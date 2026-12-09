#include "githuboauth.h"

#include "githubtokenstore.h"
#include "klogg_version.h"
#include "log.h"

#include <QCryptographicHash>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QRandomGenerator>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTimer>
#include <QUrlQuery>

#include <utility>

namespace cilogg::github {
namespace {
constexpr auto Base64UrlUnpadded
    = QByteArray::Base64UrlEncoding | QByteArray::OmitTrailingEquals;
// GitHub's answers to the token request are small JSON objects.
constexpr qint64 MaxExchangeAnswerBytes = 64 * 1024;

// Compares without stopping at the first difference.
bool sameSecret( const QByteArray& left, const QByteArray& right )
{
    if ( left.size() != right.size() || left.isEmpty() ) {
        return false;
    }
    unsigned char difference = 0;
    for ( qsizetype index = 0; index < left.size(); ++index ) {
        difference |= static_cast<unsigned char>( left.at( index ) ^ right.at( index ) );
    }
    return difference == 0;
}

// An OAuth error code from a redirect or an answer, reduced to the characters such codes use, so
// nothing the browser sent is shown or logged as it is.
QString errorCode( const QString& value )
{
    QString code;
    for ( const auto character : value.left( 64 ) ) {
        if ( ( character >= QLatin1Char( 'a' ) && character <= QLatin1Char( 'z' ) )
             || character == QLatin1Char( '_' ) ) {
            code.append( character );
        }
    }
    return code;
}

QByteArray formField( const char* name, const QByteArray& value )
{
    return QByteArray( name ) + '=' + QUrl::toPercentEncoding( QString::fromUtf8( value ) );
}

QString htmlEscaped( const QString& text )
{
    return text.toHtmlEscaped();
}
} // namespace

Endpoints Endpoints::gitHub()
{
    return { QUrl( QStringLiteral( "https://github.com/login/oauth/authorize" ) ),
             QUrl( QStringLiteral( "https://github.com/login/oauth/access_token" ) ),
             QUrl( QStringLiteral( "https://api.github.com" ) ) };
}

QUrl Endpoints::apiUrl( const QString& path ) const
{
    auto base = api.toString( QUrl::FullyEncoded );
    while ( base.endsWith( QLatin1Char( '/' ) ) ) {
        base.chop( 1 );
    }
    return QUrl( base + path );
}

QByteArray randomUrlSafe( int bytes )
{
    QByteArray random( bytes, Qt::Uninitialized );
    auto* generator = QRandomGenerator::system();
    for ( auto& byte : random ) {
        byte = static_cast<char>( generator->bounded( 256 ) );
    }
    auto encoded = random.toBase64( Base64UrlUnpadded );
    wipeBytes( random );
    return encoded;
}

QByteArray pkceChallenge( const QByteArray& verifier )
{
    return QCryptographicHash::hash( verifier, QCryptographicHash::Sha256 )
        .toBase64( Base64UrlUnpadded );
}

QUrl authorizeUrl( const OAuthApp& app, const Endpoints& endpoints, const QUrl& redirectUri,
                   const QByteArray& state, const QByteArray& challenge )
{
    // Every value percent-encoded here, so the address is the same whatever QUrlQuery would keep.
    const auto query = formField( "client_id", app.clientId.toUtf8() ) + '&'
                       + formField( "redirect_uri",
                                    redirectUri.toString( QUrl::FullyEncoded ).toUtf8() )
                       + '&' + formField( "scope", RequestedScope.toUtf8() ) + '&'
                       + formField( "state", state ) + '&'
                       + formField( "code_challenge", challenge ) + '&'
                       + formField( "code_challenge_method", "S256" ) + '&'
                       + formField( "allow_signup", "false" );
    auto url = endpoints.authorize;
    url.setQuery( QString::fromLatin1( query ), QUrl::StrictMode );
    return url;
}

LoopbackFlow::LoopbackFlow( OAuthApp app, Endpoints endpoints, QNetworkAccessManager* network,
                            QObject* parent )
    : QObject( parent )
    , app_( std::move( app ) )
    , endpoints_( std::move( endpoints ) )
    , network_( network )
{
}

LoopbackFlow::~LoopbackFlow()
{
    // No outcome is reported from the destructor; an exchange still running goes on only so a
    // token it brings reaches the sink (or is aborted without one).
    running_ = false;
    if ( exchangeReply_ ) {
        abandonExchange();
    }
    wipeBytes( token_ );
    wipeBytes( verifier_ );
    wipeBytes( state_ );
}

quint16 LoopbackFlow::port() const
{
    return server_ != nullptr && server_->isListening() ? server_->serverPort() : 0;
}

QByteArray LoopbackFlow::takeToken()
{
    auto token = token_;
    wipeBytes( token_ );
    return token;
}

QString LoopbackFlow::outcomeText( Outcome outcome )
{
    switch ( outcome ) {
    case Outcome::Succeeded:
        return QStringLiteral( "Signed in to GitHub." );
    case Outcome::Cancelled:
        return QStringLiteral( "GitHub sign-in was cancelled." );
    case Outcome::TimedOut:
        return QStringLiteral( "GitHub sign-in timed out: the browser did not answer in time." );
    case Outcome::StateMismatch:
        return QStringLiteral( "GitHub sign-in failed: the browser's answer did not belong to this "
                               "sign-in." );
    case Outcome::Denied:
        return QStringLiteral( "GitHub sign-in was declined in the browser." );
    case Outcome::ListenFailed:
        return QStringLiteral( "CILogg could not listen on 127.0.0.1 for GitHub's answer." );
    case Outcome::BrowserFailed:
        return QStringLiteral( "CILogg could not open the web browser." );
    case Outcome::ExchangeFailed:
        return QStringLiteral( "GitHub did not issue a sign-in token." );
    }
    return {};
}

bool LoopbackFlow::start( BrowserOpener opener, int timeoutMs )
{
    if ( started_ ) {
        return false;
    }
    started_ = true;
    running_ = true;
    server_ = new QTcpServer( this );
    timeout_ = new QTimer( this );
    timeout_->setSingleShot( true );
    connect( timeout_, &QTimer::timeout, this, [ this ] { finish( Outcome::TimedOut ); } );
    timeout_->start( timeoutMs );

    if ( !app_.usable() || network_ == nullptr
         || !server_->listen( QHostAddress::LocalHost, 0 ) ) {
        LOG_WARNING << "GitHub sign-in: cannot listen on 127.0.0.1";
        QTimer::singleShot( 0, this, [ this ] { finish( Outcome::ListenFailed ); } );
        return true;
    }
    connect( server_, &QTcpServer::newConnection, this, &LoopbackFlow::acceptConnection );
    redirectUri_ = QUrl( QStringLiteral( "http://127.0.0.1:%1/callback" ).arg( server_->serverPort() ) );
    state_ = randomUrlSafe( 32 );
    verifier_ = randomUrlSafe( 48 ); // 64 characters, within RFC 7636's 43..128
    const auto url = authorizeUrl( app_, endpoints_, redirectUri_, state_, pkceChallenge( verifier_ ) );
    // The address is not logged: it carries the state.
    LOG_INFO << "GitHub sign-in started; listening on 127.0.0.1:" << server_->serverPort()
             << ", timeout-ms=" << timeoutMs;
    if ( !opener || !opener( url ) ) {
        LOG_WARNING << "GitHub sign-in: the browser could not be opened";
        QTimer::singleShot( 0, this, [ this ] { finish( Outcome::BrowserFailed ); } );
    }
    return true;
}

void LoopbackFlow::cancel()
{
    if ( running_ ) {
        LOG_INFO << "GitHub sign-in cancelled";
        finish( Outcome::Cancelled );
    }
}

void LoopbackFlow::acceptConnection()
{
    while ( server_ != nullptr && server_->hasPendingConnections() ) {
        auto* socket = server_->nextPendingConnection();
        if ( !running_ || callbackSeen_ ) {
            socket->abort();
            socket->deleteLater();
            continue;
        }
        requests_.insert( socket, {} );
        connect( socket, &QTcpSocket::readyRead, this, [ this, socket ] { readRequest( socket ); } );
        connect( socket, &QTcpSocket::disconnected, socket, &QObject::deleteLater );
        connect( socket, &QObject::destroyed, this,
                 [ this, socket ] { requests_.remove( socket ); } );
        if ( socket->bytesAvailable() > 0 ) {
            readRequest( socket );
        }
    }
}

void LoopbackFlow::readRequest( QTcpSocket* socket )
{
    const auto found = requests_.find( socket );
    if ( found == requests_.end() ) {
        socket->readAll();
        return;
    }
    found->append( socket->read( MaxRequestBytes + 1 - found->size() ) );
    const auto headerEnd = found->indexOf( "\r\n\r\n" );
    if ( headerEnd < 0 ) {
        if ( found->size() > MaxRequestBytes ) {
            requests_.erase( found );
            respond( socket, 400, QStringLiteral( "Bad request" ), {} );
        }
        return;
    }
    // Only the request line matters; it is never logged, since it carries the code.
    const auto requestLine = found->left( found->indexOf( "\r\n" ) );
    wipeBytes( *found );
    requests_.erase( found );
    const auto parts = requestLine.split( ' ' );
    if ( parts.size() != 3 || !parts.at( 1 ).startsWith( '/' ) ) {
        respond( socket, 400, QStringLiteral( "Bad request" ), {} );
        return;
    }
    if ( parts.at( 0 ) != "GET" ) {
        respond( socket, 405, QStringLiteral( "Method not allowed" ), {} );
        return;
    }
    const QUrl target( QStringLiteral( "http://127.0.0.1" ) + QString::fromLatin1( parts.at( 1 ) ),
                       QUrl::StrictMode );
    if ( !target.isValid() || target.path() != QLatin1String( "/callback" ) ) {
        // Browsers also ask for /favicon.ico: not the callback, the flow goes on.
        respond( socket, 404, QStringLiteral( "Not found" ), {} );
        return;
    }
    handleCallback( socket, target );
}

void LoopbackFlow::handleCallback( QTcpSocket* socket, const QUrl& target )
{
    // Only the first callback counts. A browser's second request (a reload, a preconnected
    // socket) must neither run a second exchange nor end the one in flight.
    if ( callbackSeen_ ) {
        respond( socket, 400, tr( "CILogg sign-in" ),
                 tr( "CILogg already received GitHub's answer. You can close this tab." ) );
        return;
    }
    // The first callback ends the listening, whatever it holds; other connections still being
    // read get no answer.
    callbackSeen_ = true;
    stopListening();
    const auto others = requests_.keys();
    requests_.clear();
    for ( auto* other : others ) {
        if ( other != socket ) {
            other->abort();
            other->deleteLater();
        }
    }
    const QUrlQuery query( target );
    const auto state = query.queryItemValue( QStringLiteral( "state" ), QUrl::FullyDecoded ).toLatin1();
    const auto error = query.queryItemValue( QStringLiteral( "error" ), QUrl::FullyDecoded );
    auto code = query.queryItemValue( QStringLiteral( "code" ), QUrl::FullyDecoded ).toUtf8();
    const auto closeTab = tr( "You can close this tab and return to CILogg." );
    if ( !sameSecret( state, state_ ) ) {
        LOG_WARNING << "GitHub sign-in: the callback's state does not match";
        respond( socket, 400, tr( "CILogg sign-in failed" ),
                 tr( "This answer does not belong to the sign-in CILogg started." ) + ' '
                     + closeTab );
        wipeBytes( code );
        finish( Outcome::StateMismatch );
        return;
    }
    if ( !error.isEmpty() ) {
        const auto reason = errorCode( error );
        LOG_INFO << "GitHub sign-in: GitHub answered error=" << reason;
        respond( socket, 200, tr( "CILogg sign-in cancelled" ),
                 tr( "GitHub did not sign you in to CILogg." ) + ' ' + closeTab );
        wipeBytes( code );
        finish( Outcome::Denied, reason );
        return;
    }
    if ( code.isEmpty() ) {
        respond( socket, 400, tr( "CILogg sign-in failed" ),
                 tr( "GitHub's answer had no code." ) + ' ' + closeTab );
        finish( Outcome::ExchangeFailed, QStringLiteral( "no code" ) );
        return;
    }
    respond( socket, 200, tr( "CILogg received GitHub's answer" ), closeTab );
    exchange( code );
    wipeBytes( code );
}

void LoopbackFlow::respond( QTcpSocket* socket, int status, const QString& title,
                            const QString& text )
{
    const auto reason = status == 200   ? QByteArray( "OK" )
                        : status == 404 ? QByteArray( "Not Found" )
                        : status == 405 ? QByteArray( "Method Not Allowed" )
                                        : QByteArray( "Bad Request" );
    const auto body
        = QStringLiteral( "<!doctype html><html><head><meta charset=\"utf-8\"><title>%1</title>"
                          "</head><body style=\"font-family:sans-serif;margin:3em\"><h2>%1</h2>"
                          "<p>%2</p></body></html>" )
              .arg( htmlEscaped( title ), htmlEscaped( text ) )
              .toUtf8();
    socket->write( "HTTP/1.1 " + QByteArray::number( status ) + ' ' + reason
                   + "\r\nContent-Type: text/html; charset=utf-8\r\nCache-Control: no-store\r\n"
                     "Referrer-Policy: no-referrer\r\nContent-Length: "
                   + QByteArray::number( body.size() ) + "\r\nConnection: close\r\n\r\n" + body );
    // The answer is flushed by the event loop, possibly after the flow has finished and been
    // deleted: the socket leaves the server's (and so the flow's) ownership and deletes itself
    // once it has closed, or after ResponseLingerMs at the latest.
    socket->setParent( nullptr );
    QTimer::singleShot( ResponseLingerMs, socket, &QObject::deleteLater );
    // Sends what was written, then closes; the socket deletes itself once disconnected.
    socket->disconnectFromHost();
}

void LoopbackFlow::exchange( const QByteArray& code )
{
    if ( !running_ || network_ == nullptr ) {
        return;
    }
    QNetworkRequest request( endpoints_.token );
    request.setHeader( QNetworkRequest::ContentTypeHeader,
                       QStringLiteral( "application/x-www-form-urlencoded" ) );
    request.setRawHeader( "Accept", "application/json" );
    request.setRawHeader( "User-Agent", QByteArray( "CILogg/" ) + kloggVersion().toUtf8() );
    // The request carries the client secret: it is never sent on to another address.
    request.setAttribute( QNetworkRequest::RedirectPolicyAttribute,
                          QNetworkRequest::ManualRedirectPolicy );
    request.setTransferTimeout( ExchangeTimeoutMs );
    auto body = formField( "client_id", app_.clientId.toUtf8() ) + '&'
                + formField( "client_secret", app_.clientSecret ) + '&' + formField( "code", code )
                + '&'
                + formField( "redirect_uri", redirectUri_.toString( QUrl::FullyEncoded ).toUtf8() )
                + '&' + formField( "code_verifier", verifier_ );
    exchangeReply_ = network_->post( request, body );
    wipeBytes( body );
    auto* reply = exchangeReply_.data();
    connect( reply, &QNetworkReply::finished, this, [ this, reply ] { handleExchangeReply( reply ); } );
    LOG_INFO << "GitHub sign-in: exchanging the code for a token";
}

void LoopbackFlow::handleExchangeReply( QNetworkReply* reply )
{
    reply->deleteLater();
    if ( !running_ || reply != exchangeReply_ ) {
        return;
    }
    exchangeReply_.clear();
    const auto status = reply->attribute( QNetworkRequest::HttpStatusCodeAttribute ).toInt();
    auto answer = reply->read( MaxExchangeAnswerBytes );
    const auto object = QJsonDocument::fromJson( answer ).object();
    wipeBytes( answer );
    auto token = object.value( QStringLiteral( "access_token" ) ).toString().toUtf8();
    if ( reply->error() != QNetworkReply::NoError || status != 200 || token.isEmpty() ) {
        const auto reason = errorCode( object.value( QStringLiteral( "error" ) ).toString() );
        LOG_WARNING << "GitHub sign-in: the token exchange failed; status=" << status
                    << ", network-error=" << reply->error() << ", error=" << reason;
        if ( !token.isEmpty() && abandonedTokenSink_ ) {
            // A token came although the answer failed (a broken connection after the body): it
            // is not used, so it is revoked (Codex review of #342).
            abandonedTokenSink_( std::exchange( token, {} ) );
        }
        wipeBytes( token );
        finish( Outcome::ExchangeFailed,
                !reason.isEmpty() ? reason
                : status != 0     ? QStringLiteral( "HTTP %1" ).arg( status )
                                  : reply->errorString().left( 128 ) );
        return;
    }
    token_ = token;
    wipeBytes( token );
    LOG_INFO << "GitHub sign-in: token received; scope="
             << errorCode( object.value( QStringLiteral( "scope" ) ).toString() );
    finish( Outcome::Succeeded );
}

// The flow ended while the code was being exchanged. GitHub may already have issued a token for
// it: the exchange runs on (bounded by ExchangeTimeoutMs) without the flow, and a token it brings
// goes to the sink to be revoked (Codex review of #342), never to the flow's outcome.
void LoopbackFlow::abandonExchange()
{
    auto* reply = exchangeReply_.data();
    exchangeReply_.clear();
    reply->disconnect( this );
    if ( !abandonedTokenSink_ || reply->manager() == nullptr ) {
        reply->abort();
        return;
    }
    LOG_INFO << "GitHub sign-in: the token exchange goes on only so its token can be revoked";
    connect( reply, &QNetworkReply::finished, reply->manager(),
             [ reply, sink = abandonedTokenSink_ ] {
                 reply->deleteLater();
                 auto answer = reply->read( MaxExchangeAnswerBytes );
                 auto token = QJsonDocument::fromJson( answer )
                                  .object()
                                  .value( QStringLiteral( "access_token" ) )
                                  .toString()
                                  .toUtf8();
                 wipeBytes( answer );
                 if ( token.isEmpty() ) {
                     return;
                 }
                 LOG_INFO << "GitHub sign-in: a token issued after the sign-in ended is revoked";
                 sink( std::move( token ) );
             } );
}

void LoopbackFlow::stopListening()
{
    if ( server_ != nullptr && server_->isListening() ) {
        server_->close();
    }
}

void LoopbackFlow::finish( Outcome outcome, const QString& detail )
{
    if ( !running_ ) {
        return;
    }
    running_ = false;
    if ( timeout_ != nullptr ) {
        timeout_->stop();
    }
    stopListening();
    if ( exchangeReply_ ) {
        abandonExchange();
    }
    // Connections still being read get no answer.
    const auto pending = requests_.keys();
    requests_.clear();
    for ( auto* socket : pending ) {
        socket->abort();
        socket->deleteLater();
    }
    wipeBytes( verifier_ );
    wipeBytes( state_ );
    auto message = outcomeText( outcome );
    if ( !detail.isEmpty() ) {
        message += QStringLiteral( " (%1)" ).arg( detail );
    }
    LOG_INFO << "GitHub sign-in finished; outcome=" << static_cast<int>( outcome );
    Q_EMIT finished( outcome, message );
}
} // namespace cilogg::github
