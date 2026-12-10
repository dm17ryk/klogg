#pragma once

// AI provider layer (#263 step 1, epic #264): one interface for a cloud model (Anthropic API) and a
// local endpoint (colibri `coli serve`, llama.cpp `llama-server`, Ollama, LM Studio). Nothing here
// runs unless the user picks a provider; the default is Off and core CILogg never calls it.

#include <QMap>
#include <QString>
#include <QStringList>
#include <QUrl>

#include <functional>
#include <memory>
#include <optional>
#include <vector>

namespace cilogg::ai {

enum class ProviderKind { Off, Cloud, LocalEndpoint };
enum class Protocol { Anthropic, OpenAi };

QString providerKindId( ProviderKind kind );
std::optional<ProviderKind> providerKindFromId( const QString& id );
QString protocolId( Protocol protocol );
std::optional<Protocol> protocolFromId( const QString& id );

// What a provider can do. chat: free-text answers. tools: tool calling (used by a later local
// agent mode). decide: typed decisions with a probability per option answered natively (colibri
// /v1/systemone); without it decide() falls back to a prompt that asks for JSON.
struct Capabilities {
    bool chat = false;
    bool tools = false;
    bool decide = false;

    bool operator==( const Capabilities& other ) const
    {
        return chat == other.chat && tools == other.tools && decide == other.decide;
    }
};

// The persisted provider choice. Keys are never part of it: they live in the OS credential store
// (AiKeyStore).
struct ProviderSettings {
    static constexpr int DefaultTimeoutSeconds = 120;
    static constexpr int MinTimeoutSeconds = 5;
    static constexpr int MaxTimeoutSeconds = 3600;
    static constexpr int DefaultMaxOutputTokens = 16000;

    ProviderKind kind = ProviderKind::Off;

    QString cloudBaseUrl = QStringLiteral( "https://api.anthropic.com" );
    QString cloudModel = QStringLiteral( "claude-opus-5-5" );

    QString localBaseUrl = QStringLiteral( "http://127.0.0.1:8000" );
    Protocol localProtocol = Protocol::OpenAi;
    QString localModel;
    bool localTools = false;  // the engine supports tool calling
    bool localDecide = false; // the engine serves /v1/systemone (colibri)

    // Semantic search (#351): the embedding model (empty: the feature is off) and its endpoint, an
    // OpenAI-compatible /v1/embeddings (empty: the local endpoint address). It uses the key slot
    // of its address, and private mode applies to it as to every provider.
    QString embeddingModel;
    QString embeddingBaseUrl;

    int timeoutSeconds = DefaultTimeoutSeconds;
    int maxOutputTokens = DefaultMaxOutputTokens;

    // Private mode: nothing may leave this PC. Every provider whose URL is not a loopback address
    // is refused, the cloud provider included.
    bool privateMode = true;

    bool operator==( const ProviderSettings& other ) const;
    bool operator!=( const ProviderSettings& other ) const
    {
        return !( *this == other );
    }
};

// The endpoint a configured provider talks to, after validation.
struct ResolvedEndpoint {
    QUrl baseUrl; // without a trailing /v1
    Protocol protocol = Protocol::Anthropic;
    QString model;
    Capabilities capabilities;
    bool cloud = false;
    bool loopback = false;
};

// Checks the settings and returns the endpoint, or a user-readable reason why the provider cannot
// be used (Off, bad URL, non-loopback URL in private mode, missing model, ...).
struct Validation {
    std::optional<ResolvedEndpoint> endpoint;
    QString error;
};
Validation validate( const ProviderSettings& settings );

// The embeddings endpoint (#351): OpenAI protocol, the embedding model, the embedding address or
// else the local endpoint address. Fails when the provider is Off, no embedding model is set, or
// private mode refuses the address.
Validation validateEmbeddings( const ProviderSettings& settings );
// The address validateEmbeddings() uses, as typed (trimmed).
QString embeddingAddress( const ProviderSettings& settings );

// True for localhost, 127.0.0.0/8 and ::1. Names are never resolved: a host name other than
// "localhost" is not loopback.
bool isLoopbackUrl( const QUrl& url );

// "http://h:1/v1/" and "http://h:1" both become "http://h:1"; path below /v1 is appended per call.
QUrl normalizedBaseUrl( const QUrl& url );

// --- Requests and results -------------------------------------------------------------------

struct ChatMessage {
    enum class Role { User, Assistant };
    Role role = Role::User;
    QString text;
};

struct ChatRequest {
    QString system;
    std::vector<ChatMessage> messages;
    int maxOutputTokens = 0; // 0: the provider setting
};

struct Usage {
    int inputTokens = -1;
    int outputTokens = -1;
};

struct ChatResult {
    bool ok = false;
    QString text;
    QString error;
    QString model;
    QString stopReason;
    Usage usage;
};

// A typed decision (colibri System One shape): yes/no or one of a set of labels.
struct DecideQuestion {
    enum class Type { YesNo, Choice };
    QString id;
    Type type = Type::Choice;
    QString instructions;
    QStringList options; // Choice only
};

struct DecideRequest {
    QString state; // the document the questions are about
    std::vector<DecideQuestion> questions;
};

struct DecideAnswer {
    QString id;
    QString choice;                     // Choice: the most likely label
    QMap<QString, double> probabilities; // Choice: per label
    double yes = -1.0;                  // YesNo: probability of yes
    double confidence = -1.0;           // -1 when the provider gives none
};

struct DecideResult {
    bool ok = false;
    bool native = false; // answered by the engine's decision endpoint, not a prompt
    QString error;
    std::vector<DecideAnswer> answers;
};

// Embeddings (#351): one vector per input, in input order.
struct EmbedRequest {
    QStringList inputs;
};

struct EmbedResult {
    bool ok = false;
    QString error;
    QString model;
    std::vector<std::vector<float>> vectors;
    int inputTokens = -1;
};

using ChatDone = std::function<void( const ChatResult& )>;
using DecideDone = std::function<void( const DecideResult& )>;
using EmbedDone = std::function<void( const EmbedResult& )>;
// Cancels a running call; its callback then reports the error "Cancelled.". Safe to call after the
// call finished.
using Cancel = std::function<void()>;

class AiProvider {
public:
    virtual ~AiProvider() = default;

    virtual QString displayName() const = 0;
    virtual Capabilities capabilities() const = 0;
    // True when requests stay on this PC.
    virtual bool isLocal() const = 0;

    // The callback runs exactly once, on the thread that owns the provider, unless the provider
    // is destroyed first.
    virtual Cancel chat( const ChatRequest& request, ChatDone done ) = 0;

    // Native when capabilities().decide, else a prompt asking for JSON through chat().
    virtual Cancel decide( const DecideRequest& request, DecideDone done );

    // Embeddings (#351). The default answers, on the next event loop turn, that the provider has
    // none.
    virtual Cancel embed( const EmbedRequest& request, EmbedDone done );

protected:
    Cancel decideByPrompt( const DecideRequest& request, DecideDone done );
};

// The prompt fallback for decide(), exposed for tests.
ChatRequest decidePrompt( const DecideRequest& request );
DecideResult parseDecideAnswer( const DecideRequest& request, const QString& modelText );

} // namespace cilogg::ai
