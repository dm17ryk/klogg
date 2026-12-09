#pragma once

#include <QByteArray>
#include <QHash>
#include <QObject>
#include <QPointer>
#include <QString>
#include <QUrl>
#include <functional>

class QNetworkAccessManager;
class QNetworkReply;
class QTcpServer;
class QTcpSocket;
class QTimer;

// Sign in with GitHub (issue #339): the OAuth web flow with a loopback redirect and PKCE.
//   1. CILogg listens on http://127.0.0.1:<random port>/callback.
//   2. It opens GitHub's authorize page in the default browser, with a random `state` and an S256
//      code challenge.
//   3. The first request to /callback ends the listening. CILogg checks `state`, answers the
//      browser with a "You can close this tab" page and exchanges the code, with the PKCE verifier
//      and the client secret, for a token.
//   4. A timeout (5 minutes) or Cancel ends the flow as well.
namespace cilogg::github {
// The OAuth App (registered by the CILogg maintainers). The client ID is public; the client
// secret is injected by the build (src/github/CMakeLists.txt) and never committed.
struct OAuthApp {
    QString clientId;
    QByteArray clientSecret;

    bool usable() const
    {
        return !clientId.isEmpty() && !clientSecret.isEmpty();
    }
    // The app this build was configured with; not usable when the build had no secret.
    static OAuthApp fromBuild();
};

// GitHub's addresses; the tests point them at a local fake.
struct Endpoints {
    QUrl authorize;
    QUrl token;
    QUrl api; // https://api.github.com, no trailing "/"

    static Endpoints gitHub();
    QUrl apiUrl( const QString& path ) const;
};

// The scope CILogg asks for: private plugin repositories (CiloggPluginsPrivate) need `repo`.
inline const QString RequestedScope = QStringLiteral( "repo" );

// `bytes` random bytes as unpadded base64url: the `state` and the PKCE code verifier.
QByteArray randomUrlSafe( int bytes );
// The S256 code challenge of a verifier: unpadded base64url of its SHA-256 (RFC 7636 4.2).
QByteArray pkceChallenge( const QByteArray& verifier );
// GitHub's authorize page for this flow.
QUrl authorizeUrl( const OAuthApp& app, const Endpoints& endpoints, const QUrl& redirectUri,
                   const QByteArray& state, const QByteArray& challenge );

class LoopbackFlow final : public QObject {
    Q_OBJECT

public:
    static constexpr int DefaultTimeoutMs = 5 * 60 * 1000;
    static constexpr int ExchangeTimeoutMs = 30 * 1000;
    // A browser request larger than this is not a callback.
    static constexpr int MaxRequestBytes = 16 * 1024;
    // How long an answered browser connection may take to flush and close after the flow ends.
    static constexpr int ResponseLingerMs = 10 * 1000;

    enum class Outcome {
        Succeeded,
        Cancelled,
        TimedOut,
        StateMismatch,
        Denied,
        ListenFailed,
        BrowserFailed,
        ExchangeFailed
    };
    Q_ENUM( Outcome )

    // Opens the authorize page; false when no browser could be started.
    using BrowserOpener = std::function<bool( const QUrl& url )>;

    LoopbackFlow( OAuthApp app, Endpoints endpoints, QNetworkAccessManager* network,
                  QObject* parent = nullptr );
    ~LoopbackFlow() override;

    // Listens, then opens the authorize page. finished() follows exactly once, also when start()
    // fails (asynchronously, like every other outcome). False when the flow ran already.
    bool start( BrowserOpener opener, int timeoutMs = DefaultTimeoutMs );
    void cancel();
    bool isRunning() const
    {
        return running_;
    }
    // The port of the loopback listener while it listens; 0 otherwise.
    quint16 port() const;
    // The token after Succeeded, once; the flow keeps no copy.
    QByteArray takeToken();
    // Gets the token GitHub still issues for an exchange that was running when the flow ended
    // (Cancel, timeout), so the owner can revoke it. Without a sink that exchange is aborted.
    using AbandonedTokenSink = std::function<void( QByteArray token )>;
    void setAbandonedTokenSink( AbandonedTokenSink sink )
    {
        abandonedTokenSink_ = std::move( sink );
    }

    static QString outcomeText( Outcome outcome );

Q_SIGNALS:
    // `message` is shown to the user; it never holds the code or the token.
    void finished( Outcome outcome, const QString& message );

private:
    void acceptConnection();
    void readRequest( QTcpSocket* socket );
    void handleCallback( QTcpSocket* socket, const QUrl& target );
    void exchange( const QByteArray& code );
    void handleExchangeReply( QNetworkReply* reply );
    void respond( QTcpSocket* socket, int status, const QString& title, const QString& text );
    void finish( Outcome outcome, const QString& detail = {} );
    void stopListening();
    void abandonExchange();

    OAuthApp app_;
    AbandonedTokenSink abandonedTokenSink_;
    Endpoints endpoints_;
    QPointer<QNetworkAccessManager> network_;
    QTcpServer* server_ = nullptr;
    QTimer* timeout_ = nullptr;
    QPointer<QNetworkReply> exchangeReply_;
    // Browser connections still being read, with what they sent so far.
    QHash<QTcpSocket*, QByteArray> requests_;
    QByteArray state_;
    QByteArray verifier_;
    QByteArray token_;
    QUrl redirectUri_;
    bool started_ = false;
    bool running_ = false;
    bool callbackSeen_ = false;
};
} // namespace cilogg::github
