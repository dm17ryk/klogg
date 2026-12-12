#include "aisettings.h"

#include "aihttpprovider.h"

#include <QCoreApplication>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMutex>
#include <QRegularExpression>
#include <QSettings>
#include <QThread>

#include <algorithm>
#include <deque>

namespace cilogg::ai {

namespace {
// The user info of a well-formed authority: after "scheme://" or a leading "//", or at the start.
QString withoutAuthorityUserInfo( const QString& text )
{
    // The authority follows the first "//" before any query or fragment, whatever precedes it
    // ("http://", "//", even a mistyped "https ://"); without one, the text starts with it
    // ("user:pw@host:8000/v1"). A "//" in a query ("?next=http://other") is not one.
    auto queryStart = text.size();
    for ( const auto delimiter : { QLatin1Char( '?' ), QLatin1Char( '#' ) } ) {
        const auto found = text.indexOf( delimiter );
        if ( found >= 0 && found < queryStart ) {
            queryStart = found;
        }
    }
    // Only a "//" with nothing or a scheme before it ("http:", a mistyped "https :") opens the
    // authority: one later in a path ("host/v1//models") or inside a password ("bob:p//w@host")
    // does not.
    static const QRegularExpression schemeOnly( QStringLiteral( "^[A-Za-z][A-Za-z0-9+. -]*:$" ) );
    const auto slashes = text.left( queryStart ).indexOf( QLatin1String( "//" ) );
    const auto prefix = slashes < 0 ? QString{} : text.left( slashes );
    const bool marksAuthority
        = slashes >= 0 && ( prefix.isEmpty() || schemeOnly.match( prefix ).hasMatch() );
    const qsizetype authorityStart = marksAuthority ? slashes + 2 : 0;
    auto authorityEnd = queryStart;
    const auto pathStart = text.indexOf( QLatin1Char( '/' ), authorityStart );
    if ( pathStart >= 0 && pathStart < authorityEnd ) {
        authorityEnd = pathStart;
    }
    if ( authorityEnd < authorityStart ) {
        return text;
    }
    // Only an '@' inside the authority separates user info; one in a path or query does not.
    const auto at = text.mid( authorityStart, authorityEnd - authorityStart ).lastIndexOf( '@' );
    if ( at < 0 ) {
        return text;
    }
    return text.left( authorityStart ) + text.mid( authorityStart + at + 1 );
}
} // namespace

// A URL with a user name or password is refused as an endpoint, but it must not reach the
// settings file either: the credentials are dropped when saving. This works on the text, so a
// URL that does not parse (a bad port, a mistyped "https:/" or "https:///") loses them too.
QString urlWithoutUserInfo( const QString& text )
{
    const auto stripped = withoutAuthorityUserInfo( text );
    auto queryStart = stripped.size();
    for ( const auto delimiter : { QLatin1Char( '?' ), QLatin1Char( '#' ) } ) {
        const auto found = stripped.indexOf( delimiter );
        if ( found >= 0 && found < queryStart ) {
            queryStart = found;
        }
    }
    auto head = stripped.left( queryStart );
    // User info right after a scheme and any number of slashes, or after a leading "//".
    static const QRegularExpression afterScheme(
        QStringLiteral( "^([A-Za-z][A-Za-z0-9+. -]*:/+|//)[^/@]*@" ) );
    head.replace( afterScheme, QStringLiteral( "\\1" ) );
    const auto result = head + stripped.mid( queryStart );
    // A well-formed URL with a host and no user info keeps every '@' it has: they are in its
    // path or query ("/models/llama3:8b@q4", "?next=a@b").
    if ( !result.contains( QLatin1Char( '@' ) ) ) {
        return result;
    }
    // Tolerant parsing: a path or query with characters strict parsing refuses ('|', a space)
    // is still a well-formed address. A password made of digits followed by '/', '?' or '#'
    // ("http://bob:1234/ss@host") reads as a host and port and cannot be told apart.
    const QUrl parsed( result, QUrl::TolerantMode );
    if ( parsed.isValid() && !parsed.host().isEmpty() && parsed.userInfo().isEmpty() ) {
        return result;
    }
    // Only a ':' before the '@' can separate a password; a text that is only a path or a
    // query ("/v1/user@name", "?contact=a@b") has no user info. A leading "//" is not a path:
    // it is an address without its scheme ("///user:pw@host").
    const auto lastAt = result.lastIndexOf( QLatin1Char( '@' ) );
    const bool pathOnly = result.startsWith( QLatin1Char( '/' ) )
                          && !result.startsWith( QLatin1String( "//" ) );
    if ( pathOnly || result.startsWith( QLatin1Char( '?' ) )
         || result.startsWith( QLatin1Char( '#' ) )
         || !result.left( lastAt ).contains( QLatin1Char( ':' ) ) ) {
        return result;
    }
    // Any other text with an '@' after a ':' is not a usable address, and its user info cannot
    // be told apart (a password with an unencoded '/', '?' or '#'): keep an http(s) scheme, and
    // nothing else of what comes before the last '@' (a user name looks like a scheme too).
    static const QRegularExpression httpPrefix(
        QStringLiteral( "^\\s*https?\\s*:/*" ), QRegularExpression::CaseInsensitiveOption );
    return httpPrefix.match( result ).captured( 0 ) + result.mid( lastAt + 1 );
}

void AiConfiguration::saveToStorage( QSettings& settings ) const
{
    settings.beginGroup( QStringLiteral( "ai" ) );
    settings.setValue( QStringLiteral( "provider" ), providerKindId( settings_.kind ) );
    settings.setValue( QStringLiteral( "cloudBaseUrl" ),
                       urlWithoutUserInfo( settings_.cloudBaseUrl ) );
    settings.setValue( QStringLiteral( "cloudModel" ), settings_.cloudModel );
    settings.setValue( QStringLiteral( "localBaseUrl" ),
                       urlWithoutUserInfo( settings_.localBaseUrl ) );
    settings.setValue( QStringLiteral( "localProtocol" ), protocolId( settings_.localProtocol ) );
    settings.setValue( QStringLiteral( "localModel" ), settings_.localModel );
    settings.setValue( QStringLiteral( "localTools" ), settings_.localTools );
    settings.setValue( QStringLiteral( "localDecide" ), settings_.localDecide );
    settings.setValue( QStringLiteral( "embeddingModel" ), settings_.embeddingModel );
    settings.setValue( QStringLiteral( "embeddingBaseUrl" ),
                       urlWithoutUserInfo( settings_.embeddingBaseUrl ) );
    settings.setValue( QStringLiteral( "timeoutSeconds" ), settings_.timeoutSeconds );
    settings.setValue( QStringLiteral( "maxOutputTokens" ), settings_.maxOutputTokens );
    settings.setValue( QStringLiteral( "privateMode" ), settings_.privateMode );
    settings.setValue( QStringLiteral( "maxSendBytes" ), askSettings_.maxSendBytes );
    QJsonArray rules;
    for ( const auto& rule : askSettings_.redactionRules ) {
        rules.append( QJsonObject{ { QStringLiteral( "name" ), rule.name },
                                   { QStringLiteral( "pattern" ), rule.pattern },
                                   { QStringLiteral( "replacement" ), rule.replacement },
                                   { QStringLiteral( "enabled" ), rule.enabled } } );
    }
    settings.setValue( QStringLiteral( "redactionRules" ),
                       QString::fromUtf8( QJsonDocument( rules ).toJson( QJsonDocument::Compact ) ) );
    settings.setValue( QStringLiteral( "credentialSlots" ), credentialSlots_ );
    settings.endGroup();
}

void AiConfiguration::setStoredKey( const QString& slot, bool stored )
{
    if ( stored && !credentialSlots_.contains( slot ) ) {
        credentialSlots_.append( slot );
    }
    else if ( !stored ) {
        credentialSlots_.removeAll( slot );
    }
}

void AiConfiguration::retrieveFromStorage( QSettings& settings )
{
    const ProviderSettings defaults;
    ProviderSettings loaded;
    settings.beginGroup( QStringLiteral( "ai" ) );
    loaded.kind = providerKindFromId( settings.value( QStringLiteral( "provider" ) ).toString() )
                      .value_or( defaults.kind );
    loaded.cloudBaseUrl
        = settings.value( QStringLiteral( "cloudBaseUrl" ), defaults.cloudBaseUrl ).toString();
    loaded.cloudModel
        = settings.value( QStringLiteral( "cloudModel" ), defaults.cloudModel ).toString();
    loaded.localBaseUrl
        = settings.value( QStringLiteral( "localBaseUrl" ), defaults.localBaseUrl ).toString();
    loaded.localProtocol
        = protocolFromId( settings.value( QStringLiteral( "localProtocol" ) ).toString() )
              .value_or( defaults.localProtocol );
    loaded.localModel
        = settings.value( QStringLiteral( "localModel" ), defaults.localModel ).toString();
    loaded.localTools
        = settings.value( QStringLiteral( "localTools" ), defaults.localTools ).toBool();
    loaded.localDecide
        = settings.value( QStringLiteral( "localDecide" ), defaults.localDecide ).toBool();
    loaded.embeddingModel
        = settings.value( QStringLiteral( "embeddingModel" ), defaults.embeddingModel ).toString();
    loaded.embeddingBaseUrl
        = settings.value( QStringLiteral( "embeddingBaseUrl" ), defaults.embeddingBaseUrl )
              .toString();
    loaded.timeoutSeconds = std::clamp(
        settings.value( QStringLiteral( "timeoutSeconds" ), defaults.timeoutSeconds ).toInt(),
        ProviderSettings::MinTimeoutSeconds, ProviderSettings::MaxTimeoutSeconds );
    loaded.maxOutputTokens = std::max(
        1, settings.value( QStringLiteral( "maxOutputTokens" ), defaults.maxOutputTokens ).toInt() );
    loaded.privateMode
        = settings.value( QStringLiteral( "privateMode" ), defaults.privateMode ).toBool();
    AskSettings ask;
    ask.maxSendBytes = std::clamp(
        settings.value( QStringLiteral( "maxSendBytes" ), ask.maxSendBytes ).toLongLong(),
        AskSettings::MinMaxSendBytes, AskSettings::MaxMaxSendBytes );
    const auto rules = QJsonDocument::fromJson(
        settings.value( QStringLiteral( "redactionRules" ) ).toString().toUtf8() );
    if ( rules.isArray() ) {
        ask.redactionRules.clear();
        for ( const auto& value : rules.array() ) {
            const auto object = value.toObject();
            ask.redactionRules.push_back(
                { object.value( QStringLiteral( "name" ) ).toString(),
                  object.value( QStringLiteral( "pattern" ) ).toString(),
                  object.value( QStringLiteral( "replacement" ) ).toString(),
                  object.value( QStringLiteral( "enabled" ) ).toBool( true ) } );
        }
    }
    credentialSlots_ = settings.value( QStringLiteral( "credentialSlots" ) ).toStringList();
    settings.endGroup();
    settings_ = loaded;
    askSettings_ = ask;
}

QString AiKeyStore::serviceName( const QString& slot )
{
    return QStringLiteral( "CILogg AI provider " ) + slot;
}

QString AiKeyStore::slotFor( const ProviderSettings& settings, ProviderKind kind )
{
    // A key belongs to one origin (scheme, host, port): after the address changes, the key of the
    // old endpoint is never offered to the new one.
    const bool cloud = kind == ProviderKind::Cloud;
    const auto url = normalizedBaseUrl(
        QUrl( ( cloud ? settings.cloudBaseUrl : settings.localBaseUrl ).trimmed() ) );
    const auto prefix = cloud ? QStringLiteral( "cloud" ) : QStringLiteral( "local" );
    if ( !url.isValid() || url.host().isEmpty() ) {
        return prefix;
    }
    const auto origin = url.adjusted( QUrl::RemovePath | QUrl::RemoveUserInfo ).toString().toLower();
    return prefix + QLatin1Char( ' ' ) + origin;
}

MemoryAiKeyStore::~MemoryAiKeyStore()
{
    for ( auto& key : keys_ ) {
        key.fill( '\0' );
    }
}

void MemoryAiKeyStore::read( const QString& slot, ReadDone done )
{
    const auto found = keys_.constFind( slot );
    done( found == keys_.constEnd() ? std::nullopt : std::optional<QByteArray>( *found ),
          Status{ {}, true } );
}

void MemoryAiKeyStore::write( const QString& slot, const QByteArray& key, Done done )
{
    auto& stored = keys_[ slot ];
    stored.fill( '\0' );
    stored = key;
    done( Status{ {}, true } );
}

void MemoryAiKeyStore::remove( const QString& slot, Done done )
{
    const auto found = keys_.find( slot );
    if ( found != keys_.end() ) {
        found->fill( '\0' );
        keys_.erase( found );
    }
    done( Status{ {}, true } );
}

// One queue of pending operations per slot; the head runs, and starts the next when it is done.
// An operation joins its queue at once, under the lock, on the calling thread: the queue order is
// the order of the calls, whichever thread made them. Operations start only on the application
// thread, where the credential store's jobs belong.
struct SerializedAiKeyStore::State {
    using Operation = std::function<void( std::function<void()> finished )>;
    std::shared_ptr<AiKeyStore> inner;
    QMutex mutex;
    QHash<QString, std::deque<Operation>> queues; // guarded by mutex

    static void onApplicationThread( std::function<void()> work )
    {
        auto* application = QCoreApplication::instance();
        if ( !application || QThread::currentThread() == application->thread() ) {
            work();
            return;
        }
        QMetaObject::invokeMethod( application, std::move( work ), Qt::QueuedConnection );
    }

    static void enqueue( const std::shared_ptr<State>& state, const QString& slot,
                         Operation operation )
    {
        bool first = false;
        {
            const QMutexLocker locker( &state->mutex );
            auto& queue = state->queues[ slot ];
            queue.push_back( std::move( operation ) );
            first = queue.size() == 1;
        }
        if ( first ) {
            onApplicationThread( [ state, slot ] { runHead( state, slot ); } );
        }
    }

    // On the application thread only.
    static void runHead( const std::shared_ptr<State>& state, const QString& slot )
    {
        Operation operation;
        {
            const QMutexLocker locker( &state->mutex );
            const auto found = state->queues.constFind( slot );
            if ( found == state->queues.constEnd() || found->empty() ) {
                return;
            }
            operation = found->front();
        }
        // Run unlocked: the operation can finish at once, or its callback can ask for more.
        operation( [ state, slot ] {
            onApplicationThread( [ state, slot ] {
                bool more = false;
                {
                    const QMutexLocker locker( &state->mutex );
                    auto& queue = state->queues[ slot ];
                    queue.pop_front();
                    more = !queue.empty();
                    if ( !more ) {
                        state->queues.remove( slot );
                    }
                }
                if ( more ) {
                    runHead( state, slot );
                }
            } );
        } );
    }
};

SerializedAiKeyStore::SerializedAiKeyStore( std::shared_ptr<AiKeyStore> inner )
    : state_( std::make_shared<State>() )
{
    state_->inner = std::move( inner );
}

void SerializedAiKeyStore::read( const QString& slot, ReadDone done )
{
    const auto state = state_;
    State::enqueue( state, slot, [ state, slot, done ]( std::function<void()> finished ) {
        state->inner->read( slot, [ done, finished ]( std::optional<QByteArray> key, Status status ) {
            done( key, status );
            finished();
        } );
    } );
}

void SerializedAiKeyStore::write( const QString& slot, const QByteArray& key, Done done )
{
    const auto state = state_;
    State::enqueue( state, slot, [ state, slot, key, done ]( std::function<void()> finished ) {
        state->inner->write( slot, key, [ done, finished ]( Status status ) {
            done( status );
            finished();
        } );
    } );
}

void SerializedAiKeyStore::remove( const QString& slot, Done done )
{
    const auto state = state_;
    State::enqueue( state, slot, [ state, slot, done ]( std::function<void()> finished ) {
        state->inner->remove( slot, [ done, finished ]( Status status ) {
            done( status );
            finished();
        } );
    } );
}

namespace {
// A handle on the process-wide store: every Preferences page and the Ask AI service use the
// same queues and, without a credential store, the same session memory (Codex review of #275).
class SharedAiKeyStore final : public AiKeyStore {
public:
    explicit SharedAiKeyStore( std::shared_ptr<AiKeyStore> shared )
        : shared_( std::move( shared ) )
    {
    }
    void read( const QString& slot, ReadDone done ) override
    {
        shared_->read( slot, std::move( done ) );
    }
    void write( const QString& slot, const QByteArray& key, Done done ) override
    {
        shared_->write( slot, key, std::move( done ) );
    }
    void remove( const QString& slot, Done done ) override
    {
        shared_->remove( slot, std::move( done ) );
    }

private:
    std::shared_ptr<AiKeyStore> shared_;
};
} // namespace

namespace {
AiConfiguration& configurationForKeys()
{
    return AiConfiguration::isInitialized() ? AiConfiguration::get() : AiConfiguration::getSynced();
}

// Asks the credential store only for slots a key was stored for (AiConfiguration keeps their
// names): reading a slot without one answers at once, so a local endpoint without a key never
// opens a keychain or wallet (which may prompt, or block when it cannot prompt).
class IndexedAiKeyStore final : public AiKeyStore {
public:
    explicit IndexedAiKeyStore( std::shared_ptr<AiKeyStore> inner )
        : inner_( std::move( inner ) )
    {
    }
    void read( const QString& slot, ReadDone done ) override
    {
        if ( !configurationForKeys().hasStoredKey( slot ) ) {
            done( std::nullopt, {} );
            return;
        }
        inner_->read( slot, std::move( done ) );
    }
    void write( const QString& slot, const QByteArray& key, Done done ) override
    {
        inner_->write( slot, key, [ slot, done ]( Status status ) {
            // Listed whenever the key was kept, in the store or only for this session (with or
            // without a warning): a kept key must stay readable.
            if ( status.error.isEmpty() || status.sessionOnly ) {
                auto& configuration = configurationForKeys();
                configuration.setStoredKey( slot, true );
                configuration.save();
            }
            done( status );
        } );
    }
    void remove( const QString& slot, Done done ) override
    {
        inner_->remove( slot, [ slot, done ]( Status status ) {
            // Only a removal that reached the store forgets the slot: a key that may still be
            // stored stays listed, so it can be removed later.
            if ( status.error.isEmpty() ) {
                auto& configuration = configurationForKeys();
                configuration.setStoredKey( slot, false );
                configuration.save();
            }
            done( status );
        } );
    }

private:
    std::shared_ptr<AiKeyStore> inner_;
};
} // namespace

std::unique_ptr<AiKeyStore> createSystemAiKeyStore()
{
    // The index sits inside the per-slot queue: it is checked when an operation runs, on the
    // application thread, after the writes asked for before it have listed their slots.
    static const std::shared_ptr<AiKeyStore> shared = std::make_shared<SerializedAiKeyStore>(
        std::make_shared<IndexedAiKeyStore>( detail::createPlatformAiKeyStore() ) );
    return std::make_unique<SharedAiKeyStore>( shared );
}

#ifndef CILOGG_HAVE_QTKEYCHAIN
std::shared_ptr<AiKeyStore> detail::createPlatformAiKeyStore()
{
    return std::make_shared<MemoryAiKeyStore>();
}

bool detail::platformHasCredentialStore()
{
    return false;
}
#endif

std::unique_ptr<AiProvider> makeProvider( const ProviderSettings& settings, const QByteArray& key,
                                          QString* error )
{
    const auto validation = validate( settings );
    if ( !validation.endpoint ) {
        if ( error ) {
            *error = validation.error;
        }
        return nullptr;
    }
    if ( validation.endpoint->cloud && key.isEmpty() ) {
        if ( error ) {
            *error = QStringLiteral( "Enter the Anthropic API key." );
        }
        return nullptr;
    }
    return std::make_unique<HttpAiProvider>( *validation.endpoint, key, settings.timeoutSeconds,
                                             settings.maxOutputTokens );
}

QString AiKeyStore::embeddingSlotFor( const ProviderSettings& settings )
{
    // The local slot of the embeddings address: the same key as the local endpoint when both are
    // the same server.
    auto local = settings;
    local.localBaseUrl = embeddingAddress( settings );
    return slotFor( local, ProviderKind::LocalEndpoint );
}

std::unique_ptr<AiProvider> makeEmbeddingProvider( const ProviderSettings& settings,
                                                   const QByteArray& key, QString* error )
{
    const auto validation = validateEmbeddings( settings );
    if ( !validation.endpoint ) {
        if ( error ) {
            *error = validation.error;
        }
        return nullptr;
    }
    return std::make_unique<HttpAiProvider>( *validation.endpoint, key, settings.timeoutSeconds,
                                             settings.maxOutputTokens );
}

} // namespace cilogg::ai
