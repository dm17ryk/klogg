#include "aisettings.h"

#include "aihttpprovider.h"

#include <QCoreApplication>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSettings>
#include <QThread>

#include <algorithm>
#include <deque>

namespace cilogg::ai {

namespace {
// A URL with a user name or password is refused as an endpoint, but it must not reach the
// settings file either: the credentials are dropped when saving. This works on the text, so a
// URL that does not parse (a bad port, a typo) loses them too.
QString withoutUserInfo( const QString& text )
{
    const auto schemeEnd = text.indexOf( QLatin1String( "://" ) );
    const auto authorityStart = schemeEnd < 0 ? 0 : schemeEnd + 3;
    auto authorityEnd = text.size();
    for ( const auto delimiter : { QLatin1Char( '/' ), QLatin1Char( '?' ), QLatin1Char( '#' ) } ) {
        const auto found = text.indexOf( delimiter, authorityStart );
        if ( found >= 0 && found < authorityEnd ) {
            authorityEnd = found;
        }
    }
    const auto at = text.lastIndexOf( QLatin1Char( '@' ), authorityEnd - 1 );
    if ( at < authorityStart ) {
        return text;
    }
    return text.left( authorityStart ) + text.mid( at + 1 );
}
} // namespace

void AiConfiguration::saveToStorage( QSettings& settings ) const
{
    settings.beginGroup( QStringLiteral( "ai" ) );
    settings.setValue( QStringLiteral( "provider" ), providerKindId( settings_.kind ) );
    settings.setValue( QStringLiteral( "cloudBaseUrl" ), withoutUserInfo( settings_.cloudBaseUrl ) );
    settings.setValue( QStringLiteral( "cloudModel" ), settings_.cloudModel );
    settings.setValue( QStringLiteral( "localBaseUrl" ), withoutUserInfo( settings_.localBaseUrl ) );
    settings.setValue( QStringLiteral( "localProtocol" ), protocolId( settings_.localProtocol ) );
    settings.setValue( QStringLiteral( "localModel" ), settings_.localModel );
    settings.setValue( QStringLiteral( "localTools" ), settings_.localTools );
    settings.setValue( QStringLiteral( "localDecide" ), settings_.localDecide );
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
    settings.endGroup();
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
// The queues belong to the application thread: work asked for or finished on another thread is
// moved there, so the shared queues are never touched from two threads and every operation
// starts on the thread the credential store's jobs belong to.
struct SerializedAiKeyStore::State {
    using Operation = std::function<void( std::function<void()> finished )>;
    std::shared_ptr<AiKeyStore> inner;
    QHash<QString, std::deque<Operation>> queues;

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
        onApplicationThread( [ state, slot, operation ] {
            auto& queue = state->queues[ slot ];
            queue.push_back( operation );
            if ( queue.size() == 1 ) {
                runHead( state, slot );
            }
        } );
    }

    static void runHead( const std::shared_ptr<State>& state, const QString& slot )
    {
        const auto found = state->queues.find( slot );
        if ( found == state->queues.end() || found->empty() ) {
            return;
        }
        // A copy: the queue may change while the operation runs (it can finish at once).
        const auto operation = found->front();
        operation( [ state, slot ] {
            onApplicationThread( [ state, slot ] {
                auto& queue = state->queues[ slot ];
                queue.pop_front();
                if ( queue.empty() ) {
                    state->queues.remove( slot );
                    return;
                }
                runHead( state, slot );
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

std::unique_ptr<AiKeyStore> createSystemAiKeyStore()
{
    static const std::shared_ptr<AiKeyStore> shared
        = std::make_shared<SerializedAiKeyStore>( detail::createPlatformAiKeyStore() );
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

} // namespace cilogg::ai
