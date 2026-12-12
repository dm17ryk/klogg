#include "aiservice.h"

#include "aisearch.h"
#include "log.h"

#include <QPointer>
#include <QThreadPool>
#include <QUuid>

namespace cilogg::ai {
namespace {
const ProviderSettings& configured()
{
    return ( AiConfiguration::isInitialized() ? AiConfiguration::get()
                                              : AiConfiguration::getSynced() )
        .settings();
}
} // namespace

AiService& AiService::instance()
{
    static AiService* service = new AiService; // lives as long as the application
    return *service;
}

AiService::AiService()
    : keys_( createSystemAiKeyStore() )
{
}

AiHistory& AiService::history()
{
    return AiHistory::isInitialized() ? AiHistory::get() : AiHistory::getSynced();
}

bool AiService::isEnabled() const
{
    return override_ != nullptr || configured().kind != ProviderKind::Off;
}

QString AiService::providerDescription() const
{
    if ( override_ ) {
        return override_->displayName();
    }
    const auto validation = validate( configured() );
    if ( !validation.endpoint ) {
        return {};
    }
    const auto& endpoint = *validation.endpoint;
    return endpoint.cloud ? QStringLiteral( "Anthropic API (%1)" ).arg( endpoint.model )
                          : QStringLiteral( "%1 at %2" ).arg( endpoint.model,
                                                              endpoint.baseUrl.toString() );
}

void AiService::setProviderOverride( std::shared_ptr<AiProvider> provider )
{
    const auto wasEnabled = isEnabled();
    override_ = std::move( provider );
    if ( wasEnabled != isEnabled() ) {
        Q_EMIT enabledChanged( isEnabled() );
    }
}

void AiService::setKeyStore( std::unique_ptr<AiKeyStore> store )
{
    keys_ = std::move( store );
    cached_.reset();
    embeddingCached_.reset();
}

bool AiService::embeddingsEnabled() const
{
    if ( embeddingOverride_ ) {
        return true;
    }
    const auto& settings = configured();
    return settings.kind != ProviderKind::Off && !settings.embeddingModel.trimmed().isEmpty();
}

QString AiService::embeddingModel() const
{
    return embeddingOverride_ ? embeddingOverrideModel_ : configured().embeddingModel.trimmed();
}

QString AiService::embeddingDestination() const
{
    if ( embeddingOverride_ ) {
        return QStringLiteral( "override|%1|%2" )
            .arg( embeddingOverride_->displayName(), embeddingOverrideModel_ );
    }
    const auto validation = validateEmbeddings( configured() );
    if ( !validation.endpoint ) {
        return {};
    }
    return QStringLiteral( "local|%1|%2" )
        .arg( validation.endpoint->baseUrl.toString(), validation.endpoint->model );
}

void AiService::setEmbeddingProviderOverride( std::shared_ptr<AiProvider> provider,
                                              const QString& model )
{
    embeddingOverride_ = std::move( provider );
    embeddingOverrideModel_ = model;
}

void AiService::withEmbeddingProvider( ProviderDone done )
{
    withProvider( std::move( done ), true );
}

void AiService::reloadSettings()
{
    cached_.reset();
    embeddingCached_.reset();
    ++generation_;
    if ( AiConfiguration::isInitialized() ) {
        AiConfiguration::getSynced();
    }
    Q_EMIT enabledChanged( isEnabled() );
}

QString AiService::destination() const
{
    if ( override_ ) {
        return QStringLiteral( "override|" ) + override_->displayName();
    }
    const auto validation = validate( configured() );
    if ( !validation.endpoint ) {
        return {};
    }
    const auto& endpoint = *validation.endpoint;
    return QStringLiteral( "%1|%2|%3|%4" )
        .arg( endpoint.cloud ? QStringLiteral( "cloud" ) : QStringLiteral( "local" ),
              endpoint.baseUrl.toString(), protocolId( endpoint.protocol ), endpoint.model );
}

void AiService::beginKeyUpdate()
{
    ++pendingKeyWrites_;
    cached_.reset();
    embeddingCached_.reset();
    ++generation_;
}

void AiService::endKeyUpdate( const QString& slot, const QString& error )
{
    // A failed write leaves the old key of that slot readable, but it belongs to the old
    // settings: nothing is sent with that slot until a key is stored successfully.
    if ( error.isEmpty() ) {
        failedKeySlots_.remove( slot );
    }
    else {
        failedKeySlots_.insert( slot, error );
    }
    if ( pendingKeyWrites_ == 0 || --pendingKeyWrites_ > 0 ) {
        return;
    }
    cached_.reset();
    embeddingCached_.reset();
    ++generation_;
    auto held = std::move( heldForKeys_ );
    heldForKeys_.clear();
    for ( auto& [ embeddings, done ] : held ) {
        withProvider( std::move( done ), embeddings );
    }
}

void AiService::withProvider( ProviderDone done, bool embeddings )
{
    const auto& forced = embeddings ? embeddingOverride_ : override_;
    if ( forced ) {
        done( forced, {} );
        return;
    }
    if ( pendingKeyWrites_ > 0 ) {
        heldForKeys_.emplace_back( embeddings, std::move( done ) );
        return;
    }
    const auto& cached = embeddings ? embeddingCached_ : cached_;
    if ( cached ) {
        done( cached, {} );
        return;
    }
    const auto settings = configured();
    if ( settings.kind == ProviderKind::Off ) {
        done( nullptr, QStringLiteral( "No AI provider is configured." ) );
        return;
    }
    const auto slot = embeddings ? AiKeyStore::embeddingSlotFor( settings )
                                 : AiKeyStore::slotFor( settings, settings.kind );
    if ( failedKeySlots_.contains( slot ) ) {
        done( nullptr, QStringLiteral( "The new API key was not stored (%1). Enter it again in "
                                       "Preferences > AI." )
                           .arg( failedKeySlots_.value( slot ) ) );
        return;
    }
    const auto generation = generation_;
    QPointer<AiService> self( this );
    keys_->read( slot,
                 [ self, settings, generation, done, embeddings ]( std::optional<QByteArray> key,
                                                                   AiKeyStore::Status status ) {
                     if ( !self ) {
                         return;
                     }
                     // The settings or the key changed while this read ran (e.g. a key is being
                     // rotated): the key read may be the old one, so start over; that waits for a
                     // pending key write.
                     if ( generation != self->generation_ ) {
                         self->withProvider( done, embeddings );
                         return;
                     }
                     // A store that failed must not turn into a request without the key.
                     if ( !status.error.isEmpty() ) {
                         done( nullptr, status.error );
                         return;
                     }
                     QString error;
                     auto bytes = key.value_or( QByteArray{} );
                     std::shared_ptr<AiProvider> provider
                         = embeddings ? makeEmbeddingProvider( settings, bytes, &error )
                                      : makeProvider( settings, bytes, &error );
                     bytes.fill( '\0' );
                     if ( provider ) {
                         ( embeddings ? self->embeddingCached_ : self->cached_ ) = provider;
                     }
                     done( provider, error );
                 } );
}

QString AiService::startAsk( const AskPreview& preview, QString* error )
{
    return start( preview, kind::Ask, error );
}

QString AiService::startSearch( const AskPreview& preview, QString* error )
{
    return start( preview, kind::Search, error );
}

QString AiService::start( const AskPreview& preview, const QString& entryKind, QString* error )
{
    const auto fail = [ error ]( const QString& reason ) {
        if ( error ) {
            *error = reason;
        }
        return QString{};
    };
    if ( !isEnabled() ) {
        return fail( QStringLiteral( "ai_disabled" ) );
    }
    // The preview's digest was computed for its kind: an ask preview is never sent as a search.
    if ( preview.kind != entryKind ) {
        return fail( QStringLiteral( "preview_kind" ) );
    }
    if ( preview.question.isEmpty() ) {
        return fail( QStringLiteral( "question_required" ) );
    }
    if ( preview.sentLines.empty() ) {
        return fail( QStringLiteral( "empty_scope" ) );
    }

    HistoryEntry entry;
    entry.kind = entryKind;
    entry.id = QUuid::createUuid().toString( QUuid::WithoutBraces );
    entry.createdUtc = QDateTime::currentDateTimeUtc();
    entry.state = QStringLiteral( "running" );
    entry.question = preview.question;
    entry.scopeKind = preview.scopeKind;
    entry.tabId = preview.tabId;
    entry.tabName = preview.tabName;
    entry.sourceId = preview.sourceId;
    entry.sourceGeneration = preview.sourceGeneration;
    entry.sentLineCount = preview.sentLines.size();
    entry.totalLines = preview.totalLines;
    entry.bytes = preview.bytes;
    entry.partial = preview.partial;
    entry.partialNote = preview.partialNote;
    entry.redactionRules = preview.redactionRules;
    entry.redactions = preview.redactions;
    entry.provider = providerDescription();
    entry.sentLines = preview.sentLines;
    const auto id = entry.id;
    history().put( entry );
    history().save();
    Q_EMIT historyChanged( id );

    const auto request
        = entryKind == kind::Search ? searchRequest( preview ) : askRequest( preview );
    running_.insert( id, [] {} );
    Pending pending;
    if ( entryKind == kind::Search ) {
        pending.sampleText = preview.text;
    }
    pending_.insert( id, pending );
    QPointer<AiService> self( this );
    // The preview was approved for this destination; if the settings change before the provider
    // is ready (e.g. while a key is being stored), nothing is sent.
    const auto approved = destination();
    const auto sourcePath = preview.sourcePath;
    withProvider( [ self, id, request, approved, sourcePath ]( std::shared_ptr<AiProvider> provider,
                                                               QString reason ) {
        if ( !self || !self->running_.contains( id ) ) {
            return;
        }
        if ( provider && self->destination() != approved ) {
            provider.reset();
            reason = QStringLiteral( "The AI provider settings changed after the preview. "
                                     "Preview again before sending." );
        }
        // The ask may have waited for a key: a tab marked "never send" meanwhile is not sent.
        if ( provider && !sourcePath.isEmpty() && self->history().isNeverSend( sourcePath ) ) {
            provider.reset();
            reason = QStringLiteral( "The tab was marked \"never send\" before the ask was sent." );
        }
        if ( !provider ) {
            ChatResult failed;
            failed.error = reason;
            self->finish( id, failed );
            return;
        }
        if ( const auto* stored = self->history().find( id ) ) {
            auto updated = *stored;
            updated.local = provider->isLocal();
            self->history().put( updated );
        }
        if ( self->pending_.contains( id ) ) {
            self->pending_[ id ].sent.start();
        }
        // The provider is kept alive by the callback until it answers.
        auto cancel = provider->chat( request, [ self, id, provider ]( const ChatResult& result ) {
            if ( self ) {
                self->finish( id, result );
            }
        } );
        if ( self->running_.contains( id ) ) {
            self->running_[ id ] = cancel;
        }
    } );
    return id;
}

bool AiService::cancel( const QString& id )
{
    const auto it = running_.find( id );
    if ( it == running_.end() ) {
        return false;
    }
    auto cancelCall = it.value();
    cancelCall(); // reports "Cancelled." through finish() when the call was started
    if ( running_.contains( id ) ) {
        ChatResult cancelled;
        cancelled.error = QStringLiteral( "Cancelled." );
        finish( id, cancelled );
    }
    return true;
}

void AiService::finish( const QString& id, const ChatResult& result )
{
    if ( !running_.contains( id ) ) {
        return;
    }
    running_.remove( id );
    const auto pending = pending_.take( id );
    const auto* stored = history().find( id );
    if ( !stored ) {
        return;
    }
    auto entry = *stored;
    if ( pending.sent.isValid() ) {
        entry.elapsedMs = pending.sent.elapsed();
    }
    // A cancel after the answer (while its proposal is checked) keeps what the provider reported.
    if ( result.usage.inputTokens >= 0 ) {
        entry.inputTokens = result.usage.inputTokens;
    }
    if ( result.usage.outputTokens >= 0 ) {
        entry.outputTokens = result.usage.outputTokens;
    }
    if ( result.ok && entry.kind == kind::Search ) {
        entry.answer = result.text;
        entry.model = result.model;
        const auto parsed = parseSearchProposal( result.text );
        if ( parsed.proposal ) {
            // The check compiles and runs a pattern the model wrote on up to the whole sent
            // text: off the GUI thread. The entry stays running (and cancellable) meanwhile.
            history().put( entry );
            running_.insert( id, [] {} );
            const auto proposal = *parsed.proposal;
            const auto sample = pending.sampleText;
            QThreadPool::globalInstance()->start( [ id, proposal, sample ] {
                const auto check = checkProposal( proposal, sample );
                // The service lives as long as the application.
                QMetaObject::invokeMethod(
                    &AiService::instance(),
                    [ id, proposal, check ] {
                        AiService::instance().finishCheck( id, proposal.toVariantMap(),
                                                           check.toVariantMap() );
                    },
                    Qt::QueuedConnection );
            } );
            return;
        }
        else {
            // The answer is kept so the user can see what the model wrote.
            entry.state = QStringLiteral( "failed" );
            entry.error = QStringLiteral( "The model's answer is not a search proposal: %1" )
                              .arg( parsed.error );
            LOG_INFO << "AI search answer refused id=" << id << " reason=" << parsed.error;
        }
    }
    else if ( result.ok ) {
        entry.state = QStringLiteral( "completed" );
        entry.answer = result.text;
        entry.model = result.model;
        entry.citedLines = citedLines( result.text, entry.sentLines );
    }
    else {
        entry.state = result.error == QLatin1String( "Cancelled." ) ? QStringLiteral( "cancelled" )
                                                                     : QStringLiteral( "failed" );
        entry.error = result.error;
    }
    history().put( entry );
    history().save();
    Q_EMIT historyChanged( id );
}

void AiService::finishCheck( const QString& id, QVariantMap proposal, const QVariantMap& check )
{
    // Cancelled while the check ran: the entry already says so.
    if ( !running_.contains( id ) ) {
        return;
    }
    running_.remove( id );
    const auto* stored = history().find( id );
    if ( !stored ) {
        return;
    }
    auto entry = *stored;
    for ( auto it = check.begin(); it != check.end(); ++it ) {
        proposal.insert( it.key(), it.value() );
    }
    entry.state = QStringLiteral( "completed" );
    entry.proposal = proposal;
    LOG_INFO << "AI search proposal id=" << id << " valid=" << check.value( "valid" ).toBool()
             << " sampleMatches=" << check.value( "sampleMatches" ).toInt() << "/"
             << check.value( "sampleLines" ).toInt() << " elapsedMs=" << entry.elapsedMs;
    history().put( entry );
    history().save();
    Q_EMIT historyChanged( id );
}

QVariantMap AiService::LocalSetup::toVariantMap() const
{
    QVariantList servers;
    for ( const auto& server : detection.servers ) {
        servers.append( server.toVariantMap() );
    }
    QVariantList unanswered;
    for ( const auto& entry : detection.unanswered ) {
        unanswered.append( QVariantMap{ { "baseUrl", entry.baseUrl }, { "reason", entry.reason } } );
    }
    QVariantList recommended;
    for ( const auto& recommendation : recommendations ) {
        recommended.append( recommendation.toVariantMap() );
    }
    QVariantList engines;
    for ( const auto& engine : knownLocalEngines() ) {
        engines.append( QVariantMap{ { "id", engine.id },
                                     { "name", engine.name },
                                     { "port", engine.port },
                                     { "setupUrl", engine.setupUrl } } );
    }
    const auto stateName = state == State::Running ? QStringLiteral( "running" )
                           : state == State::Done  ? QStringLiteral( "done" )
                                                   : QStringLiteral( "idle" );
    QVariantMap map{ { "state", stateName }, { "engines", engines } };
    if ( state == State::Done ) {
        map.insert( "servers", servers );
        map.insert( "unanswered", unanswered );
        map.insert( "skipped", detection.skipped );
        map.insert( "elapsedMs", detection.elapsedMs );
        map.insert( "machine", machine.toVariantMap() );
        map.insert( "recommendations", recommended );
        map.insert( "catalog", catalogSource );
        map.insert( "catalogWarning", catalogWarning );
        map.insert( "finishedUtc", finishedUtc.toString( Qt::ISODateWithMs ) );
    }
    return map;
}

void AiService::setLocalDetectionOverrides( LocalDetectionOverrides overrides )
{
    localOverrides_ = std::move( overrides );
    detector_.reset();
    localSetup_ = {};
}

std::vector<DetectTarget> AiService::localDetectTargets( const QString& localEndpoint ) const
{
    // A server on another port (or scheme, or path) is found when it is the local endpoint.
    return withLocalEndpoint( localOverrides_.targets.value_or( defaultDetectTargets() ),
                              localEndpoint.isEmpty() ? configured().localBaseUrl : localEndpoint );
}

bool AiService::startLocalDetection( const QString& localEndpoint )
{
    if ( localSetup_.state == LocalSetup::State::Running ) {
        return false;
    }
    if ( !detector_ ) {
        detector_ = std::make_unique<LocalServerDetector>( localOverrides_.probeTimeoutMs );
    }
    localSetup_.state = LocalSetup::State::Running;
    Q_EMIT localSetupChanged();
    QPointer<AiService> self( this );
    detector_->detect( localDetectTargets( localEndpoint ), [ self ]( const DetectionResult& result ) {
        if ( !self ) {
            return;
        }
        auto& setup = self->localSetup_;
        setup.detection = result;
        setup.machine = self->localOverrides_.machine.value_or( detectMachine() );
        QString warning;
        const auto catalog = loadModelCatalog(
            self->localOverrides_.catalogPath.value_or( defaultModelCatalogPath() ), &warning );
        setup.recommendations = recommendModels( catalog, setup.machine );
        setup.catalogSource = catalog.source;
        setup.catalogWarning = warning;
        setup.finishedUtc = QDateTime::currentDateTimeUtc();
        setup.state = LocalSetup::State::Done;
        Q_EMIT self->localSetupChanged();
    } );
    return true;
}

} // namespace cilogg::ai
