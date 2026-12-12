#include "aihttpprovider.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QNetworkAccessManager>
#include <QNetworkProxy>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QTimer>

#include <algorithm>
#include <cmath>

#include "klogg_version.h"

namespace cilogg::ai {
namespace wire {
namespace {
QString roleName( ChatMessage::Role role )
{
    return role == ChatMessage::Role::Assistant ? QStringLiteral( "assistant" )
                                                : QStringLiteral( "user" );
}

QJsonObject parseObject( const QByteArray& body )
{
    const auto document = QJsonDocument::fromJson( body );
    return document.isObject() ? document.object() : QJsonObject{};
}
} // namespace

QJsonObject anthropicBody( const ChatRequest& request, const QString& model, int maxTokens,
                           bool /*cloud*/ )
{
    QJsonObject body;
    body[ QStringLiteral( "model" ) ] = model;
    body[ QStringLiteral( "max_tokens" ) ] = maxTokens;
    if ( !request.system.isEmpty() ) {
        body[ QStringLiteral( "system" ) ] = request.system;
    }
    QJsonArray messages;
    for ( const auto& message : request.messages ) {
        messages.append( QJsonObject{ { QStringLiteral( "role" ), roleName( message.role ) },
                                      { QStringLiteral( "content" ), message.text } } );
    }
    body[ QStringLiteral( "messages" ) ] = messages;
    return body;
}

QJsonObject openAiBody( const ChatRequest& request, const QString& model, int maxTokens )
{
    QJsonObject body;
    body[ QStringLiteral( "model" ) ] = model;
    body[ QStringLiteral( "max_tokens" ) ] = maxTokens;
    body[ QStringLiteral( "stream" ) ] = false;
    QJsonArray messages;
    if ( !request.system.isEmpty() ) {
        messages.append( QJsonObject{ { QStringLiteral( "role" ), QStringLiteral( "system" ) },
                                      { QStringLiteral( "content" ), request.system } } );
    }
    for ( const auto& message : request.messages ) {
        messages.append( QJsonObject{ { QStringLiteral( "role" ), roleName( message.role ) },
                                      { QStringLiteral( "content" ), message.text } } );
    }
    body[ QStringLiteral( "messages" ) ] = messages;
    return body;
}

QJsonObject systemOneBody( const DecideRequest& request, const QString& model )
{
    QJsonObject questions;
    for ( const auto& question : request.questions ) {
        QJsonObject entry;
        if ( !question.instructions.isEmpty() ) {
            entry[ QStringLiteral( "instructions" ) ] = question.instructions;
        }
        if ( question.type == DecideQuestion::Type::YesNo ) {
            entry[ QStringLiteral( "type" ) ] = QStringLiteral( "noul" );
        }
        else {
            entry[ QStringLiteral( "type" ) ] = QStringLiteral( "choice" );
            QJsonObject criteria;
            for ( const auto& option : question.options ) {
                criteria[ option ] = QJsonValue::Null;
            }
            entry[ QStringLiteral( "criteria" ) ] = criteria;
        }
        questions[ question.id ] = entry;
    }
    QJsonObject body;
    if ( !model.isEmpty() ) {
        body[ QStringLiteral( "model" ) ] = model;
    }
    body[ QStringLiteral( "state" ) ] = request.state;
    body[ QStringLiteral( "questions" ) ] = questions;
    return body;
}

QString errorMessage( const QByteArray& body )
{
    const auto object = parseObject( body );
    const auto error = object.value( QStringLiteral( "error" ) );
    if ( error.isObject() ) {
        return error.toObject().value( QStringLiteral( "message" ) ).toString();
    }
    if ( error.isString() ) {
        return error.toString();
    }
    return object.value( QStringLiteral( "detail" ) ).toString();
}

ChatResult parseAnthropicReply( const QByteArray& body )
{
    ChatResult result;
    const auto object = parseObject( body );
    const auto content = object.value( QStringLiteral( "content" ) );
    if ( !content.isArray() ) {
        result.error = QStringLiteral( "The reply is not an Anthropic Messages response." );
        return result;
    }
    for ( const auto& block : content.toArray() ) {
        const auto blockObject = block.toObject();
        if ( blockObject.value( QStringLiteral( "type" ) ).toString() == QLatin1String( "text" ) ) {
            result.text += blockObject.value( QStringLiteral( "text" ) ).toString();
        }
    }
    result.model = object.value( QStringLiteral( "model" ) ).toString();
    result.stopReason = object.value( QStringLiteral( "stop_reason" ) ).toString();
    const auto usage = object.value( QStringLiteral( "usage" ) ).toObject();
    result.usage.inputTokens = usage.value( QStringLiteral( "input_tokens" ) ).toInt( -1 );
    result.usage.outputTokens = usage.value( QStringLiteral( "output_tokens" ) ).toInt( -1 );
    if ( result.stopReason == QLatin1String( "refusal" ) ) {
        result.error = QStringLiteral( "The model declined to answer this request." );
        return result;
    }
    // A success status with no text (no content, only non-text blocks) is no answer.
    if ( result.text.trimmed().isEmpty() ) {
        result.error = QStringLiteral( "The reply has no answer text (stop reason: %1)." )
                           .arg( result.stopReason.isEmpty() ? QStringLiteral( "none" )
                                                             : result.stopReason );
        return result;
    }
    result.ok = true;
    return result;
}

ChatResult parseOpenAiReply( const QByteArray& body )
{
    ChatResult result;
    const auto object = parseObject( body );
    const auto choices = object.value( QStringLiteral( "choices" ) ).toArray();
    if ( choices.isEmpty() ) {
        result.error = QStringLiteral( "The reply is not an OpenAI chat completion." );
        return result;
    }
    const auto choice = choices.first().toObject();
    const auto message = choice.value( QStringLiteral( "message" ) ).toObject();
    const auto content = message.value( QStringLiteral( "content" ) );
    QString refusal = message.value( QStringLiteral( "refusal" ) ).toString();
    if ( content.isArray() ) {
        for ( const auto& part : content.toArray() ) {
            const auto partObject = part.toObject();
            result.text += partObject.value( QStringLiteral( "text" ) ).toString();
            // A refusal may also come as a content part of its own.
            if ( refusal.isEmpty()
                 && partObject.value( QStringLiteral( "type" ) ).toString()
                        == QLatin1String( "refusal" ) ) {
                refusal = partObject.value( QStringLiteral( "refusal" ) ).toString();
            }
        }
    }
    else {
        result.text = content.toString();
    }
    result.model = object.value( QStringLiteral( "model" ) ).toString();
    result.stopReason = choice.value( QStringLiteral( "finish_reason" ) ).toString();
    const auto usage = object.value( QStringLiteral( "usage" ) ).toObject();
    result.usage.inputTokens = usage.value( QStringLiteral( "prompt_tokens" ) ).toInt( -1 );
    result.usage.outputTokens = usage.value( QStringLiteral( "completion_tokens" ) ).toInt( -1 );
    // No text is no answer: a refusal, a filtered answer, a tool call or a malformed reply.
    if ( result.text.trimmed().isEmpty() ) {
        if ( !refusal.isEmpty() ) {
            result.error = QStringLiteral( "The model declined: %1" ).arg( refusal );
        }
        else if ( result.stopReason == QLatin1String( "content_filter" ) ) {
            result.error = QStringLiteral( "The endpoint filtered the answer (content_filter)." );
        }
        else {
            result.error = QStringLiteral( "The reply has no answer text (finish reason: %1)." )
                               .arg( result.stopReason.isEmpty() ? QStringLiteral( "none" )
                                                                 : result.stopReason );
        }
        return result;
    }
    result.ok = true;
    return result;
}

DecideResult parseSystemOneReply( const DecideRequest& request, const QByteArray& body )
{
    DecideResult result;
    result.native = true;
    const auto answers = parseObject( body ).value( QStringLiteral( "answers" ) ).toObject();
    if ( answers.isEmpty() ) {
        result.error = QStringLiteral( "The reply has no decision answers." );
        return result;
    }
    for ( const auto& question : request.questions ) {
        const auto entry = answers.value( question.id ).toObject();
        if ( entry.isEmpty() ) {
            result.error = QStringLiteral( "No answer for \"%1\"." ).arg( question.id );
            return result;
        }
        DecideAnswer answer;
        answer.id = question.id;
        if ( question.type == DecideQuestion::Type::YesNo ) {
            const auto yes = entry.value( QStringLiteral( "noul" ) );
            if ( !yes.isDouble() || yes.toDouble() < 0.0 || yes.toDouble() > 1.0 ) {
                result.error = QStringLiteral( "The answer for \"%1\" has no yes probability." )
                                   .arg( question.id );
                return result;
            }
            answer.yes = yes.toDouble();
        }
        else {
            const auto invalid = [ &result, &question ] {
                result.error = QStringLiteral( "The answer for \"%1\" is not a valid choice." )
                                   .arg( question.id );
                return result;
            };
            const auto isProbability = []( const QJsonValue& value ) {
                return value.isDouble() && value.toDouble() >= 0.0 && value.toDouble() <= 1.0;
            };
            answer.choice = entry.value( QStringLiteral( "choice" ) ).toString();
            if ( !question.options.contains( answer.choice ) ) {
                return invalid();
            }
            // Every label needs a probability in 0..1, and no other label may appear.
            const auto probabilities = entry.value( QStringLiteral( "probabilities" ) );
            if ( !probabilities.isObject()
                 || probabilities.toObject().size() != question.options.size() ) {
                return invalid();
            }
            for ( const auto& option : question.options ) {
                const auto value = probabilities.toObject().value( option );
                if ( !isProbability( value ) ) {
                    return invalid();
                }
                answer.probabilities.insert( option, value.toDouble() );
            }
            // The probabilities are a distribution (colibri rounds each to 6 decimals).
            constexpr double SumTolerance = 1e-3;
            double sum = 0.0;
            for ( const auto probability : std::as_const( answer.probabilities ) ) {
                sum += probability;
            }
            if ( std::abs( sum - 1.0 ) > SumTolerance ) {
                return invalid();
            }
            // The choice is the most likely label; a reply that says otherwise is inconsistent.
            const auto chosen = answer.probabilities.value( answer.choice );
            for ( auto it = answer.probabilities.cbegin(); it != answer.probabilities.cend(); ++it ) {
                if ( it.value() > chosen ) {
                    return invalid();
                }
            }
            // Confidence in a choice can never exceed the probability of that choice (true of the
            // top probability, a margin or a normalized entropy alike): a coin flip is not certain.
            const auto confidence = entry.value( QStringLiteral( "confidence" ) );
            if ( !confidence.isUndefined()
                 && ( !isProbability( confidence ) || confidence.toDouble() > chosen + SumTolerance ) ) {
                return invalid();
            }
            answer.confidence = confidence.isUndefined() ? -1.0 : confidence.toDouble();
        }
        result.answers.push_back( answer );
    }
    result.ok = true;
    return result;
}

QJsonObject embeddingsBody( const EmbedRequest& request, const QString& model )
{
    QJsonObject body;
    body[ QStringLiteral( "model" ) ] = model;
    body[ QStringLiteral( "input" ) ] = QJsonArray::fromStringList( request.inputs );
    body[ QStringLiteral( "encoding_format" ) ] = QStringLiteral( "float" );
    return body;
}

EmbedResult parseEmbeddingsReply( const EmbedRequest& request, const QByteArray& body )
{
    EmbedResult result;
    const auto object = parseObject( body );
    const auto data = object.value( QStringLiteral( "data" ) );
    if ( !data.isArray() ) {
        result.error = QStringLiteral( "The reply is not an embeddings response." );
        return result;
    }
    const auto count = request.inputs.size();
    const auto items = data.toArray();
    if ( items.size() != count ) {
        result.error = QStringLiteral( "The reply has %1 embeddings for %2 inputs." )
                           .arg( items.size() )
                           .arg( count );
        return result;
    }
    const auto fail = [ &result ]( const QString& reason ) {
        result.error = reason;
        result.vectors.clear();
        return result;
    };
    result.vectors.resize( static_cast<size_t>( count ) );
    std::vector<bool> seen( static_cast<size_t>( count ), false );
    qsizetype dimension = -1;
    for ( qsizetype position = 0; position < items.size(); ++position ) {
        const auto item = items.at( position ).toObject();
        // Servers order by "index"; without one, the array order is the input order.
        const auto indexValue = item.value( QStringLiteral( "index" ) );
        const auto index
            = indexValue.isDouble() ? indexValue.toInt( -1 ) : static_cast<int>( position );
        if ( index < 0 || index >= count || seen[ static_cast<size_t>( index ) ] ) {
            return fail( QStringLiteral( "The reply has a bad embedding index." ) );
        }
        const auto values = item.value( QStringLiteral( "embedding" ) ).toArray();
        if ( values.isEmpty() || ( dimension >= 0 && values.size() != dimension ) ) {
            return fail( QStringLiteral( "The reply has embeddings of different or no length." ) );
        }
        dimension = values.size();
        auto& vector = result.vectors[ static_cast<size_t>( index ) ];
        vector.reserve( static_cast<size_t>( dimension ) );
        for ( const auto& value : values ) {
            if ( !value.isDouble() || !std::isfinite( value.toDouble() ) ) {
                return fail( QStringLiteral( "The reply has an embedding that is not numbers." ) );
            }
            vector.push_back( static_cast<float>( value.toDouble() ) );
        }
        seen[ static_cast<size_t>( index ) ] = true;
    }
    result.model = object.value( QStringLiteral( "model" ) ).toString();
    result.inputTokens = object.value( QStringLiteral( "usage" ) )
                             .toObject()
                             .value( QStringLiteral( "prompt_tokens" ) )
                             .toInt( -1 );
    result.ok = true;
    return result;
}
} // namespace wire

HttpAiProvider::HttpAiProvider( ResolvedEndpoint endpoint, QByteArray apiKey, int timeoutSeconds,
                                int maxOutputTokens )
    : endpoint_( std::move( endpoint ) )
    , apiKey_( std::move( apiKey ) )
    , timeoutMs_( std::clamp( timeoutSeconds, ProviderSettings::MinTimeoutSeconds,
                              ProviderSettings::MaxTimeoutSeconds )
                  * 1000 )
    , maxOutputTokens_( std::max( 1, maxOutputTokens ) )
    , network_( std::make_unique<QNetworkAccessManager>() )
{
    // A loopback endpoint is reached directly: a system proxy must never see the logs or the key
    // (private mode promises they stay on this PC).
    if ( endpoint_.loopback ) {
        network_->setProxy( QNetworkProxy::NoProxy );
    }
}

QNetworkProxy HttpAiProvider::proxy() const
{
    return network_->proxy();
}

HttpAiProvider::~HttpAiProvider()
{
    apiKey_.fill( '\0' );
    // A caller may keep the provider alive only through a pending callback, so this destructor
    // can run while a reply of this manager is itself being destroyed. Deleting the manager now
    // would delete that reply a second time: it goes when control is back in the event loop.
    // Replies still running then are dropped without calling back.
    *alive_ = false;
    network_.release()->deleteLater();
}

QString HttpAiProvider::displayName() const
{
    if ( endpoint_.cloud ) {
        return QStringLiteral( "Anthropic API (%1)" ).arg( endpoint_.model );
    }
    return QStringLiteral( "%1 at %2 (%3)" )
        .arg( endpoint_.model, endpoint_.baseUrl.toString(),
              endpoint_.protocol == Protocol::Anthropic ? QStringLiteral( "Anthropic protocol" )
                                                        : QStringLiteral( "OpenAI protocol" ) );
}

Cancel HttpAiProvider::post( const QString& path, const QJsonObject& body, ReplyDone done )
{
    auto url = endpoint_.baseUrl;
    url.setPath( url.path() + path );
    QNetworkRequest request( url );
    request.setHeader( QNetworkRequest::ContentTypeHeader, QStringLiteral( "application/json" ) );
    request.setRawHeader( "User-Agent", QByteArray( "CILogg/" ) + kloggVersion().toUtf8() );
    // A redirect could carry the key to another host.
    request.setAttribute( QNetworkRequest::RedirectPolicyAttribute,
                          QNetworkRequest::ManualRedirectPolicy );
    request.setTransferTimeout( timeoutMs_ );
    const bool anthropic = endpoint_.protocol == Protocol::Anthropic
                           && path.startsWith( QLatin1String( "/v1/messages" ) );
    if ( anthropic ) {
        request.setRawHeader( "anthropic-version", endpoint_.cloud ? wire::CloudAnthropicVersion
                                                                   : wire::LocalAnthropicVersion );
        if ( !apiKey_.isEmpty() ) {
            request.setRawHeader( "x-api-key", apiKey_ );
        }
    }
    else if ( !apiKey_.isEmpty() ) {
        request.setRawHeader( "Authorization", QByteArray( "Bearer " ) + apiKey_ );
    }

    struct State {
        QPointer<QNetworkReply> reply;
        bool cancelled = false;
        bool timedOut = false;
        bool tooLarge = false;
    };
    auto state = std::make_shared<State>();
    auto* reply = network_->post( request, QJsonDocument( body ).toJson( QJsonDocument::Compact ) );
    state->reply = reply;
    const int timeoutSeconds = timeoutMs_ / 1000;
    const auto maxReplyBytes = maxReplyBytes_;
    // Checked while the reply arrives, and against the announced length before it does.
    QObject::connect( reply, &QNetworkReply::downloadProgress, reply,
                      [ state, maxReplyBytes ]( qint64 received, qint64 total ) {
                          if ( ( received > maxReplyBytes || total > maxReplyBytes )
                               && state->reply && state->reply->isRunning() ) {
                              state->tooLarge = true;
                              state->reply->abort();
                          }
                      } );
    // The transfer timeout only catches silence; this deadline also ends an endpoint that keeps
    // trickling bytes. The timer belongs to the reply and dies with it.
    auto* deadline = new QTimer( reply );
    deadline->setSingleShot( true );
    QObject::connect( deadline, &QTimer::timeout, reply, [ state ] {
        if ( state->reply && state->reply->isRunning() ) {
            state->timedOut = true;
            state->reply->abort();
        }
    } );
    deadline->start( timeoutMs_ );
    QObject::connect( reply, &QNetworkReply::finished, reply,
                      [ reply, state, done, timeoutSeconds, maxReplyBytes, alive = alive_ ] {
                          reply->deleteLater();
                          if ( !*alive ) {
                              return;
                          }
                          const auto status
                              = reply->attribute( QNetworkRequest::HttpStatusCodeAttribute ).toInt();
                          const bool success = status >= 200 && status < 300;
                          QByteArray bytes;
                          if ( !state->tooLarge && reply->isOpen() ) {
                              bytes = reply->readAll();
                          }
                          QString error;
                          if ( state->cancelled ) {
                              error = QStringLiteral( "Cancelled." );
                          }
                          else if ( state->tooLarge || bytes.size() > maxReplyBytes ) {
                              error = QStringLiteral( "The reply is larger than %1 MB." )
                                          .arg( static_cast<double>( maxReplyBytes ) / ( 1024 * 1024 ),
                                                0, 'g', 3 );
                          }
                          else if ( state->timedOut ) {
                              error = QStringLiteral( "No answer within %1 s." ).arg( timeoutSeconds );
                          }
                          else if ( reply->error() == QNetworkReply::OperationCanceledError ) {
                              error = QStringLiteral( "No answer within %1 s." ).arg( timeoutSeconds );
                          }
                          // An HTTP error status keeps its body for the message. A transport
                          // error on a success status means a cut reply: never parse part of it.
                          else if ( ( status == 0 || success )
                                    && reply->error() != QNetworkReply::NoError ) {
                              error = reply->errorString();
                          }
                          done( status, bytes, error );
                      } );
    return [ state ] {
        if ( state->reply && state->reply->isRunning() ) {
            state->cancelled = true;
            state->reply->abort();
        }
    };
}

namespace {
QString httpError( int status, const QByteArray& body )
{
    const auto message = wire::errorMessage( body );
    return message.isEmpty() ? QStringLiteral( "The endpoint answered HTTP %1." ).arg( status )
                             : QStringLiteral( "HTTP %1: %2" ).arg( status ).arg( message );
}
} // namespace

Cancel HttpAiProvider::chat( const ChatRequest& request, ChatDone done )
{
    const auto maxTokens = request.maxOutputTokens > 0 ? request.maxOutputTokens : maxOutputTokens_;
    const bool anthropic = endpoint_.protocol == Protocol::Anthropic;
    const auto body
        = anthropic ? wire::anthropicBody( request, endpoint_.model, maxTokens, endpoint_.cloud )
                    : wire::openAiBody( request, endpoint_.model, maxTokens );
    const auto path = anthropic ? QStringLiteral( "/v1/messages" )
                                : QStringLiteral( "/v1/chat/completions" );
    return post( path, body,
                 [ anthropic, done ]( int status, const QByteArray& bytes, const QString& error ) {
                     ChatResult result;
                     if ( !error.isEmpty() ) {
                         result.error = error;
                     }
                     else if ( status < 200 || status >= 300 ) {
                         result.error = httpError( status, bytes );
                     }
                     else {
                         result = anthropic ? wire::parseAnthropicReply( bytes )
                                            : wire::parseOpenAiReply( bytes );
                     }
                     done( result );
                 } );
}

Cancel HttpAiProvider::decide( const DecideRequest& request, DecideDone done )
{
    if ( !endpoint_.capabilities.decide ) {
        return decideByPrompt( request, std::move( done ) );
    }
    return post( QStringLiteral( "/v1/systemone" ), wire::systemOneBody( request, endpoint_.model ),
                 [ request, done ]( int status, const QByteArray& bytes, const QString& error ) {
                     DecideResult result;
                     result.native = true;
                     if ( !error.isEmpty() ) {
                         result.error = error;
                     }
                     else if ( status < 200 || status >= 300 ) {
                         result.error = httpError( status, bytes );
                     }
                     else {
                         result = wire::parseSystemOneReply( request, bytes );
                     }
                     done( result );
                 } );
}

Cancel HttpAiProvider::embed( const EmbedRequest& request, EmbedDone done )
{
    return post( QStringLiteral( "/v1/embeddings" ), wire::embeddingsBody( request, endpoint_.model ),
                 [ request, done ]( int status, const QByteArray& bytes, const QString& error ) {
                     EmbedResult result;
                     if ( !error.isEmpty() ) {
                         result.error = error;
                     }
                     else if ( status < 200 || status >= 300 ) {
                         result.error = httpError( status, bytes );
                     }
                     else {
                         result = wire::parseEmbeddingsReply( request, bytes );
                     }
                     done( result );
                 } );
}

} // namespace cilogg::ai
