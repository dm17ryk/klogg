#pragma once

#include "aiask.h"
#include "ailocalsetup.h"
#include "aiprovider.h"
#include "aisettings.h"

#include <QDateTime>
#include <QElapsedTimer>
#include <QMap>
#include <QObject>

#include <memory>
#include <optional>

namespace cilogg::ai {

// The application's AI entry point (#261): whether AI is configured, the provider built from the
// saved settings and key, and the asks that run and are kept in the history. With the provider Off
// it never builds a provider and isEnabled() is false.
class AiService final : public QObject {
    Q_OBJECT
public:
    static AiService& instance();

    bool isEnabled() const;
    // "Anthropic API (model)", "<model> at <url> (...)", or empty when off.
    QString providerDescription() const;

    // Tests: use this provider instead of the configured one (nullptr restores the configuration).
    void setProviderOverride( std::shared_ptr<AiProvider> provider );
    // Tests: the key store used for the configured provider.
    void setKeyStore( std::unique_ptr<AiKeyStore> store );

    // The settings or key changed: the next ask builds a new provider.
    void reloadSettings();
    // Where Send would go now ("local|<url>|<protocol>|<model>", "cloud|...", or empty when
    // off); part of the preview digest.
    QString destination() const;
    // Preferences started / finished writing a key of a slot (AiKeyStore::slotFor). While a write
    // is pending no provider is built: an ask waits, so it never pairs a new endpoint with the
    // previous key. A failed write blocks asks with that slot until a later write succeeds.
    void beginKeyUpdate();
    void endKeyUpdate( const QString& slot, const QString& error = {} );

    // Records a running entry for the preview and sends it. Fails (empty id) when AI is off or
    // nothing is to be sent.
    QString startAsk( const AskPreview& preview, QString* error );
    // Natural-language search (#340): the same, for a preview built with kind "search". The
    // answer is stored as a proposal, compiled and tried on the sent lines; nothing is searched.
    QString startSearch( const AskPreview& preview, QString* error );
    bool cancel( const QString& id );
    bool isRunning( const QString& id ) const
    {
        return running_.contains( id );
    }

    AiHistory& history();

    // Embeddings (#351): their own endpoint and model, built like the chat provider (same key
    // handling); enabled when AI is on and an embedding model is set, or with an override.
    bool embeddingsEnabled() const;
    QString embeddingModel() const;
    // Where embeddings go ("local|<url>|<model>", or empty when off).
    QString embeddingDestination() const;
    // Tests: embed with this provider as `model` (nullptr restores the configuration).
    void setEmbeddingProviderOverride( std::shared_ptr<AiProvider> provider,
                                       const QString& model = QStringLiteral( "fake-embed" ) );
    using ProviderDone = std::function<void( std::shared_ptr<AiProvider> provider, QString error )>;
    void withEmbeddingProvider( ProviderDone done );

    // Local setup help (#311): what a detection found. It runs only when asked, also while AI is
    // off (it is how a local provider gets set up), and only one runs at a time.
    struct LocalSetup {
        enum class State { Idle, Running, Done };
        State state = State::Idle;
        DetectionResult detection;
        MachineInfo machine;
        std::vector<Recommendation> recommendations;
        QString catalogSource;
        QString catalogWarning;
        QDateTime finishedUtc;

        QVariantMap toVariantMap() const;
    };
    // Probes the known engines' default ports and a local endpoint address: the given one (the
    // address being edited in Preferences), else the configured one. False when a detection is
    // already running (it goes on; its result is the one reported).
    bool startLocalDetection( const QString& localEndpoint = {} );
    const LocalSetup& localSetup() const
    {
        return localSetup_;
    }
    // Tests: probe these targets instead, describe this machine, read this catalog file, and wait
    // this long for each probe.
    struct LocalDetectionOverrides {
        std::optional<std::vector<DetectTarget>> targets;
        std::optional<MachineInfo> machine;
        std::optional<QString> catalogPath;
        int probeTimeoutMs = LocalServerDetector::DefaultProbeTimeoutMs;
    };
    void setLocalDetectionOverrides( LocalDetectionOverrides overrides );

Q_SIGNALS:
    void historyChanged( const QString& id );
    void enabledChanged( bool enabled );
    void localSetupChanged();

private:
    AiService();
    void withProvider( ProviderDone done, bool embeddings = false );
    QString start( const AskPreview& preview, const QString& kind, QString* error );
    void finish( const QString& id, const ChatResult& result );
    // A search proposal's check, done off the GUI thread, is stored.
    void finishCheck( const QString& id, QVariantMap proposal, const QVariantMap& check );

    struct Pending {
        QElapsedTimer sent;    // started when the request goes to the provider
        QString sampleText;    // search: the sent lines the proposal is tried on
    };
    QMap<QString, Pending> pending_;

    std::shared_ptr<AiProvider> override_;
    std::shared_ptr<AiProvider> cached_;
    std::shared_ptr<AiProvider> embeddingOverride_;
    QString embeddingOverrideModel_;
    std::shared_ptr<AiProvider> embeddingCached_;
    std::shared_ptr<AiKeyStore> keys_;
    QMap<QString, Cancel> running_;
    quint64 generation_ = 0;
    int pendingKeyWrites_ = 0;
    std::vector<std::pair<bool, ProviderDone>> heldForKeys_; // embeddings?, callback
    QMap<QString, QString> failedKeySlots_; // slot -> store error

    std::vector<DetectTarget> localDetectTargets( const QString& localEndpoint ) const;
    LocalSetup localSetup_;
    LocalDetectionOverrides localOverrides_;
    std::unique_ptr<LocalServerDetector> detector_;
};

} // namespace cilogg::ai
