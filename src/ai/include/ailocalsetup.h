#pragma once

// Local setup help (#311, part of #263): find a model server already running on this PC, show the
// models it serves, measure how fast it answers and recommend a model for the machine. Nothing here
// runs in the background: detection starts only when the user (or a command) asks for it, and it
// only ever connects to loopback addresses.

#include "aiprovider.h"

#include <QMap>
#include <QString>
#include <QStringList>
#include <QUrl>
#include <QVariantMap>

#include <functional>
#include <memory>
#include <optional>
#include <vector>

class QNetworkAccessManager;

namespace cilogg::ai {

// --- Engines ---------------------------------------------------------------------------------

struct LocalEngine {
    QString id;   // "colibri", "llamacpp", "ollama", "lmstudio"
    QString name; // shown to the user
    quint16 port = 0; // the engine's default port
    QString setupUrl;
};

// The engines CILogg looks for, in the order they are probed and listed.
const std::vector<LocalEngine>& knownLocalEngines();
const LocalEngine* findLocalEngine( const QString& id );

// --- What a server serves --------------------------------------------------------------------

struct LocalModel {
    QString id;
    QString details;        // "8.2B Q4_K_M" when the engine says, else empty
    bool embedding = false; // an embedding model: never offered for chat

    bool operator==( const LocalModel& other ) const
    {
        return id == other.id && details == other.details && embedding == other.embedding;
    }
};

struct DetectedServer {
    QString engineId;        // a LocalEngine id
    bool identified = false; // false: only the default port says which engine it is
    QString baseUrl;         // "http://127.0.0.1:11434"
    Protocol protocol = Protocol::OpenAi;
    QString version;         // when the engine reports it
    std::vector<LocalModel> models;
    bool decide = false;     // serves typed decisions (/v1/systemone)
    qint64 responseMs = -1;  // time of the model list request

    // The model to preselect: the first chat model, or empty.
    QString suggestedModel() const;
    QVariantMap toVariantMap() const;
};

// Reply parsers, kept free of networking so tests can feed them bytes.
namespace detect {
struct OpenAiModels {
    std::vector<LocalModel> models;
    QStringList owners; // the owned_by values, which hint at the engine
};
// GET /v1/models; nullopt when the body is not an OpenAI model list.
std::optional<OpenAiModels> parseOpenAiModels( const QByteArray& body );
// GET /api/version (Ollama); nullopt when the body has no version.
std::optional<QString> parseOllamaVersion( const QByteArray& body );
// GET /api/tags (Ollama): the models with their size and quantization.
std::vector<LocalModel> parseOllamaTags( const QByteArray& body );
// GET /api/v0/models (LM Studio): the models with their type; nullopt when not that shape.
std::optional<std::vector<LocalModel>> parseLmStudioModels( const QByteArray& body );
// GET /props (llama.cpp llama-server): true when the body is llama-server's properties; the build
// goes to *version when given.
bool parseLlamaCppProps( const QByteArray& body, QString* version );
// True for a model id that names an embedding model ("nomic-embed-text", "bge-m3", ...).
bool looksLikeEmbeddingModel( const QString& id );
// Details from another list (Ollama tags, LM Studio models) merged into the OpenAI list by id.
std::vector<LocalModel> mergeModels( std::vector<LocalModel> models,
                                     const std::vector<LocalModel>& extra );
} // namespace detect

// --- Detection -------------------------------------------------------------------------------

struct DetectTarget {
    QString engineId; // the engine expected on this address (its default port)
    QUrl baseUrl;
};

// 127.0.0.1 on each known engine's default port.
std::vector<DetectTarget> defaultDetectTargets();

// The targets plus the local endpoint address when it is loopback and none of them already probes
// that exact base URL (scheme, host, port and path; "localhost" and 127.0.0.1 count as the same
// host).
std::vector<DetectTarget> withLocalEndpoint( std::vector<DetectTarget> targets,
                                             const QString& localEndpoint );

struct DetectionResult {
    // Something listens at the address but gives no model list: no answer in time, another kind
    // of server (HTTP 404, a web page), or a broken reply. A refused connection is not listed.
    struct Unanswered {
        QString baseUrl;
        QString reason;
    };
    std::vector<DetectedServer> servers;
    std::vector<Unanswered> unanswered;
    QStringList skipped; // targets refused before probing (not loopback)
    qint64 elapsedMs = 0;
    bool cancelled = false;
};

// Probes the targets at once over loopback, without a proxy and without following redirects.
// Each target gets GET /v1/models; a target that answers with a model list is then identified:
// Ollama (/api/version, /api/tags), LM Studio (/api/v0/models), llama.cpp (/props), and colibri
// (POST /v1/systemone with an empty body, only for a server none of the others claimed).
class LocalServerDetector {
public:
    static constexpr int DefaultProbeTimeoutMs = 2500;
    static constexpr qint64 MaxReplyBytes = 1024 * 1024;

    explicit LocalServerDetector( int probeTimeoutMs = DefaultProbeTimeoutMs );
    ~LocalServerDetector();
    LocalServerDetector( const LocalServerDetector& ) = delete;
    LocalServerDetector& operator=( const LocalServerDetector& ) = delete;

    using Done = std::function<void( const DetectionResult& )>;
    // Done runs once, on this thread, when every target has answered, failed or timed out, unless
    // the detector is destroyed first. The returned function cancels: done then reports
    // cancelled with what was found so far.
    Cancel detect( const std::vector<DetectTarget>& targets, Done done );

private:
    struct Run;
    int probeTimeoutMs_;
    std::shared_ptr<bool> alive_ = std::make_shared<bool>( true );
    std::unique_ptr<QNetworkAccessManager> network_;
};

// --- The machine -----------------------------------------------------------------------------

struct MachineInfo {
    quint64 ramBytes = 0;
    quint64 gpuMemoryBytes = 0; // dedicated GPU memory; 0 when unknown or none
    QString gpuName;
    bool unifiedMemory = false; // the GPU uses the RAM (Apple silicon)

    QVariantMap toVariantMap() const;
};

// RAM and the GPU with the most dedicated memory (DXGI on Windows, sysfs on Linux for GPUs that
// report it, unified memory on Apple silicon).
MachineInfo detectMachine();

// --- Model catalog and recommendation --------------------------------------------------------

struct CatalogModel {
    QString id;
    QString name;
    bool embedding = false;
    double sizeGiB = 0;  // the weights to download
    double gpuGiB = 0;   // GPU memory to run fully on the GPU; 0: not meant for that
    double ramGiB = 0;   // RAM to run partly or wholly on the CPU
    QMap<QString, QString> get; // engine id -> how to get the model ("ollama pull qwen3:4b")
    QString url;         // the model's page
    QString note;
};

struct ModelCatalog {
    static constexpr int FormatVersion = 1;
    QString source; // "built-in" or the file it came from
    std::vector<CatalogModel> models; // best first
};

// The catalog JSON: {"version":1,"models":[{"id","name","kind":"chat"|"embedding","sizeGiB",
// "gpuGiB","ramGiB","get":{"ollama":"..."},"url","note"}]}. Returns nullopt with *error set
// when the file is not a valid catalog.
std::optional<ModelCatalog> parseModelCatalog( const QByteArray& json, QString* error );
const ModelCatalog& builtInModelCatalog();
// The file ai_model_catalog.json next to the application settings when it is a valid catalog,
// else the built-in one (*warning says why a file present was not used).
ModelCatalog loadModelCatalog( const QString& path, QString* warning );
QString defaultModelCatalogPath();

struct Recommendation {
    enum class Fit { Gpu, Offload, Cpu };
    CatalogModel model;
    Fit fit = Fit::Cpu;
    QString reason;

    QVariantMap toVariantMap() const;
};

// Picks from the catalog (best first): the best chat model that fits wholly in GPU memory, up to
// two larger chat models that fit in RAM (partly on the GPU when there is one), and the best
// embedding model that fits. Empty when nothing fits.
std::vector<Recommendation> recommendModels( const ModelCatalog& catalog,
                                             const MachineInfo& machine );

QString fitId( Recommendation::Fit fit );

// --- Speed test ------------------------------------------------------------------------------

// The prompt of the connection test: short, but long enough to measure the output speed.
ChatRequest speedTestRequest();
// "Connected in 1.3 s, about 31 tokens/s." (the speed only when the server reports enough output
// tokens to measure).
QString speedSummary( qint64 elapsedMs, const Usage& usage );

} // namespace cilogg::ai
