#include "aiprovider.h"

#include <QHostAddress>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTimer>

#include <algorithm>

namespace cilogg::ai {

QString providerKindId( ProviderKind kind )
{
    switch ( kind ) {
    case ProviderKind::Cloud:
        return QStringLiteral( "cloud" );
    case ProviderKind::LocalEndpoint:
        return QStringLiteral( "local" );
    case ProviderKind::Off:
    default:
        return QStringLiteral( "off" );
    }
}

std::optional<ProviderKind> providerKindFromId( const QString& id )
{
    if ( id == QLatin1String( "off" ) )
        return ProviderKind::Off;
    if ( id == QLatin1String( "cloud" ) )
        return ProviderKind::Cloud;
    if ( id == QLatin1String( "local" ) )
        return ProviderKind::LocalEndpoint;
    return std::nullopt;
}

QString protocolId( Protocol protocol )
{
    return protocol == Protocol::Anthropic ? QStringLiteral( "anthropic" )
                                           : QStringLiteral( "openai" );
}

std::optional<Protocol> protocolFromId( const QString& id )
{
    if ( id == QLatin1String( "anthropic" ) )
        return Protocol::Anthropic;
    if ( id == QLatin1String( "openai" ) )
        return Protocol::OpenAi;
    return std::nullopt;
}

bool ProviderSettings::operator==( const ProviderSettings& other ) const
{
    return kind == other.kind && cloudBaseUrl == other.cloudBaseUrl
           && cloudModel == other.cloudModel && localBaseUrl == other.localBaseUrl
           && localProtocol == other.localProtocol && localModel == other.localModel
           && localTools == other.localTools && localDecide == other.localDecide
           && embeddingModel == other.embeddingModel && embeddingBaseUrl == other.embeddingBaseUrl
           && timeoutSeconds == other.timeoutSeconds && maxOutputTokens == other.maxOutputTokens
           && privateMode == other.privateMode;
}

bool isLoopbackUrl( const QUrl& url )
{
    const auto host = url.host();
    if ( host.compare( QLatin1String( "localhost" ), Qt::CaseInsensitive ) == 0 ) {
        return true;
    }
    QHostAddress address;
    return address.setAddress( host ) && address.isLoopback();
}

QUrl normalizedBaseUrl( const QUrl& url )
{
    auto normalized = url.adjusted( QUrl::RemoveQuery | QUrl::RemoveFragment
                                    | QUrl::StripTrailingSlash );
    auto path = normalized.path();
    if ( path.endsWith( QLatin1String( "/v1" ) ) ) {
        path.chop( 3 );
    }
    while ( path.endsWith( QLatin1Char( '/' ) ) ) {
        path.chop( 1 );
    }
    normalized.setPath( path );
    return normalized;
}

namespace {
std::optional<QString> checkUrl( const QUrl& url )
{
    if ( !url.isValid() || url.host().isEmpty() ) {
        return QStringLiteral( "The address is not a valid URL." );
    }
    const auto scheme = url.scheme().toLower();
    if ( scheme != QLatin1String( "http" ) && scheme != QLatin1String( "https" ) ) {
        return QStringLiteral( "The address must start with http:// or https://." );
    }
    if ( !url.userInfo().isEmpty() ) {
        return QStringLiteral( "Put the key in the key field, not in the address." );
    }
    return std::nullopt;
}
} // namespace

Validation validate( const ProviderSettings& settings )
{
    Validation result;
    if ( settings.kind == ProviderKind::Off ) {
        result.error = QStringLiteral( "No AI provider is configured." );
        return result;
    }

    ResolvedEndpoint endpoint;
    const bool cloud = settings.kind == ProviderKind::Cloud;
    const auto url = QUrl( ( cloud ? settings.cloudBaseUrl : settings.localBaseUrl ).trimmed() );
    if ( const auto error = checkUrl( url ) ) {
        result.error = *error;
        return result;
    }
    endpoint.baseUrl = normalizedBaseUrl( url );
    endpoint.cloud = cloud;
    endpoint.loopback = isLoopbackUrl( endpoint.baseUrl );

    if ( cloud ) {
        if ( endpoint.baseUrl.scheme().toLower() != QLatin1String( "https" ) ) {
            result.error = QStringLiteral( "The cloud provider needs an https:// address." );
            return result;
        }
        endpoint.protocol = Protocol::Anthropic;
        endpoint.model = settings.cloudModel.trimmed();
        endpoint.capabilities = { true, true, false };
    }
    else {
        endpoint.protocol = settings.localProtocol;
        endpoint.model = settings.localModel.trimmed();
        endpoint.capabilities = { true, settings.localTools, settings.localDecide };
    }

    if ( settings.privateMode && !endpoint.loopback ) {
        result.error = cloud ? QStringLiteral( "Private mode is on: the cloud provider would send "
                                               "data off this PC. Turn private mode off to use it." )
                             : QStringLiteral( "Private mode is on: only a loopback address "
                                               "(localhost, 127.0.0.1, ::1) is allowed." );
        return result;
    }
    if ( endpoint.model.isEmpty() ) {
        result.error = QStringLiteral( "Enter the model id." );
        return result;
    }
    result.endpoint = endpoint;
    return result;
}

QString embeddingAddress( const ProviderSettings& settings )
{
    const auto own = settings.embeddingBaseUrl.trimmed();
    return own.isEmpty() ? settings.localBaseUrl.trimmed() : own;
}

Validation validateEmbeddings( const ProviderSettings& settings )
{
    Validation result;
    if ( settings.kind == ProviderKind::Off ) {
        result.error = QStringLiteral( "No AI provider is configured." );
        return result;
    }
    ResolvedEndpoint endpoint;
    endpoint.model = settings.embeddingModel.trimmed();
    if ( endpoint.model.isEmpty() ) {
        result.error = QStringLiteral( "No embedding model is set (Preferences > AI)." );
        return result;
    }
    const auto url = QUrl( embeddingAddress( settings ) );
    if ( const auto error = checkUrl( url ) ) {
        result.error = QStringLiteral( "Embeddings address: %1" ).arg( *error );
        return result;
    }
    endpoint.baseUrl = normalizedBaseUrl( url );
    endpoint.loopback = isLoopbackUrl( endpoint.baseUrl );
    endpoint.protocol = Protocol::OpenAi;
    if ( settings.privateMode && !endpoint.loopback ) {
        result.error = QStringLiteral( "Private mode is on: the embeddings address must be a "
                                       "loopback address (localhost, 127.0.0.1, ::1)." );
        return result;
    }
    result.endpoint = endpoint;
    return result;
}

Cancel AiProvider::embed( const EmbedRequest& /*request*/, EmbedDone done )
{
    auto alive = std::make_shared<bool>( true );
    QTimer::singleShot( 0, [ alive, done ] {
        if ( *alive ) {
            EmbedResult result;
            result.error = QStringLiteral( "This provider does not compute embeddings." );
            done( result );
        }
    } );
    return [ alive ] { *alive = false; };
}

// --- decide() through a prompt ---------------------------------------------------------------

Cancel AiProvider::decide( const DecideRequest& request, DecideDone done )
{
    return decideByPrompt( request, std::move( done ) );
}

Cancel AiProvider::decideByPrompt( const DecideRequest& request, DecideDone done )
{
    return chat( decidePrompt( request ), [ request, done ]( const ChatResult& chat ) {
        if ( !chat.ok ) {
            DecideResult failed;
            failed.error = chat.error;
            done( failed );
            return;
        }
        done( parseDecideAnswer( request, chat.text ) );
    } );
}

ChatRequest decidePrompt( const DecideRequest& request )
{
    ChatRequest chat;
    chat.system = QStringLiteral(
        "You classify a document. Answer with one JSON object and nothing else. For each "
        "question id give either {\"choice\": \"<one of the labels>\", \"confidence\": <0..1>} "
        "for a choice question, or {\"yes\": <probability 0..1>} for a yes/no question." );
    QString text = QStringLiteral( "Document:\n<<<\n%1\n>>>\n\nQuestions:\n" ).arg( request.state );
    for ( const auto& question : request.questions ) {
        if ( question.type == DecideQuestion::Type::YesNo ) {
            text += QStringLiteral( "- %1 (yes/no): %2\n" ).arg( question.id, question.instructions );
        }
        else {
            text += QStringLiteral( "- %1 (choice of: %2): %3\n" )
                        .arg( question.id, question.options.join( QStringLiteral( ", " ) ),
                              question.instructions );
        }
    }
    chat.messages.push_back( { ChatMessage::Role::User, text } );
    chat.maxOutputTokens = 1024;
    return chat;
}

namespace {
QJsonObject firstJsonObject( const QString& text )
{
    // Models wrap JSON in prose or code fences; take the outermost {...}.
    const auto start = text.indexOf( QLatin1Char( '{' ) );
    const auto end = text.lastIndexOf( QLatin1Char( '}' ) );
    if ( start < 0 || end <= start ) {
        return {};
    }
    const auto document = QJsonDocument::fromJson( text.mid( start, end - start + 1 ).toUtf8() );
    return document.isObject() ? document.object() : QJsonObject{};
}
} // namespace

DecideResult parseDecideAnswer( const DecideRequest& request, const QString& modelText )
{
    DecideResult result;
    const auto object = firstJsonObject( modelText );
    if ( object.isEmpty() ) {
        result.error = QStringLiteral( "The model did not answer with JSON." );
        return result;
    }
    for ( const auto& question : request.questions ) {
        const auto entry = object.value( question.id ).toObject();
        DecideAnswer answer;
        answer.id = question.id;
        if ( question.type == DecideQuestion::Type::YesNo ) {
            const auto yes = entry.value( QStringLiteral( "yes" ) );
            if ( !yes.isDouble() && !yes.isBool() ) {
                result.error = QStringLiteral( "No answer for \"%1\"." ).arg( question.id );
                return result;
            }
            if ( yes.isDouble() && ( yes.toDouble() < 0.0 || yes.toDouble() > 1.0 ) ) {
                result.error = QStringLiteral( "The answer for \"%1\" is not a probability." )
                                   .arg( question.id );
                return result;
            }
            answer.yes = yes.isBool() ? ( yes.toBool() ? 1.0 : 0.0 ) : yes.toDouble();
        }
        else {
            const auto choice = entry.value( QStringLiteral( "choice" ) ).toString();
            if ( !question.options.contains( choice ) ) {
                result.error = QStringLiteral( "The answer for \"%1\" is not one of its labels." )
                                   .arg( question.id );
                return result;
            }
            answer.choice = choice;
            const auto confidence = entry.value( QStringLiteral( "confidence" ) );
            if ( !confidence.isUndefined()
                 && ( !confidence.isDouble() || confidence.toDouble() < 0.0
                      || confidence.toDouble() > 1.0 ) ) {
                result.error = QStringLiteral( "The confidence for \"%1\" is not a probability." )
                                   .arg( question.id );
                return result;
            }
            if ( confidence.isDouble() ) {
                answer.confidence = confidence.toDouble();
            }
        }
        result.answers.push_back( answer );
    }
    result.ok = true;
    return result;
}

} // namespace cilogg::ai
