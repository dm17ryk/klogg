#include "aisettings.h"

#include "aihttpprovider.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSettings>

#include <algorithm>

namespace cilogg::ai {

namespace {
// A URL with a user name or password is refused as an endpoint, but it must not reach the
// settings file either: the credentials are dropped when saving.
QString withoutUserInfo( const QString& text )
{
    const QUrl url( text.trimmed() );
    if ( !url.isValid() || url.userInfo().isEmpty() ) {
        return text;
    }
    return url.adjusted( QUrl::RemoveUserInfo ).toString();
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

#ifndef CILOGG_HAVE_QTKEYCHAIN
namespace {
// Without QtKeychain every store of the process shares one in-memory store, so a key kept "until
// CILogg exits" outlives the preferences dialog that stored it (Codex review of #275).
class SessionAiKeyStore final : public AiKeyStore {
public:
    void read( const QString& slot, ReadDone done ) override
    {
        shared().read( slot, std::move( done ) );
    }
    void write( const QString& slot, const QByteArray& key, Done done ) override
    {
        shared().write( slot, key, std::move( done ) );
    }
    void remove( const QString& slot, Done done ) override
    {
        shared().remove( slot, std::move( done ) );
    }

private:
    static MemoryAiKeyStore& shared()
    {
        static MemoryAiKeyStore store;
        return store;
    }
};
} // namespace

std::unique_ptr<AiKeyStore> createSystemAiKeyStore()
{
    return std::make_unique<SessionAiKeyStore>();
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
