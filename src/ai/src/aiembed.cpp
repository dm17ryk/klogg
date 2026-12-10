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

LineGrouper::LineGrouper( int maxGroups, quint64 maxStoredTotal )
    : maxGroups_( std::max( 1, maxGroups ) )
    , maxStoredTotal_( maxStoredTotal )
{
}

void LineGrouper::add( quint64 lineNumber, const QString& text )
{
    const auto shape = normalizeForEmbedding( text );
    if ( shape.isEmpty() ) {
        return; // an empty line says nothing
    }
    // A fixed-size digest stands for the shape: the full normalized line of a long record is not
    // kept for the whole build.
    const auto key = QCryptographicHash::hash(
        QByteArrayView( reinterpret_cast<const char*>( shape.constData() ),
                        shape.size() * static_cast<qsizetype>( sizeof( QChar ) ) ),
        QCryptographicHash::Sha1 );
    const auto found = byShape_.constFind( key );
    if ( found != byShape_.constEnd() ) {
        auto& group = groups_[ static_cast<size_t>( found.value() ) ];
        if ( group.lines.size() < MaxStoredLines && storedLines_ < maxStoredTotal_ ) {
            group.lines.push_back( lineNumber );
            ++storedLines_;
        }
        ++group.lineCount;
        ++groupedLines_;
        return;
    }
    if ( static_cast<int>( groups_.size() ) >= maxGroups_ ) {
        ++skippedLines_;
        return;
    }
    byShape_.insert( key, static_cast<int>( groups_.size() ) );
    // Past the budget a text keeps no line number of its own, only its count.
    std::vector<quint64> first;
    if ( storedLines_ < maxStoredTotal_ ) {
        first.push_back( lineNumber );
        ++storedLines_;
    }
    groups_.push_back( { text.trimmed().left( MaxTextChars ), std::move( first ), 1 } );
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
        const auto wide = static_cast<double>( value );
        norm += wide * wide;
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
// 2: a line count beside the stored line numbers; 3: the destination the vectors came from.
constexpr quint32 FormatVersion = 3;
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
    // What cannot be read back is not written.
    quint64 stored = 0;
    for ( const auto& entry : index.entries ) {
        stored += entry.lines.size();
        if ( static_cast<int>( entry.vector.values.size() ) != index.dimension
             || entry.lines.size() > LineGrouper::MaxStoredLines
             || stored > LineGrouper::MaxStoredLinesTotal ) {
            setError( error, QStringLiteral( "The vector index is inconsistent; not written." ) );
            return false;
        }
    }
    QSaveFile file( path );
    if ( !file.open( QIODevice::WriteOnly ) ) {
        setError( error, QStringLiteral( "Cannot write %1: %2" ).arg( path, file.errorString() ) );
        return false;
    }
    QDataStream out( &file );
    out.setVersion( QDataStream::Qt_5_15 );
    out << Magic << FormatVersion << index.model << index.destination << qint32( index.dimension )
        << index.sourcePath
        << index.fileKey << quint64( index.totalLines ) << quint64( index.groupedLines )
        << index.partial << index.partialNote << index.builtUtc << qint64( index.buildMs )
        << quint32( index.entries.size() );
    for ( const auto& entry : index.entries ) {
        out << entry.text << entry.vector.scale;
        out.writeRawData( reinterpret_cast<const char*>( entry.vector.values.data() ),
                          static_cast<int>( entry.vector.values.size() ) );
        out << quint64( std::max<quint64>( entry.lineCount, entry.lines.size() ) )
            << quint32( entry.lines.size() );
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

std::optional<VectorIndex> readVectorIndex( const QString& path, QString* error, bool headerOnly )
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
    in >> index.model >> index.destination >> dimension >> index.sourcePath >> index.fileKey
        >> totalLines
        >> groupedLines >> index.partial >> index.partialNote >> index.builtUtc >> buildMs >> count;
    // Every count is checked against what the file can still hold before anything is allocated:
    // a damaged or foreign file must not make CILogg allocate gigabytes.
    const auto remaining = [ &file ] { return static_cast<quint64>( file.bytesAvailable() ); };
    // An entry holds at least its text length, scale, vector, line count and stored count.
    const auto minimalEntry = static_cast<quint64>( dimension > 0 ? dimension : 0 ) + 4 + 4 + 8 + 4;
    if ( in.status() != QDataStream::Ok || dimension <= 0 || dimension > MaxDimension
         || count > MaxEntries || static_cast<quint64>( count ) * minimalEntry > remaining() ) {
        return damaged();
    }
    index.dimension = dimension;
    index.totalLines = totalLines;
    index.groupedLines = groupedLines;
    index.buildMs = buildMs;
    index.entryCount = count;
    if ( headerOnly ) {
        return index;
    }
    index.entries.reserve( count );
    quint64 storedTotal = 0;
    for ( quint32 i = 0; i < count; ++i ) {
        VectorEntry entry;
        in >> entry.text >> entry.vector.scale;
        entry.vector.values.resize( static_cast<size_t>( dimension ) );
        if ( in.readRawData( reinterpret_cast<char*>( entry.vector.values.data() ), dimension )
             != dimension ) {
            return damaged();
        }
        quint64 lineCount = 0;
        quint32 stored = 0;
        in >> lineCount >> stored;
        if ( in.status() != QDataStream::Ok || lineCount > totalLines || stored > lineCount
             || stored > LineGrouper::MaxStoredLines
             || static_cast<quint64>( stored ) * 8 > remaining() ) {
            return damaged();
        }
        storedTotal += stored;
        if ( storedTotal > LineGrouper::MaxStoredLinesTotal ) {
            return damaged();
        }
        entry.lineCount = lineCount;
        entry.lines.resize( stored );
        for ( auto& line : entry.lines ) {
            quint64 value = 0;
            in >> value;
            // A line number is a navigation target: it must be a line of the file.
            if ( value == 0 || value > totalLines ) {
                return damaged();
            }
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
        const auto wide = static_cast<double>( value );
        norm += wide * wide;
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
    const auto lineCount = std::max<quint64>( entry.lineCount, entry.lines.size() );
    return { { "text", entry.text },
             { "score", std::round( static_cast<double>( hit.score ) * 1000.0 ) / 1000.0 },
             { "lineCount", QVariant::fromValue( lineCount ) },
             { "lines", lines } };
}

} // namespace cilogg::ai
