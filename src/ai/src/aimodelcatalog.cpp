// The model catalog and the recommendation for this machine (#311). The catalog is configuration:
// a file next to the settings replaces the built-in list, so newer models need no CILogg release.
#include "ailocalsetup.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QUrl>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>

#include <algorithm>

#include "persistentinfo.h"

namespace cilogg::ai {

namespace {
constexpr double BytesPerGiB = 1024.0 * 1024.0 * 1024.0;
// macOS lets the GPU use about two thirds of the unified memory.
constexpr double UnifiedGpuShare = 0.65;
constexpr qint64 MaxCatalogBytes = 1024 * 1024;

// Best first. Sizes are the Q4_K_M weights; the GPU figure adds room for a working context.
constexpr auto BuiltInCatalog = R"json({
  "version": 1,
  "models": [
    {
      "id": "qwen3-30b-a3b",
      "name": "Qwen3 30B-A3B (mixture of experts, Q4_K_M)",
      "kind": "chat",
      "sizeGiB": 17.3, "gpuGiB": 20, "ramGiB": 24,
      "get": {
        "ollama": "ollama pull qwen3:30b",
        "llamacpp": "llama-server -hf Qwen/Qwen3-30B-A3B-GGUF:Q4_K_M"
      },
      "url": "https://huggingface.co/Qwen/Qwen3-30B-A3B-GGUF",
      "note": "Only 3B parameters are active per token, so it stays usable partly on the CPU; colibri tiers its experts across GPU, RAM and disk."
    },
    {
      "id": "qwen3-8b",
      "name": "Qwen3 8B (Q4_K_M)",
      "kind": "chat",
      "sizeGiB": 4.7, "gpuGiB": 6, "ramGiB": 12,
      "get": {
        "ollama": "ollama pull qwen3:8b",
        "llamacpp": "llama-server -hf Qwen/Qwen3-8B-GGUF:Q4_K_M"
      },
      "url": "https://huggingface.co/Qwen/Qwen3-8B-GGUF"
    },
    {
      "id": "qwen3-4b",
      "name": "Qwen3 4B (Q4_K_M)",
      "kind": "chat",
      "sizeGiB": 2.4, "gpuGiB": 3.5, "ramGiB": 8,
      "get": {
        "ollama": "ollama pull qwen3:4b",
        "llamacpp": "llama-server -hf Qwen/Qwen3-4B-GGUF:Q4_K_M"
      },
      "url": "https://huggingface.co/Qwen/Qwen3-4B-GGUF"
    },
    {
      "id": "qwen3-1.7b",
      "name": "Qwen3 1.7B (Q4_K_M)",
      "kind": "chat",
      "sizeGiB": 1.1, "gpuGiB": 2, "ramGiB": 4,
      "get": {
        "ollama": "ollama pull qwen3:1.7b",
        "llamacpp": "llama-server -hf Qwen/Qwen3-1.7B-GGUF:Q4_K_M"
      },
      "url": "https://huggingface.co/Qwen/Qwen3-1.7B-GGUF"
    },
    {
      "id": "nomic-embed-text-v1.5",
      "name": "nomic-embed-text v1.5 (embeddings)",
      "kind": "embedding",
      "sizeGiB": 0.3, "gpuGiB": 0.5, "ramGiB": 2,
      "get": {
        "ollama": "ollama pull nomic-embed-text",
        "llamacpp": "llama-server --embeddings -hf nomic-ai/nomic-embed-text-v1.5-GGUF:Q8_0"
      },
      "url": "https://huggingface.co/nomic-ai/nomic-embed-text-v1.5-GGUF",
      "note": "For similar-failure search (#266)."
    }
  ]
})json";

QString gib( double value )
{
    return QString::number( value, 'f', 1 );
}

bool fitsGpu( const CatalogModel& model, double gpuGiB )
{
    return model.gpuGiB > 0 && gpuGiB > 0 && model.gpuGiB <= gpuGiB;
}

bool fitsRam( const CatalogModel& model, double ramGiB )
{
    return model.ramGiB > 0 && ramGiB > 0 && model.ramGiB <= ramGiB;
}
} // namespace

std::optional<ModelCatalog> parseModelCatalog( const QByteArray& json, QString* error )
{
    const auto fail = [ error ]( const QString& reason ) {
        if ( error ) {
            *error = reason;
        }
        return std::nullopt;
    };
    QJsonParseError parseError{};
    const auto document = QJsonDocument::fromJson( json, &parseError );
    if ( !document.isObject() ) {
        return fail( parseError.error != QJsonParseError::NoError ? parseError.errorString()
                                                                   : QStringLiteral( "not a JSON object" ) );
    }
    const auto root = document.object();
    if ( root.value( QStringLiteral( "version" ) ).toInt() != ModelCatalog::FormatVersion ) {
        return fail( QStringLiteral( "version must be %1" ).arg( ModelCatalog::FormatVersion ) );
    }
    const auto models = root.value( QStringLiteral( "models" ) );
    if ( !models.isArray() || models.toArray().isEmpty() ) {
        return fail( QStringLiteral( "models must be a non-empty array" ) );
    }
    ModelCatalog catalog;
    QStringList ids;
    for ( const auto& entry : models.toArray() ) {
        const auto object = entry.toObject();
        CatalogModel model;
        model.id = object.value( QStringLiteral( "id" ) ).toString().trimmed();
        model.name = object.value( QStringLiteral( "name" ) ).toString().trimmed();
        const auto kind = object.value( QStringLiteral( "kind" ) ).toString();
        if ( model.id.isEmpty() || model.name.isEmpty() ) {
            return fail( QStringLiteral( "every model needs an id and a name" ) );
        }
        if ( ids.contains( model.id ) ) {
            return fail( QStringLiteral( "model %1 is listed twice" ).arg( model.id ) );
        }
        if ( kind != QLatin1String( "chat" ) && kind != QLatin1String( "embedding" ) ) {
            return fail( QStringLiteral( "model %1: kind must be chat or embedding" ).arg( model.id ) );
        }
        model.embedding = kind == QLatin1String( "embedding" );
        // Every size is a JSON number: a missing or mistyped one must not quietly become 0
        // (gpuGiB 0 would mean "not meant for the GPU").
        for ( const auto* key : { "sizeGiB", "gpuGiB", "ramGiB" } ) {
            if ( !object.value( QLatin1String( key ) ).isDouble() ) {
                return fail( QStringLiteral( "model %1: %2 must be a number" ).arg( model.id, QLatin1String( key ) ) );
            }
        }
        model.sizeGiB = object.value( QStringLiteral( "sizeGiB" ) ).toDouble();
        model.gpuGiB = object.value( QStringLiteral( "gpuGiB" ) ).toDouble();
        model.ramGiB = object.value( QStringLiteral( "ramGiB" ) ).toDouble();
        if ( model.sizeGiB <= 0 || model.ramGiB <= 0 || model.gpuGiB < 0 ) {
            return fail( QStringLiteral( "model %1: sizeGiB and ramGiB must be positive, gpuGiB not "
                                         "negative" )
                             .arg( model.id ) );
        }
        const auto get = object.value( QStringLiteral( "get" ) ).toObject();
        for ( auto it = get.begin(); it != get.end(); ++it ) {
            if ( it.value().isString() && !it.value().toString().trimmed().isEmpty() ) {
                model.get.insert( it.key(), it.value().toString().trimmed() );
            }
        }
        // A recommendation says how to get the model.
        if ( model.get.isEmpty() ) {
            return fail( QStringLiteral( "model %1: get needs at least one command" ).arg( model.id ) );
        }
        const auto url = QUrl( object.value( QStringLiteral( "url" ) ).toString() );
        // Shown as a link: only web pages.
        if ( url.isValid() && ( url.scheme() == QLatin1String( "https" )
                                || url.scheme() == QLatin1String( "http" ) ) ) {
            model.url = url.toString();
        }
        model.note = object.value( QStringLiteral( "note" ) ).toString().trimmed();
        ids.append( model.id );
        catalog.models.push_back( model );
    }
    return catalog;
}

const ModelCatalog& builtInModelCatalog()
{
    static const ModelCatalog catalog = [] {
        QString error;
        auto parsed = parseModelCatalog( QByteArray( BuiltInCatalog ), &error );
        Q_ASSERT_X( parsed, "builtInModelCatalog", qPrintable( error ) );
        auto result = parsed.value_or( ModelCatalog{} );
        result.source = QStringLiteral( "built-in" );
        return result;
    }();
    return catalog;
}

QString defaultModelCatalogPath()
{
    const auto settingsFile = PersistentInfo::getSettings( app_settings{} ).fileName();
    return QFileInfo( settingsFile ).absoluteDir().filePath( QStringLiteral( "ai_model_catalog.json" ) );
}

ModelCatalog loadModelCatalog( const QString& path, QString* warning )
{
    if ( path.isEmpty() || !QFileInfo::exists( path ) ) {
        return builtInModelCatalog();
    }
    const auto useBuiltIn = [ &path, warning ]( const QString& reason ) {
        if ( warning ) {
            *warning = QStringLiteral( "%1 was not used (%2); the built-in catalog applies." )
                           .arg( QDir::toNativeSeparators( path ), reason );
        }
        return builtInModelCatalog();
    };
    QFile file( path );
    if ( !file.open( QIODevice::ReadOnly ) ) {
        return useBuiltIn( file.errorString() );
    }
    if ( file.size() > MaxCatalogBytes ) {
        return useBuiltIn( QStringLiteral( "larger than 1 MB" ) );
    }
    QString error;
    auto catalog = parseModelCatalog( file.read( MaxCatalogBytes + 1 ), &error );
    if ( !catalog ) {
        return useBuiltIn( error );
    }
    catalog->source = path;
    return *catalog;
}

QString fitId( Recommendation::Fit fit )
{
    switch ( fit ) {
    case Recommendation::Fit::Gpu:
        return QStringLiteral( "gpu" );
    case Recommendation::Fit::Offload:
        return QStringLiteral( "offload" );
    case Recommendation::Fit::Cpu:
        break;
    }
    return QStringLiteral( "cpu" );
}

QVariantMap Recommendation::toVariantMap() const
{
    QVariantMap get;
    for ( auto it = model.get.cbegin(); it != model.get.cend(); ++it ) {
        get.insert( it.key(), it.value() );
    }
    return { { "id", model.id },
             { "name", model.name },
             { "kind", model.embedding ? QStringLiteral( "embedding" ) : QStringLiteral( "chat" ) },
             { "sizeGiB", model.sizeGiB },
             { "fit", fitId( fit ) },
             { "reason", reason },
             { "get", get },
             { "url", model.url },
             { "note", model.note } };
}

std::vector<Recommendation> recommendModels( const ModelCatalog& catalog,
                                             const MachineInfo& machine )
{
    const auto ramGiB = static_cast<double>( machine.ramBytes ) / BytesPerGiB;
    const auto gpuGiB = machine.unifiedMemory
                            ? ramGiB * UnifiedGpuShare
                            : static_cast<double>( machine.gpuMemoryBytes ) / BytesPerGiB;
    const auto onGpu = [ & ]( const CatalogModel& model ) {
        Recommendation recommendation;
        recommendation.model = model;
        recommendation.fit = Recommendation::Fit::Gpu;
        recommendation.reason
            = machine.unifiedMemory
                  ? QStringLiteral( "Runs on the GPU in unified memory (needs %1 GB, %2 GB usable)." )
                        .arg( gib( model.gpuGiB ), gib( gpuGiB ) )
                  : QStringLiteral( "Runs wholly on the GPU (needs %1 GB of GPU memory, %2 GB found)." )
                        .arg( gib( model.gpuGiB ), gib( gpuGiB ) );
        return recommendation;
    };
    const auto inRam = [ & ]( const CatalogModel& model ) {
        Recommendation recommendation;
        recommendation.model = model;
        // Partly on the GPU only for a model meant for it (gpuGiB 0: CPU only).
        if ( gpuGiB > 0 && !machine.unifiedMemory && model.gpuGiB > 0 ) {
            recommendation.fit = Recommendation::Fit::Offload;
            recommendation.reason
                = QStringLiteral( "Too large for the GPU's %1 GB: part runs on the GPU, the rest on "
                                  "the CPU (needs %2 GB of RAM, %3 GB found)." )
                      .arg( gib( gpuGiB ), gib( model.ramGiB ), gib( ramGiB ) );
        }
        else {
            recommendation.fit = Recommendation::Fit::Cpu;
            recommendation.reason = QStringLiteral( "Runs on the CPU (needs %1 GB of RAM, %2 GB found)." )
                                        .arg( gib( model.ramGiB ), gib( ramGiB ) );
        }
        return recommendation;
    };

    std::vector<Recommendation> result;
    const CatalogModel* gpuPick = nullptr;
    for ( const auto& model : catalog.models ) {
        if ( !model.embedding && fitsGpu( model, gpuGiB ) ) {
            gpuPick = &model;
            result.push_back( onGpu( model ) );
            break;
        }
    }
    constexpr int MaxLargerModels = 2;
    int larger = 0;
    for ( const auto& model : catalog.models ) {
        if ( larger == MaxLargerModels ) {
            break;
        }
        if ( model.embedding || &model == gpuPick || fitsGpu( model, gpuGiB )
             || !fitsRam( model, ramGiB ) || ( gpuPick && model.sizeGiB <= gpuPick->sizeGiB ) ) {
            continue;
        }
        result.push_back( inRam( model ) );
        ++larger;
    }
    for ( const auto& model : catalog.models ) {
        if ( !model.embedding ) {
            continue;
        }
        if ( fitsGpu( model, gpuGiB ) ) {
            result.push_back( onGpu( model ) );
            break;
        }
        if ( fitsRam( model, ramGiB ) ) {
            result.push_back( inRam( model ) );
            break;
        }
    }
    return result;
}

} // namespace cilogg::ai
