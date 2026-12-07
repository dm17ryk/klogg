#include "ailocalsetup.h"

#include <QElapsedTimer>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QNetworkProxy>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QPointer>
#include <QTimer>

#include <algorithm>
#include <cmath>

#include "klogg_version.h"

namespace cilogg::ai {

namespace {
const QString OpenAiCompatibleId = QStringLiteral( "openai" );

QJsonObject parseObject( const QByteArray& body )
{
    const auto document = QJsonDocument::fromJson( body );
    return document.isObject() ? document.object() : QJsonObject{};
}

QString joinNonEmpty( const QStringList& parts )
{
    QStringList kept;
    for ( const auto& part : parts ) {
        if ( !part.trimmed().isEmpty() ) {
            kept.append( part.trimmed() );
        }
    }
    return kept.join( QLatin1Char( ' ' ) );
}
} // namespace

const std::vector<LocalEngine>& knownLocalEngines()
{
    static const std::vector<LocalEngine> engines{
        { QStringLiteral( "colibri" ), QStringLiteral( "colibri (coli serve)" ), 8000,
          QStringLiteral( "https://github.com/JustVugg/colibri" ) },
        { QStringLiteral( "llamacpp" ), QStringLiteral( "llama.cpp (llama-server)" ), 8080,
          QStringLiteral( "https://github.com/ggml-org/llama.cpp" ) },
        { QStringLiteral( "ollama" ), QStringLiteral( "Ollama" ), 11434,
          QStringLiteral( "https://ollama.com/download" ) },
        { QStringLiteral( "lmstudio" ), QStringLiteral( "LM Studio" ), 1234,
          QStringLiteral( "https://lmstudio.ai" ) },
    };
    return engines;
}

const LocalEngine* findLocalEngine( const QString& id )
{
    const auto& engines = knownLocalEngines();
    const auto found = std::find_if( engines.begin(), engines.end(),
                                     [ &id ]( const LocalEngine& engine ) { return engine.id == id; } );
    return found == engines.end() ? nullptr : &*found;
}

QString DetectedServer::suggestedModel() const
{
    const auto found = std::find_if( models.begin(), models.end(),
                                     []( const LocalModel& model ) { return !model.embedding; } );
    return found == models.end() ? QString{} : found->id;
}

QVariantMap DetectedServer::toVariantMap() const
{
    QVariantList modelList;
    for ( const auto& model : models ) {
        modelList.append( QVariantMap{ { "id", model.id },
                                       { "details", model.details },
                                       { "kind", model.embedding ? QStringLiteral( "embedding" )
                                                                 : QStringLiteral( "chat" ) } } );
    }
    const auto* engine = findLocalEngine( engineId );
    return { { "engine", engineId },
             { "engineName", engine ? engine->name : QStringLiteral( "OpenAI-compatible server" ) },
             { "identified", identified },
             { "baseUrl", baseUrl },
             { "protocol", protocolId( protocol ) },
             { "version", version },
             { "models", modelList },
             { "suggestedModel", suggestedModel() },
             { "decide", decide },
             { "responseMs", responseMs } };
}

namespace detect {

bool looksLikeEmbeddingModel( const QString& id )
{
    const auto lower = id.toLower();
    return lower.contains( QLatin1String( "embed" ) ) || lower.contains( QLatin1String( "bge-" ) )
           || lower.contains( QLatin1String( "e5-" ) ) || lower.contains( QLatin1String( "minilm" ) );
}

std::optional<OpenAiModels> parseOpenAiModels( const QByteArray& body )
{
    const auto object = parseObject( body );
    const auto data = object.value( QStringLiteral( "data" ) );
    if ( !data.isArray() ) {
        return std::nullopt;
    }
    OpenAiModels result;
    for ( const auto& entry : data.toArray() ) {
        const auto model = entry.toObject();
        const auto id = model.value( QStringLiteral( "id" ) );
        if ( !id.isString() || id.toString().isEmpty() ) {
            return std::nullopt; // not a model list
        }
        LocalModel parsed;
        parsed.id = id.toString();
        parsed.embedding = looksLikeEmbeddingModel( parsed.id );
        result.models.push_back( parsed );
        const auto owner = model.value( QStringLiteral( "owned_by" ) ).toString();
        if ( !owner.isEmpty() && !result.owners.contains( owner ) ) {
            result.owners.append( owner );
        }
    }
    return result;
}

std::optional<QString> parseOllamaVersion( const QByteArray& body )
{
    const auto version = parseObject( body ).value( QStringLiteral( "version" ) );
    if ( !version.isString() || version.toString().isEmpty() ) {
        return std::nullopt;
    }
    return version.toString();
}

std::vector<LocalModel> parseOllamaTags( const QByteArray& body )
{
    std::vector<LocalModel> result;
    for ( const auto& entry : parseObject( body ).value( QStringLiteral( "models" ) ).toArray() ) {
        const auto model = entry.toObject();
        auto name = model.value( QStringLiteral( "model" ) ).toString();
        if ( name.isEmpty() ) {
            name = model.value( QStringLiteral( "name" ) ).toString();
        }
        if ( name.isEmpty() ) {
            continue;
        }
        const auto details = model.value( QStringLiteral( "details" ) ).toObject();
        LocalModel parsed;
        parsed.id = name;
        parsed.details
            = joinNonEmpty( { details.value( QStringLiteral( "parameter_size" ) ).toString(),
                              details.value( QStringLiteral( "quantization_level" ) ).toString() } );
        const auto family = details.value( QStringLiteral( "family" ) ).toString().toLower();
        parsed.embedding = looksLikeEmbeddingModel( name ) || family.contains( QLatin1String( "bert" ) );
        result.push_back( parsed );
    }
    return result;
}

std::optional<std::vector<LocalModel>> parseLmStudioModels( const QByteArray& body )
{
    const auto data = parseObject( body ).value( QStringLiteral( "data" ) );
    if ( !data.isArray() ) {
        return std::nullopt;
    }
    std::vector<LocalModel> result;
    for ( const auto& entry : data.toArray() ) {
        const auto model = entry.toObject();
        const auto id = model.value( QStringLiteral( "id" ) ).toString();
        const auto type = model.value( QStringLiteral( "type" ) );
        // The LM Studio REST API gives every model a type; an OpenAI list does not.
        if ( id.isEmpty() || !type.isString() ) {
            return std::nullopt;
        }
        LocalModel parsed;
        parsed.id = id;
        parsed.embedding = type.toString() == QLatin1String( "embeddings" );
        const auto quantization = model.value( QStringLiteral( "quantization" ) ).toString();
        const auto state = model.value( QStringLiteral( "state" ) ).toString();
        parsed.details = joinNonEmpty(
            { quantization, state == QLatin1String( "loaded" ) ? QStringLiteral( "loaded" ) : QString{} } );
        result.push_back( parsed );
    }
    return result;
}

bool parseLlamaCppProps( const QByteArray& body, QString* version )
{
    const auto object = parseObject( body );
    if ( !object.contains( QStringLiteral( "default_generation_settings" ) )
         && !object.contains( QStringLiteral( "total_slots" ) ) ) {
        return false;
    }
    if ( version ) {
        *version = object.value( QStringLiteral( "build_info" ) ).toString();
    }
    return true;
}

std::vector<LocalModel> mergeModels( std::vector<LocalModel> models,
                                     const std::vector<LocalModel>& extra )
{
    for ( auto& model : models ) {
        const auto found = std::find_if( extra.begin(), extra.end(), [ &model ]( const LocalModel& other ) {
            return other.id == model.id;
        } );
        if ( found != extra.end() ) {
            if ( !found->details.isEmpty() ) {
                model.details = found->details;
            }
            model.embedding = model.embedding || found->embedding;
        }
    }
    return models;
}

} // namespace detect

std::vector<DetectTarget> defaultDetectTargets()
{
    std::vector<DetectTarget> targets;
    for ( const auto& engine : knownLocalEngines() ) {
        QUrl url;
        url.setScheme( QStringLiteral( "http" ) );
        url.setHost( QStringLiteral( "127.0.0.1" ) );
        url.setPort( engine.port );
        targets.push_back( { engine.id, url } );
    }
    return targets;
}

std::vector<DetectTarget> withLocalEndpoint( std::vector<DetectTarget> targets,
                                             const QString& localEndpoint )
{
    const auto endpoint = normalizedBaseUrl( QUrl( localEndpoint.trimmed() ) );
    if ( !endpoint.isValid() || endpoint.host().isEmpty() || !isLoopbackUrl( endpoint ) ) {
        return targets;
    }
    // "localhost" is its own target: a server listening only on ::1 answers there and not on
    // 127.0.0.1. When both reach the same server, the detection lists it once.
    const auto covered = std::any_of( targets.begin(), targets.end(), [ & ]( const DetectTarget& target ) {
        const auto base = normalizedBaseUrl( target.baseUrl );
        return base.scheme() == endpoint.scheme() && base.port() == endpoint.port()
               && base.path() == endpoint.path()
               && base.host().compare( endpoint.host(), Qt::CaseInsensitive ) == 0;
    } );
    if ( !covered ) {
        // The engine expected on that port, when it is one's default port.
        QString engineId;
        for ( const auto& engine : knownLocalEngines() ) {
            if ( endpoint.port() == engine.port ) {
                engineId = engine.id;
            }
        }
        targets.push_back( { engineId, endpoint } );
    }
    return targets;
}

// One detection: the targets, what each answered so far, and the requests still running.
struct LocalServerDetector::Run {
    struct Target {
        DetectTarget target;
        std::optional<DetectedServer> server;
        detect::OpenAiModels listed;
        int identityPending = 0;
        std::optional<QString> ollamaVersion;
        std::vector<LocalModel> ollamaTags;
        std::optional<std::vector<LocalModel>> lmStudioModels;
        bool llamaCpp = false;
        QString llamaCppBuild;
        QString unanswered; // why something listening gave no model list
    };

    std::vector<Target> targets;
    QStringList skipped;
    int pending = 0;
    bool finished = false;
    bool cancelled = false;
    QElapsedTimer timer;
    Done done;
    std::vector<QPointer<QNetworkReply>> replies;
};

LocalServerDetector::LocalServerDetector( int probeTimeoutMs )
    : probeTimeoutMs_( std::max( 100, probeTimeoutMs ) )
    , network_( std::make_unique<QNetworkAccessManager>() )
{
    // Loopback only: a system proxy must never see what runs on this PC.
    network_->setProxy( QNetworkProxy::NoProxy );
}

LocalServerDetector::~LocalServerDetector()
{
    *alive_ = false;
    // As in HttpAiProvider: a reply of this manager may be the one running this destructor.
    network_.release()->deleteLater();
}

namespace {
// failure is empty when the server answered with an HTTP status, RefusedFailure when nothing
// could be reached (refused, or no connection in time: some firewalls drop instead of refusing),
// else why a server that took the request gave no answer (a timeout, a cut or oversized reply).
using ReplyDone = std::function<void( int status, const QByteArray& body, const QString& failure )>;
const QString RefusedFailure = QStringLiteral( "refused" );
} // namespace

Cancel LocalServerDetector::detect( const std::vector<DetectTarget>& targets, Done done )
{
    auto run = std::make_shared<Run>();
    run->done = std::move( done );
    run->timer.start();
    for ( const auto& target : targets ) {
        if ( !target.baseUrl.isValid() || !isLoopbackUrl( target.baseUrl ) ) {
            run->skipped.append( target.baseUrl.toString() );
            continue;
        }
        Run::Target entry;
        entry.target = { target.engineId, normalizedBaseUrl( target.baseUrl ) };
        run->targets.push_back( entry );
    }

    const auto alive = alive_;
    auto* network = network_.get();
    const auto timeoutMs = probeTimeoutMs_;

    const auto finish = [ run ] {
        if ( run->finished ) {
            return;
        }
        run->finished = true;
        DetectionResult result;
        // A "localhost" target may reach the server a 127.0.0.1 target reached, or another one
        // listening on ::1 at the same port. Qt does not say which address a request used, so the
        // localhost result is dropped only when it is indistinguishable from the 127.0.0.1 one
        // (same engine, version and models): two distinct servers both stay listed.
        const auto sameAsIpv4Server = [ &run ]( const Run::Target& target ) {
            const auto& url = target.target.baseUrl;
            if ( !target.server
                 || url.host().compare( QLatin1String( "localhost" ), Qt::CaseInsensitive ) != 0 ) {
                return false;
            }
            const auto& mine = *target.server;
            return std::any_of( run->targets.begin(), run->targets.end(), [ &url, &mine ]( const auto& other ) {
                const auto& base = other.target.baseUrl;
                return other.server && base.host() == QLatin1String( "127.0.0.1" )
                       && base.scheme() == url.scheme() && base.port() == url.port()
                       && base.path() == url.path() && other.server->engineId == mine.engineId
                       && other.server->version == mine.version
                       && other.server->models == mine.models;
            } );
        };
        for ( const auto& target : run->targets ) {
            if ( sameAsIpv4Server( target ) ) {
                continue;
            }
            if ( target.server ) {
                result.servers.push_back( *target.server );
            }
            else if ( !target.unanswered.isEmpty() ) {
                result.unanswered.push_back( { target.target.baseUrl.toString(), target.unanswered } );
            }
        }
        result.skipped = run->skipped;
        result.elapsedMs = run->timer.elapsed();
        result.cancelled = run->cancelled;
        auto callback = std::move( run->done );
        run->done = {};
        if ( callback ) {
            callback( result );
        }
    };

    // Starts one request; the callback runs unless the run was cancelled, then the run finishes
    // when nothing else is pending.
    std::function<void( const QUrl&, bool, ReplyDone )> request;
    request = [ run, network, timeoutMs, alive, finish ]( const QUrl& url, bool post, ReplyDone onReply ) {
        QNetworkRequest networkRequest( url );
        networkRequest.setRawHeader( "User-Agent", QByteArray( "CILogg/" ) + kloggVersion().toUtf8() );
        networkRequest.setAttribute( QNetworkRequest::RedirectPolicyAttribute,
                                     QNetworkRequest::ManualRedirectPolicy );
        networkRequest.setTransferTimeout( timeoutMs );
        QNetworkReply* reply = nullptr;
        if ( post ) {
            networkRequest.setHeader( QNetworkRequest::ContentTypeHeader,
                                      QStringLiteral( "application/json" ) );
            reply = network->post( networkRequest, QByteArrayLiteral( "{}" ) );
        }
        else {
            reply = network->get( networkRequest );
        }
        ++run->pending;
        run->replies.emplace_back( reply );
        auto tooLarge = std::make_shared<bool>( false );
        auto timedOut = std::make_shared<bool>( false );
        // Set once the request went out on an open connection: a timeout before that means nothing
        // was reachable, not a silent server.
        auto sent = std::make_shared<bool>( false );
#if QT_VERSION >= QT_VERSION_CHECK( 6, 3, 0 )
        QObject::connect( reply, &QNetworkReply::requestSent, reply, [ sent ] { *sent = true; } );
#else
        *sent = true;
#endif
        QObject::connect( reply, &QNetworkReply::downloadProgress, reply,
                          [ reply, tooLarge ]( qint64 received, qint64 total ) {
                              if ( ( received > MaxReplyBytes || total > MaxReplyBytes )
                                   && reply->isRunning() ) {
                                  *tooLarge = true;
                                  reply->abort();
                              }
                          } );
        // The transfer timeout only catches silence; this deadline also ends a server that
        // trickles bytes.
        auto* deadline = new QTimer( reply );
        deadline->setSingleShot( true );
        QObject::connect( deadline, &QTimer::timeout, reply, [ reply, timedOut ] {
            if ( reply->isRunning() ) {
                *timedOut = true;
                reply->abort();
            }
        } );
        deadline->start( timeoutMs );
        QObject::connect( reply, &QNetworkReply::finished, reply,
                          [ run, reply, tooLarge, timedOut, sent, onReply, alive, finish, timeoutMs ] {
                              reply->deleteLater();
                              if ( !*alive || run->finished ) {
                                  return;
                              }
                              if ( !run->cancelled ) {
                                  const auto status
                                      = reply->attribute( QNetworkRequest::HttpStatusCodeAttribute )
                                            .toInt();
                                  QByteArray body;
                                  if ( !*tooLarge && reply->error() == QNetworkReply::NoError ) {
                                      // The progress check can miss a reply that finished between
                                      // two updates: the body itself is checked too.
                                      body = reply->read( MaxReplyBytes + 1 );
                                      if ( body.size() > MaxReplyBytes ) {
                                          *tooLarge = true;
                                          body.clear();
                                      }
                                  }
                                  // An HTTP error status keeps its status; a refused connection,
                                  // a timeout or a cut reply is status 0 with the reason.
                                  const auto error = reply->error();
                                  QString failure;
                                  if ( *tooLarge ) {
                                      failure = QStringLiteral( "the reply is larger than 1 MB" );
                                  }
                                  else if ( error == QNetworkReply::ConnectionRefusedError ) {
                                      failure = RefusedFailure;
                                  }
                                  else if ( ( *timedOut || error == QNetworkReply::OperationCanceledError )
                                            && !*sent ) {
                                      failure = RefusedFailure;
                                  }
                                  else if ( *timedOut || error == QNetworkReply::OperationCanceledError ) {
                                      failure = QStringLiteral( "no answer within %1 s" )
                                                    .arg( static_cast<double>( timeoutMs ) / 1000.0, 0, 'g', 3 );
                                  }
                                  else if ( error != QNetworkReply::NoError
                                            && ( status == 0 || ( status >= 200 && status < 300 ) ) ) {
                                      failure = reply->errorString();
                                  }
                                  onReply( failure.isEmpty() ? status : 0, body, failure );
                              }
                              if ( --run->pending == 0 ) {
                                  finish();
                              }
                          } );
    };

    for ( size_t index = 0; index < run->targets.size(); ++index ) {
        const auto base = run->targets[ index ].target.baseUrl;
        const auto at = [ base ]( const QString& path ) {
            auto url = base;
            url.setPath( url.path() + path );
            return url;
        };
        // Called when the identity probes of this target are all back.
        const auto conclude = [ run, index, request, at ] {
            auto& target = run->targets[ index ];
            auto& server = *target.server;
            if ( target.ollamaVersion ) {
                server.engineId = QStringLiteral( "ollama" );
                server.identified = true;
                server.version = *target.ollamaVersion;
                server.models = detect::mergeModels( server.models, target.ollamaTags );
            }
            else if ( target.lmStudioModels ) {
                server.engineId = QStringLiteral( "lmstudio" );
                server.identified = true;
                server.models = detect::mergeModels( server.models, *target.lmStudioModels );
            }
            else if ( target.llamaCpp
                      || target.listed.owners.contains( QStringLiteral( "llamacpp" ) ) ) {
                server.engineId = QStringLiteral( "llamacpp" );
                server.identified = true;
                server.version = target.llamaCppBuild;
            }
            if ( server.identified ) {
                return;
            }
            // colibri serves typed decisions: it refuses an empty question set as invalid (400 or
            // 422) without running the model. Any other answer (404, 405, an auth error, a
            // redirect, a catch-all 200) is not taken as colibri.
            request( at( QStringLiteral( "/v1/systemone" ) ), true,
                     [ run, index ]( int status, const QByteArray&, const QString& ) {
                         auto& colibri = *run->targets[ index ].server;
                         if ( status == 400 || status == 422 ) {
                             colibri.engineId = QStringLiteral( "colibri" );
                             colibri.identified = true;
                             colibri.decide = true;
                         }
                     } );
        };
        const auto identityDone = [ run, index, conclude ] {
            if ( --run->targets[ index ].identityPending == 0 ) {
                conclude();
            }
        };

        request( at( QStringLiteral( "/v1/models" ) ), false,
                 [ run, index, request, at, identityDone ]( int status, const QByteArray& body,
                                                            const QString& failure ) {
                     auto& target = run->targets[ index ];
                     auto listed = status >= 200 && status < 300 ? detect::parseOpenAiModels( body )
                                                                 : std::nullopt;
                     if ( !listed ) {
                         // Nothing listens (not reported), or something that is no model server
                         // or did not answer in time (reported, so it is not mistaken for absence).
                         if ( failure != RefusedFailure ) {
                             target.unanswered
                                 = !failure.isEmpty()
                                       ? failure
                                       : status >= 200 && status < 300
                                             ? QStringLiteral( "the answer is not an OpenAI model list" )
                                             : QStringLiteral( "HTTP %1 for /v1/models" ).arg( status );
                         }
                         return;
                     }
                     DetectedServer server;
                     server.engineId = findLocalEngine( target.target.engineId )
                                           ? target.target.engineId
                                           : OpenAiCompatibleId;
                     server.baseUrl = target.target.baseUrl.toString();
                     server.protocol = Protocol::OpenAi;
                     server.models = listed->models;
                     server.responseMs = run->timer.elapsed();
                     target.listed = *listed;
                     target.server = server;
                     target.identityPending = 4;
                     request( at( QStringLiteral( "/api/version" ) ), false,
                              [ run, index, identityDone ]( int code, const QByteArray& bytes, const QString& ) {
                                  if ( code >= 200 && code < 300 ) {
                                      run->targets[ index ].ollamaVersion
                                          = detect::parseOllamaVersion( bytes );
                                  }
                                  identityDone();
                              } );
                     request( at( QStringLiteral( "/api/tags" ) ), false,
                              [ run, index, identityDone ]( int code, const QByteArray& bytes, const QString& ) {
                                  if ( code >= 200 && code < 300 ) {
                                      run->targets[ index ].ollamaTags = detect::parseOllamaTags( bytes );
                                  }
                                  identityDone();
                              } );
                     request( at( QStringLiteral( "/api/v0/models" ) ), false,
                              [ run, index, identityDone ]( int code, const QByteArray& bytes, const QString& ) {
                                  if ( code >= 200 && code < 300 ) {
                                      run->targets[ index ].lmStudioModels
                                          = detect::parseLmStudioModels( bytes );
                                  }
                                  identityDone();
                              } );
                     request( at( QStringLiteral( "/props" ) ), false,
                              [ run, index, identityDone ]( int code, const QByteArray& bytes, const QString& ) {
                                  if ( code >= 200 && code < 300 ) {
                                      auto& probed = run->targets[ index ];
                                      probed.llamaCpp
                                          = detect::parseLlamaCppProps( bytes, &probed.llamaCppBuild );
                                  }
                                  identityDone();
                              } );
                 } );
    }

    if ( run->pending == 0 ) {
        // Nothing to probe: report on the next turn of the event loop, as a probe would.
        QTimer::singleShot( 0, network, [ alive, finish ] {
            if ( *alive ) {
                finish();
            }
        } );
    }

    return [ run, alive, finish ] {
        if ( !*alive || run->finished ) {
            return;
        }
        run->cancelled = true;
        for ( const auto& reply : run->replies ) {
            if ( reply && reply->isRunning() ) {
                reply->abort();
            }
        }
        finish();
    };
}

ChatRequest speedTestRequest()
{
    ChatRequest request;
    request.messages.push_back( { ChatMessage::Role::User,
                                  QStringLiteral( "Count from 1 to 20, separated by spaces. Reply "
                                                  "with the numbers only." ) } );
    request.maxOutputTokens = 256;
    return request;
}

QString speedSummary( qint64 elapsedMs, const Usage& usage )
{
    constexpr int MinTokensToMeasure = 8;
    const auto seconds = static_cast<double>( std::max<qint64>( elapsedMs, 0 ) ) / 1000.0;
    auto text = QStringLiteral( "Connected in %1 s" ).arg( seconds, 0, 'f', 1 );
    if ( usage.outputTokens >= MinTokensToMeasure && elapsedMs > 0 ) {
        const auto rate = static_cast<double>( usage.outputTokens ) * 1000.0
                          / static_cast<double>( elapsedMs );
        text += QStringLiteral( ", about %1 tokens/s" ).arg( std::lround( rate ) );
    }
    return text + QLatin1Char( '.' );
}

} // namespace cilogg::ai
