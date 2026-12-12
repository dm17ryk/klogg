#pragma once

#include "aiask.h"
#include "aiprovider.h"
#include "persistable.h"

#include <QByteArray>

namespace cilogg::ai {

// The provider choice, saved with the other application settings (group "ai"). Off by default.
class AiConfiguration final : public Persistable<AiConfiguration> {
public:
    const ProviderSettings& settings() const
    {
        return settings_;
    }
    void setSettings( const ProviderSettings& settings )
    {
        settings_ = settings;
    }
    // Ask AI (#261): redaction rules and the size cap of what is sent.
    const AskSettings& askSettings() const
    {
        return askSettings_;
    }
    void setAskSettings( const AskSettings& settings )
    {
        askSettings_ = settings;
    }

    // The key slots (AiKeyStore::slotFor) a key was stored for: names only, never a key. A slot
    // that is not listed has no key, so the credential store is not asked (no keychain or wallet
    // prompt for a local endpoint without a key).
    bool hasStoredKey( const QString& slot ) const
    {
        return credentialSlots_.contains( slot );
    }
    void setStoredKey( const QString& slot, bool stored );

    void saveToStorage( QSettings& settings ) const;
    void retrieveFromStorage( QSettings& settings );

    static const char* persistableName()
    {
        return "AiConfiguration";
    }

private:
    ProviderSettings settings_;
    AskSettings askSettings_;
    QStringList credentialSlots_;
};

// API keys in the OS credential store (Windows Credential Manager, macOS Keychain, Secret Service
// or KWallet) through QtKeychain, with this session's memory as the fallback when no store can be
// used. A key is never written to the settings file.
class AiKeyStore {
public:
    struct Status {
        QString error;
        bool sessionOnly = false; // kept in memory only, gone when CILogg exits
    };
    using ReadDone = std::function<void( std::optional<QByteArray> key, Status status )>;
    using Done = std::function<void( Status status )>;

    virtual ~AiKeyStore() = default;
    // slot: slotFor(), e.g. "local http://127.0.0.1:8000" or "cloud https://api.anthropic.com"
    virtual void read( const QString& slot, ReadDone done ) = 0;
    virtual void write( const QString& slot, const QByteArray& key, Done done ) = 0;
    virtual void remove( const QString& slot, Done done ) = 0;

    static QString serviceName( const QString& slot );
    // The key slot of a provider kind: the kind and the origin of its address in `settings`.
    static QString slotFor( const ProviderSettings& settings, ProviderKind kind );
    // The key slot of the embeddings endpoint (#351): the local slot of its address.
    static QString embeddingSlotFor( const ProviderSettings& settings );
};

class MemoryAiKeyStore final : public AiKeyStore {
public:
    ~MemoryAiKeyStore() override;
    void read( const QString& slot, ReadDone done ) override;
    void write( const QString& slot, const QByteArray& key, Done done ) override;
    void remove( const QString& slot, Done done ) override;

private:
    QMap<QString, QByteArray> keys_;
};

// Runs the operations on one slot one at a time, in the order they were asked for, across every
// handle that shares it: a key applied twice is never left at the older value because the first,
// slower write finished last, and a read after a write sees that write. Slots do not wait for
// each other.
class SerializedAiKeyStore final : public AiKeyStore {
public:
    explicit SerializedAiKeyStore( std::shared_ptr<AiKeyStore> inner );
    void read( const QString& slot, ReadDone done ) override;
    void write( const QString& slot, const QByteArray& key, Done done ) override;
    void remove( const QString& slot, Done done ) override;

private:
    struct State;
    std::shared_ptr<State> state_;
};

// The process-wide store of the platform, serialized per slot; every handle shares it. On Linux
// without a D-Bus session with a credential service (headless, containers) it keeps keys in
// memory for the session: the Secret Service and KWallet both need one.
std::unique_ptr<AiKeyStore> createSystemAiKeyStore();

namespace detail {
// The platform store behind createSystemAiKeyStore(): QtKeychain, or memory without it.
std::shared_ptr<AiKeyStore> createPlatformAiKeyStore();
// Whether this build talks to an OS credential store at all (QtKeychain was built).
bool platformHasCredentialStore();
} // namespace detail

// `text` without a user name or password in its authority (saved settings never keep them).
// Works on the text, so a URL that does not parse loses them too.
QString urlWithoutUserInfo( const QString& text );

// Builds the provider the settings describe, or returns nullptr with the reason.
std::unique_ptr<AiProvider> makeProvider( const ProviderSettings& settings, const QByteArray& key,
                                          QString* error );
// Builds the embeddings provider (#351) of the settings, or returns nullptr with the reason.
std::unique_ptr<AiProvider> makeEmbeddingProvider( const ProviderSettings& settings,
                                                   const QByteArray& key, QString* error );

} // namespace cilogg::ai
