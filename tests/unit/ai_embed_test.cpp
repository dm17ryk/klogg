// #351 semantic search with local embeddings: the /v1/embeddings wire format, the embeddings
// settings and private mode, line shapes and grouping, int8 vectors, the stored index, ranking,
// and the index builder and similar-lines queries of the service with a fake provider.
#include <catch2/catch.hpp>

#include <QDir>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QSettings>
#include <QTemporaryDir>
#include <QTimer>

#include <atomic>
#include <cmath>
#include <functional>
#include <memory>

#include "aiembed.h"
#include "aiembedservice.h"
#include "aifakeprovider.h"
#include "aihttpprovider.h"
#include "aisearch.h"
#include "aiservice.h"
#include "aisettings.h"

using namespace cilogg::ai;

namespace {
template <typename Predicate>
bool waitFor( Predicate done, int timeoutMs = 5000 )
{
    QElapsedTimer timer;
    timer.start();
    while ( !done() && timer.elapsed() < timeoutMs ) {
        QEventLoop loop;
        QTimer::singleShot( 5, &loop, &QEventLoop::quit );
        loop.exec();
    }
    return done();
}

QByteArray json( const QJsonObject& object )
{
    return QJsonDocument( object ).toJson( QJsonDocument::Compact );
}

QJsonObject item( int index, std::initializer_list<double> values )
{
    QJsonArray vector;
    for ( const auto value : values ) {
        vector.append( value );
    }
    return QJsonObject{ { "object", "embedding" }, { "index", index }, { "embedding", vector } };
}

double cosine( const std::vector<float>& a, const std::vector<float>& b )
{
    double dot = 0, na = 0, nb = 0;
    for ( size_t i = 0; i < a.size(); ++i ) {
        const auto x = static_cast<double>( a[ i ] );
        const auto y = static_cast<double>( b[ i ] );
        dot += x * y;
        na += x * x;
        nb += y * y;
    }
    return dot / std::sqrt( na * nb );
}

std::vector<float> dequantized( const QuantizedVector& vector )
{
    std::vector<float> values;
    for ( const auto value : vector.values ) {
        values.push_back( static_cast<float>( value ) * vector.scale );
    }
    return values;
}

const std::vector<QString>& captureLines()
{
    static const std::vector<QString> lines{
        "12:00:01 tcp send failed err=-5",  // 1
        "12:00:01 socket 3 closed",         // 2
        "12:00:02 modem ready",             // 3
        "12:00:03 tcp send failed err=-11", // 4: same shape as 1
        "12:00:03 socket 4 closed by peer", // 5
        "",                                 // 6: empty, not indexed
        "12:00:04 connect to 10.1.2.3 ok",  // 7
        "12:00:05 modem ready" };           // 8: same shape as 3
    return lines;
}

AiEmbeddings::Source sourceOf( const QString& path, const QString& fileKey,
                               const std::vector<QString>& lines )
{
    AiEmbeddings::Source source;
    source.path = path;
    source.fileKey = fileKey;
    source.lineCount = lines.size();
    source.read = [ lines ]( quint64 first, quint64 count ) {
        std::vector<QString> result;
        for ( auto i = first; i < first + count && i < lines.size(); ++i ) {
            result.push_back( lines[ i ] );
        }
        return result;
    };
    return source;
}

AiEmbeddings::Query queryOf( const QString& path, const QString& key, const QString& text,
                             const QString& origin = QStringLiteral( "text" ), int limit = 50 )
{
    AiEmbeddings::Query query;
    query.path = path;
    query.fileKey = key;
    query.tabId = QStringLiteral( "tab" );
    query.tabName = QStringLiteral( "capture" );
    query.sourceId = QStringLiteral( "source" );
    query.sourceGeneration = 3;
    query.text = text;
    query.origin = origin;
    query.limit = limit;
    return query;
}

// The service with a fake embedder and indexes in a fresh folder; restored on exit.
struct EmbeddingFixture {
    QTemporaryDir directory;
    std::shared_ptr<FakeAiProvider> fake = std::make_shared<FakeAiProvider>();
    AiEmbeddings& embeddings = AiEmbeddings::instance();
    AiService& service = AiService::instance();

    EmbeddingFixture()
    {
        REQUIRE( directory.isValid() );
        embeddings.setIndexDirectory( directory.path() );
        embeddings.setMaxGroups( LineGrouper::DefaultMaxGroups );
        service.setEmbeddingProviderOverride( fake, QStringLiteral( "fake-embed" ) );
    }
    ~EmbeddingFixture()
    {
        service.setEmbeddingProviderOverride( nullptr );
        embeddings.setMaxGroups( LineGrouper::DefaultMaxGroups );
        embeddings.setIndexDirectory( {} );
    }

    QString state( const QString& path, const QString& key )
    {
        return embeddings.status( path, key ).value( "state" ).toString();
    }
    bool build( const AiEmbeddings::Source& source )
    {
        QString error;
        const bool started = embeddings.startBuild( source, &error );
        INFO( error.toStdString() );
        REQUIRE( started );
        return waitFor( [ & ] {
            return state( source.path, source.fileKey ) != QLatin1String( "building" );
        } );
    }
};
} // namespace

TEST_CASE( "ai embeddings request and reply follow the OpenAI embeddings format", "[ai]" )
{
    EmbedRequest request{ { "first", "second" } };
    const auto body = wire::embeddingsBody( request, QStringLiteral( "nomic-embed-text" ) );
    CHECK( json( body )
           == R"({"encoding_format":"float","input":["first","second"],"model":"nomic-embed-text"})" );

    SECTION( "vectors are ordered by index" )
    {
        const auto reply = json( QJsonObject{
            { "data", QJsonArray{ item( 1, { 0.0, 2.0 } ), item( 0, { 1.0, 0.5 } ) } },
            { "model", "nomic-embed-text" },
            { "usage", QJsonObject{ { "prompt_tokens", 7 } } } } );
        const auto result = wire::parseEmbeddingsReply( request, reply );
        REQUIRE( result.ok );
        CHECK( result.vectors
               == std::vector<std::vector<float>>{ { 1.0f, 0.5f }, { 0.0f, 2.0f } } );
        CHECK( result.model == QLatin1String( "nomic-embed-text" ) );
        CHECK( result.inputTokens == 7 );
    }
    SECTION( "bad replies are refused with a reason" )
    {
        const auto refused = [ &request ]( const QJsonObject& reply ) {
            const auto result = wire::parseEmbeddingsReply( request, json( reply ) );
            CHECK_FALSE( result.ok );
            CHECK( result.vectors.empty() );
            return result.error;
        };
        CHECK( refused( { { "choices", QJsonArray{} } } ).contains( "not an embeddings" ) );
        CHECK( refused( { { "data", QJsonArray{ item( 0, { 1.0 } ) } } } )
                   .contains( "1 embeddings for 2" ) );
        CHECK( refused( { { "data", QJsonArray{ item( 0, { 1.0 } ), item( 0, { 1.0 } ) } } } )
                   .contains( "bad embedding index" ) );
        CHECK( refused( { { "data", QJsonArray{ item( 0, { 1.0 } ), item( 5, { 1.0 } ) } } } )
                   .contains( "bad embedding index" ) );
        CHECK( refused(
                   { { "data", QJsonArray{ item( 0, { 1.0 } ), item( 1, { 1.0, 2.0 } ) } } } )
                   .contains( "different or no length" ) );
        CHECK( refused( { { "data", QJsonArray{ item( 0, {} ), item( 1, {} ) } } } )
                   .contains( "different or no length" ) );
        auto words = item( 1, { 1.0 } );
        words[ "embedding" ] = QJsonArray{ "x" };
        CHECK( refused( { { "data", QJsonArray{ item( 0, { 1.0 } ), words } } } )
                   .contains( "not numbers" ) );
    }
}

TEST_CASE( "ai embeddings settings: model, address, private mode and key slot", "[ai]" )
{
    ProviderSettings settings;
    CHECK( validateEmbeddings( settings ).error.contains( "No AI provider" ) );

    settings.kind = ProviderKind::LocalEndpoint;
    settings.localModel = QStringLiteral( "qwen" );
    CHECK( validateEmbeddings( settings ).error.contains( "No embedding model" ) );

    settings.embeddingModel = QStringLiteral( " nomic-embed-text " );
    auto validation = validateEmbeddings( settings );
    REQUIRE( validation.endpoint );
    // Without its own address, embeddings go to the local endpoint, always in the OpenAI protocol.
    CHECK( validation.endpoint->baseUrl == QUrl( "http://127.0.0.1:8000" ) );
    CHECK( validation.endpoint->model == QLatin1String( "nomic-embed-text" ) );
    CHECK( validation.endpoint->protocol == Protocol::OpenAi );
    CHECK( validation.endpoint->loopback );
    CHECK( AiKeyStore::embeddingSlotFor( settings )
           == AiKeyStore::slotFor( settings, ProviderKind::LocalEndpoint ) );

    settings.embeddingBaseUrl = QStringLiteral( "http://localhost:8081/v1/" );
    validation = validateEmbeddings( settings );
    REQUIRE( validation.endpoint );
    CHECK( validation.endpoint->baseUrl == QUrl( "http://localhost:8081" ) );
    CHECK( AiKeyStore::embeddingSlotFor( settings )
           == QLatin1String( "local http://localhost:8081" ) );

    // Private mode (the default) keeps embeddings on this PC, also with a cloud chat provider.
    settings.kind = ProviderKind::Cloud;
    settings.embeddingBaseUrl = QStringLiteral( "http://10.0.0.5:8081" );
    CHECK( validateEmbeddings( settings ).error.contains( "Private mode" ) );
    settings.privateMode = false;
    CHECK( validateEmbeddings( settings ).endpoint );

    settings.embeddingBaseUrl = QStringLiteral( "ftp://localhost:1" );
    CHECK( validateEmbeddings( settings ).error.contains( "Embeddings address" ) );

    SECTION( "the embeddings settings are saved without user info and read back" )
    {
        QTemporaryDir dir;
        REQUIRE( dir.isValid() );
        const auto path = dir.filePath( QStringLiteral( "ai.ini" ) );
        settings.embeddingBaseUrl = QStringLiteral( "http://user:pw@localhost:8081" );
        {
            QSettings storage( path, QSettings::IniFormat );
            AiConfiguration configuration;
            configuration.setSettings( settings );
            configuration.saveToStorage( storage );
        }
        QSettings storage( path, QSettings::IniFormat );
        AiConfiguration loaded;
        loaded.retrieveFromStorage( storage );
        CHECK( loaded.settings().embeddingModel == settings.embeddingModel );
        CHECK( loaded.settings().embeddingBaseUrl == QLatin1String( "http://localhost:8081" ) );
    }
}

TEST_CASE( "ai embeddings group lines by shape", "[ai]" )
{
    CHECK( normalizeForEmbedding( "12:00:01 tcp send failed err=-5" )
           == normalizeForEmbedding( "12:00:03 TCP  SEND FAILED err=-11" ) );
    CHECK( normalizeForEmbedding( "at 0xDEADBEEF hash 9f86d081884c id 42" )
           == QLatin1String( "at # hash # id #" ) );
    CHECK( normalizeForEmbedding( "socket closed" ) != normalizeForEmbedding( "socket opened" ) );
    CHECK( normalizeForEmbedding( "   " ).isEmpty() );

    LineGrouper grouper;
    const auto& lines = captureLines();
    for ( size_t i = 0; i < lines.size(); ++i ) {
        grouper.add( i + 1, lines[ i ] );
    }
    CHECK_FALSE( grouper.capped() );
    CHECK( grouper.groupedLines() == 7 );
    const auto groups = grouper.take();
    REQUIRE( groups.size() == 5 );
    CHECK( groups[ 0 ].text == QLatin1String( "12:00:01 tcp send failed err=-5" ) );
    CHECK( groups[ 0 ].lines == std::vector<quint64>{ 1, 4 } );
    CHECK( groups[ 2 ].lines == std::vector<quint64>{ 3, 8 } );

    LineGrouper capped( 2 );
    for ( size_t i = 0; i < lines.size(); ++i ) {
        capped.add( i + 1, lines[ i ] );
    }
    CHECK( capped.capped() );
    CHECK( capped.groupedLines() == 3 ); // lines 1, 2 and 4
    CHECK( capped.skippedLines() == 4 ); // lines 3, 5, 7 and 8

    LineGrouper longLines;
    longLines.add( 1, QString( 5000, QLatin1Char( 'x' ) ) );
    CHECK( longLines.take().front().text.size() == LineGrouper::MaxTextChars );

    // A message repeated more often than the stored lines keeps its count.
    LineGrouper repeated;
    const auto times = LineGrouper::MaxStoredLines + 5;
    for ( quint64 i = 1; i <= times; ++i ) {
        repeated.add( i, QStringLiteral( "heartbeat %1" ).arg( i ) );
    }
    const auto heartbeat = repeated.take();
    REQUIRE( heartbeat.size() == 1 );
    CHECK( heartbeat[ 0 ].lines.size() == LineGrouper::MaxStoredLines );
    CHECK( heartbeat[ 0 ].lineCount == times );

    // Past the stored-lines budget of the whole file, texts keep their counts but no more lines.
    LineGrouper budget( LineGrouper::DefaultMaxGroups, 3 );
    for ( size_t i = 0; i < lines.size(); ++i ) {
        budget.add( i + 1, lines[ i ] );
    }
    CHECK( budget.groupedLines() == 7 );
    const auto budgeted = budget.take();
    REQUIRE( budgeted.size() == 5 );
    size_t storedInAll = 0;
    for ( const auto& group : budgeted ) {
        storedInAll += group.lines.size();
    }
    CHECK( storedInAll == 3 );
    CHECK( budgeted[ 0 ].lines == std::vector<quint64>{ 1 } ); // line 4 is past the budget
    CHECK( budgeted[ 0 ].lineCount == 2 );
    CHECK( budgeted[ 4 ].lines.empty() );
    CHECK( budgeted[ 4 ].lineCount >= 1 );

    CHECK( embeddingPrefixes( "nomic-embed-text:v1.5" ).query
           == QLatin1String( "search_query: " ) );
    CHECK( embeddingPrefixes( "nomic-ai/nomic-embed-text-v1.5-GGUF" ).document
           == QLatin1String( "search_document: " ) );
    CHECK( embeddingPrefixes( "multilingual-e5-small" ).query == QLatin1String( "query: " ) );
    CHECK( embeddingPrefixes( "bge-m3" ).query.isEmpty() );
}

TEST_CASE( "ai embeddings keep unit vectors as int8 and rank them by cosine", "[ai]" )
{
    const std::vector<float> original{ 0.3f, -1.7f, 0.02f, 4.0f, -0.6f };
    const auto quantized = quantize( original );
    REQUIRE( quantized.values.size() == original.size() );
    CHECK( *std::max_element( quantized.values.begin(), quantized.values.end() ) == 127 );
    CHECK( cosine( original, dequantized( quantized ) ) > 0.999 );
    CHECK( quantize( { 0.0f, 0.0f } ).values.empty() );
    CHECK( quantize( {} ).values.empty() );

    VectorIndex index;
    index.dimension = 3;
    index.totalLines = 6;
    const auto add = [ &index ]( const QString& text, std::vector<float> vector,
                                 std::vector<quint64> lines ) {
        const auto count = static_cast<quint64>( lines.size() );
        index.entries.push_back( { text, quantize( vector ), std::move( lines ), count } );
    };
    add( "east", { 1, 0, 0 }, { 1 } );
    add( "north", { 0, 1, 0 }, { 2, 3 } );
    add( "north-east", { 1, 1, 0 }, { 4, 5, 6 } );

    const auto hits = rankSimilar( index, { 10, 1, 0 }, 2 );
    REQUIRE( hits.size() == 2 );
    CHECK( hits[ 0 ].entry == 0 );
    CHECK( hits[ 1 ].entry == 2 );
    CHECK( hits[ 0 ].score > hits[ 1 ].score );
    CHECK( rankSimilar( index, { 0, 1, 0 }, 10, 0.5f ).size() == 2 ); // north, north-east
    CHECK( rankSimilar( index, { 1, 0 }, 10 ).empty() );               // another dimension
    CHECK( rankSimilar( index, { 0, 0, 0 }, 10 ).empty() );

    const auto map = hitToVariantMap( index, hits[ 1 ], 2 );
    CHECK( map.value( "text" ).toString() == QLatin1String( "north-east" ) );
    CHECK( map.value( "lineCount" ).toULongLong() == 3 );
    CHECK( map.value( "lines" ).toList().size() == 2 );
    CHECK( map.value( "score" ).toDouble() == Approx( 0.774 ).margin( 0.01 ) );
}

TEST_CASE( "ai embeddings store an index file and refuse a damaged one", "[ai]" )
{
    QTemporaryDir dir;
    REQUIRE( dir.isValid() );
    VectorIndex index;
    index.model = QStringLiteral( "nomic-embed-text" );
    index.destination = QStringLiteral( "local|http://127.0.0.1:11434|nomic-embed-text" );
    index.dimension = 4;
    index.sourcePath = QStringLiteral( "C:/logs/run 1.log" );
    index.fileKey = QStringLiteral( "1234:abcd" );
    index.totalLines = 10;
    index.groupedLines = 9;
    index.partial = true;
    index.partialNote = QStringLiteral( "capped" );
    index.builtUtc = QDateTime::currentDateTimeUtc();
    index.buildMs = 1500;
    index.entries.push_back( { "first", quantize( { 1, 2, 3, 4 } ), { 1, 2 }, 5 } );
    index.entries.push_back( { "second", quantize( { -1, 0, 0, 0.5 } ), { 9 }, 1 } );

    const auto name = vectorIndexFileName( index.sourcePath );
    CHECK( name.endsWith( ".vidx" ) );
    CHECK( name != vectorIndexFileName( "C:/logs/run 2.log" ) );
    const auto path = dir.filePath( name );
    QString error;
    REQUIRE( writeVectorIndex( path, index, &error ) );

    const auto read = readVectorIndex( path, &error );
    REQUIRE( read );
    CHECK( read->model == index.model );
    CHECK( read->dimension == 4 );
    CHECK( read->sourcePath == index.sourcePath );
    CHECK( read->fileKey == index.fileKey );
    CHECK( read->totalLines == 10 );
    CHECK( read->groupedLines == 9 );
    CHECK( read->partial );
    CHECK( read->partialNote == QLatin1String( "capped" ) );
    CHECK( read->buildMs == 1500 );
    REQUIRE( read->entries.size() == 2 );
    CHECK( read->entries[ 0 ].text == QLatin1String( "first" ) );
    CHECK( read->entries[ 0 ].vector.values == index.entries[ 0 ].vector.values );
    CHECK( read->entries[ 0 ].vector.scale == index.entries[ 0 ].vector.scale );
    CHECK( read->entries[ 1 ].lines == std::vector<quint64>{ 9 } );
    CHECK( read->entries[ 0 ].lineCount == 5 ); // more lines than are stored
    CHECK( read->destination == index.destination );
    CHECK( read->entryCount == 2 );

    // The header alone gives what the status shows, without the vectors.
    const auto header = readVectorIndex( path, &error, true );
    REQUIRE( header );
    CHECK( header->destination == index.destination );
    CHECK( header->entryCount == 2 );
    CHECK( header->entries.empty() );

    // An entry whose vector does not match the dimension is not written.
    auto inconsistent = index;
    inconsistent.entries[ 1 ].vector.values.pop_back();
    CHECK_FALSE( writeVectorIndex( dir.filePath( "bad.vidx" ), inconsistent, &error ) );

    // A line number outside the file is damage, not a navigation target.
    auto outside = index;
    outside.entries[ 1 ].lines = { 11 };
    REQUIRE( writeVectorIndex( dir.filePath( "outside.vidx" ), outside, &error ) );
    CHECK_FALSE( readVectorIndex( dir.filePath( "outside.vidx" ), &error ) );

    // A huge entry count in a small file is refused before anything is allocated.
    {
        QFile huge( dir.filePath( "huge.vidx" ) );
        REQUIRE( huge.open( QIODevice::WriteOnly ) );
        QDataStream out( &huge );
        out.setVersion( QDataStream::Qt_5_15 );
        out << quint32( 0x43495658 ) << quint32( 3 ) << QStringLiteral( "m" )
            << QStringLiteral( "local|d|m" ) << qint32( 4 )
            << QStringLiteral( "p" ) << QStringLiteral( "k" ) << quint64( 10 ) << quint64( 10 )
            << false << QString{} << QDateTime::currentDateTimeUtc() << qint64( 1 )
            << quint32( 9000000 );
    }
    CHECK_FALSE( readVectorIndex( dir.filePath( "huge.vidx" ), &error ) );
    CHECK( error.contains( "damaged" ) );

    CHECK_FALSE( readVectorIndex( dir.filePath( "missing.vidx" ), &error ) );
    CHECK( error.contains( "No vector index" ) );

    QFile truncated( path );
    REQUIRE( truncated.open( QIODevice::ReadWrite ) );
    REQUIRE( truncated.resize( truncated.size() - 10 ) );
    truncated.close();
    CHECK_FALSE( readVectorIndex( path, &error ) );
    CHECK( error.contains( "damaged" ) );

    QFile other( dir.filePath( "other.vidx" ) );
    REQUIRE( other.open( QIODevice::WriteOnly ) );
    other.write( QByteArray( "\x43\x49\x56\x58\x00\x00\x00\x09", 8 ) ); // magic, version 9
    other.close();
    CHECK_FALSE( readVectorIndex( other.fileName(), &error ) );
    CHECK( error.contains( "format version" ) );
}

TEST_CASE( "ai embeddings build an index in batches and answer similar-lines queries", "[ai]" )
{
    EmbeddingFixture fixture;
    auto& embeddings = fixture.embeddings;
    const auto path = QStringLiteral( "C:/logs/capture.log" );
    const auto key = QStringLiteral( "key-1" );

    CHECK( fixture.state( path, key ) == QLatin1String( "none" ) );
    QString error;
    CHECK( embeddings.startSimilar( queryOf( path, key, "tcp" ), &error ).isEmpty() );
    CHECK( error == QLatin1String( "index_missing" ) );

    // More distinct shapes than one batch holds: words, not numbers, tell them apart.
    auto lines = captureLines();
    for ( int i = 0; i < AiEmbeddings::BatchSize + 5; ++i ) {
        lines.push_back( QStringLiteral( "event %1" ).arg( QString( i + 1, QLatin1Char( 'q' ) ) ) );
    }
    REQUIRE( fixture.build( sourceOf( path, key, lines ) ) );
    auto status = embeddings.status( path, key );
    INFO( QJsonDocument::fromVariant( status ).toJson().toStdString() );
    REQUIRE( status.value( "state" ).toString() == QLatin1String( "ready" ) );
    const auto texts = status.value( "texts" ).toInt();
    CHECK( texts == 5 + AiEmbeddings::BatchSize + 5 );
    CHECK( status.value( "totalLines" ).toULongLong() == lines.size() );
    CHECK( status.value( "indexModel" ).toString() == QLatin1String( "fake-embed" ) );
    CHECK( status.value( "dimension" ).toInt() == FakeAiProvider::FakeEmbeddingDimension );
    CHECK_FALSE( status.value( "partial" ).toBool() );
    REQUIRE( fixture.fake->embedRequests().size() == 2 ); // 32 and the rest
    CHECK( fixture.fake->embedRequests()[ 0 ].inputs.size() == AiEmbeddings::BatchSize );
    // Lines are redacted before they are sent: the IP address never leaves.
    for ( const auto& request : fixture.fake->embedRequests() ) {
        CHECK_FALSE( request.inputs.join( "\n" ).contains( "10.1.2.3" ) );
    }

    SECTION( "a query lists the closest messages with their lines" )
    {
        const auto id = embeddings.startSimilar(
            queryOf( path, key, "12:09:00 tcp send failed err=-1", "line 1", 3 ), &error );
        INFO( error.toStdString() );
        REQUIRE_FALSE( id.isEmpty() );
        CHECK( embeddings.isRunning( id ) );
        REQUIRE( waitFor( [ & ] { return !embeddings.isRunning( id ); } ) );
        const auto* entry = fixture.service.history().find( id );
        REQUIRE( entry );
        CHECK( entry->kind == kind::Similar );
        CHECK( entry->state == QLatin1String( "completed" ) );
        CHECK( entry->question == QLatin1String( "12:09:00 tcp send failed err=-1" ) );
        CHECK( entry->tabId == QLatin1String( "tab" ) );
        CHECK( entry->sourceGeneration == 3 );
        CHECK( entry->model == QLatin1String( "fake-embed" ) );
        CHECK( entry->local );
        CHECK( entry->elapsedMs >= 0 );
        CHECK( entry->similar.value( "origin" ).toString() == QLatin1String( "line 1" ) );
        CHECK( entry->similar.value( "indexTexts" ).toInt() == texts );
        const auto hits = entry->similar.value( "hits" ).toList();
        REQUIRE( hits.size() == 3 );
        const auto best = hits.front().toMap();
        CHECK( best.value( "text" ).toString()
               == QLatin1String( "12:00:01 tcp send failed err=-5" ) );
        CHECK( best.value( "score" ).toDouble() == Approx( 1.0 ).margin( 0.01 ) );
        CHECK( best.value( "lineCount" ).toULongLong() == 2 );
        const auto bestLines = best.value( "lines" ).toList();
        REQUIRE( bestLines.size() == 2 );
        CHECK( bestLines[ 0 ].toULongLong() == 1 );
        CHECK( bestLines[ 1 ].toULongLong() == 4 );
        CHECK( hits[ 1 ].toMap().value( "score" ).toDouble()
               <= best.value( "score" ).toDouble() );

        // The entry, with its hits, survives the history round trip.
        const auto copy = HistoryEntry::fromVariantMap( entry->toVariantMap() );
        CHECK( copy.kind == kind::Similar );
        CHECK( copy.similar.value( "hits" ).toList().size() == 3 );
        CHECK( copy.similar.value( "origin" ) == entry->similar.value( "origin" ) );
    }
    SECTION( "another file content or model makes the index stale" )
    {
        status = embeddings.status( path, QStringLiteral( "key-2" ) );
        CHECK( status.value( "state" ).toString() == QLatin1String( "stale" ) );
        CHECK( status.value( "staleReason" ).toString().contains( "file changed" ) );
        CHECK( embeddings.startSimilar( queryOf( path, "key-2", "tcp" ), &error ).isEmpty() );
        CHECK( error == QLatin1String( "index_stale" ) );

        fixture.service.setEmbeddingProviderOverride( fixture.fake, QStringLiteral( "other" ) );
        status = embeddings.status( path, key );
        CHECK( status.value( "state" ).toString() == QLatin1String( "stale" ) );
        CHECK( status.value( "staleReason" ).toString().contains( "other" ) );
    }
    SECTION( "the index is read back from its file and can be deleted" )
    {
        embeddings.setIndexDirectory( fixture.directory.path() ); // drops what is in memory
        CHECK( fixture.state( path, key ) == QLatin1String( "ready" ) );
        REQUIRE( embeddings.deleteIndex( path, &error ) );
        CHECK( fixture.state( path, key ) == QLatin1String( "none" ) );
        CHECK( embeddings.deleteAll() == 0 );
    }
    SECTION( "a tab marked never send is neither indexed nor queried" )
    {
        fixture.service.history().setNeverSend( path, true );
        CHECK( embeddings.startSimilar( queryOf( path, key, "tcp" ), &error ).isEmpty() );
        CHECK( error == QLatin1String( "never_send" ) );
        CHECK_FALSE( embeddings.startBuild( sourceOf( path, key, lines ), &error ) );
        CHECK( error == QLatin1String( "never_send" ) );
        fixture.service.history().setNeverSend( path, false );
    }
    SECTION( "an empty query is refused" )
    {
        CHECK( embeddings.startSimilar( queryOf( path, key, "  " ), &error ).isEmpty() );
        CHECK( error == QLatin1String( "text_required" ) );
    }
    SECTION( "a query longer than the bound is refused, not cut before its redaction" )
    {
        // Cut, the quoted secret would lose its closing quote and only its start be masked.
        const auto text = QStringLiteral( "password=\"" )
                          + QString( AiEmbeddings::MaxQueryChars, QLatin1Char( 's' ) )
                          + QStringLiteral( "\"" );
        const auto before = fixture.fake->embedRequests().size();
        CHECK( embeddings.startSimilar( queryOf( path, key, text ), &error ).isEmpty() );
        CHECK( error == QLatin1String( "query_too_long" ) );
        CHECK( fixture.fake->embedRequests().size() == before );
        // At the bound it is still a query.
        const auto id = embeddings.startSimilar(
            queryOf( path, key, QString( AiEmbeddings::MaxQueryChars, QLatin1Char( 'q' ) ) ),
            &error );
        REQUIRE_FALSE( id.isEmpty() );
        REQUIRE( waitFor( [ & ] { return !embeddings.isRunning( id ); } ) );
    }
}

TEST_CASE( "ai embeddings builds stop on a cap, an endpoint error and a cancel", "[ai]" )
{
    EmbeddingFixture fixture;
    auto& embeddings = fixture.embeddings;
    const auto path = QStringLiteral( "C:/logs/other.log" );
    QString error;

    SECTION( "the distinct-text cap makes a partial index" )
    {
        embeddings.setMaxGroups( 2 );
        REQUIRE( fixture.build( sourceOf( path, "k", captureLines() ) ) );
        const auto status = embeddings.status( path, "k" );
        CHECK( status.value( "state" ).toString() == QLatin1String( "ready" ) );
        CHECK( status.value( "texts" ).toInt() == 2 );
        CHECK( status.value( "partial" ).toBool() );
        CHECK( status.value( "partialNote" ).toString().startsWith( "4 lines" ) );
    }
    SECTION( "an endpoint error fails the build and keeps no index" )
    {
        EmbedResult failed;
        failed.error = QStringLiteral( "HTTP 500: model not loaded" );
        fixture.fake->queueEmbed( failed );
        REQUIRE( fixture.build( sourceOf( path, "k", captureLines() ) ) );
        const auto status = embeddings.status( path, "k" );
        CHECK( status.value( "state" ).toString() == QLatin1String( "failed" ) );
        CHECK( status.value( "error" ).toString().contains( "model not loaded" ) );
    }
    SECTION( "a wrong number of vectors fails the build" )
    {
        EmbedResult shortReply;
        shortReply.ok = true;
        shortReply.vectors = { { 1.0f } };
        fixture.fake->queueEmbed( shortReply );
        REQUIRE( fixture.build( sourceOf( path, "k", captureLines() ) ) );
        CHECK( embeddings.status( path, "k" ).value( "error" ).toString().contains(
            "wrong number" ) );
    }
    SECTION( "a cancel stops the build and a second build cannot start meanwhile" )
    {
        std::vector<QString> many( 50000, QStringLiteral( "same message" ) );
        REQUIRE( embeddings.startBuild( sourceOf( path, "k", many ), &error ) );
        CHECK_FALSE( embeddings.startBuild( sourceOf( path, "k", many ), &error ) );
        CHECK( error.startsWith( "index_building" ) );
        CHECK( embeddings.cancelBuild( path ) );
        CHECK( fixture.state( path, "k" ) == QLatin1String( "cancelled" ) );
        CHECK_FALSE( embeddings.cancelBuild( path ) );
        // What was still running ends without bringing the build back.
        waitFor( [] { return false; }, 200 );
        CHECK( fixture.state( path, "k" ) == QLatin1String( "cancelled" ) );
    }
    SECTION( "changed embedding settings stop the build before anything is sent" )
    {
        REQUIRE( embeddings.startBuild( sourceOf( path, "k", captureLines() ), &error ) );
        // Another model is another destination: the batches approved for the first are not sent.
        fixture.service.setEmbeddingProviderOverride( fixture.fake, "another-embed" );
        REQUIRE( waitFor( [ & ] { return fixture.state( path, "k" ) != "building"; } ) );
        CHECK( fixture.state( path, "k" ) == QLatin1String( "failed" ) );
        CHECK( embeddings.status( path, "k" ).value( "error" ).toString().contains(
            "settings changed" ) );
        CHECK( fixture.fake->embedRequests().empty() );
    }
    SECTION( "a file that shrinks while it is read gives no index" )
    {
        auto source = sourceOf( path, "k", captureLines() );
        source.lineCount += 5; // the file had more lines when the build started
        REQUIRE( embeddings.startBuild( std::move( source ), &error ) );
        REQUIRE( waitFor( [ & ] { return fixture.state( path, "k" ) != "building"; } ) );
        CHECK( fixture.state( path, "k" ) == QLatin1String( "failed" ) );
        CHECK( embeddings.status( path, "k" ).value( "error" ).toString().contains(
            "changed while it was read" ) );
        CHECK( fixture.fake->embedRequests().empty() );
    }
    SECTION( "closing the tab stops its build" )
    {
        auto owner = std::make_unique<QObject>();
        auto source = sourceOf( path, "k", std::vector<QString>( 50000, "same message" ) );
        source.owner = owner.get();
        REQUIRE( embeddings.startBuild( std::move( source ), &error ) );
        owner.reset();
        // The cancel is queued to the GUI thread: the owner may go away on another thread.
        REQUIRE( waitFor( [ & ] { return fixture.state( path, "k" ) == "cancelled"; } ) );
    }
    SECTION( "a record too large to read is left out and noted" )
    {
        auto lines = captureLines();
        lines.insert( lines.begin() + 2, QString{} ); // the reader's mark for an oversized record
        REQUIRE( fixture.build( sourceOf( path, "k", lines ) ) );
        const auto status = embeddings.status( path, "k" );
        CHECK( status.value( "state" ).toString() == QLatin1String( "ready" ) );
        CHECK( status.value( "totalLines" ).toULongLong() == lines.size() );
        CHECK( status.value( "partial" ).toBool() );
        CHECK( status.value( "partialNote" ).toString().startsWith( "1 lines larger than" ) );
    }
}

TEST_CASE( "ai embeddings keep the stored index when a rebuild stops and delete all stops builds",
           "[ai]" )
{
    EmbeddingFixture fixture;
    auto& embeddings = fixture.embeddings;
    const auto path = QStringLiteral( "C:/logs/rebuild.log" );
    QString error;
    const auto indexFiles = [ &fixture ] {
        return QDir( fixture.directory.path() )
            .entryList( { QStringLiteral( "*.vidx*" ) }, QDir::Files );
    };
    // Runs `action` once, when the build reaches its writing phase. A connection whose action
    // never ran is dropped with the section, before the references it holds go away.
    std::vector<std::shared_ptr<QMetaObject::Connection>> connections;
    struct DisconnectAll {
        std::vector<std::shared_ptr<QMetaObject::Connection>>& list;
        ~DisconnectAll()
        {
            for ( const auto& connection : list ) {
                QObject::disconnect( *connection );
            }
        }
    } const disconnectAll{ connections };
    const auto atWriting = [ & ]( std::function<void()> action ) {
        auto connection = std::make_shared<QMetaObject::Connection>();
        connections.push_back( connection );
        *connection = QObject::connect(
            &embeddings, &AiEmbeddings::indexChanged, [ &, connection, action ]( const QString& p ) {
                if ( p == path
                     && embeddings.status( path, "k" ).value( "phase" ).toString() == "writing" ) {
                    QObject::disconnect( *connection );
                    action();
                }
            } );
    };

    SECTION( "a rebuild stopped while it writes leaves the previous index" )
    {
        REQUIRE( fixture.build( sourceOf( path, "k", captureLines() ) ) );
        REQUIRE( fixture.state( path, "k" ) == QLatin1String( "ready" ) );
        atWriting( [ & ] { embeddings.cancelBuild( path ); } );
        REQUIRE( embeddings.startBuild( sourceOf( path, "k", captureLines() ), &error ) );
        REQUIRE( waitFor( [ & ] { return fixture.state( path, "k" ) != "building"; } ) );
        const auto status = embeddings.status( path, "k" );
        CHECK( status.value( "state" ).toString() == QLatin1String( "ready" ) );
        CHECK( status.value( "lastBuild" ).toString() == QLatin1String( "cancelled" ) );
        embeddings.setIndexDirectory( fixture.directory.path() ); // read it back from its file
        CHECK( fixture.state( path, "k" ) == QLatin1String( "ready" ) );
        CHECK( indexFiles().size() == 1 );
    }
    SECTION( "delete all stops a build that is reading" )
    {
        REQUIRE( embeddings.startBuild(
            sourceOf( path, "k", std::vector<QString>( 50000, "same message" ) ), &error ) );
        embeddings.deleteAll();
        CHECK( fixture.state( path, "k" ) != QLatin1String( "building" ) );
        waitFor( [] { return false; }, 200 );
        CHECK( fixture.state( path, "k" ) != QLatin1String( "ready" ) );
        CHECK( indexFiles().isEmpty() );
    }
    SECTION( "delete all while a build writes leaves no index behind" )
    {
        atWriting( [ & ] { embeddings.deleteAll(); } );
        REQUIRE( embeddings.startBuild( sourceOf( path, "k", captureLines() ), &error ) );
        REQUIRE( waitFor( [ & ] { return fixture.state( path, "k" ) != "building"; } ) );
        CHECK( fixture.state( path, "k" ) == QLatin1String( "cancelled" ) );
        CHECK( indexFiles().isEmpty() );
    }
}
