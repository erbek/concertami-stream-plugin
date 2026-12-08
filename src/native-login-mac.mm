#include "native-login.hpp"

#include <QWidget>
#import <AppKit/AppKit.h>
#import <AuthenticationServices/AuthenticationServices.h>

@interface ConcertAmiAuthAnchor : NSObject <ASWebAuthenticationPresentationContextProviding>
@property(nonatomic, weak) NSWindow *window;
@end

@implementation ConcertAmiAuthAnchor
- (ASPresentationAnchor)presentationAnchorForWebAuthenticationSession:(ASWebAuthenticationSession *)session
{
    (void)session;
    return self.window;
}
@end

namespace {
class MacLogin final : public NativeLogin {
public:
    explicit MacLogin(QWidget *parent) : parent_(parent) {}
    ~MacLogin() override { [session_ cancel]; }

    void open(const QUrl &url, Completion complete) override
    {
        auto *view = (__bridge NSView *)reinterpret_cast<void *>(parent_->window()->winId());
        anchor_ = [[ConcertAmiAuthAnchor alloc] init];
        anchor_.window = view.window;
        if (!anchor_.window) {
            complete({}, QStringLiteral("OBS nie ma aktywnego okna do logowania."));
            return;
        }

        NSURL *login = [NSURL URLWithString:url.toString(QUrl::FullyEncoded).toNSString()];
        auto handler = ^(NSURL *callback, NSError *error) {
            if (!callback) {
                const bool canceled = [error.domain isEqualToString:ASWebAuthenticationSessionErrorDomain] &&
                                      error.code == ASWebAuthenticationSessionErrorCodeCanceledLogin;
                complete({}, canceled ? QStringLiteral("Logowanie anulowane.")
                                      : QStringLiteral("Nie udało się otworzyć sesji logowania macOS."));
                return;
            }

            NSURLComponents *parts = [NSURLComponents componentsWithURL:callback resolvingAgainstBaseURL:NO];
            if (![parts.scheme isEqualToString:@"concertami-obs"] ||
                ![parts.host isEqualToString:@"authenticated"]) {
                complete({}, QStringLiteral("Otrzymano nieprawidłową odpowiedź logowania."));
                return;
            }

            for (NSURLQueryItem *item in parts.queryItems) {
                if ([item.name isEqualToString:@"code"]) {
                    complete(QString::fromNSString(item.value), {});
                    return;
                }
            }
            complete({}, QStringLiteral("Brakuje odpowiedzi ConcertAmi."));
        };

        if (@available(macOS 14.4, *)) {
            session_ = [[ASWebAuthenticationSession alloc]
                initWithURL:login
                callback:[ASWebAuthenticationSessionCallback callbackWithCustomScheme:@"concertami-obs"]
                completionHandler:handler];
        } else {
            session_ = [[ASWebAuthenticationSession alloc]
                initWithURL:login callbackURLScheme:@"concertami-obs" completionHandler:handler];
        }
        session_.presentationContextProvider = anchor_;
        if (![session_ start])
            complete({}, QStringLiteral("Nie udało się uruchomić logowania systemowego."));
    }

private:
    QWidget *parent_;
    __strong ConcertAmiAuthAnchor *anchor_ = nil;
    __strong ASWebAuthenticationSession *session_ = nil;
};
}

std::unique_ptr<NativeLogin> makeNativeLogin(QWidget *parent, QCef *)
{
    return std::make_unique<MacLogin>(parent);
}

#include "panel-view.hpp"
#import <WebKit/WebKit.h>

@interface ConcertAmiPlatformPopup : NSObject <WKUIDelegate, WKScriptMessageHandler>
@property(nonatomic, copy) void (^panelAction)(NSString *);
@end

@implementation ConcertAmiPlatformPopup
- (void)userContentController:(WKUserContentController *)controller
      didReceiveScriptMessage:(WKScriptMessage *)message
{
    (void)controller;
    WKSecurityOrigin *origin = message.frameInfo.securityOrigin;
    if (message.frameInfo.isMainFrame && [origin.protocol isEqualToString:@"https"] &&
        [origin.host isEqualToString:@"stream.concertami.com"] && (origin.port == 0 || origin.port == 443) &&
        [message.frameInfo.request.URL.path isEqualToString:@"/obs"] &&
        [message.body isKindOfClass:[NSString class]] && self.panelAction) {
        self.panelAction(message.body);
    }
}

- (WKWebView *)webView:(WKWebView *)webView
    createWebViewWithConfiguration:(WKWebViewConfiguration *)configuration
    forNavigationAction:(WKNavigationAction *)navigationAction
    windowFeatures:(WKWindowFeatures *)windowFeatures
{
    (void)webView; (void)configuration; (void)windowFeatures;
    NSURL *url = navigationAction.request.URL;
    if ([url.scheme isEqualToString:@"https"] &&
        ([url.host isEqualToString:@"accounts.google.com"] || [url.host isEqualToString:@"www.facebook.com"] ||
         [url.host isEqualToString:@"studio.youtube.com"])) {
        [[NSWorkspace sharedWorkspace] openURL:url];
    }
    return nil;
}
@end

namespace {
class MacPanelView final : public PanelView {
public:
    MacPanelView(QWidget *parent, const QUrl &url, PanelAction action) : PanelView(parent)
    {
        setAttribute(Qt::WA_NativeWindow);
        auto *host = (__bridge NSView *)reinterpret_cast<void *>(winId());
        popup_ = [[ConcertAmiPlatformPopup alloc] init];
        popup_.panelAction = ^(NSString *value) { action(QString::fromNSString(value)); };
        auto *config = [WKWebViewConfiguration new];
        [config.userContentController addScriptMessageHandler:popup_ name:@"concertAmiLogin"];
        webView_ = [[WKWebView alloc] initWithFrame:host.bounds configuration:config];
        webView_.UIDelegate = popup_;
        webView_.autoresizingMask = NSViewWidthSizable | NSViewHeightSizable;
        [host addSubview:webView_];
        navigate(url);
    }

    ~MacPanelView() override
    {
        [webView_.configuration.userContentController removeScriptMessageHandlerForName:@"concertAmiLogin"];
        [webView_ removeFromSuperview];
    }

    void navigate(const QUrl &url) override
    {
        NSURL *address = [NSURL URLWithString:url.toString(QUrl::FullyEncoded).toNSString()];
        [webView_ loadRequest:[NSURLRequest requestWithURL:address]];
    }

    void executeScript(const QString &script) override
    {
        [webView_ evaluateJavaScript:script.toNSString() completionHandler:nil];
    }

private:
    __strong WKWebView *webView_ = nil;
    __strong ConcertAmiPlatformPopup *popup_ = nil;
};
}

PanelView *makePanelView(QWidget *parent, QCef *, const QUrl &url, PanelAction action)
{
    return new MacPanelView(parent, url, std::move(action));
}

#include "transport.hpp"
#include <QPointer>

@interface ConcertAmiNoRedirects : NSObject <NSURLSessionTaskDelegate>
@end

@implementation ConcertAmiNoRedirects
- (void)URLSession:(NSURLSession *)session task:(NSURLSessionTask *)task
    willPerformHTTPRedirection:(NSHTTPURLResponse *)response
    newRequest:(NSURLRequest *)request completionHandler:(void (^)(NSURLRequest *))completionHandler
{
    (void)session; (void)task; (void)response; (void)request;
    completionHandler(nil);
}
@end

void postJson(QObject *owner, QThreadPool &, const QUrl &url, const QByteArray &body, TransportResponse done)
{
    auto *address = [NSURL URLWithString:url.toString(QUrl::FullyEncoded).toNSString()];
    auto *request = [NSMutableURLRequest requestWithURL:address cachePolicy:NSURLRequestReloadIgnoringLocalCacheData
                                        timeoutInterval:8];
    request.HTTPMethod = @"POST";
    request.HTTPBody = [NSData dataWithBytes:body.constData() length:body.size()];
    [request setValue:@"application/json" forHTTPHeaderField:@"Content-Type"];
    [request setValue:@"https://stream.concertami.com" forHTTPHeaderField:@"Origin"];
    auto *config = NSURLSessionConfiguration.ephemeralSessionConfiguration;
    config.timeoutIntervalForResource = 10;
    auto *session = [NSURLSession sessionWithConfiguration:config
                                                  delegate:[ConcertAmiNoRedirects new] delegateQueue:NSOperationQueue.mainQueue];
    const QPointer<QObject> target(owner);
    [[session dataTaskWithRequest:request completionHandler:^(NSData *responseBody, NSURLResponse *response, NSError *) {
        if (target) {
            auto *http = [response isKindOfClass:NSHTTPURLResponse.class] ? (NSHTTPURLResponse *)response : nil;
            done((int)http.statusCode, QByteArray((const char *)responseBody.bytes, responseBody.length));
        }
    }] resume];
    [session finishTasksAndInvalidate];
}
