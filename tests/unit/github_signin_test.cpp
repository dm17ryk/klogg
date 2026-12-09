// Issue #339: Sign in with GitHub. A local fake GitHub answers the token exchange and the REST API,
// and a fake browser follows the authorize page back to CILogg's loopback listener.
#include <catch2/catch.hpp>

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QSignalSpy>
#include <QTcpServer>
#include <QTest>
#include <QTcpSocket>
#include <QThread>
#include <QTimer>
#include <QUrlQuery>

#include <functional>
#include <memory>
#include <optional>
#include <utility>

#include "cli.h"
#include "commander.h"
#include "githubaccount.h"
#include "githuboauth.h"
#include "githubtokenstore.h"
#include "log.h"
#include "logger.h"
#include "mcp/mcp.h"
#include "versionchecker.h"

using namespace cilogg::github;

namespace {
constexpr auto ClientId = "test-client";
constexpr auto ClientSecret = "test-client-secret-value";
constexpr auto Code = "test-code-4711";
constexpr auto Token = "gho_testtoken0123456789";
constexpr auto Login = "octo";

bool waitUntil( const std::function<bool()>& condition, int timeoutMs = 5000 )
{
    QElapsedTimer timer;
    timer.start();
    while ( !condition() ) {
        if ( timer.elapsed() > timeoutMs ) {
            return false;
        }
        QCoreApplication::processEvents( QEventLoop::AllEvents, 20 );
        QThread::msleep( 2 );
    }
    return true;
}

// True when nothing listens on 127.0.0.1:port any more: another server can take the port.
// (A connect probe cannot tell: since Qt 6.12, QNativeSocketEngine checks a pending connect with
// SO_ERROR, and on macOS a refused loopback connect can then be reported as connected.)
bool portIsFree( quint16 port )
{
    QTcpServer server;
    return server.listen( QHostAddress::LocalHost, port );
}

// Restores what tests_main.cpp configured, also when an assertion ends the test early.
struct LoggingGuard {
    ~LoggingGuard()
    {
        logging::setRecentLogCapacity( 2000 );
        logging::enableLogging( true, qEnvironmentVariableIsSet( "CILOGG_TEST_DEBUG" )
                                          ? logging::LogLevel::Debug
                                          : logging::LogLevel::Info );
    }
};

struct Seen {
    QByteArray method;
    QByteArray target;
    QMap<QByteArray, QByteArray> headers; // names in lower case
    QByteArray body;
};

struct Answer {
    int status = 200;
    QByteArray body = "{}";
    QList<QPair<QByteArray, QByteArray>> headers = {};
    int delayMs = 0;
};

// GitHub over plain HTTP on 127.0.0.1: one request per connection.
class FakeGitHub {
public:
    QList<Seen> requests;
    std::function<Answer( const Seen& )> handler;

    FakeGitHub()
    {
        QObject::connect( &server_, &QTcpServer::newConnection, &server_, [ this ] { accept(); } );
        listening_ = server_.listen( QHostAddress::LocalHost, 0 );
    }

    bool listening() const
    {
        return listening_;
    }

    QString url( const QString& path ) const
    {
        return QStringLiteral( "http://127.0.0.1:%1%2" ).arg( server_.serverPort() ).arg( path );
    }

    Endpoints endpoints() const
    {
        return { QUrl( url( QStringLiteral( "/login/oauth/authorize" ) ) ),
                 QUrl( url( QStringLiteral( "/login/oauth/access_token" ) ) ),
                 QUrl( url( QString() ) ) };
    }

    QList<Seen> requestsTo( const QByteArray& prefix ) const
    {
        QList<Seen> found;
        for ( const auto& request : requests ) {
            if ( request.target.startsWith( prefix ) ) {
                found.append( request );
            }
        }
        return found;
    }

private:
    void accept()
    {
        while ( auto* socket = server_.nextPendingConnection() ) {
            auto buffer = std::make_shared<QByteArray>();
            QObject::connect( socket, &QTcpSocket::readyRead, socket, [ this, socket, buffer ] {
                buffer->append( socket->readAll() );
                const auto end = buffer->indexOf( "\r\n\r\n" );
                if ( end < 0 ) {
                    return;
                }
                Seen request;
                const auto lines = buffer->left( end ).split( '\n' );
                const auto first = lines.value( 0 ).trimmed().split( ' ' );
                request.method = first.value( 0 );
                request.target = first.value( 1 );
                qsizetype length = 0;
                for ( int index = 1; index < lines.size(); ++index ) {
                    const auto line = lines.at( index ).trimmed();
                    const auto colon = line.indexOf( ':' );
                    if ( colon > 0 ) {
                        const auto name = line.left( colon ).trimmed().toLower();
                        request.headers.insert( name, line.mid( colon + 1 ).trimmed() );
                        if ( name == "content-length" ) {
                            length = line.mid( colon + 1 ).trimmed().toLongLong();
                        }
                    }
                }
                if ( buffer->size() < end + 4 + length ) {
                    return;
                }
                request.body = buffer->mid( end + 4, length );
                buffer->clear();
                requests.append( request );
                const auto answer = handler ? handler( request ) : Answer{ 404, "{}" };
                QByteArray extra;
                for ( const auto& [ name, value ] : answer.headers ) {
                    extra += name + ": " + value + "\r\n";
                }
                const QByteArray response
                    = "HTTP/1.1 " + QByteArray::number( answer.status )
                      + " Status\r\nContent-Type: application/json\r\nContent-Length: "
                      + QByteArray::number( answer.body.size() ) + "\r\n" + extra
                      + "Connection: close\r\n\r\n" + answer.body;
                QTimer::singleShot( answer.delayMs, socket, [ socket, response ] {
                    socket->write( response );
                    socket->flush();
                    socket->disconnectFromHost();
                } );
            } );
            QObject::connect( socket, &QTcpSocket::disconnected, socket, &QObject::deleteLater );
        }
    }

    QTcpServer server_;
    bool listening_ = false;
};

// The user in the web browser: opens the authorize page and is sent back to CILogg.
struct FakeBrowser {
    enum class Mode { Approve, ForgedState, Deny, Idle, NoBrowser };

    QNetworkAccessManager network;
    QUrl opened;
    int callbackStatus = 0;
    QByteArray page;

    LoopbackFlow::BrowserOpener opener( Mode mode )
    {
        return [ this, mode ]( const QUrl& url ) {
            opened = url;
            if ( mode == Mode::NoBrowser ) {
                return false;
            }
            if ( mode == Mode::Idle ) {
                return true;
            }
            const QUrlQuery query( url );
            QUrl callback( query.queryItemValue( QStringLiteral( "redirect_uri" ), QUrl::FullyDecoded ) );
            QUrlQuery back;
            if ( mode == Mode::Deny ) {
                // GitHub sends the state back with an error too.
                back.addQueryItem( QStringLiteral( "error" ), QStringLiteral( "access_denied" ) );
                back.addQueryItem( QStringLiteral( "state" ),
                                   query.queryItemValue( QStringLiteral( "state" ) ) );
            }
            else {
                back.addQueryItem( QStringLiteral( "code" ), QString::fromLatin1( Code ) );
                back.addQueryItem( QStringLiteral( "state" ),
                                   mode == Mode::ForgedState
                                       ? QStringLiteral( "forged-state" )
                                       : query.queryItemValue( QStringLiteral( "state" ) ) );
            }
            callback.setQuery( back );
            QTimer::singleShot( 0, &network, [ this, callback ] {
                auto* reply = network.get( QNetworkRequest( callback ) );
                QObject::connect( reply, &QNetworkReply::finished, reply, [ this, reply ] {
                    callbackStatus
                        = reply->attribute( QNetworkRequest::HttpStatusCodeAttribute ).toInt();
                    page = reply->readAll();
                    reply->deleteLater();
                } );
            } );
            return true;
        };
    }

    QString openedQuery( const QString& name ) const
    {
        return QUrlQuery( opened ).queryItemValue( name, QUrl::FullyDecoded );
    }
};

QByteArray storedSignIn( const QByteArray& token, const QString& login )
{
    return QJsonDocument( QJsonObject{ { QStringLiteral( "token" ), QString::fromUtf8( token ) },
                                       { QStringLiteral( "login" ), login } } )
        .toJson( QJsonDocument::Compact );
}

// For accounts whose own requests must reach no real server: port 9 on this computer.
Endpoints nowhere()
{
    return { QUrl( QStringLiteral( "http://127.0.0.1:9/login/oauth/authorize" ) ),
             QUrl( QStringLiteral( "http://127.0.0.1:9/login/oauth/access_token" ) ),
             QUrl( QStringLiteral( "http://127.0.0.1:9" ) ) };
}

OAuthApp testApp()
{
    return { QString::fromLatin1( ClientId ), QByteArray( ClientSecret ) };
}

// GitHub as it answers a good sign-in: the exchange checks the PKCE verifier against the challenge
// the browser saw, /user names the account.
void serveGoodGitHub( FakeGitHub& github, const FakeBrowser& browser )
{
    github.handler = [ &browser ]( const Seen& request ) -> Answer {
        if ( request.method == "POST" && request.target == "/login/oauth/access_token" ) {
            const QUrlQuery form( QString::fromUtf8( request.body ) );
            const auto field = [ &form ]( const char* name ) {
                return form.queryItemValue( QString::fromLatin1( name ), QUrl::FullyDecoded );
            };
            const bool good
                = field( "client_id" ) == QLatin1String( ClientId )
                  && field( "client_secret" ) == QLatin1String( ClientSecret )
                  && field( "code" ) == QLatin1String( Code )
                  && field( "redirect_uri" ) == browser.openedQuery( QStringLiteral( "redirect_uri" ) )
                  && pkceChallenge( field( "code_verifier" ).toUtf8() )
                         == browser.openedQuery( QStringLiteral( "code_challenge" ) ).toUtf8();
            if ( !good ) {
                return { 200, R"({"error":"bad_verification_code"})" };
            }
            return { 200, QByteArray( R"({"access_token":")" ) + Token
                              + R"(","token_type":"bearer","scope":"repo"})" };
        }
        if ( request.method == "GET" && request.target == "/user" ) {
            if ( request.headers.value( "authorization" ) != QByteArray( "Bearer " ) + Token ) {
                return { 401, R"({"message":"Bad credentials"})" };
            }
            return { 200, QByteArray( R"({"login":")" ) + Login + R"("})",
                     { { "x-ratelimit-limit", "5000" },
                       { "x-ratelimit-remaining", "4999" },
                       { "x-ratelimit-reset", "1900000000" },
                       { "x-ratelimit-resource", "core" } } };
        }
        if ( request.method == "DELETE" ) {
            return { 204, {} };
        }
        return { 404, R"({"message":"Not Found"})" };
    };
}

// A store whose read answers only when the test says so, like a slow keychain at start.
class DeferredStore final : public TokenStore {
public:
    std::optional<QByteArray> secret;
    ReadDone pendingRead;
    // With deferWrites, a write takes effect and answers only on finishWrite().
    bool deferWrites = false;
    std::optional<QByteArray> pendingValue;
    Done pendingWrite;
    // What the store ends with, readable after the store is gone.
    std::shared_ptr<std::optional<QByteArray>> last
        = std::make_shared<std::optional<QByteArray>>();

    void read( ReadDone done ) override
    {
        pendingRead = std::move( done );
    }
    // With failWrites, a write changes nothing and answers with an error.
    bool failWrites = false;

    void write( const QByteArray& value, Done done ) override
    {
        if ( failWrites ) {
            done( { QStringLiteral( "the store refused the write" ), false } );
            return;
        }
        if ( deferWrites ) {
            pendingValue = value;
            pendingWrite = std::move( done );
            return;
        }
        secret = value;
        *last = secret;
        if ( done ) {
            done( {} );
        }
    }
    // The answer can delete this store (the account is gone and nothing else waits): it is the
    // last thing done here.
    void finishWrite()
    {
        secret = std::exchange( pendingValue, std::nullopt );
        *last = secret;
        auto done = std::exchange( pendingWrite, {} );
        if ( done ) {
            done( {} );
        }
    }
    void remove( Done done ) override
    {
        secret.reset();
        last->reset();
        if ( done ) {
            done( {} );
        }
    }
    void answer()
    {
        auto done = std::exchange( pendingRead, {} );
        done( secret, {} );
    }
};

std::unique_ptr<GitHubAccount> signedInAccount( const Endpoints& endpoints )
{
    auto store = std::make_unique<MemoryTokenStore>();
    store->write( storedSignIn( Token, QString::fromLatin1( Login ) ), {} );
    auto account = std::make_unique<GitHubAccount>( testApp(), endpoints, std::move( store ) );
    account->load();
    REQUIRE( account->state() == GitHubAccount::State::SignedIn );
    return account;
}

QByteArray releasesResponse()
{
    return R"json([{"tag_name":"v1.0.0","draft":false,"prerelease":false,
      "published_at":"2026-07-14T12:00:00Z","html_url":"https://github.com/dm17ryk/klogg"}])json";
}
} // namespace

TEST_CASE( "PKCE challenges and the authorize page follow RFC 7636 and GitHub", "[github][signin]" )
{
    // RFC 7636 appendix B.
    CHECK( pkceChallenge( "dBjftJeZ4CVP-mB92K27uhbUJU1p1r_wW1gFWFOEjXk" )
           == "E9Melhoa2OwvFrEMTJguCHaoeK1t8URWbuGJSstw-cM" );
    const auto first = randomUrlSafe( 32 );
    CHECK( first.size() == 43 );
    CHECK( first != randomUrlSafe( 32 ) );
    CHECK_FALSE( first.contains( '=' ) );

    const auto url = authorizeUrl( testApp(), Endpoints::gitHub(),
                                   QUrl( QStringLiteral( "http://127.0.0.1:5555/callback" ) ),
                                   "st+ate", "chal" );
    CHECK( url.host() == QLatin1String( "github.com" ) );
    CHECK( url.path() == QLatin1String( "/login/oauth/authorize" ) );
    const QUrlQuery query( url );
    const auto item = [ &query ]( const char* name ) {
        return query.queryItemValue( QString::fromLatin1( name ), QUrl::FullyDecoded );
    };
    CHECK( item( "client_id" ) == QLatin1String( ClientId ) );
    CHECK( item( "redirect_uri" ) == QLatin1String( "http://127.0.0.1:5555/callback" ) );
    CHECK( item( "state" ) == QLatin1String( "st+ate" ) );
    CHECK( item( "code_challenge" ) == QLatin1String( "chal" ) );
    CHECK( item( "code_challenge_method" ) == QLatin1String( "S256" ) );
    CHECK( item( "scope" ) == QLatin1String( "repo" ) );
    // The secret never goes to the browser.
    CHECK_FALSE( url.toString().contains( QLatin1String( ClientSecret ) ) );
}

TEST_CASE( "Sign in with GitHub stores the token and reports only the login", "[github][signin]" )
{
    LoggingGuard guard;
    logging::enableLogging( true, logging::LogLevel::Debug );
    logging::clearRecentLogLines();

    FakeGitHub github;
    REQUIRE( github.listening() );
    FakeBrowser browser;
    serveGoodGitHub( github, browser );
    auto store = std::make_unique<MemoryTokenStore>();
    auto* kept = store.get();
    GitHubAccount account( testApp(), github.endpoints(), std::move( store ) );
    account.load();
    REQUIRE( account.state() == GitHubAccount::State::SignedOut );
    CHECK( account.authorization().isEmpty() );

    QSignalSpy finished( &account, &GitHubAccount::signInFinished );
    REQUIRE( account.startSignIn( browser.opener( FakeBrowser::Mode::Approve ) ) );
    CHECK( account.isSigningIn() );
    REQUIRE( waitUntil( [ & ] { return finished.size() == 1; } ) );
    INFO( finished.at( 0 ).at( 1 ).toString().toStdString() );
    CHECK( finished.at( 0 ).at( 0 ).toBool() );
    CHECK( finished.at( 0 ).at( 1 ).toString().contains( QLatin1String( Login ) ) );

    // The browser got the "close this tab" page, and the listener is gone.
    CHECK( waitUntil( [ & ] { return browser.callbackStatus != 0; } ) );
    CHECK( browser.callbackStatus == 200 );
    CHECK( browser.page.contains( "You can close this tab" ) );
    const QUrl redirect( browser.openedQuery( QStringLiteral( "redirect_uri" ) ) );
    CHECK( redirect.host() == QLatin1String( "127.0.0.1" ) );
    CHECK( redirect.path() == QLatin1String( "/callback" ) );
    CHECK( portIsFree( static_cast<quint16>( redirect.port() ) ) );

    CHECK( account.state() == GitHubAccount::State::SignedIn );
    CHECK( account.login() == QLatin1String( Login ) );
    CHECK( account.authorization() == QByteArray( "Bearer " ) + Token );
    CHECK( account.rateLimit().remaining == 4999 );

    // The store keeps the token with the login, so the login shows at the next start.
    REQUIRE( kept->holds() );
    std::optional<QByteArray> stored;
    kept->read( [ & ]( std::optional<QByteArray> secret, TokenStore::Status ) { stored = secret; } );
    REQUIRE( stored );
    const auto storedObject = QJsonDocument::fromJson( *stored ).object();
    CHECK( storedObject.value( QStringLiteral( "token" ) ).toString() == QLatin1String( Token ) );
    CHECK( storedObject.value( QStringLiteral( "login" ) ).toString() == QLatin1String( Login ) );

    // status() names the account and the limit, never the token.
    const auto status = account.status();
    CHECK( status.value( QStringLiteral( "signedIn" ) ).toBool() );
    CHECK( status.value( QStringLiteral( "login" ) ).toString() == QLatin1String( Login ) );
    CHECK( status.value( QStringLiteral( "rateLimit" ) ).toMap().value( QStringLiteral( "remaining" ) )
               .toInt()
           == 4999 );
    CHECK_FALSE( QJsonDocument::fromVariant( status ).toJson().contains( Token ) );
    CHECK( account.statusText().contains( QLatin1String( Login ) ) );

    // Sign out forgets the token and asks GitHub to revoke it with the app's credentials.
    QString signOutError = QStringLiteral( "not called" );
    account.signOut( [ & ]( const QString& error ) { signOutError = error; } );
    CHECK( signOutError.isEmpty() );
    CHECK( account.state() == GitHubAccount::State::SignedOut );
    CHECK( account.authorization().isEmpty() );
    CHECK_FALSE( kept->holds() );
    REQUIRE( waitUntil( [ & ] { return !github.requestsTo( "/applications/" ).isEmpty(); } ) );
    const auto revoke = github.requestsTo( "/applications/" ).last();
    CHECK( revoke.method == "DELETE" );
    CHECK( revoke.target == QByteArray( "/applications/" ) + ClientId + "/token" );
    CHECK( revoke.headers.value( "authorization" )
           == "Basic " + ( QByteArray( ClientId ) + ':' + ClientSecret ).toBase64() );
    CHECK( QJsonDocument::fromJson( revoke.body ).object().value( QStringLiteral( "access_token" ) )
               .toString()
           == QLatin1String( Token ) );

    // Nothing secret reached the log, even at debug level.
    const auto lines = logging::recentLogLines().join( '\n' );
    CHECK( lines.contains( QLatin1String( "GitHub" ) ) );
    CHECK_FALSE( lines.contains( QLatin1String( Token ) ) );
    CHECK_FALSE( lines.contains( QLatin1String( Code ) ) );
    CHECK_FALSE( lines.contains( QLatin1String( ClientSecret ) ) );
    CHECK_FALSE( lines.contains( browser.openedQuery( QStringLiteral( "state" ) ) ) );
    CHECK_FALSE( lines.contains( browser.openedQuery( QStringLiteral( "code_challenge" ) ) ) );
}

TEST_CASE( "A GitHub sign-in ends on a forged state, a denial, a timeout or Cancel",
           "[github][signin]" )
{
    LoggingGuard guard;
    logging::enableLogging( true, logging::LogLevel::Debug );
    logging::clearRecentLogLines();
    FakeGitHub github;
    REQUIRE( github.listening() );
    FakeBrowser browser;
    serveGoodGitHub( github, browser );

    const auto run = [ & ]( FakeBrowser::Mode mode, int timeoutMs,
                            const std::function<void( LoopbackFlow& )>& meanwhile = {} ) {
        LoopbackFlow flow( testApp(), github.endpoints(), &browser.network );
        QSignalSpy finished( &flow, &LoopbackFlow::finished );
        browser.callbackStatus = 0;
        REQUIRE( flow.start( browser.opener( mode ), timeoutMs ) );
        if ( meanwhile ) {
            meanwhile( flow );
        }
        REQUIRE( waitUntil( [ & ] { return finished.size() == 1; } ) );
        CHECK( flow.takeToken().isEmpty() );
        CHECK_FALSE( flow.isRunning() );
        CHECK( flow.port() == 0 );
        // A failed sign-in logs neither the code nor the state either.
        const auto lines = logging::recentLogLines().join( '\n' );
        CHECK_FALSE( lines.contains( QLatin1String( Code ) ) );
        const auto state = browser.openedQuery( QStringLiteral( "state" ) );
        if ( !state.isEmpty() ) {
            CHECK_FALSE( lines.contains( state ) );
        }
        return finished.at( 0 ).at( 0 ).value<LoopbackFlow::Outcome>();
    };

    SECTION( "a callback with another state is refused and nothing is exchanged" )
    {
        CHECK( run( FakeBrowser::Mode::ForgedState, 5000 ) == LoopbackFlow::Outcome::StateMismatch );
        CHECK( waitUntil( [ & ] { return browser.callbackStatus != 0; } ) );
        CHECK( browser.callbackStatus == 400 );
        CHECK( github.requestsTo( "/login/oauth/access_token" ).isEmpty() );
    }
    SECTION( "the user declines on GitHub" )
    {
        CHECK( run( FakeBrowser::Mode::Deny, 5000 ) == LoopbackFlow::Outcome::Denied );
        CHECK( github.requestsTo( "/login/oauth/access_token" ).isEmpty() );
    }
    SECTION( "nobody comes back before the timeout" )
    {
        CHECK( run( FakeBrowser::Mode::Idle, 300 ) == LoopbackFlow::Outcome::TimedOut );
    }
    SECTION( "Cancel stops listening at once" )
    {
        quint16 port = 0;
        CHECK( run( FakeBrowser::Mode::Idle, 60000,
                    [ & ]( LoopbackFlow& flow ) {
                        port = flow.port();
                        CHECK( port != 0 );
                        flow.cancel();
                    } )
               == LoopbackFlow::Outcome::Cancelled );
        CHECK( portIsFree( port ) );
    }
    SECTION( "no web browser could be opened" )
    {
        CHECK( run( FakeBrowser::Mode::NoBrowser, 5000 ) == LoopbackFlow::Outcome::BrowserFailed );
    }
}

TEST_CASE( "A sign-out while a sign-in is confirmed wins and the new token is revoked",
           "[github][signin]" )
{
    FakeGitHub github;
    REQUIRE( github.listening() );
    FakeBrowser browser;
    serveGoodGitHub( github, browser );
    // GET /user answers late, so the user can sign out while CILogg waits for it.
    const auto good = github.handler;
    github.handler = [ good ]( const Seen& request ) {
        auto answer = good( request );
        if ( request.target == "/user" ) {
            answer.delayMs = 500;
        }
        return answer;
    };
    auto store = std::make_unique<MemoryTokenStore>();
    auto* kept = store.get();
    GitHubAccount account( testApp(), github.endpoints(), std::move( store ) );
    account.load();

    QSignalSpy finished( &account, &GitHubAccount::signInFinished );
    REQUIRE( account.startSignIn( browser.opener( FakeBrowser::Mode::Approve ) ) );
    REQUIRE( waitUntil( [ & ] { return !github.requestsTo( "/user" ).isEmpty(); } ) );
    account.signOut();
    REQUIRE( waitUntil( [ & ] { return finished.size() == 1; } ) );
    CHECK_FALSE( finished.at( 0 ).at( 0 ).toBool() );
    CHECK( account.state() == GitHubAccount::State::SignedOut );
    CHECK( account.authorization().isEmpty() );
    CHECK_FALSE( kept->holds() );
    REQUIRE( waitUntil( [ & ] { return !github.requestsTo( "/applications/" ).isEmpty(); } ) );
    CHECK( QJsonDocument::fromJson( github.requestsTo( "/applications/" ).last().body )
               .object()
               .value( QStringLiteral( "access_token" ) )
               .toString()
           == QLatin1String( Token ) );
}

TEST_CASE( "Cancel while GitHub confirms the new token does not sign in", "[github][signin]" )
{
    FakeGitHub github;
    REQUIRE( github.listening() );
    FakeBrowser browser;
    serveGoodGitHub( github, browser );
    const auto good = github.handler;
    github.handler = [ good ]( const Seen& request ) {
        auto answer = good( request );
        if ( request.target == "/user" ) {
            answer.delayMs = 500;
        }
        return answer;
    };
    auto store = std::make_unique<MemoryTokenStore>();
    auto* kept = store.get();
    GitHubAccount account( testApp(), github.endpoints(), std::move( store ) );
    account.load();

    QSignalSpy finished( &account, &GitHubAccount::signInFinished );
    REQUIRE( account.startSignIn( browser.opener( FakeBrowser::Mode::Approve ) ) );
    REQUIRE( waitUntil( [ & ] { return !github.requestsTo( "/user" ).isEmpty(); } ) );
    CHECK( account.isSigningIn() );
    // A second sign-in cannot start while the first is confirmed.
    CHECK_FALSE( account.startSignIn( browser.opener( FakeBrowser::Mode::Idle ) ) );
    // Cancel ends the attempt at once, without waiting for GitHub's answer.
    account.cancelSignIn();
    REQUIRE( finished.size() == 1 );
    CHECK_FALSE( finished.at( 0 ).at( 0 ).toBool() );
    CHECK( finished.at( 0 ).at( 2 ).toBool() );
    CHECK_FALSE( account.isSigningIn() );
    CHECK( account.state() == GitHubAccount::State::SignedOut );
    CHECK_FALSE( kept->holds() );
    REQUIRE( waitUntil( [ & ] { return !github.requestsTo( "/applications/" ).isEmpty(); } ) );
    CHECK( QJsonDocument::fromJson( github.requestsTo( "/applications/" ).last().body )
               .object()
               .value( QStringLiteral( "access_token" ) )
               .toString()
           == QLatin1String( Token ) );

    // A new sign-in can start at once; the late answer to the first GET /user ends nothing.
    REQUIRE( account.startSignIn( browser.opener( FakeBrowser::Mode::Idle ) ) );
    QTest::qWait( 700 );
    CHECK( finished.size() == 1 );
    CHECK( account.isSigningIn() );
    CHECK( account.state() == GitHubAccount::State::SignedOut );
    account.cancelSignIn();
    REQUIRE( finished.size() == 2 );
}

TEST_CASE( "Cancel while the code is exchanged revokes the token GitHub still issues",
           "[github][signin]" )
{
    FakeGitHub github;
    REQUIRE( github.listening() );
    FakeBrowser browser;
    serveGoodGitHub( github, browser );
    const auto good = github.handler;
    github.handler = [ good ]( const Seen& request ) {
        auto answer = good( request );
        if ( request.target == "/login/oauth/access_token" ) {
            answer.delayMs = 500;
        }
        return answer;
    };
    auto store = std::make_unique<MemoryTokenStore>();
    auto* kept = store.get();
    GitHubAccount account( testApp(), github.endpoints(), std::move( store ) );
    account.load();

    QSignalSpy finished( &account, &GitHubAccount::signInFinished );
    REQUIRE( account.startSignIn( browser.opener( FakeBrowser::Mode::Approve ) ) );
    REQUIRE( waitUntil(
        [ & ] { return !github.requestsTo( "/login/oauth/access_token" ).isEmpty(); } ) );
    account.cancelSignIn();
    REQUIRE( finished.size() == 1 );
    CHECK_FALSE( finished.at( 0 ).at( 0 ).toBool() );
    CHECK( finished.at( 0 ).at( 2 ).toBool() );
    CHECK_FALSE( account.isSigningIn() );

    // The token GitHub issued anyway is neither kept nor confirmed, but revoked.
    REQUIRE( waitUntil( [ & ] { return !github.requestsTo( "/applications/" ).isEmpty(); } ) );
    CHECK( QJsonDocument::fromJson( github.requestsTo( "/applications/" ).last().body )
               .object()
               .value( QStringLiteral( "access_token" ) )
               .toString()
           == QLatin1String( Token ) );
    CHECK( github.requestsTo( "/user" ).isEmpty() );
    CHECK( account.state() == GitHubAccount::State::SignedOut );
    CHECK_FALSE( kept->holds() );
    CHECK( finished.size() == 1 );
}

TEST_CASE( "A sign-out during the browser step signs out before the sign-in ends",
           "[github][signin]" )
{
    GitHubAccount account( testApp(), nowhere(), std::make_unique<MemoryTokenStore>() );
    account.load();
    FakeBrowser browser;
    std::optional<GitHubAccount::State> stateAtEnd;
    bool cancelled = false;
    QObject::connect( &account, &GitHubAccount::signInFinished, &account,
                      [ & ]( bool, const QString&, bool wasCancelled ) {
                          stateAtEnd = account.state();
                          cancelled = wasCancelled;
                      } );
    REQUIRE( account.startSignIn( browser.opener( FakeBrowser::Mode::Idle ) ) );
    // A Commander or CLI sign-out while the waiting dialog is open: the dialog closes silently.
    account.signOut();
    REQUIRE( stateAtEnd.has_value() );
    CHECK( *stateAtEnd == GitHubAccount::State::SignedOut );
    CHECK( cancelled );
    CHECK_FALSE( account.isSigningIn() );
}

TEST_CASE( "Cancel while the new sign-in is stored signs it out again", "[github][signin]" )
{
    FakeGitHub github;
    REQUIRE( github.listening() );
    FakeBrowser browser;
    serveGoodGitHub( github, browser );
    auto store = std::make_unique<DeferredStore>();
    auto* deferred = store.get();
    GitHubAccount account( testApp(), github.endpoints(), std::move( store ) );
    account.load();
    deferred->answer();
    REQUIRE( account.isLoaded() );
    deferred->deferWrites = true;

    QSignalSpy finished( &account, &GitHubAccount::signInFinished );
    REQUIRE( account.startSignIn( browser.opener( FakeBrowser::Mode::Approve ) ) );
    // GitHub confirmed the token; the store has not answered the write yet.
    REQUIRE( waitUntil( [ & ] { return deferred->pendingWrite != nullptr; } ) );
    CHECK( finished.isEmpty() );
    CHECK( account.isSigningIn() );
    CHECK_FALSE( account.startSignIn( browser.opener( FakeBrowser::Mode::Idle ) ) );

    // Cancel ends the attempt at once, although the store has not answered yet.
    account.cancelSignIn();
    REQUIRE( finished.size() == 1 );
    CHECK_FALSE( finished.at( 0 ).at( 0 ).toBool() );
    CHECK( finished.at( 0 ).at( 2 ).toBool() );
    CHECK_FALSE( account.isSigningIn() );
    CHECK( account.state() == GitHubAccount::State::SignedOut );
    CHECK( account.authorization().isEmpty() );

    // A new sign-in may start; the first attempt's late write must not end it.
    REQUIRE( account.startSignIn( browser.opener( FakeBrowser::Mode::Idle ) ) );
    // The write lands first, then the queued removal: the store ends without the token.
    deferred->finishWrite();
    CHECK( finished.size() == 1 );
    CHECK( account.isSigningIn() );
    CHECK_FALSE( deferred->secret.has_value() );
    account.cancelSignIn();
    REQUIRE( waitUntil( [ & ] { return finished.size() == 2; } ) );
    CHECK_FALSE( account.isSigningIn() );
    REQUIRE( waitUntil( [ & ] { return !github.requestsTo( "/applications/" ).isEmpty(); } ) );
    CHECK( QJsonDocument::fromJson( github.requestsTo( "/applications/" ).last().body )
               .object()
               .value( QStringLiteral( "access_token" ) )
               .toString()
           == QLatin1String( Token ) );
}

TEST_CASE( "A removal queued behind a pending write still runs after the account is gone",
           "[github][signin]" )
{
    FakeGitHub github;
    REQUIRE( github.listening() );
    FakeBrowser browser;
    serveGoodGitHub( github, browser );
    auto store = std::make_unique<DeferredStore>();
    auto* deferred = store.get();
    const auto last = deferred->last;
    auto account
        = std::make_unique<GitHubAccount>( testApp(), github.endpoints(), std::move( store ) );
    account->load();
    deferred->answer();
    deferred->deferWrites = true;

    REQUIRE( account->startSignIn( browser.opener( FakeBrowser::Mode::Approve ) ) );
    REQUIRE( waitUntil( [ & ] { return deferred->pendingWrite != nullptr; } ) );
    // Cancel queues the removal behind the write; then CILogg quits before the store answers.
    account->cancelSignIn();
    account.reset();
    // The write lands, and the removal still follows it: no cancelled token is left stored.
    deferred->finishWrite(); // the store goes with its last operation; not used after this
    CHECK_FALSE( last->has_value() );
}

TEST_CASE( "A sign-out before the stored sign-in is read revokes it after a new sign-in too",
           "[github][signin]" )
{
    constexpr auto OldToken = "gho_oldtoken9876543210";
    FakeGitHub github;
    REQUIRE( github.listening() );
    FakeBrowser browser;
    serveGoodGitHub( github, browser );
    auto store = std::make_unique<DeferredStore>();
    store->secret = storedSignIn( OldToken, QString::fromLatin1( Login ) );
    auto* deferred = store.get();
    GitHubAccount account( testApp(), github.endpoints(), std::move( store ) );
    account.load();
    REQUIRE_FALSE( account.isLoaded() );

    account.signOut();
    REQUIRE( account.startSignIn( browser.opener( FakeBrowser::Mode::Approve ) ) );
    REQUIRE( waitUntil( [ & ] { return account.state() == GitHubAccount::State::SignedIn; } ) );
    // The read returns the old token only now, after the new sign-in.
    deferred->answer();
    CHECK( account.state() == GitHubAccount::State::SignedIn );
    CHECK( account.authorization() == QByteArray( "Bearer " ) + Token );
    const auto revokedOld = [ & ] {
        for ( const auto& request : github.requestsTo( "/applications/" ) ) {
            if ( QJsonDocument::fromJson( request.body )
                     .object()
                     .value( QStringLiteral( "access_token" ) )
                     .toString()
                 == QLatin1String( OldToken ) ) {
                return true;
            }
        }
        return false;
    };
    REQUIRE( waitUntil( revokedOld ) );
    // The new sign-in is stored after the sign-out's removal, and is not revoked.
    REQUIRE( deferred->secret.has_value() );
    CHECK( deferred->secret->contains( Token ) );
    for ( const auto& request : github.requestsTo( "/applications/" ) ) {
        CHECK_FALSE( request.body.contains( Token ) );
    }
}

TEST_CASE( "A sign-out after a sign-in that beat the stored read revokes both tokens",
           "[github][signin]" )
{
    constexpr auto OldToken = "gho_oldtoken9876543210";
    FakeGitHub github;
    REQUIRE( github.listening() );
    FakeBrowser browser;
    serveGoodGitHub( github, browser );
    auto store = std::make_unique<DeferredStore>();
    store->secret = storedSignIn( OldToken, QString::fromLatin1( Login ) );
    auto* deferred = store.get();
    GitHubAccount account( testApp(), github.endpoints(), std::move( store ) );
    account.load();
    REQUIRE_FALSE( account.isLoaded() );

    // The keychain is slow; the user signs in meanwhile, then signs out (Commander).
    REQUIRE( account.startSignIn( browser.opener( FakeBrowser::Mode::Approve ) ) );
    REQUIRE( waitUntil( [ & ] { return account.state() == GitHubAccount::State::SignedIn; } ) );
    account.signOut();
    deferred->answer();
    CHECK( account.state() == GitHubAccount::State::SignedOut );
    CHECK_FALSE( deferred->secret.has_value() );
    const auto revoked = [ & ]( const char* token ) {
        for ( const auto& request : github.requestsTo( "/applications/" ) ) {
            if ( QJsonDocument::fromJson( request.body )
                     .object()
                     .value( QStringLiteral( "access_token" ) )
                     .toString()
                 == QLatin1String( token ) ) {
                return true;
            }
        }
        return false;
    };
    REQUIRE( waitUntil( [ & ] { return revoked( Token ) && revoked( OldToken ); } ) );
}

TEST_CASE( "A sign-in that replaces another revokes the replaced token", "[github][signin]" )
{
    constexpr auto OldToken = "gho_oldtoken9876543210";
    FakeGitHub github;
    REQUIRE( github.listening() );
    FakeBrowser browser;
    serveGoodGitHub( github, browser );
    const auto revoked = [ & ]( const char* token ) {
        for ( const auto& request : github.requestsTo( "/applications/" ) ) {
            if ( QJsonDocument::fromJson( request.body )
                     .object()
                     .value( QStringLiteral( "access_token" ) )
                     .toString()
                 == QLatin1String( token ) ) {
                return true;
            }
        }
        return false;
    };
    auto store = std::make_unique<DeferredStore>();
    store->secret = storedSignIn( OldToken, QString::fromLatin1( Login ) );
    auto* deferred = store.get();
    GitHubAccount account( testApp(), github.endpoints(), std::move( store ) );
    account.load();

    SECTION( "the stored sign-in, read only after the new one" )
    {
        REQUIRE( account.startSignIn( browser.opener( FakeBrowser::Mode::Approve ) ) );
        REQUIRE(
            waitUntil( [ & ] { return account.state() == GitHubAccount::State::SignedIn; } ) );
        deferred->answer();
    }
    SECTION( "the loaded sign-in" )
    {
        deferred->answer();
        REQUIRE( account.authorization() == QByteArray( "Bearer " ) + OldToken );
        REQUIRE( account.startSignIn( browser.opener( FakeBrowser::Mode::Approve ) ) );
        REQUIRE( waitUntil( [ & ] {
            return account.authorization() == QByteArray( "Bearer " ) + Token;
        } ) );
    }
    REQUIRE( waitUntil( [ & ] { return revoked( OldToken ); } ) );
    CHECK_FALSE( revoked( Token ) );
    CHECK( account.authorization() == QByteArray( "Bearer " ) + Token );
    REQUIRE( waitUntil( [ & ] { return !account.isSigningIn(); } ) );
    REQUIRE( deferred->secret.has_value() );
    CHECK( deferred->secret->contains( Token ) );
}

TEST_CASE( "A token in a failed exchange answer goes to the sink", "[github][signin]" )
{
    FakeGitHub github;
    REQUIRE( github.listening() );
    FakeBrowser browser;
    serveGoodGitHub( github, browser );
    const auto good = github.handler;
    github.handler = [ good ]( const Seen& request ) {
        auto answer = good( request );
        if ( request.target == "/login/oauth/access_token" ) {
            answer.status = 502; // the body still names a token
        }
        return answer;
    };
    QNetworkAccessManager network;
    QByteArray abandoned;
    LoopbackFlow flow( testApp(), github.endpoints(), &network );
    flow.setAbandonedTokenSink( [ & ]( QByteArray token ) { abandoned = std::move( token ); } );
    QSignalSpy finished( &flow, &LoopbackFlow::finished );
    REQUIRE( flow.start( browser.opener( FakeBrowser::Mode::Approve ) ) );
    REQUIRE( waitUntil( [ & ] { return finished.size() == 1; } ) );
    CHECK( finished.at( 0 ).at( 0 ).value<LoopbackFlow::Outcome>()
           == LoopbackFlow::Outcome::ExchangeFailed );
    CHECK( flow.takeToken().isEmpty() );
    CHECK( abandoned == Token );
}

TEST_CASE( "A 401 while the new sign-in is stored ends it as expired", "[github][signin]" )
{
    FakeGitHub github;
    REQUIRE( github.listening() );
    FakeBrowser browser;
    serveGoodGitHub( github, browser );
    auto store = std::make_unique<DeferredStore>();
    auto* deferred = store.get();
    GitHubAccount account( testApp(), github.endpoints(), std::move( store ) );
    account.load();
    deferred->answer();
    deferred->deferWrites = true;

    QSignalSpy finished( &account, &GitHubAccount::signInFinished );
    REQUIRE( account.startSignIn( browser.opener( FakeBrowser::Mode::Approve ) ) );
    REQUIRE( waitUntil( [ & ] { return deferred->pendingWrite != nullptr; } ) );
    // A request with the new sign-in was refused before the store answered.
    account.reportUnauthorized( account.authorization() );
    REQUIRE( finished.size() == 1 );
    CHECK_FALSE( finished.at( 0 ).at( 0 ).toBool() );
    CHECK_FALSE( finished.at( 0 ).at( 2 ).toBool() );
    CHECK_FALSE( account.isSigningIn() );
    CHECK( account.state() == GitHubAccount::State::Expired );

    // The late write reports nothing, and the expiry written after it is what stays.
    deferred->finishWrite();
    CHECK( finished.size() == 1 );
    CHECK( account.state() == GitHubAccount::State::Expired );
    REQUIRE( deferred->pendingWrite != nullptr );
    deferred->finishWrite();
    REQUIRE( deferred->secret.has_value() );
    CHECK_FALSE( deferred->secret->contains( Token ) );
    CHECK( account.authorization().isEmpty() );
}

TEST_CASE( "A refused sign-in whose expiry cannot be written is removed from the store",
           "[github][signin]" )
{
    auto store = std::make_unique<DeferredStore>();
    store->secret = storedSignIn( Token, QString::fromLatin1( Login ) );
    auto* deferred = store.get();
    GitHubAccount account( testApp(), nowhere(), std::move( store ) );
    account.load();
    deferred->answer();
    REQUIRE( account.state() == GitHubAccount::State::SignedIn );

    deferred->failWrites = true;
    account.reportUnauthorized( account.authorization() );
    CHECK( account.state() == GitHubAccount::State::Expired );
    // A restart must not bring the refused token back.
    CHECK_FALSE( deferred->secret.has_value() );
}

TEST_CASE( "A sign-out from a handler of the new sign-in stores nothing", "[github][signin]" )
{
    FakeGitHub github;
    REQUIRE( github.listening() );
    FakeBrowser browser;
    serveGoodGitHub( github, browser );
    auto store = std::make_unique<MemoryTokenStore>();
    auto* kept = store.get();
    GitHubAccount account( testApp(), github.endpoints(), std::move( store ) );
    account.load();

    QSignalSpy finished( &account, &GitHubAccount::signInFinished );
    bool signedOut = false;
    QObject::connect( &account, &GitHubAccount::changed, &account, [ & ] {
        if ( !signedOut && account.state() == GitHubAccount::State::SignedIn ) {
            signedOut = true;
            account.signOut();
        }
    } );
    REQUIRE( account.startSignIn( browser.opener( FakeBrowser::Mode::Approve ) ) );
    REQUIRE( waitUntil( [ & ] { return finished.size() == 1; } ) );
    CHECK( signedOut );
    CHECK_FALSE( finished.at( 0 ).at( 0 ).toBool() );
    CHECK( finished.at( 0 ).at( 2 ).toBool() );
    CHECK( account.state() == GitHubAccount::State::SignedOut );
    CHECK_FALSE( account.isSigningIn() );
    CHECK_FALSE( kept->holds() );
    REQUIRE( waitUntil( [ & ] { return !github.requestsTo( "/applications/" ).isEmpty(); } ) );
    QTest::qWait( 100 );
    CHECK( finished.size() == 1 );
    CHECK_FALSE( kept->holds() );
}

TEST_CASE( "A sign-in started when the sign-out is done is not cancelled by that sign-out",
           "[github][signin]" )
{
    GitHubAccount account( testApp(), nowhere(), std::make_unique<MemoryTokenStore>() );
    account.load();
    FakeBrowser browser;
    bool started = false;
    // The memory store answers at once, inside signOut().
    account.signOut( [ & ]( const QString& ) {
        started = account.startSignIn( browser.opener( FakeBrowser::Mode::Idle ) );
    } );
    REQUIRE( started );
    CHECK( account.isSigningIn() );
    QSignalSpy finished( &account, &GitHubAccount::signInFinished );
    account.cancelSignIn();
    CHECK( finished.size() == 1 );
}

TEST_CASE( "No sign-in starts from a handler while the old attempt is being ended",
           "[github][signin]" )
{
    GitHubAccount account( testApp(), nowhere(), std::make_unique<MemoryTokenStore>() );
    account.load();
    FakeBrowser browser;
    QSignalSpy finished( &account, &GitHubAccount::signInFinished );
    REQUIRE( account.startSignIn( browser.opener( FakeBrowser::Mode::Idle ) ) );
    int startsTried = 0;
    bool anyStarted = false;
    const auto connection
        = QObject::connect( &account, &GitHubAccount::changed, &account, [ & ] {
              if ( !account.isSigningIn() ) {
                  ++startsTried;
                  anyStarted = anyStarted
                               || account.startSignIn( browser.opener( FakeBrowser::Mode::Idle ) );
              }
          } );
    // The sign-out tells observers it signed out before it cancels the attempt: a sign-in started
    // from that notice would be cancelled by it, or take the old attempt's end for its own.
    account.signOut();
    QObject::disconnect( connection );
    CHECK( startsTried > 0 );
    CHECK_FALSE( anyStarted );
    REQUIRE( finished.size() == 1 );
    CHECK( finished.at( 0 ).at( 2 ).toBool() );
    // Once it has ended, a sign-in starts as usual.
    REQUIRE( account.startSignIn( browser.opener( FakeBrowser::Mode::Idle ) ) );
    account.cancelSignIn();
    CHECK( finished.size() == 2 );
}

TEST_CASE( "A flow deleted during the exchange hands GitHub's token to its sink",
           "[github][signin]" )
{
    FakeGitHub github;
    REQUIRE( github.listening() );
    FakeBrowser browser;
    serveGoodGitHub( github, browser );
    const auto good = github.handler;
    github.handler = [ good ]( const Seen& request ) {
        auto answer = good( request );
        if ( request.target == "/login/oauth/access_token" ) {
            answer.delayMs = 300;
        }
        return answer;
    };
    QNetworkAccessManager network;
    QByteArray abandoned;
    auto flow = std::make_unique<LoopbackFlow>( testApp(), github.endpoints(), &network );
    flow->setAbandonedTokenSink( [ & ]( QByteArray token ) { abandoned = std::move( token ); } );
    QSignalSpy finished( flow.get(), &LoopbackFlow::finished );
    REQUIRE( flow->start( browser.opener( FakeBrowser::Mode::Approve ) ) );
    REQUIRE( waitUntil(
        [ & ] { return !github.requestsTo( "/login/oauth/access_token" ).isEmpty(); } ) );
    flow.reset();
    CHECK( finished.isEmpty() );
    REQUIRE( waitUntil( [ & ] { return !abandoned.isEmpty(); } ) );
    CHECK( abandoned == Token );
}

TEST_CASE( "A sign-in GitHub refused stays expired after a restart", "[github][signin]" )
{
    auto store = std::make_unique<MemoryTokenStore>();
    store->write( storedSignIn( Token, QString::fromLatin1( Login ) ), {} );
    auto* kept = store.get();
    GitHubAccount account( testApp(), nowhere(), std::move( store ) );
    account.load();
    REQUIRE( account.state() == GitHubAccount::State::SignedIn );
    QSignalSpy expired( &account, &GitHubAccount::signInExpired );

    // Another credential's 401 does not count.
    account.reportUnauthorized( "Bearer some-other-token" );
    CHECK( account.state() == GitHubAccount::State::SignedIn );
    account.reportUnauthorized( account.authorization() );
    CHECK( account.state() == GitHubAccount::State::Expired );
    CHECK( expired.size() == 1 );

    // The store no longer holds the refused token, only the login and the expiry.
    std::optional<QByteArray> stored;
    kept->read( [ & ]( std::optional<QByteArray> secret, TokenStore::Status ) { stored = secret; } );
    REQUIRE( stored );
    CHECK_FALSE( stored->contains( Token ) );

    // At the next start the account is expired, not signed in with the refused token.
    auto restartStore = std::make_unique<MemoryTokenStore>();
    restartStore->write( *stored, {} );
    GitHubAccount restarted( testApp(), nowhere(), std::move( restartStore ) );
    restarted.load();
    CHECK( restarted.state() == GitHubAccount::State::Expired );
    CHECK( restarted.login() == QLatin1String( Login ) );
    CHECK( restarted.authorization().isEmpty() );
    CHECK( restarted.statusText().contains( QLatin1String( "expired" ) ) );
}

TEST_CASE( "A sign-out before the stored sign-in is read revokes it once it is read",
           "[github][signin]" )
{
    FakeGitHub github;
    REQUIRE( github.listening() );
    github.handler = []( const Seen& ) -> Answer { return { 204, {} }; };
    auto store = std::make_unique<DeferredStore>();
    store->secret = storedSignIn( Token, QString::fromLatin1( Login ) );
    auto* deferred = store.get();
    GitHubAccount account( testApp(), github.endpoints(), std::move( store ) );
    account.load();
    REQUIRE_FALSE( account.isLoaded() );

    // The delete waits for the read: the store's operations run in order.
    account.signOut();
    CHECK( account.state() == GitHubAccount::State::SignedOut );
    CHECK( deferred->secret.has_value() );
    deferred->answer();
    CHECK_FALSE( deferred->secret.has_value() );
    CHECK( account.state() == GitHubAccount::State::SignedOut );
    REQUIRE( waitUntil( [ & ] { return !github.requestsTo( "/applications/" ).isEmpty(); } ) );
    CHECK( QJsonDocument::fromJson( github.requestsTo( "/applications/" ).last().body )
               .object()
               .value( QStringLiteral( "access_token" ) )
               .toString()
           == QLatin1String( Token ) );
}

TEST_CASE( "A build without the OAuth App's secret cannot sign in", "[github][signin]" )
{
    GitHubAccount account( OAuthApp{ QString::fromLatin1( ClientId ), {} }, nowhere(),
                           std::make_unique<MemoryTokenStore>() );
    account.load();
    CHECK_FALSE( account.canSignIn() );
    FakeBrowser browser;
    CHECK_FALSE( account.startSignIn( browser.opener( FakeBrowser::Mode::Approve ) ) );
    CHECK( browser.opened.isEmpty() );
    CHECK_FALSE( account.status().value( QStringLiteral( "available" ) ).toBool() );
}

TEST_CASE( "The update check sends the sign-in and goes on without it after a 401",
           "[github][signin][updater]" )
{
    FakeGitHub github;
    REQUIRE( github.listening() );
    auto account = signedInAccount( nowhere() );
    QSignalSpy expired( account.get(), &GitHubAccount::signInExpired );
    github.handler = []( const Seen& request ) -> Answer {
        if ( request.headers.contains( "authorization" ) ) {
            return { 401, R"({"message":"Bad credentials"})" };
        }
        return { 200, releasesResponse() };
    };
    VersionChecker checker( QUrl( github.url( QStringLiteral( "/releases" ) ) ) );
    checker.setGitHubAccount( account.get() );
    QSignalSpy result( &checker, &VersionChecker::checkFinished );
    checker.forceCheck( UpdateChannel::Stable );
    REQUIRE( result.wait( 5000 ) );
    INFO( result.at( 0 ).at( 1 ).toString().toStdString() );
    CHECK( result.at( 0 ).at( 1 ).toString().contains( QLatin1String( "up to date" ),
                                                       Qt::CaseInsensitive ) );

    const auto requests = github.requestsTo( "/releases" );
    REQUIRE( requests.size() == 2 );
    CHECK( requests.at( 0 ).headers.value( "authorization" ) == QByteArray( "Bearer " ) + Token );
    CHECK_FALSE( requests.at( 1 ).headers.contains( "authorization" ) );
    CHECK( expired.size() == 1 );
    CHECK( account->state() == GitHubAccount::State::Expired );
    CHECK( account->authorization().isEmpty() );
    CHECK( account->statusText().contains( QLatin1String( "expired" ) ) );

    // The next check goes without the expired sign-in from the start.
    checker.forceCheck( UpdateChannel::Stable );
    REQUIRE( result.wait( 5000 ) );
    CHECK( github.requestsTo( "/releases" ).size() == 3 );
    CHECK_FALSE( github.requestsTo( "/releases" ).last().headers.contains( "authorization" ) );
}

TEST_CASE( "A rate-limited update check says so and a signed-in check records the limit",
           "[github][signin][updater]" )
{
    FakeGitHub github;
    REQUIRE( github.listening() );
    auto account = signedInAccount( nowhere() );
    github.handler = []( const Seen& ) -> Answer {
        return { 403, R"({"message":"API rate limit exceeded"})",
                 { { "x-ratelimit-limit", "5000" },
                   { "x-ratelimit-remaining", "0" },
                   { "x-ratelimit-reset", "1900000000" } } };
    };
    VersionChecker checker( QUrl( github.url( QStringLiteral( "/releases" ) ) ) );
    checker.setGitHubAccount( account.get() );
    QSignalSpy result( &checker, &VersionChecker::checkFinished );
    checker.forceCheck( UpdateChannel::Stable );
    REQUIRE( result.wait( 5000 ) );
    CHECK( checker.lastFailureWasRateLimit() );
    CHECK( account->rateLimit().remaining == 0 );
    CHECK( account->rateLimit().limit == 5000 );
    CHECK( account->rateLimit().authenticated );
    // A 403 is not a refused sign-in.
    CHECK( account->state() == GitHubAccount::State::SignedIn );

    github.handler = []( const Seen& ) -> Answer { return { 200, releasesResponse() }; };
    checker.forceCheck( UpdateChannel::Stable );
    REQUIRE( result.wait( 5000 ) );
    CHECK_FALSE( checker.lastFailureWasRateLimit() );
}

TEST_CASE( "The update check waits for the stored sign-in", "[github][signin][updater]" )
{
    FakeGitHub github;
    REQUIRE( github.listening() );
    github.handler = []( const Seen& ) -> Answer { return { 200, releasesResponse() }; };
    auto store = std::make_unique<DeferredStore>();
    store->secret = storedSignIn( Token, QString::fromLatin1( Login ) );
    auto* deferred = store.get();
    GitHubAccount account( testApp(), nowhere(), std::move( store ) );
    account.load();
    REQUIRE_FALSE( account.isLoaded() );

    VersionChecker checker( QUrl( github.url( QStringLiteral( "/releases" ) ) ) );
    checker.setGitHubAccount( &account );
    QSignalSpy result( &checker, &VersionChecker::checkFinished );
    checker.forceCheck( UpdateChannel::Stable );
    QCoreApplication::processEvents( QEventLoop::AllEvents, 100 );
    CHECK( github.requests.isEmpty() );

    deferred->answer();
    REQUIRE( result.wait( 5000 ) );
    REQUIRE( github.requestsTo( "/releases" ).size() == 1 );
    CHECK( github.requestsTo( "/releases" ).at( 0 ).headers.value( "authorization" )
           == QByteArray( "Bearer " ) + Token );
}

TEST_CASE( "GitHub account commands parse and appear in the catalog", "[github][commander]" )
{
    const CliParameters help( { "cilogg", "command", "--help" } );
    const auto catalog
        = cilogg::mcp::parseCommandHelp( help.exit_message ).value( "commands" ).toObject();
    CHECK( catalog.contains( QLatin1String( "get_github_account" ) ) );
    CHECK( catalog.contains( QLatin1String( "github_account_sign_out" ) ) );

    const CliParameters get( { "cilogg", "command", "--action", "get_github_account" } );
    REQUIRE_FALSE( get.parse_error );
    REQUIRE( get.commander_request );
    CHECK( get.commander_request->action == CommanderAction::GetGitHubAccount );

    const CliParameters signOut( { "cilogg", "command", "--action", "github_account_sign_out" } );
    REQUIRE_FALSE( signOut.parse_error );
    REQUIRE( signOut.commander_request );
    CHECK( signOut.commander_request->action == CommanderAction::GitHubAccountSignOut );

    const CliParameters selector(
        { "cilogg", "command", "--action", "github_account_sign_out", "--tab-id", "abc" } );
    CHECK( selector.parse_error );
}
