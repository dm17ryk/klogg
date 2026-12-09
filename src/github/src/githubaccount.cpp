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

GitHubAccount::GitHubAccount( OAuthApp app, Endpoints endpoints, std::unique_ptr<TokenStore> store,
                              QObject* parent )
    : QObject( parent )
    , app_( std::move( app ) )
    , endpoints_( std::move( endpoints ) )
    , store_( std::move( store ) )
    , network_( new QNetworkAccessManager( this ) )
{
}

GitHubAccount::~GitHubAccount()
{
    *alive_ = false;
    wipeBytes( token_ );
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
    auto alive = alive_;
    enqueueStore( [ this, alive ]( std::function<void()> next ) {
        store_->read( [ this, alive, next ]( std::optional<QByteArray> stored,
                                             TokenStore::Status status ) {
            if ( !*alive ) {
                if ( stored ) {
                    wipeBytes( *stored );
                }
                return;
            }
            if ( !status.error.isEmpty() ) {
                LOG_WARNING << "GitHub sign-in could not be read: " << status.error;
            }
            finishLoading( std::move( stored ) );
            next();
        } );
    } );
}

void GitHubAccount::enqueueStore( StoreOperation operation )
{
    storeQueue_.append( std::move( operation ) );
    if ( !storeBusy_ ) {
        runNextStore();
    }
}

void GitHubAccount::runNextStore()
{
    if ( storeQueue_.isEmpty() ) {
        storeBusy_ = false;
        return;
    }
    storeBusy_ = true;
    auto operation = storeQueue_.takeFirst();
    auto alive = alive_;
    operation( [ this, alive ] {
        if ( *alive ) {
            runNextStore();
        }
    } );
}

void GitHubAccount::finishLoading( std::optional<QByteArray> stored )
{
    // The user signed out before the stored sign-in was read: that token is revoked too.
    if ( std::exchange( revokeStoredOnLoad_, false ) && state_ == State::SignedOut && stored
         && !stored->isEmpty() ) {
        revoke( QJsonDocument::fromJson( *stored )
                    .object()
                    .value( QStringLiteral( "token" ) )
                    .toString()
                    .toUtf8() );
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
    if ( !canSignIn() || isSigningIn() ) {
        return false;
    }
    flow_ = new LoopbackFlow( app_, endpoints_, network_, this );
    connect( flow_, &LoopbackFlow::finished, this, &GitHubAccount::handleFlowFinished );
    flow_->start( std::move( opener ), timeoutMs );
    Q_EMIT changed();
    return true;
}

void GitHubAccount::cancelSignIn()
{
    if ( flow_ != nullptr ) {
        flow_->cancel();
    }
    if ( confirming_ ) {
        // The token was issued and GET /user is pending: its answer must not sign in.
        ++generation_;
    }
    if ( persisting_ ) {
        // The sign-in is confirmed but still being stored: Cancel signs it out again, so the
        // store ends without the token and GitHub is asked to revoke it.
        persisting_ = false;
        dropSignIn( {} );
    }
}

void GitHubAccount::handleFlowFinished( LoopbackFlow::Outcome outcome, const QString& message )
{
    auto* flow = std::exchange( flow_, nullptr );
    auto token = flow->takeToken();
    flow->deleteLater();
    if ( outcome != LoopbackFlow::Outcome::Succeeded || token.isEmpty() ) {
        wipeBytes( token );
        Q_EMIT changed();
        Q_EMIT signInFinished( false, message );
        return;
    }
    confirmSignIn( std::move( token ) );
}

// The new token must work for GET /user, which also names the account.
void GitHubAccount::confirmSignIn( QByteArray token )
{
    auto* reply = network_->get( apiRequest( endpoints_.apiUrl( QStringLiteral( "/user" ) ),
                                             bearer( token ) ) );
    const auto generation = ++generation_;
    confirming_ = true;
    connect( reply, &QNetworkReply::finished, this, [ this, reply, token, generation ]() mutable {
        reply->deleteLater();
        confirming_ = false;
        if ( generation != generation_ ) {
            // The user signed out (or signed in again) meanwhile: this token is not kept.
            LOG_INFO << "GitHub sign-in: superseded while it was confirmed";
            revoke( std::move( token ) );
            Q_EMIT changed();
            Q_EMIT signInFinished( false, tr( "GitHub sign-in was cancelled." ) );
            return;
        }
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
            revoke( std::move( token ) );
            Q_EMIT changed();
            Q_EMIT signInFinished( false, tr( "GitHub did not accept the new sign-in (HTTP %1)." )
                                              .arg( status ) );
            return;
        }
        if ( const auto seen = RateLimit::fromHeaders( *reply, true ) ) {
            rateLimit_ = *seen;
        }
        completeSignIn( std::move( token ), login );
    } );
}

void GitHubAccount::completeSignIn( QByteArray token, const QString& login )
{
    wipeBytes( token_ );
    token_ = token;
    login_ = login;
    loadStarted_ = true;
    setState( State::SignedIn );
    auto stored = storedForm( token, login );
    wipeBytes( token );
    auto alive = alive_;
    persisting_ = true;
    const auto generation = generation_;
    enqueueStore( [ this, alive, login, stored, generation ]( std::function<void()> next ) mutable {
        store_->write( stored, [ this, alive, login, next, generation ]( TokenStore::Status status ) {
            if ( !*alive ) {
                return;
            }
            if ( generation != generation_ ) {
                // Cancelled or signed out while it was stored: the queued removal follows.
                LOG_INFO << "GitHub sign-in: superseded while it was stored";
                Q_EMIT changed();
                Q_EMIT signInFinished( false, tr( "GitHub sign-in was cancelled." ) );
                next();
                return;
            }
            persisting_ = false;
            if ( !status.error.isEmpty() ) {
                LOG_WARNING << "GitHub sign-in was not stored: " << status.error;
            }
            LOG_INFO << "Signed in to GitHub; session-only=" << status.sessionOnly;
            Q_EMIT signInFinished(
                true, status.error.isEmpty()
                          ? tr( "Signed in to GitHub as %1." ).arg( login )
                          : tr( "Signed in to GitHub as %1 for this session only: %2" )
                                .arg( login, status.error ) );
            next();
        } );
        wipeBytes( stored );
    } );
    wipeBytes( stored );
}

void GitHubAccount::signOut( std::function<void( const QString& error )> done )
{
    // A sign-in still being stored is undone by the sign-out below, not by cancelSignIn().
    persisting_ = false;
    cancelSignIn();
    dropSignIn( std::move( done ) );
}

void GitHubAccount::dropSignIn( std::function<void( const QString& error )> done )
{
    // A sign-in still confirming (GET /user) or being stored loses: it sees another generation.
    ++generation_;
    if ( state_ == State::Loading ) {
        // The stored token is not known yet; it is revoked once the store returns it.
        revokeStoredOnLoad_ = true;
    }
    auto token = std::exchange( token_, {} );
    login_.clear();
    loadStarted_ = true;
    setState( State::SignedOut );
    auto alive = alive_;
    enqueueStore( [ this, alive, done ]( std::function<void()> next ) {
        store_->remove( [ alive, done, next ]( TokenStore::Status status ) {
            if ( !status.error.isEmpty() ) {
                LOG_WARNING << "GitHub sign-out: " << status.error;
            }
            if ( *alive && done ) {
                done( status.error );
            }
            if ( *alive ) {
                next();
            }
        } );
    } );
    LOG_INFO << "Signed out of GitHub";
    revoke( std::move( token ) );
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
    LOG_WARNING << "GitHub refused the sign-in (401): GitHub sign-in expired";
    // The refused token is dropped from memory and from the store, so a restart does not bring it
    // back; the store keeps only the login and that the sign-in expired.
    wipeBytes( token_ );
    setState( State::Expired );
    auto expired = QJsonDocument( QJsonObject{ { QStringLiteral( "login" ), login_ },
                                               { QStringLiteral( "expired" ), true } } )
                       .toJson( QJsonDocument::Compact );
    auto alive = alive_;
    enqueueStore( [ this, alive, expired ]( std::function<void()> next ) {
        store_->write( expired, [ alive, next ]( TokenStore::Status status ) {
            if ( !status.error.isEmpty() ) {
                LOG_WARNING << "GitHub sign-in expiry was not stored: " << status.error;
            }
            if ( *alive ) {
                next();
            }
        } );
    } );
    Q_EMIT signInExpired();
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
