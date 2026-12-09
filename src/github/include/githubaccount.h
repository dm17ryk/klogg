#pragma once

#include "githuboauth.h"
#include "githubtokenstore.h"

#include <QDateTime>
#include <QList>
#include <QObject>
#include <QPair>
#include <QPointer>
#include <QVariantMap>
#include <functional>
#include <memory>
#include <optional>

class QNetworkAccessManager;
class QNetworkReply;

// The GitHub account CILogg is signed in with (issue #339). The update check and GitHub plugin
// repositories send its token to api.github.com, which raises GitHub's limit from 60 to 5000
// requests per hour. The token stays in this object and the credential store: status() and every
// command report the state, the login and the rate limit, never the token.
namespace cilogg::github {
// GitHub's core API rate limit as last seen.
struct RateLimit {
    int limit = -1;
    int remaining = -1;
    QDateTime reset;
    QDateTime checkedAt;
    bool authenticated = false;

    bool known() const
    {
        return limit >= 0 && remaining >= 0;
    }
    QVariantMap toVariantMap() const;
    // The x-ratelimit-* headers of a reply from api.github.com; nothing when they are missing or
    // describe another resource than "core".
    static std::optional<RateLimit> fromHeaders( const QNetworkReply& reply, bool authenticated );
};

class GitHubAccount final : public QObject {
    Q_OBJECT

public:
    enum class State { Loading, SignedOut, SignedIn, Expired };
    Q_ENUM( State )

    GitHubAccount( OAuthApp app, Endpoints endpoints, std::unique_ptr<TokenStore> store,
                   QObject* parent = nullptr );
    ~GitHubAccount() override;

    // The account of this process, with the build's OAuth App and the operating system credential
    // store, loaded on first use. Main thread only.
    static GitHubAccount& shared();

    // Whether this build can sign in (it has an OAuth App with a secret).
    bool canSignIn() const
    {
        return app_.usable();
    }
    State state() const
    {
        return state_;
    }
    QString login() const
    {
        return login_;
    }
    // From the browser step until GitHub confirmed the new token (GET /user).
    bool isSigningIn() const
    {
        return flow_ != nullptr || confirming_ || persisting_;
    }
    bool isLoaded() const
    {
        return state_ != State::Loading;
    }

    // Reads the stored sign-in once; later calls do nothing.
    void load();
    // Runs `callback` once the stored sign-in was read: at once when it was, otherwise later on
    // `context`'s thread, and never after `context` is gone.
    void whenLoaded( QObject* context, std::function<void()> callback );

    // "Bearer <token>" while signed in; empty when signed out, expired or still loading.
    QByteArray authorization() const;

    // Starts the browser sign-in; false when this build cannot sign in or one is running.
    // signInFinished() follows.
    bool startSignIn( LoopbackFlow::BrowserOpener opener,
                      int timeoutMs = LoopbackFlow::DefaultTimeoutMs );
    void cancelSignIn();
    // Deletes the stored token and asks GitHub to revoke it (best effort). `done` gets the
    // credential store's error, empty when it deleted the token.
    void signOut( std::function<void( const QString& error )> done = {} );

    // GitHub answered 401 to a request that carried `authorizationUsed`: when that is still the
    // current sign-in, it is expired. Requests then go without it until the user signs in again.
    void reportUnauthorized( const QByteArray& authorizationUsed );
    // Remembers the rate limit a reply from api.github.com reports.
    void noteRateLimit( const QNetworkReply& reply, bool authenticated );
    RateLimit rateLimit() const
    {
        return rateLimit_;
    }
    // Asks GitHub for the current rate limit (GET /rate_limit, which does not count against it).
    void refreshRateLimit();

    // For Commander, MCP and the CLI: available, state, signedIn, login, signingIn and rateLimit.
    QVariantMap status() const;
    // One line for the Settings dialog.
    QString statusText() const;

    static QString stateName( State state );

    // Test-only: the endpoints and the network this account uses.
    QNetworkAccessManager* network() const
    {
        return network_;
    }

Q_SIGNALS:
    void changed();
    // Once per startSignIn(). `cancelled` when Cancel or a sign-out ended it: nothing to report.
    void signInFinished( bool succeeded, const QString& message, bool cancelled );
    // The stored sign-in was refused with 401: "GitHub sign-in expired".
    void signInExpired();

private:
    void finishLoading( std::optional<QByteArray> stored );
    void handleFlowFinished( LoopbackFlow::Outcome outcome, const QString& message );
    void confirmSignIn( QByteArray token );
    void completeSignIn( QByteArray token, const QString& login );
    void dropSignIn( std::function<void( const QString& error )> done );
    void forgetSignIn();
    void removeStoredSignIn( std::function<void( const QString& error )> done );
    QByteArray endConfirmation();
    void revoke( QByteArray token );
    void setState( State state );
    // Store operations run one after the other, in the order asked: a sign-out right after a
    // sign-in must not have its delete overtaken by the sign-in's write. The queue and the store
    // outlive this account while an operation runs, so a removal or an expiry queued behind a
    // pending write still reaches the store. Each operation calls `next` exactly once.
    using StoreOperation = std::function<void( TokenStore& store, std::function<void()> next )>;
    struct StoreQueue;
    void enqueueStore( StoreOperation operation );

    OAuthApp app_;
    Endpoints endpoints_;
    std::shared_ptr<StoreQueue> storeQueue_;
    QNetworkAccessManager* network_ = nullptr;
    LoopbackFlow* flow_ = nullptr;
    State state_ = State::Loading;
    bool loadStarted_ = false;
    bool refreshing_ = false;
    // GET /user for a new token is pending, with that token.
    bool confirming_ = false;
    QPointer<QNetworkReply> confirmReply_;
    QByteArray confirmToken_;
    // A confirmed sign-in is being written to the store; Cancel still undoes it.
    bool persisting_ = false;
    // An attempt, a sign-out or an expiry is being ended and its notifications are going out: a
    // sign-in started from a handler of them would be taken for, or ended with, the old attempt.
    int ending_ = 0;
    // The stored sign-in is being read.
    bool readPending_ = false;
    // A sign-out while the stored sign-in was being read: that token is revoked once it is read.
    bool revokeStoredOnLoad_ = false;
    // Counts sign-ins, sign-outs and expiries; a sign-in still being stored that sees another
    // count lost.
    quint64 generation_ = 0;
    QByteArray token_;
    QString login_;
    RateLimit rateLimit_;
    QList<QPair<QPointer<QObject>, std::function<void()>>> loadWaiters_;
    // Shared with store and network callbacks, which can run after this account is gone.
    std::shared_ptr<bool> alive_ = std::make_shared<bool>( true );
};
} // namespace cilogg::github
