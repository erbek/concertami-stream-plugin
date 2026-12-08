#include "native-login.hpp"
#include "panel-view.hpp"

#include <browser-panel.hpp>
#include <QDialog>
#include <QLabel>
#include <QVBoxLayout>

namespace {
class LoginDialog final : public QDialog {
    Q_OBJECT

public:
    LoginDialog(QWidget *parent, QCef *browser, const QUrl &url)
        : QDialog(parent, Qt::Dialog)
    {
        setWindowTitle(QStringLiteral("ConcertAmi Stream · Logowanie do OBS"));
        setWindowModality(Qt::WindowModal);
        resize(480, 620);
        auto *layout = new QVBoxLayout(this);
        view_ = browser->create_widget(this, url.toString(QUrl::FullyEncoded).toStdString());
        if (!view_) {
            layout->addWidget(new QLabel(QStringLiteral("Nie udało się uruchomić okna logowania."), this));
            return;
        }
        layout->addWidget(view_);
        connect(view_, SIGNAL(urlChanged(QString)), this, SLOT(navigationChanged(QString)));
    }

    QString code() const { return code_; }

private slots:
    void navigationChanged(const QString &address)
    {
        const QUrl url(address);
        if (url.scheme() != QStringLiteral("https") || url.host() != QStringLiteral("stream.concertami.com") ||
            url.port(443) != 443 || url.path() != QStringLiteral("/native-callback"))
            return;

        code_ = url.fragment();
        accept();
    }

private:
    QCefWidget *view_ = nullptr;
    QString code_;
};

class WindowsLogin final : public NativeLogin {
public:
    WindowsLogin(QWidget *parent, QCef *browser) : parent_(parent), browser_(browser) {}

    void open(const QUrl &url, Completion complete) override
    {
        auto *dialog = new LoginDialog(parent_, browser_, url);
        QObject::connect(dialog, &QDialog::finished, dialog, [dialog, complete = std::move(complete)](int result) {
            const QString code = dialog->code();
            dialog->deleteLater();
            if (result == QDialog::Accepted)
                complete(code, {});
            else
                complete({}, QStringLiteral("Logowanie anulowane."));
        });
        dialog->open();
    }

private:
    QWidget *parent_;
    QCef *browser_;
};
}

std::unique_ptr<NativeLogin> makeNativeLogin(QWidget *parent, QCef *browser)
{
    return std::make_unique<WindowsLogin>(parent, browser);
}

namespace {
class WindowsPanelView final : public PanelView {
    Q_OBJECT

public:
    WindowsPanelView(QWidget *parent, QCefWidget *view, PanelAction action)
        : PanelView(parent), view_(view), action_(std::move(action))
    {
        auto *layout = new QVBoxLayout(this);
        layout->setContentsMargins(0, 0, 0, 0);
        layout->addWidget(view_);
        connect(view_, SIGNAL(urlChanged(QString)), this, SLOT(navigationChanged(QString)));
        connect(view_, SIGNAL(titleChanged(QString)), this, SLOT(titleChanged(QString)));
    }

    void navigate(const QUrl &url) override
    {
        view_->setURL(url.toString(QUrl::FullyEncoded).toStdString());
    }

    void executeScript(const QString &script) override
    {
        view_->executeJavaScript(script.toStdString());
    }

private slots:
    void navigationChanged(const QString &address)
    {
        const QUrl url(address);
        const auto query = url.query();
        streamPanel_ = url.scheme() == QStringLiteral("https") && url.host() == QStringLiteral("stream.concertami.com") &&
                       url.port(443) == 443 && url.path() == QStringLiteral("/obs") &&
                       (query == QStringLiteral("native=2&docks=1&oauth=1&ig=1&optimize=1") ||
                        query == QStringLiteral("native=2&view=transmission&optimize=1"));
    }

    void titleChanged(const QString &title)
    {
        if (!streamPanel_) return;
        const auto prefix = QStringLiteral("ConcertAmi Stream · OBS:");
        if (title == QStringLiteral("ConcertAmi Stream · Zaloguj")) action_(QStringLiteral("login"));
        else if (title.startsWith(prefix)) action_(title.mid(prefix.size()));
    }

private:
    QCefWidget *view_;
    const PanelAction action_;
    bool streamPanel_ = false;
};
}

PanelView *makePanelView(QWidget *parent, QCef *browser, const QUrl &url, PanelAction action)
{
    auto *view = browser->create_widget(parent, url.toString(QUrl::FullyEncoded).toStdString());
    return view ? new WindowsPanelView(parent, view, std::move(action)) : nullptr;
}

#include "native-login-win.moc"

#include "transport.hpp"
#include <QPointer>
#include <QThreadPool>
#include <windows.h>
#include <winhttp.h>

namespace {
struct InternetHandle {
    HINTERNET value = nullptr;
    ~InternetHandle() { if (value) WinHttpCloseHandle(value); }
};

std::pair<int, QByteArray> sendJson(const QUrl &url, const QByteArray &body)
{
    InternetHandle agent{WinHttpOpen(L"ConcertAmi Stream for OBS", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                                     WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0)};
    if (!agent.value) return {};
    WinHttpSetTimeouts(agent.value, 5000, 5000, 5000, 8000);
    const auto host = url.host().toStdWString();
    InternetHandle origin{WinHttpConnect(agent.value, host.c_str(), INTERNET_DEFAULT_HTTPS_PORT, 0)};
    if (!origin.value) return {};
    const auto path = url.path(QUrl::FullyEncoded).toStdWString();
    InternetHandle request{WinHttpOpenRequest(origin.value, L"POST", path.c_str(), nullptr,
                                             WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE)};
    if (!request.value) return {};
    DWORD redirects = WINHTTP_OPTION_REDIRECT_POLICY_NEVER;
    WinHttpSetOption(request.value, WINHTTP_OPTION_REDIRECT_POLICY, &redirects, sizeof(redirects));
    const auto size = static_cast<DWORD>(body.size());
    if (!WinHttpSendRequest(request.value,
            L"Content-Type: application/json\r\nOrigin: https://stream.concertami.com\r\n",
            static_cast<DWORD>(-1L), const_cast<char *>(body.constData()), size, size, 0) ||
        !WinHttpReceiveResponse(request.value, nullptr))
        return {};

    DWORD status = 0;
    DWORD length = sizeof(status);
    if (!WinHttpQueryHeaders(request.value, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                             WINHTTP_HEADER_NAME_BY_INDEX, &status, &length, WINHTTP_NO_HEADER_INDEX))
        return {};

    QByteArray response;
    char chunk[4096];
    DWORD read = 0;
    do {
        if (!WinHttpReadData(request.value, chunk, sizeof(chunk), &read)) return {};
        response.append(chunk, read);
        if (response.size() > 65536) return {};
    } while (read);
    return {static_cast<int>(status), response};
}
}

void postJson(QObject *owner, QThreadPool &pool, const QUrl &url, const QByteArray &body, TransportResponse done)
{
    pool.start([owner, url, body, done = std::move(done)]() {
        auto [status, response] = sendJson(url, body);
        QMetaObject::invokeMethod(owner, [done, status, response] { done(status, response); }, Qt::QueuedConnection);
    });
}
