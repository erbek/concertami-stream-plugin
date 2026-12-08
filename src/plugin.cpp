#include "native-login.hpp"
#include "panel-view.hpp"
#include "transport.hpp"

#include <obs-module.h>
#include <obs-frontend-api.h>
#include <util/config-file.h>
#ifdef _WIN32
#include <browser-panel.hpp>
#endif

#include <QCryptographicHash>
#include <QDesktopServices>
#include <QDir>
#include <QDockWidget>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QPointer>
#include <QRandomGenerator>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSettings>
#include <QTimer>
#include <QThreadPool>
#include <QVBoxLayout>
#include <algorithm>

OBS_DECLARE_MODULE()

namespace {
constexpr auto dockId = "concertami-stream-native";
constexpr auto transmissionDockId = "concertami-stream-transmission";
const auto panelOrigin = QStringLiteral("https://stream.concertami.com");
const auto panelUrl = panelOrigin + QStringLiteral("/obs?native=2&docks=1&oauth=1&ig=1&optimize=1");
const auto transmissionUrl = panelOrigin + QStringLiteral("/obs?native=2&view=transmission&optimize=1");

bool isProviderAuthorization(const QUrl &url)
{
    if (!url.isValid() || url.scheme() != QStringLiteral("https") || url.port(443) != 443 ||
        !url.userInfo().isEmpty() || url.hasFragment())
        return false;
    if (url.host() == QStringLiteral("accounts.google.com"))
        return url.path() == QStringLiteral("/o/oauth2/v2/auth");
    static const QRegularExpression metaPath(QStringLiteral("\\A/v[0-9]+\\.[0-9]+/dialog/oauth\\z"));
    return url.host() == QStringLiteral("www.facebook.com") && metaPath.match(url.path()).hasMatch();
}

bool isToken(const QString &value)
{
    static const QRegularExpression token(QStringLiteral("\\A[a-f0-9]{64}\\z"));
    return token.match(value).hasMatch();
}

QString activeProfile()
{
    char *profile = obs_frontend_get_current_profile();
    const auto name = QString::fromUtf8(profile);
    bfree(profile);
    return name;
}

QString ingestProfileState()
{
    auto *current = obs_frontend_get_streaming_service();
    if (!current) return QStringLiteral("empty");
    const auto type = QString::fromUtf8(obs_service_get_type(current));
    auto *settings = obs_service_get_settings(current);
    const auto server = QString::fromUtf8(obs_data_get_string(settings, "server"));
    const auto key = QString::fromUtf8(obs_data_get_string(settings, "key"));
    const auto serviceName = QString::fromUtf8(obs_data_get_string(settings, "service"));
    obs_data_release(settings);
    const QUrl url(server);
    if (type == QStringLiteral("rtmp_custom") && url.scheme() == QStringLiteral("rtmps") &&
        url.host() == QStringLiteral("stream.concertami.com") && url.path() == QStringLiteral("/live") && !key.isEmpty()) {
        return QStringLiteral("ready");
    }
    if (!server.isEmpty() || !key.isEmpty() || !serviceName.isEmpty() ||
        (type != QStringLiteral("rtmp_custom") && type != QStringLiteral("rtmp_common"))) {
        return QStringLiteral("existing");
    }
    return QStringLiteral("empty");
}

QString configureIngest(const QJsonObject &result, const QString &loginProfile)
{
    const auto server = result.value(QStringLiteral("ingestServer")).toString();
    const auto key = result.value(QStringLiteral("ingestKey")).toString();
    const QUrl url(server);
    static const QRegularExpression keyFormat(QStringLiteral("\\A[A-Za-z0-9_-]{32,64}\\z"));
    if (!url.isValid() || url.scheme() != QStringLiteral("rtmps") || url.host() != QStringLiteral("stream.concertami.com") ||
        (url.port(443) != 1936 && url.port(443) != 443) || url.path() != QStringLiteral("/live") ||
        url.authority().contains(QLatin1Char('@')) || url.hasQuery() || url.hasFragment() || !keyFormat.match(key).hasMatch()) {
        return QStringLiteral("invalid");
    }
    if (loginProfile.isEmpty() || loginProfile != activeProfile() || obs_frontend_streaming_active()) {
        return QStringLiteral("skipped");
    }

    const auto current = ingestProfileState();
    if (current != QStringLiteral("empty")) return current;

    auto *settings = obs_data_create();
    obs_data_set_string(settings, "server", server.toUtf8().constData());
    obs_data_set_string(settings, "key", key.toUtf8().constData());
    auto *service = obs_service_create("rtmp_custom", "ConcertAmi Stream", settings, nullptr);
    obs_data_release(settings);
    if (!service) return QStringLiteral("invalid");
    obs_frontend_set_streaming_service(service);
    obs_frontend_save_streaming_service();
    obs_service_release(service);
    return QStringLiteral("ready");
}

bool writeEncoderFile(const QString &path, const QByteArray &data)
{
    QSaveFile file(path);
    return file.open(QIODevice::WriteOnly) && file.write(data) == data.size() && file.commit();
}

QString optimizeObs()
{
    if (obs_frontend_streaming_active() || obs_frontend_recording_active() ||
        obs_frontend_replay_buffer_active() || obs_frontend_virtualcam_active() || obs_video_active()) {
        return QStringLiteral("Zakończ nadawanie, nagrywanie oraz działanie kamery wirtualnej lub bufora powtórek.");
    }
    if (ingestProfileState() != QStringLiteral("ready")) {
        return QStringLiteral("Wybierz profil OBS z serwerem ConcertAmi Stream i ponów próbę.");
    }

    auto *config = obs_frontend_get_profile_config();
    char *rawProfilePath = obs_frontend_get_current_profile_path();
    const auto profilePath = QString::fromUtf8(rawProfilePath);
    bfree(rawProfilePath);
    if (!config || profilePath.isEmpty() || !obs_get_encoder_codec("obs_x264") || !obs_get_encoder_codec("ffmpeg_aac")) {
        return QStringLiteral("Nie udało się odczytać profilu OBS lub znaleźć enkoderów H.264 i AAC.");
    }

    const auto baseWidth = config_get_uint(config, "Video", "BaseCX");
    const auto baseHeight = config_get_uint(config, "Video", "BaseCY");
    if (baseWidth < 4 || baseHeight < 2) return QStringLiteral("Sprawdź rozdzielczość bazową w ustawieniach OBS.");
    const bool portrait = baseHeight > baseWidth;
    const double scale = std::min({1.0, (portrait ? 720.0 : 1280.0) / baseWidth,
                                  (portrait ? 1280.0 : 720.0) / baseHeight});
    const auto width = static_cast<unsigned>(baseWidth * scale) & ~3u;
    const auto height = static_cast<unsigned>(baseHeight * scale) & ~1u;
    if (width < 4 || height < 2) return QStringLiteral("Sprawdź proporcje obrazu w ustawieniach OBS.");

    const auto encoderPath = QDir(profilePath).filePath(QStringLiteral("streamEncoder.json"));
    QFile previous(encoderPath);
    const bool hadEncoderFile = previous.exists();
    if (hadEncoderFile && !previous.open(QIODevice::ReadOnly)) {
        return QStringLiteral("Nie udało się odczytać ustawień enkodera OBS.");
    }
    const auto oldEncoder = hadEncoderFile ? previous.readAll() : QByteArray{};
    if (hadEncoderFile) previous.close();
    auto *encoder = hadEncoderFile ? obs_data_create_from_json(oldEncoder.constData()) : obs_data_create();
    if (!encoder) return QStringLiteral("Nie udało się odczytać ustawień enkodera OBS.");
    obs_data_set_string(encoder, "rate_control", "CBR");
    obs_data_set_int(encoder, "bitrate", 4000);
    obs_data_set_int(encoder, "keyint_sec", 2);
    obs_data_set_string(encoder, "preset", "veryfast");
    obs_data_set_string(encoder, "x264opts", "");
    const bool encoderSaved = writeEncoderFile(encoderPath, QByteArray(obs_data_get_json(encoder)));
    obs_data_release(encoder);
    if (!encoderSaved) return QStringLiteral("Nie udało się zapisać ustawień enkodera OBS.");

    struct Setting {
        const char *section;
        const char *key;
        QByteArray value;
        QByteArray previous;
        bool hadUserValue = false;
    };
    Setting settings[] = {
        {"Output", "Mode", "Advanced"}, {"AdvOut", "Encoder", "obs_x264"},
        {"AdvOut", "AudioEncoder", "ffmpeg_aac"}, {"AdvOut", "TrackIndex", "1"},
        {"AdvOut", "Track1Bitrate", "160"}, {"AdvOut", "UseRescale", "false"},
        {"AdvOut", "RescaleFilter", "0"}, {"AdvOut", "VodTrackEnabled", "false"},
        {"Video", "FPSType", "0"}, {"Video", "FPSCommon", "30"},
        {"Video", "OutputCX", QByteArray::number(width)}, {"Video", "OutputCY", QByteArray::number(height)}
    };
    for (auto &setting : settings) {
        setting.hadUserValue = config_has_user_value(config, setting.section, setting.key);
        if (setting.hadUserValue) setting.previous = config_get_string(config, setting.section, setting.key);
        config_set_string(config, setting.section, setting.key, setting.value.constData());
    }
    if (config_save_safe(config, "concertami-tmp", "concertami-bak") != CONFIG_SUCCESS) {
        for (const auto &setting : settings) {
            if (setting.hadUserValue) config_set_string(config, setting.section, setting.key, setting.previous.constData());
            else config_remove_value(config, setting.section, setting.key);
        }
        const bool restored = hadEncoderFile ? writeEncoderFile(encoderPath, oldEncoder) : QFile::remove(encoderPath);
        return restored ? QStringLiteral("Nie udało się zapisać profilu OBS.")
                        : QStringLiteral("Nie udało się zapisać profilu ani przywrócić pliku enkodera OBS.");
    }
    return QStringLiteral("Zapisano %1 × %2, 30 FPS, H.264 4000 kb/s, AAC 160 kb/s i klatki kluczowe co 2 s. Uruchom OBS ponownie przed nadawaniem.")
        .arg(width).arg(height);
}

class StreamDock final : public QWidget {
public:
    explicit StreamDock(QCef *browser) : browserApi_(browser) {}

    void initializeView()
    {
        auto *layout = new QVBoxLayout(this);
        layout->setContentsMargins(0, 0, 0, 0);
        view_ = makePanelView(this, browserApi_, QUrl(panelUrl), [this](const QString &action) {
            panelAction(view_, action);
        });
        if (view_) {
            layout->addWidget(view_);
        } else {
            layout->addStretch();
            auto *message = new QLabel(QStringLiteral("Nie udało się załadować panelu ConcertAmi Stream."), this);
            message->setWordWrap(true);
            layout->addWidget(message);
        }
    }

    void registerTransmission()
    {
        auto *content = new QWidget;
        content->setMinimumSize(240, 150);
        auto *layout = new QVBoxLayout(content);
        layout->setContentsMargins(0, 0, 0, 0);
        if (!obs_frontend_add_dock_by_id(transmissionDockId, "ConcertAmi Transmisja", content)) {
            delete content;
            blog(LOG_WARNING, "[ConcertAmi Stream] Could not register the transmission dock");
            return;
        }
        transmissionDock_ = qobject_cast<QDockWidget *>(content->parentWidget());
        if (transmissionDock_) {
            transmissionDock_->setFloating(false);
            transmissionDock_->hide();
        }
        const QPointer<StreamDock> dock(this);
        transmissionView_ = makePanelView(content, browserApi_, QUrl(transmissionUrl), [dock](const QString &action) {
            if (dock) dock->panelAction(dock->transmissionView_, action);
        });
        if (!transmissionView_) {
            obs_frontend_remove_dock(transmissionDockId);
            blog(LOG_WARNING, "[ConcertAmi Stream] Could not load the transmission view");
            return;
        }
        layout->addWidget(transmissionView_);
    }

private:
    void notifyPanel(PanelView *view, const QString &event, const QString &message)
    {
        if (!view) return;
        const auto arguments = QJsonDocument(QJsonArray{message}).toJson(QJsonDocument::Compact);
        view->executeScript(QStringLiteral("window.dispatchEvent(new CustomEvent('%1',{detail:%2[0]}));")
                             .arg(event, QString::fromUtf8(arguments)));
    }

    void panelAction(PanelView *view, const QString &action)
    {
        if (!view) return;
        if (action == QStringLiteral("inspect")) {
            notifyPanel(view, QStringLiteral("concertami:ingest-status"), ingestProfileState());
        } else if (view == view_ && action == QStringLiteral("clear")) {
            ingestCredentials_ = {};
            configureView_.clear();
            view_->executeScript(QStringLiteral("document.title = 'ConcertAmi Stream';"));
        } else if (view == view_ && action == QStringLiteral("transmission")) {
            view_->executeScript(QStringLiteral("document.title = 'ConcertAmi Stream';"));
            if (transmissionDock_) {
                transmissionDock_->show();
                transmissionDock_->raise();
                if (transmissionDock_->isFloating()) transmissionDock_->activateWindow();
            }
        } else if (action == QStringLiteral("optimize")) {
            notifyPanel(view, QStringLiteral("concertami:obs-optimize"), optimizeObs());
        } else if (view == view_ && action == QStringLiteral("open-instagram")) {
            const bool opened = QDesktopServices::openUrl(QUrl(QStringLiteral("https://www.instagram.com/")));
            notifyPanel(view, QStringLiteral("concertami:instagram-launch"),
                        opened ? QStringLiteral("opened") : QStringLiteral("error"));
        } else if (view == view_ && action.startsWith(QStringLiteral("authorize:"))) {
            const auto request = action.mid(10);
            const auto separator = request.indexOf(u'|');
            if (separator < 0) return;
            const auto platform = request.left(separator);
            if (platform != QStringLiteral("facebook") && platform != QStringLiteral("youtube")) return;
            const QUrl authorization = QUrl::fromEncoded(request.mid(separator + 1).toUtf8(), QUrl::StrictMode);
            const auto expectedHost = platform == QStringLiteral("facebook") ? QStringLiteral("www.facebook.com")
                                                                            : QStringLiteral("accounts.google.com");
            const bool opened = authorization.host() == expectedHost && isProviderAuthorization(authorization) &&
                                QDesktopServices::openUrl(authorization);
            notifyPanel(view, QStringLiteral("concertami:provider-auth"),
                        platform + (opened ? QStringLiteral("|opened") : QStringLiteral("|link")));
        } else if (action == QStringLiteral("configure")) {
            if (loginInProgress_) {
                notifyPanel(view, QStringLiteral("concertami:ingest-error"), QStringLiteral("Zakończ logowanie i spróbuj ponownie."));
                return;
            }
            const auto profileState = ingestProfileState();
            if (profileState != QStringLiteral("empty")) {
                notifyPanel(view, QStringLiteral("concertami:ingest-status"), profileState);
            } else if (ingestCredentials_.isEmpty()) {
                connectAccount(view);
            } else {
                notifyPanel(view, QStringLiteral("concertami:ingest-status"), configureIngest(ingestCredentials_, activeProfile()));
            }
        } else if (view == view_ && action == QStringLiteral("login")) {
            connectAccount(nullptr);
        }
    }

    void failure(const QString &message)
    {
        loginInProgress_ = false;
        if (configureView_) {
            notifyPanel(configureView_, QStringLiteral("concertami:ingest-error"), message);
            configureView_.clear();
        } else {
            notifyPanel(view_, QStringLiteral("concertami:native-login-error"), message);
        }
    }

    using Response = std::function<void(const QJsonObject &)>;
    void post(const QString &route, const QJsonObject &data, Response received)
    {
        postJson(this, network_, QUrl(panelOrigin + route), QJsonDocument(data).toJson(QJsonDocument::Compact),
                 [this, received = std::move(received)](int status, const QByteArray &response) {
            const auto body = QJsonDocument::fromJson(response).object();
            if (status != 200) {
                failure(body.value(QStringLiteral("error")).toString(QStringLiteral("Nie udało się połączyć z ConcertAmi Stream.")));
                return;
            }
            received(body);
        });
    }

    void connectAccount(PanelView *configureView)
    {
        if (!view_ || loginInProgress_) return;
        loginInProgress_ = true;
        configureView_ = configureView;
        const bool configure = configureView != nullptr;
        const auto profile = activeProfile();

        QByteArray entropy(32, Qt::Uninitialized);
        for (auto &byte : entropy)
            byte = static_cast<char>(QRandomGenerator::system()->generate() & 0xFFu);
        const QByteArray verifier = entropy.toHex();
        const auto challenge = QString::fromLatin1(QCryptographicHash::hash(verifier, QCryptographicHash::Sha256).toHex());
#ifdef Q_OS_MACOS
        const auto platform = QStringLiteral("mac");
#else
        const auto platform = QStringLiteral("windows");
#endif
        post(QStringLiteral("/api/native/start"),
             {{QStringLiteral("platform"), platform}, {QStringLiteral("challenge"), challenge}},
             [this, verifier, profile, configure](const QJsonObject &result) {
            const auto id = result.value(QStringLiteral("id")).toString();
            const QUrl url(result.value(QStringLiteral("login")).toString());
            if (!isToken(id) || url.scheme() != QStringLiteral("https") || url.host() != QStringLiteral("concertami.com") ||
                url.port(443) != 443 || url.path() != QStringLiteral("/stream-connect/native") || url.fragment() != id) {
                failure(QStringLiteral("Otrzymano nieprawidłowy adres logowania."));
                return;
            }
            auto *mainWindow = static_cast<QWidget *>(obs_frontend_get_main_window());
            if (!mainWindow) {
                failure(QStringLiteral("Nie można znaleźć okna OBS."));
                return;
            }
            login_ = makeNativeLogin(mainWindow, browserApi_);
            const QPointer<StreamDock> dock(this);
            login_->open(url, [dock, id, verifier, profile, configure](QString code, QString error) {
                if (!dock) return;
                QMetaObject::invokeMethod(dock.data(), [dock, id, verifier, code, error, profile, configure] {
                    if (!dock) return;
                    dock->finishLogin(id, verifier, code, error, profile, configure);
                }, Qt::QueuedConnection);
            });
        });
    }

    void finishLogin(const QString &id, const QByteArray &verifier, const QString &code, const QString &error,
                     const QString &profile, bool configure)
    {
        if (configure && !configureView_) {
            loginInProgress_ = false;
            return;
        }
        if (!isToken(code)) {
            failure(error.isEmpty() ? QStringLiteral("Odpowiedź logowania jest nieprawidłowa.") : error);
            return;
        }
        post(QStringLiteral("/api/native/exchange"),
             {{QStringLiteral("id"), id}, {QStringLiteral("code"), code},
              {QStringLiteral("verifier"), QString::fromLatin1(verifier)},
              {QStringLiteral("ingestControl"), QStringLiteral("manual")}},
             [this, profile, configure](const QJsonObject &result) {
            const auto handoff = result.value(QStringLiteral("handoff")).toString();
            if (!isToken(handoff)) {
                failure(QStringLiteral("Nie udało się otworzyć sesji panelu."));
                return;
            }
            loginInProgress_ = false;
            if (configure && !configureView_) return;
            ingestCredentials_ = {
                {QStringLiteral("ingestServer"), result.value(QStringLiteral("ingestServer"))},
                {QStringLiteral("ingestKey"), result.value(QStringLiteral("ingestKey"))}
            };
            if (configure) {
                notifyPanel(configureView_, QStringLiteral("concertami:ingest-status"), configureIngest(ingestCredentials_, profile));
                configureView_.clear();
            } else {
                QUrl address(panelUrl);
                address.setFragment(QStringLiteral("native=") + handoff);
                view_->navigate(address);
            }
            if (auto *window = static_cast<QWidget *>(obs_frontend_get_main_window())) {
                window->raise();
                window->activateWindow();
            }
        });
    }

    QCef *browserApi_;
    QThreadPool network_;
    PanelView *view_ = nullptr;
    QPointer<PanelView> transmissionView_;
    QPointer<QDockWidget> transmissionDock_;
    QPointer<PanelView> configureView_;
    bool loginInProgress_ = false;
    QJsonObject ingestCredentials_;
    std::unique_ptr<NativeLogin> login_;
};

QPointer<QWidget> panel;
QPointer<QTimer> startupTimer;
QCef *browserApi = nullptr;

void registerDock()
{
    auto *dock = new StreamDock(browserApi);
    if (!obs_frontend_add_dock_by_id(dockId, "ConcertAmi Stream", dock)) {
        delete dock;
        return;
    }
    panel = dock;
    QSettings preferences(QStringLiteral("ConcertAmi"), QStringLiteral("OBS Stream"));
    if (auto *container = qobject_cast<QDockWidget *>(dock->parentWidget())) {
        container->setFloating(false);
        if (!preferences.value(QStringLiteral("dockShown")).toBool()) {
            container->show();
            preferences.setValue(QStringLiteral("dockShown"), true);
        } else {
            container->hide();
        }
    }
    dock->initializeView();
    dock->registerTransmission();
}

void setupDock()
{
    auto *mainWindow = static_cast<QWidget *>(obs_frontend_get_main_window());
    if (!mainWindow) return;
#ifdef Q_OS_MACOS
    QTimer::singleShot(0, mainWindow, registerDock);
#else
    startupTimer = new QTimer(mainWindow);
    startupTimer->setInterval(200);
    QObject::connect(startupTimer.data(), &QTimer::timeout, mainWindow, [attempts = 0]() mutable {
        if (!browserApi) {
            browserApi = obs_browser_init_panel();
            if (browserApi) browserApi->init_browser();
        }
        if (browserApi && browserApi->initialized()) {
            startupTimer->stop();
            registerDock();
        } else if (++attempts >= 50) {
            startupTimer->stop();
            blog(LOG_WARNING, "[ConcertAmi Stream] OBS browser panels unavailable");
        }
    });
    startupTimer->start();
#endif
}

void frontendEvent(enum obs_frontend_event event, void *)
{
    if (event == OBS_FRONTEND_EVENT_FINISHED_LOADING) setupDock();
    if (event == OBS_FRONTEND_EVENT_EXIT && startupTimer) startupTimer->stop();
}
}

bool obs_module_load(void)
{
    obs_frontend_add_event_callback(frontendEvent, nullptr);
    return true;
}

void obs_module_unload(void)
{
    obs_frontend_remove_event_callback(frontendEvent, nullptr);
    if (startupTimer) delete startupTimer.data();
    if (panel) {
        obs_frontend_remove_dock(transmissionDockId);
        obs_frontend_remove_dock(dockId);
    }
    browserApi = nullptr;
}
