// Propose Changes (E16e, docs/plugin-repositories.md 4.8): the REST calls to the GitHub and Azure
// DevOps hosts that read a pack's source folder and write a branch, a commit and a pull request.
#include "pluginmanager.h"

#include "azuredevops.h"
#include "log.h"
#include <QJsonDocument>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QTimer>
#include <QUrl>

namespace cilogg::plugins {
namespace {
constexpr int RestTimeoutMs = 30000;

bool httpsUrl( const QUrl& url )
{
    return url.isValid() && url.scheme() == QLatin1String( "https" ) && !url.host().isEmpty()
           && url.userInfo().isEmpty();
}

// An HTML page instead of JSON: a sign-in page (Azure DevOps answers one to a missing credential).
bool htmlAnswer( QNetworkReply* reply, const QByteArray& body )
{
    return reply->header( QNetworkRequest::ContentTypeHeader )
               .toString()
               .contains( QLatin1String( "text/html" ), Qt::CaseInsensitive )
           || body.trimmed().startsWith( '<' );
}
} // namespace

void PluginManager::restCall( const QByteArray& method, const QString& url, const QByteArray& body,
                              qint64 limit, const QString& jobId, RestHandler handler,
                              DownloadAuth auth )
{
    const QUrl target( url );
    const auto finish = [ this, jobId ]( const RestHandler& done, const QByteArray& bytes,
                                         const RestOutcome& outcome ) {
        const auto it = jobs_.find( jobId );
        if ( it != jobs_.end() && !it->second.cancelRequested && !shuttingDown_ ) {
            done( bytes, outcome );
        }
    };
    if ( !httpsUrl( target ) ) {
        // Asynchronous like every other outcome, so callers see one completion order.
        QTimer::singleShot( 0, this, [ finish, handler ] {
            finish( handler, {}, { 0, QStringLiteral( "The address must be HTTPS." ) } );
        } );
        return;
    }
    QNetworkRequest request( target );
    // A write is never sent on to another address, and a credential never follows a redirect.
    request.setAttribute( QNetworkRequest::RedirectPolicyAttribute,
                          QNetworkRequest::ManualRedirectPolicy );
    request.setRawHeader( "Accept", "application/json" );
    request.setHeader( QNetworkRequest::UserAgentHeader, QStringLiteral( "CILogg" ) );
    if ( auth.credential && auth.scope && auth.scope->contains( target ) ) {
        request.setRawHeader( "Authorization", auth.credential->authorization() );
    }
    if ( auth.azureDevOps && target.host().compare( AzureDevOpsHost, Qt::CaseInsensitive ) == 0 ) {
        // A missing or expired credential answers 401 instead of redirecting to a sign-in page.
        request.setRawHeader( "X-TFS-FedAuthRedirect", "Suppress" );
    }
    QNetworkReply* reply = nullptr;
    if ( method == "GET" ) {
        reply = networkAccess_->get( request );
    }
    else {
        request.setHeader( QNetworkRequest::ContentTypeHeader,
                           QStringLiteral( "application/json; charset=utf-8" ) );
        reply = networkAccess_->sendCustomRequest( request, method, body );
    }
    auto bytes = std::make_shared<QByteArray>();
    auto oversized = std::make_shared<bool>( false );
    auto timedOut = std::make_shared<bool>( false );
    connect( reply, &QNetworkReply::readyRead, this, [ reply, bytes, oversized, limit ] {
        bytes->append( reply->read( limit + 1 - bytes->size() ) );
        if ( bytes->size() > limit ) {
            *oversized = true;
            reply->abort();
        }
    } );
    QTimer::singleShot( RestTimeoutMs, reply, [ reply, timedOut ] {
        if ( !reply->isFinished() ) {
            *timedOut = true;
            reply->abort();
        }
    } );
    connect( reply, &QNetworkReply::finished, this,
             [ reply, bytes, oversized, timedOut, finish, handler, method ] {
                 reply->deleteLater();
                 RestOutcome outcome;
                 outcome.status
                     = reply->attribute( QNetworkRequest::HttpStatusCodeAttribute ).toInt();
                 if ( *oversized ) {
                     outcome.error = QStringLiteral( "The answer exceeds the size limit." );
                 }
                 else if ( *timedOut ) {
                     outcome.error = QStringLiteral( "No answer within 30 seconds." );
                 }
                 else if ( outcome.status >= 300 && outcome.status < 400 ) {
                     outcome.error = QStringLiteral( "The host answered with a redirect (HTTP %1), "
                                                     "which is not followed." )
                                         .arg( outcome.status );
                 }
                 else if ( outcome.status == 401 ) {
                     outcome.signInNeeded = true;
                     outcome.error = QStringLiteral( "Sign-in needed." );
                 }
                 // "No write access" only for a write: a 403 to a read is a rate limit, single
                 // sign-on enforcement or a missing read permission (independent review of #237).
                 else if ( outcome.status == 403 && method != "GET" ) {
                     outcome.forbidden = true;
                     outcome.error = QStringLiteral( "No write access (HTTP 403)." );
                 }
                 else if ( outcome.status >= 400 ) {
                     outcome.error = QStringLiteral( "HTTP %1 %2" )
                                         .arg( outcome.status )
                                         .arg( reply->attribute(
                                                        QNetworkRequest::HttpReasonPhraseAttribute )
                                                   .toString()
                                                   .left( 128 ) )
                                         .trimmed();
                 }
                 else if ( reply->error() != QNetworkReply::NoError ) {
                     // The error text never names the address (it can carry a token).
                     outcome.error = reply->errorString();
                 }
                 else if ( outcome.status == 203 || htmlAnswer( reply, *bytes ) ) {
                     outcome.signInNeeded = true;
                     outcome.error = QStringLiteral( "Sign-in needed." );
                 }
                 LOG_DEBUG << "Propose REST " << method.constData() << " status=" << outcome.status
                           << " bytes=" << bytes->size() << " error=" << outcome.error.toStdString();
                 finish( handler, *bytes, outcome );
             } );
}
} // namespace cilogg::plugins
