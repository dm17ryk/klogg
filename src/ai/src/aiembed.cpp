#include "aiembed.h"

#include <QCryptographicHash>
#include <QDataStream>
#include <QFile>
#include <QRegularExpression>
#include <QSaveFile>

#include <algorithm>
#include <cmath>

namespace cilogg::ai {

QString normalizeForEmbedding( const QString& line )
{
    // Order matters: 0x-prefixed and long hex runs (addresses, MACs, hashes) first, then digits,
    // which also turns times and dates into "#:#:#" and "#-#-#".
    static const QRegularExpression prefixedHex( QStringLiteral( "0[xX][0-9a-fA-F]+" ) );
    static const QRegularExpression hexRun(
        QStringLiteral( "\\b(?=[0-9a-fA-F]*[0-9])[0-9a-fA-F]{6,}\\b" ) );
    static const QRegularExpression digits( QStringLiteral( "\\d+" ) );
    static const QRegularExpression spaces( QStringLiteral( "\\s+" ) );
    auto shape = line;
    shape.replace( prefixedHex, QStringLiteral( "#" ) );
    shape.replace( hexRun, QStringLiteral( "#" ) );
    shape.replace( digits, QStringLiteral( "#" ) );
    shape.replace( spaces, QStringLiteral( " " ) );
    return shape.trimmed().toLower();
}

EmbeddingPrefixes embeddingPrefixes( const QString& model )
{
    const auto id = model.toLower();
    if ( id.contains( QLatin1String( "nomic-embed" ) ) ) {
        return { QStringLiteral( "search_query: " ), QStringLiteral( "search_document: " ) };
    }
    if ( id.contains( QLatin1String( "e5-" ) ) || id.startsWith( QLatin1String( "e5" ) ) ) {
        return { QStringLiteral( "query: " ), QStringLiteral( "passage: " ) };
    }
    return {};
}

LineGrouper::LineGrouper( int maxGroups )
    : maxGroups_( std::max( 1, maxGroups ) )
{
}

void LineGrouper::add( quint64 lineNumber, const QString& text )
{
    const auto shape = normalizeForEmbedding( text );
    if ( shape.isEmpty() ) {
        return; // an empty line says nothing
    }
    const auto found = byShape_.constFind( shape );
    if ( found != byShape_.constEnd() ) {
        groups_[ static_cast<size_t>( found.value() ) ].lines.push_back( lineNumber );
        ++groupedLines_;
        return;
    }
    if ( static_cast<int>( groups_.size() ) >= maxGroups_ ) {
        ++skippedLines_;
        return;
    }
    byShape_.insert( shape, static_cast<int>( groups_.size() ) );
    groups_.push_back( { text.trimmed().left( MaxTextChars ), { lineNumber } } );
    ++groupedLines_;
}

std::vector<LineGroup> LineGrouper::take()
{
    byShape_.clear();
    return std::move( groups_ );
}

QuantizedVector quantize( const std::vector<float>& vector )
{
    QuantizedVector result;
    double norm = 0.0;
    float largest = 0.0f;
    for ( const auto value : vector ) {
        norm += static_cast<double>( value ) * value;
        largest = std::max( largest, std::abs( value ) );
    }
    if ( vector.empty() || norm <= 0.0 || !std::isfinite( norm ) ) {
        return result;
    }
    norm = std::sqrt( norm );
    // The unit vector's largest component maps to 127.
    const auto unitLargest = static_cast<double>( largest ) / norm;
    result.scale = static_cast<float>( unitLargest / 127.0 );
    result.values.reserve( vector.size() );
    for ( const auto value : vector ) {
        const auto unit = static_cast<double>( value ) / norm;
        result.values.push_back( static_cast<qint8>(
            std::clamp( std::lround( unit / static_cast<double>( result.scale ) ), -127L, 127L ) ) );
    }
    return result;
}

namespace {
constexpr quint32 Magic = 0x43495658; // "CIVX"
constexpr quint32 FormatVersion = 1;
constexpr int MaxDimension = 16384;
constexpr quint32 MaxEntries = 10000000;

void setError( QString* error, const QString& reason )
{
    if ( error ) {
        *error = reason;
    }
}
} // namespace

QString vectorIndexFileName( const QString& sourcePath )
{
    const auto digest = QCryptographicHash::hash( sourcePath.toUtf8(), QCryptographicHash::Sha1 );
    return QString::fromLatin1( digest.toHex() ) + QStringLiteral( ".vidx" );
}

bool writeVectorIndex( const QString& path, const VectorIndex& index, QString* error )
{
    QSaveFile file( path );
    if ( !file.open( QIODevice::WriteOnly ) ) {
        setError( error, QStringLiteral( "Cannot write %1: %2" ).arg( path, file.errorString() ) );
        return false;
    }
    QDataStream out( &file );
    out.setVersion( QDataStream::Qt_5_15 );
    out << Magic << FormatVersion << index.model << qint32( index.dimension ) << index.sourcePath
        << index.fileKey << quint64( index.totalLines ) << quint64( index.groupedLines )
        << index.partial << index.partialNote << index.builtUtc << qint64( index.buildMs )
        << quint32( index.entries.size() );
    for ( const auto& entry : index.entries ) {
        out << entry.text << entry.vector.scale;
        out.writeRawData( reinterpret_cast<const char*>( entry.vector.values.data() ),
                          static_cast<int>( entry.vector.values.size() ) );
        out << quint32( entry.lines.size() );
        for ( const auto line : entry.lines ) {
            out << quint64( line );
        }
    }
    if ( out.status() != QDataStream::Ok || !file.commit() ) {
        setError( error, QStringLiteral( "Cannot write %1: %2" ).arg( path, file.errorString() ) );
        return false;
    }
    return true;
}

std::optional<VectorIndex> readVectorIndex( const QString& path, QString* error )
{
    QFile file( path );
    if ( !file.open( QIODevice::ReadOnly ) ) {
        setError( error, QStringLiteral( "No vector index." ) );
        return std::nullopt;
    }
    QDataStream in( &file );
    in.setVersion( QDataStream::Qt_5_15 );
    const auto damaged = [ error ]() -> std::optional<VectorIndex> {
        setError( error, QStringLiteral( "The vector index file is damaged." ) );
        return std::nullopt;
    };
    quint32 magic = 0;
    quint32 version = 0;
    in >> magic >> version;
    if ( in.status() != QDataStream::Ok || magic != Magic ) {
        return damaged();
    }
    if ( version != FormatVersion ) {
        setError( error, QStringLiteral( "The vector index has another format version." ) );
        return std::nullopt;
    }
    VectorIndex index;
    qint32 dimension = 0;
    quint64 totalLines = 0;
    quint64 groupedLines = 0;
    qint64 buildMs = -1;
    quint32 count = 0;
    in >> index.model >> dimension >> index.sourcePath >> index.fileKey >> totalLines
        >> groupedLines >> index.partial >> index.partialNote >> index.builtUtc >> buildMs >> count;
    if ( in.status() != QDataStream::Ok || dimension <= 0 || dimension > MaxDimension
         || count > MaxEntries ) {
        return damaged();
    }
    index.dimension = dimension;
    index.totalLines = totalLines;
    index.groupedLines = groupedLines;
    index.buildMs = buildMs;
    index.entries.reserve( count );
    for ( quint32 i = 0; i < count; ++i ) {
        VectorEntry entry;
        in >> entry.text >> entry.vector.scale;
        entry.vector.values.resize( static_cast<size_t>( dimension ) );
        if ( in.readRawData( reinterpret_cast<char*>( entry.vector.values.data() ), dimension )
             != dimension ) {
            return damaged();
        }
        quint32 lineCount = 0;
        in >> lineCount;
        if ( in.status() != QDataStream::Ok || lineCount > totalLines ) {
            return damaged();
        }
        entry.lines.resize( lineCount );
        for ( auto& line : entry.lines ) {
            quint64 value = 0;
            in >> value;
            line = value;
        }
        if ( in.status() != QDataStream::Ok ) {
            return damaged();
        }
        index.entries.push_back( std::move( entry ) );
    }
    return index;
}

std::vector<SimilarHit> rankSimilar( const VectorIndex& index, const std::vector<float>& query,
                                     int limit, float minScore )
{
    std::vector<SimilarHit> hits;
    if ( limit <= 0 || static_cast<int>( query.size() ) != index.dimension ) {
        return hits;
    }
    double norm = 0.0;
    for ( const auto value : query ) {
        norm += static_cast<double>( value ) * value;
    }
    if ( norm <= 0.0 || !std::isfinite( norm ) ) {
        return hits;
    }
    const auto inverse = static_cast<float>( 1.0 / std::sqrt( norm ) );
    std::vector<float> unit( query.size() );
    std::transform( query.begin(), query.end(), unit.begin(),
                    [ inverse ]( float value ) { return value * inverse; } );
    hits.reserve( index.entries.size() );
    for ( size_t i = 0; i < index.entries.size(); ++i ) {
        const auto& vector = index.entries[ i ].vector;
        if ( vector.values.size() != unit.size() ) {
            continue;
        }
        float dot = 0.0f;
        for ( size_t d = 0; d < unit.size(); ++d ) {
            dot += static_cast<float>( vector.values[ d ] ) * unit[ d ];
        }
        const auto score = dot * vector.scale;
        if ( score >= minScore ) {
            hits.push_back( { static_cast<int>( i ), score } );
        }
    }
    const auto keep = std::min( hits.size(), static_cast<size_t>( limit ) );
    std::partial_sort( hits.begin(), hits.begin() + static_cast<std::ptrdiff_t>( keep ), hits.end(),
                       []( const SimilarHit& a, const SimilarHit& b ) {
                           return a.score != b.score ? a.score > b.score : a.entry < b.entry;
                       } );
    hits.resize( keep );
    return hits;
}

QVariantMap hitToVariantMap( const VectorIndex& index, const SimilarHit& hit, int maxLines )
{
    const auto& entry = index.entries[ static_cast<size_t>( hit.entry ) ];
    QVariantList lines;
    const auto shown
        = std::min( entry.lines.size(), static_cast<size_t>( std::max( 0, maxLines ) ) );
    for ( size_t i = 0; i < shown; ++i ) {
        lines.append( QVariant::fromValue( entry.lines[ i ] ) );
    }
    // Three decimals are enough to rank and compare by eye.
    return { { "text", entry.text },
             { "score", std::round( static_cast<double>( hit.score ) * 1000.0 ) / 1000.0 },
             { "lineCount", QVariant::fromValue( static_cast<quint64>( entry.lines.size() ) ) },
             { "lines", lines } };
}

} // namespace cilogg::ai
