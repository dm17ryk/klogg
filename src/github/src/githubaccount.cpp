#include "githubaccount.h"

#include "klogg_version.h"
#include "log.h"

#include <QCoreApplication>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QTimer>

#include <utility>

namespace cilogg::github {
namespace {
constexpr int ApiTimeoutMs = 30 * 1000;
constexpr qint64 MaxApiAnswerBytes = 256 * 1024;

// A request to GitHub's REST API. It follows no redirect: it may carry a credential.
QNetworkRequest apiRequest( const QUrl& url, const QByteArray& authorization )
{
    QNetworkRequest request( url );
    request.setRawHeader( "Accept", "application/vnd.github+json" );
    request.setRawHeader( "X-GitHub-Api-Version", "2022-11-28" );
    request.setRawHeader( "User-Agent", QByteArray( "CILogg/" ) + kloggVersion().toUtf8() );
    if ( !authorization.isEmpty() ) {
        request.setRawHeader( "Authorization", authorization );
    }
    request.setAttribute( QNetworkRequest::RedirectPolicyAttribute,
                          QNetworkRequest::ManualRedirectPolicy );
    request.setTransferTimeout( ApiTimeoutMs );
    return request;
}

QByteArray bearer( const QByteArray& token )
{
    return token.isEmpty() ? QByteArray{} : QByteArray( "Bearer " ) + token;
}

// The stored form: {"token": ..., "login": ...}, so the login shows without a request at start.
QByteArray storedForm( const QByteArray& token, const QString& login )
{
    return QJsonDocument( QJsonObject{ { QStringLiteral( "token" ), QString::fromUtf8( token ) },
                                       { QStringLiteral( "login" ), login } } )
        .toJson( QJsonDocument::Compact );
}

int headerNumber( const QNetworkReply& reply, const char* name, bool* ok )
{
    return reply.rawHeader( name ).trimmed().toInt( ok );
}

// Marks a transition whose changed() and signInFinished() are going out (see ending_).
class EndingGuard {
public:
    explicit EndingGuard( int& depth )
        : depth_( depth )
    {
        ++depth_;
    }
    ~EndingGuard()
    {
        --depth_;
    }
    EndingGuard( const EndingGuard& ) = delete;
    EndingGuard& operator=( const EndingGuard& ) = delete;

private:
    int& depth_;
};
} // namespace

QVariantMap RateLimit::toVariantMap() const
{
    if ( !known() ) {
        return {};
    }
    return { { QStringLiteral( "limit" ), limit },
             { QStringLiteral( "remaining" ), remaining },
             { QStringLiteral( "reset" ), reset.toUTC().toString( Qt::ISODate ) },
             { QStringLiteral( "checkedAt" ), checkedAt.toUTC().toString( Qt::ISODate ) },
             { QStringLiteral( "authenticated" ), authenticated } };
}

std::optional<RateLimit> RateLimit::fromHeaders( const QNetworkReply& reply, bool authenticated )
{
    const auto resource = reply.rawHeader( "x-ratelimit-resource" );
    if ( !resource.isEmpty() && resource != "core" ) {
        return std::nullopt;
    }
    bool limitOk = false;
    bool remainingOk = false;
    bool resetOk = false;
    RateLimit seen;
    seen.limit = headerNumber( reply, "x-ratelimit-limit", &limitOk );
    seen.remaining = headerNumber( reply, "x-ratelimit-remaining", &remainingOk );
    const auto reset = reply.rawHeader( "x-ratelimit-reset" ).trimmed().toLongLong( &resetOk );
    if ( !limitOk || !remainingOk || seen.limit < 0 || seen.remaining < 0 ) {
        return std::nullopt;
    }
    if ( resetOk ) {
        // Qt::TimeSpec overloads are deprecated in newer Qt; toUTC() works with every version.
        seen.reset = QDateTime::fromSecsSinceEpoch( reset ).toUTC();
    }
    seen.checkedAt = QDateTime::currentDateTimeUtc();
    seen.authenticated = authenticated;
    return seen;
}

struct GitHubAccount::StoreQueue {
    std::unique_ptr<TokenStore> store;
    QList<StoreOperation> pending;
    bool busy = false;

    // `next` holds the queue, so it and the store stay while an operation runs; the operations
    // waiting in `pending` do not hold it.
    static void runNext( const std::shared_ptr<StoreQueue>& queue )
    {
        if ( queue->pending.isEmpty() ) {
            queue->busy = false;
            return;
        }
        queue->busy = true;
        auto operation = queue->pending.takeFirst();
        operation( *queue->store, [ queue ] { runNext( queue ); } );
    }
};

GitHubAccount::GitHubAccount( OAuthApp app, Endpoints endpoints, std::unique_ptr<TokenStore> store,
                              QObject* parent )
    : QObject( parent )
    , app_( std::move( app ) )
    , endpoints_( std::move( endpoints ) )
    , storeQueue_( std::make_shared<StoreQueue>() )
    , network_( new QNetworkAccessManager( this ) )
{
    storeQueue_->store = std::move( store );
}

GitHubAccount::~GitHubAccount()
{
    // Store operations still queued run on without this account (see StoreQueue). Network
    // requests end with it: a revocation not sent yet cannot be sent any more.
    *alive_ = false;
    wipeBytes( token_ );
    wipeBytes( confirmToken_ );
}

GitHubAccount& GitHubAccount::shared()
{
    // Owned by the application object, so it goes before the network stack does.
    static QPointer<GitHubAccount> account;
    if ( account.isNull() ) {
        account = new GitHubAccount( OAuthApp::fromBuild(), Endpoints::gitHub(),
                                     createSystemTokenStore(), QCoreApplication::instance() );
        account->load();
    }
    return *account;
}

void GitHubAccount::load()
{
    if ( loadStarted_ ) {
        return;
    }
    loadStarted_ = true;
    readPending_ = true;
    auto alive = alive_;
    enqueueStore( [ this, alive ]( TokenStore& store, std::function<void()> next ) {
        store.read( [ this, alive, next ]( std::optional<QByteArray> stored,
                                           TokenStore::Status status ) {
            if ( *alive ) {
                if ( !status.error.isEmpty() ) {
                    LOG_WARNING << "GitHub sign-in could not be read: " << status.error;
                }
                finishLoading( std::move( stored ) );
            }
            else if ( stored ) {
                wipeBytes( *stored );
            }
            next();
        } );
    } );
}

void GitHubAccount::enqueueStore( StoreOperation operation )
{
    storeQueue_->pending.append( std::move( operation ) );
    if ( !storeQueue_->busy ) {
        StoreQueue::runNext( storeQueue_ );
    }
}

void GitHubAccount::finishLoading( std::optional<QByteArray> stored )
{
    readPending_ = false;
    // The user signed out or signed in anew before the stored sign-in was read: the token it
    // returns is not kept, so it is revoked (unless it is the current one).
    const bool discarded = std::exchange( revokeStoredOnLoad_, false ) || state_ != State::Loading;
    if ( discarded && stored && !stored->isEmpty() ) {
        auto storedToken = QJsonDocument::fromJson( *stored )
                               .object()
                               .value( QStringLiteral( "token" ) )
                               .toString()
                               .toUtf8();
        if ( storedToken != token_ ) {
            revoke( std::move( storedToken ) );
        }
        else {
            wipeBytes( storedToken );
        }
    }
    // A sign-in or sign-out while the store was read wins over what it returned.
    if ( state_ == State::Loading ) {
        bool expired = false;
        if ( stored && !stored->isEmpty() ) {
            const auto object = QJsonDocument::fromJson( *stored ).object();
            expired = object.value( QStringLiteral( "expired" ) ).toBool();
            if ( !expired ) {
                token_ = object.value( QStringLiteral( "token" ) ).toString().toUtf8();
            }
            login_ = object.value( QStringLiteral( "login" ) ).toString();
        }
        LOG_INFO << "GitHub sign-in loaded; signed-in=" << !token_.isEmpty()
                 << ", expired=" << expired;
        setState( expired && !login_.isEmpty() ? State::Expired
                  : token_.isEmpty()           ? State::SignedOut
                                               : State::SignedIn );
    }
    if ( stored ) {
        wipeBytes( *stored );
    }
    const auto waiters = std::exchange( loadWaiters_, {} );
    for ( const auto& [ context, callback ] : waiters ) {
        if ( context ) {
            callback();
        }
    }
}

void GitHubAccount::whenLoaded( QObject* context, std::function<void()> callback )
{
    if ( isLoaded() ) {
        callback();
        return;
    }
    loadWaiters_.append( { QPointer<QObject>( context ), std::move( callback ) } );
    load();
}

QByteArray GitHubAccount::authorization() const
{
    return state_ == State::SignedIn ? bearer( token_ ) : QByteArray{};
}

bool GitHubAccount::startSignIn( LoopbackFlow::BrowserOpener opener, int timeoutMs )
{
    if ( !canSignIn() || isSigningIn() || ending_ > 0 ) {
        return false;
    }
    flow_ = new LoopbackFlow( app_, endpoints_, network_, this );
    connect( flow_, &LoopbackFlow::finished, this, &GitHubAccount::handleFlowFinished );
    // A token GitHub issues for an exchange that Cancel or the timeout cut short is revoked.
    QPointer<GitHubAccount> self( this );
    flow_->setAbandonedTokenSink( [ self ]( QByteArray token ) {
        if ( self ) {
            self->revoke( std::move( token ) );
        }
        else {
            wipeBytes( token );
        }
    } );
    flow_->start( std::move( opener ), timeoutMs );
    Q_EMIT changed();
    return true;
}

void GitHubAccount::cancelSignIn()
{
    const EndingGuard ending( ending_ );
    if ( flow_ != nullptr ) {
        // Its finished() ends the attempt at once, as cancelled.
        flow_->cancel();
    }
    if ( confirming_ ) {
        // The token was issued and GET /user is pending: the attempt ends now, the token is
        // revoked, and the late answer is not looked at.
        LOG_INFO << "GitHub sign-in cancelled while GitHub confirmed the new token";
        revoke( endConfirmation() );
        Q_EMIT changed();
        Q_EMIT signInFinished( false, tr( "GitHub sign-in was cancelled." ), true );
    }
    if ( persisting_ ) {
        // The sign-in is confirmed but still being stored: Cancel signs it out again, so the
        // store ends without the token and GitHub is asked to revoke it. The attempt ends now;
        // its pending write reports nothing, so it cannot end a sign-in started after it.
        persisting_ = false;
        dropSignIn( {} );
        Q_EMIT signInFinished( false, tr( "GitHub sign-in was cancelled." ), true );
    }
}

void GitHubAccount::handleFlowFinished( LoopbackFlow::Outcome outcome, const QString& message )
{
    const EndingGuard ending( ending_ );
    auto* flow = std::exchange( flow_, nullptr );
    auto token = flow->takeToken();
    flow->deleteLater();
    if ( outcome != LoopbackFlow::Outcome::Succeeded || token.isEmpty() ) {
        wipeBytes( token );
        Q_EMIT changed();
        Q_EMIT signInFinished( false, message, outcome == LoopbackFlow::Outcome::Cancelled );
        return;
    }
    confirmSignIn( std::move( token ) );
}

// Ends a pending GET /user and returns its token; an answer that still comes is not looked at.
QByteArray GitHubAccount::endConfirmation()
{
    confirming_ = false;
    if ( auto* reply = confirmReply_.data() ) {
        confirmReply_.clear();
        reply->disconnect( this );
        reply->abort();
        reply->deleteLater();
    }
    return std::exchange( confirmToken_, {} );
}

// The new token must work for GET /user, which also names the account.
void GitHubAccount::confirmSignIn( QByteArray token )
{
    auto* reply = network_->get( apiRequest( endpoints_.apiUrl( QStringLiteral( "/user" ) ),
                                             bearer( token ) ) );
    confirming_ = true;
    confirmReply_ = reply;
    confirmToken_ = std::move( token );
    connect( reply, &QNetworkReply::finished, this, [ this, reply ] {
        reply->deleteLater();
        if ( reply != confirmReply_.data() ) {
            return;
        }
        const EndingGuard ending( ending_ );
        confirmReply_.clear();
        confirming_ = false;
        auto confirmed = std::exchange( confirmToken_, {} );
        const auto status = reply->attribute( QNetworkRequest::HttpStatusCodeAttribute ).toInt();
        const auto login = QJsonDocument::fromJson( reply->read( MaxApiAnswerBytes ) )
                               .object()
                               .value( QStringLiteral( "login" ) )
                               .toString()
                               .left( 128 );
        if ( reply->error() != QNetworkReply::NoError || status != 200 || login.isEmpty() ) {
            LOG_WARNING << "GitHub sign-in: GET /user failed; status=" << status
                        << ", network-error=" << reply->error();
            // GitHub issued the token; it is not kept, so it is not left valid either.
            revoke( std::move( confirmed ) );
            Q_EMIT changed();
            Q_EMIT signInFinished(
                false, tr( "GitHub did not accept the new sign-in (HTTP %1)." ).arg( status ), false );
            return;
        }
        if ( const auto seen = RateLimit::fromHeaders( *reply, true ) ) {
            rateLimit_ = *seen;
        }
        completeSignIn( std::move( confirmed ), login );
    } );
}

void GitHubAccount::completeSignIn( QByteArray token, const QString& login )
{
    // A sign-in this one replaces is not kept anywhere any more: it is revoked.
    auto replaced = std::exchange( token_, token );
    if ( replaced != token ) {
        revoke( std::move( replaced ) );
    }
    else {
        wipeBytes( replaced );
    }
    login_ = login;
    loadStarted_ = true;
    // The attempt counts as being stored before anyone hears of the sign-in: a sign-out, Cancel or
    // 401 from a changed() handler below then ends it like one during the store write.
    persisting_ = true;
    const auto generation = generation_;
    auto stored = storedForm( token, login );
    wipeBytes( token );
    setState( State::SignedIn );
    if ( generation != generation_ ) {
        // Ended from a changed() handler, which also reported its end: nothing is stored.
        wipeBytes( stored );
        return;
    }
    auto alive = alive_;
    enqueueStore( [ this, alive, login, stored, generation ]( TokenStore& store,
                                                              std::function<void()> next ) mutable {
        store.write( stored, [ this, alive, login, next, generation ]( TokenStore::Status status ) {
            if ( !*alive ) {
                next();
                return;
            }
            const EndingGuard ending( ending_ );
            if ( generation != generation_ ) {
                // Cancelled, signed out or expired while it was stored: the queued removal or
                // expiry follows, and the attempt already reported its end (Codex review of
                // #342: a late report here would end a newer sign-in).
                LOG_INFO << "GitHub sign-in: superseded while it was stored";
                Q_EMIT changed();
                next();
                return;
            }
            persisting_ = false;
            if ( !status.error.isEmpty() ) {
                LOG_WARNING << "GitHub sign-in was not stored: " << status.error;
            }
            LOG_INFO << "Signed in to GitHub; session-only=" << status.sessionOnly;
            Q_EMIT changed();
            Q_EMIT signInFinished(
                true,
                status.error.isEmpty()
                    ? tr( "Signed in to GitHub as %1." ).arg( login )
                    : tr( "Signed in to GitHub as %1 for this session only: %2" )
                          .arg( login, status.error ),
                false );
            next();
        } );
        wipeBytes( stored );
    } );
    wipeBytes( stored );
}

void GitHubAccount::signOut( std::function<void( const QString& error )> done )
{
    // The sign-out takes effect first; a sign-in still running then ends as cancelled, so whoever
    // shows that end finds the account signed out and does not hold the sign-out up (Codex review
    // of #342). A sign-in still being stored is undone by this sign-out, not by cancelSignIn().
    // `done` runs last, once the store answers: a sign-in it starts is not cancelled here.
    {
        const EndingGuard ending( ending_ );
        const bool wasPersisting = std::exchange( persisting_, false );
        forgetSignIn();
        cancelSignIn();
        if ( wasPersisting ) {
            Q_EMIT signInFinished( false, tr( "GitHub sign-in was cancelled." ), true );
        }
    }
    removeStoredSignIn( std::move( done ) );
}

void GitHubAccount::dropSignIn( std::function<void( const QString& error )> done )
{
    forgetSignIn();
    removeStoredSignIn( std::move( done ) );
}

void GitHubAccount::forgetSignIn()
{
    // A sign-in still being stored loses: it sees another generation.
    ++generation_;
    if ( readPending_ ) {
        // The stored token is not known yet, also when a new sign-in finished before the store
        // answered: it is revoked once the store returns it.
        revokeStoredOnLoad_ = true;
    }
    auto token = std::exchange( token_, {} );
    login_.clear();
    loadStarted_ = true;
    LOG_INFO << "Signed out of GitHub";
    revoke( std::move( token ) );
    setState( State::SignedOut );
}

void GitHubAccount::removeStoredSignIn( std::function<void( const QString& error )> done )
{
    auto alive = alive_;
    enqueueStore( [ alive, done ]( TokenStore& store, std::function<void()> next ) {
        store.remove( [ alive, done, next ]( TokenStore::Status status ) {
            if ( !status.error.isEmpty() ) {
                LOG_WARNING << "GitHub sign-out: " << status.error;
            }
            if ( *alive && done ) {
                done( status.error );
            }
            next();
        } );
    } );
}

// DELETE /applications/{client_id}/token with the app's credentials. The token is gone from
// CILogg either way; GitHub is only asked not to accept it any more.
void GitHubAccount::revoke( QByteArray token )
{
    if ( token.isEmpty() || !app_.usable() ) {
        wipeBytes( token );
        return;
    }
    auto request = apiRequest(
        endpoints_.apiUrl( QStringLiteral( "/applications/%1/token" )
                               .arg( QString::fromLatin1(
                                   QUrl::toPercentEncoding( app_.clientId ) ) ) ),
        "Basic " + ( app_.clientId.toUtf8() + ':' + app_.clientSecret ).toBase64() );
    request.setHeader( QNetworkRequest::ContentTypeHeader, QStringLiteral( "application/json" ) );
    auto body = QJsonDocument( QJsonObject{ { QStringLiteral( "access_token" ),
                                              QString::fromUtf8( token ) } } )
                    .toJson( QJsonDocument::Compact );
    wipeBytes( token );
    auto* reply = network_->sendCustomRequest( request, "DELETE", body );
    wipeBytes( body );
    connect( reply, &QNetworkReply::finished, this, [ reply ] {
        reply->deleteLater();
        LOG_INFO << "GitHub token revocation answered; status="
                 << reply->attribute( QNetworkRequest::HttpStatusCodeAttribute ).toInt()
                 << ", network-error=" << reply->error();
    } );
}

void GitHubAccount::reportUnauthorized( const QByteArray& authorizationUsed )
{
    if ( state_ != State::SignedIn || authorizationUsed.isEmpty()
         || authorizationUsed != authorization() ) {
        return;
    }
    const EndingGuard ending( ending_ );
    LOG_WARNING << "GitHub refused the sign-in (401): GitHub sign-in expired";
    // A sign-in still being stored ends here as failed; its pending write reports nothing
    // (another generation), and the expiry written below follows it (Codex review of #342).
    const bool wasPersisting = std::exchange( persisting_, false );
    if ( wasPersisting ) {
        ++generation_;
    }
    // The refused token is dropped from memory and from the store, so a restart does not bring it
    // back; the store keeps only the login and that the sign-in expired.
    wipeBytes( token_ );
    setState( State::Expired );
    auto expired = QJsonDocument( QJsonObject{ { QStringLiteral( "login" ), login_ },
                                               { QStringLiteral( "expired" ), true } } )
                       .toJson( QJsonDocument::Compact );
    enqueueStore( [ expired ]( TokenStore& store, std::function<void()> next ) {
        auto* target = &store; // stays while `next` is held
        store.write( expired, [ target, next ]( TokenStore::Status status ) {
            if ( status.error.isEmpty() ) {
                next();
                return;
            }
            // The refused token must not come back at the next start: without the expiry, the
            // entry goes, and the login with it (Codex review of #342).
            LOG_WARNING << "GitHub sign-in expiry was not stored: " << status.error;
            target->remove( [ next ]( TokenStore::Status removed ) {
                if ( !removed.error.isEmpty() ) {
                    LOG_WARNING << "GitHub sign-in expiry: the refused sign-in stays stored: "
                                << removed.error;
                }
                next();
            } );
        } );
    } );
    Q_EMIT signInExpired();
    if ( wasPersisting ) {
        Q_EMIT signInFinished( false, tr( "GitHub sign-in expired. Sign in again." ), false );
    }
}

void GitHubAccount::noteRateLimit( const QNetworkReply& reply, bool authenticated )
{
    if ( const auto seen = RateLimit::fromHeaders( reply, authenticated ) ) {
        rateLimit_ = *seen;
        Q_EMIT changed();
    }
}

void GitHubAccount::refreshRateLimit()
{
    if ( refreshing_ ) {
        return;
    }
    refreshing_ = true;
    whenLoaded( this, [ this ] {
        const auto used = authorization();
        auto* reply = network_->get(
            apiRequest( endpoints_.apiUrl( QStringLiteral( "/rate_limit" ) ), used ) );
        connect( reply, &QNetworkReply::finished, this, [ this, reply, used ] {
            reply->deleteLater();
            refreshing_ = false;
            const auto status = reply->attribute( QNetworkRequest::HttpStatusCodeAttribute ).toInt();
            if ( status == 401 ) {
                reportUnauthorized( used );
                return;
            }
            const auto core = QJsonDocument::fromJson( reply->read( MaxApiAnswerBytes ) )
                                  .object()
                                  .value( QStringLiteral( "resources" ) )
                                  .toObject()
                                  .value( QStringLiteral( "core" ) )
                                  .toObject();
            if ( status != 200 || !core.contains( QStringLiteral( "remaining" ) ) ) {
                LOG_INFO << "GitHub rate limit check failed; status=" << status;
                return;
            }
            RateLimit seen;
            seen.limit = core.value( QStringLiteral( "limit" ) ).toInt( -1 );
            seen.remaining = core.value( QStringLiteral( "remaining" ) ).toInt( -1 );
            seen.reset = QDateTime::fromSecsSinceEpoch(
                             static_cast<qint64>( core.value( QStringLiteral( "reset" ) ).toDouble() ) )
                             .toUTC();
            seen.checkedAt = QDateTime::currentDateTimeUtc();
            seen.authenticated = !used.isEmpty();
            rateLimit_ = seen;
            Q_EMIT changed();
        } );
    } );
}

QString GitHubAccount::stateName( State state )
{
    switch ( state ) {
    case State::Loading:
        return QStringLiteral( "loading" );
    case State::SignedOut:
        return QStringLiteral( "signed_out" );
    case State::SignedIn:
        return QStringLiteral( "signed_in" );
    case State::Expired:
        return QStringLiteral( "expired" );
    }
    return {};
}

QVariantMap GitHubAccount::status() const
{
    QVariantMap status{ { QStringLiteral( "available" ), canSignIn() },
                        { QStringLiteral( "state" ), stateName( state_ ) },
                        { QStringLiteral( "signedIn" ), state_ == State::SignedIn },
                        { QStringLiteral( "signingIn" ), isSigningIn() },
                        { QStringLiteral( "message" ), statusText() } };
    if ( !login_.isEmpty() ) {
        status.insert( QStringLiteral( "login" ), login_ );
    }
    status.insert( QStringLiteral( "rateLimit" ),
                   rateLimit_.known() ? QVariant( rateLimit_.toVariantMap() ) : QVariant() );
    return status;
}

QString GitHubAccount::statusText() const
{
    if ( isSigningIn() ) {
        return tr( "Waiting for GitHub in the web browser..." );
    }
    switch ( state_ ) {
    case State::Loading:
        return tr( "Reading the GitHub sign-in..." );
    case State::SignedOut:
        return tr( "Not signed in to GitHub." );
    case State::SignedIn:
        return tr( "Signed in as %1" ).arg( login_ );
    case State::Expired:
        return tr( "GitHub sign-in expired. Sign in again." );
    }
    return {};
}

void GitHubAccount::setState( State state )
{
    state_ = state;
    Q_EMIT changed();
}
} // namespace cilogg::github
