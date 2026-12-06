// Copyright (C) 2026 CILogg contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "capturedatasetadapter.h"
#include <QJsonDocument>
#include <QJsonObject>
#include <algorithm>
#include <catch2/catch.hpp>
#include <cmath>
#include <cstring>
#include <functional>
#include <optional>
#include <utility>

namespace {
using Change = std::function<void( QVariantMap& )>;
struct SpecCase {
    Change change;
    const char* code;
    const char* path;
};
QVariantMap jsonRoundTrip( const QVariantMap& value )
{
    return QJsonDocument::fromJson( QJsonDocument( QJsonObject::fromVariantMap( value ) ).toJson() )
        .object()
        .toVariantMap();
}
QVariantMap specWire()
{
    return { { "schemaVersion", 1 },
             { "subpattern", 0 },
             { "captures", QVariantList{ QVariantMap{ { "capture", "value" },
                                                      { "fieldId", "value" },
                                                      { "name", "Value" },
                                                      { "unit", "ms" },
                                                      { "type", "uint64" },
                                                      { "role", "measure" } },
                                         QVariantMap{ { "capture", 2 },
                                                      { "fieldId", "label" },
                                                      { "name", "Label" },
                                                      { "type", "string" } } } } };
}
CaptureDatasetSpec spec( const QVariantMap& wire = specWire() )
{
    auto decoded = decodeCaptureDatasetSpec( wire );
    INFO( decoded.error.code.toStdString() );
    REQUIRE( decoded.value );
    return *decoded.value;
}
QVariantMap group( int number, const QString& name, const std::optional<QString>& value )
{
    return { { "number", number },
             { "name", name },
             { "matched", value.has_value() },
             { "value", value ? QVariant( *value ) : QVariant() },
             { "startUtf16", 0 },
             { "lengthUtf16", value ? value->size() : 0 } };
}
// One subpattern (index 0); `value` and `label` are groups 1 and 2. No value: no match.
QVariantMap rawRow( quint64 line, std::optional<QString> value, std::optional<QString> label = {},
                    bool subpatternMatched = true )
{
    QVariantList matches;
    if ( subpatternMatched )
        matches.push_back( QVariantMap{
            { "startUtf16", 0 },
            { "lengthUtf16", 1 },
            { "groups", QVariantList{ group( 0, {}, QStringLiteral( "x" ) ),
                                      group( 1, QStringLiteral( "value" ), value ),
                                      group( 2, QStringLiteral( "label" ), label ) } } } );
    return { { "lineNumber", QVariant::fromValue( line ) },
             { "text", QStringLiteral( "line" ) },
             { "matched", subpatternMatched },
             { "subpatterns",
               QVariantList{ QVariantMap{
                   { "index", 0 }, { "matched", subpatternMatched }, { "matches", matches } } } },
             { "offsetConvention", "zero-based UTF-16" } };
}
QVariantMap status( const QString& state = QStringLiteral( "completed" ), bool complete = true,
                    const QString& reason = {}, const QString& jobId = QStringLiteral( "job-1" ) )
{
    return { { "jobId", jobId },        { "kind", "regex" },      { "state", state },
             { "reason", reason },      { "complete", complete }, { "requestRevision", "7" },
             { "sourceRevision", "3" }, { "historical", false },  { "newerDataAvailable", false },
             { "resultRecords", 0 } };
}
// A results() page; its state, completeness and reason are those of `job`.
QVariantMap results( const QVariantList& rows, const QString& next = {},
                     const QString& jobId = QStringLiteral( "job-1" ),
                     const QVariantMap& job = status() )
{
    return { { "jobId", jobId },
             { "rows", rows },
             { "requestRevision", "7" },
             { "source", QVariantMap{} },
             { "nextCursor", next },
             { "state", job.value( "state" ) },
             { "complete", job.value( "complete" ) },
             { "reason", job.value( "reason" ) } };
}
DatasetPage page( const QVariantMap& jobStatus, const QVariantMap& resultsPage,
                  const CaptureDatasetSpec& captures = spec(), bool firstPage = true,
                  quint64 firstRow = 0 )
{
    auto decoded
        = decodeCaptureDatasetPage( jobStatus, resultsPage, captures, firstPage, firstRow );
    INFO( decoded.error.code.toStdString() << " " << decoded.error.fieldId.toStdString() );
    REQUIRE( decoded.value );
    // Every produced envelope decodes with the generic F01g codec, also after JSON.
    const auto wire = encodeDatasetPage( *decoded.value );
    auto again = decodeDatasetPage( jsonRoundTrip( wire ) );
    INFO( again.error.code.toStdString() << " " << again.error.fieldId.toStdString() );
    REQUIRE( again.value );
    CHECK( jsonRoundTrip( encodeDatasetPage( *again.value ) ) == jsonRoundTrip( wire ) );
    return std::move( *decoded.value );
}
DatasetDescriptor descriptor( const QVariantMap& jobStatus )
{
    auto described = describeCaptureDataset( jobStatus, spec() );
    INFO( described.error.code.toStdString() );
    REQUIRE( described.value );
    const auto wire = encodeDatasetDescriptor( *described.value );
    auto again = decodeDatasetDescriptor( jsonRoundTrip( wire ) );
    INFO( again.error.code.toStdString() << " " << again.error.fieldId.toStdString() );
    REQUIRE( again.value );
    CHECK( jsonRoundTrip( encodeDatasetDescriptor( *again.value ) ) == jsonRoundTrip( wire ) );
    return std::move( *described.value );
}
QVariantMap matchOf( const QString& value )
{
    return { { "startUtf16", 0 },
             { "lengthUtf16", 1 },
             { "groups",
               QVariantList{ group( 0, {}, value ), group( 1, QStringLiteral( "value" ), value ),
                             group( 2, QStringLiteral( "label" ), {} ) } } };
}
QVariantMap subpatternOf( int index, const QVariantList& matches )
{
    return { { "index", index }, { "matched", !matches.isEmpty() }, { "matches", matches } };
}
QVariantMap rowOf( quint64 line, const QVariantList& subpatterns )
{
    return { { "lineNumber", QVariant::fromValue( line ) },
             { "text", QStringLiteral( "line" ) },
             { "matched", true },
             { "subpatterns", subpatterns },
             { "offsetConvention", "zero-based UTF-16" } };
}
class AcceptAll : public IDatasetReferenceLookup {
public:
    cilogg::DataStatus check( DatasetReferenceKind, const DatasetRevisionStamp&,
                              const QString& ) const override
    {
        return { true, {} };
    }
};
QVariantMap captureAt( int index )
{
    return specWire().value( "captures" ).toList().at( index ).toMap();
}
void setCapture( QVariantMap& wire, int index, const char* key, const QVariant& value )
{
    auto list = wire[ "captures" ].toList();
    auto column = list[ index ].toMap();
    column[ QString::fromLatin1( key ) ] = value;
    list[ index ] = column;
    wire[ "captures" ] = list;
}
QVariantMap typedSpecWire( const char* type )
{
    auto wire = specWire();
    setCapture( wire, 0, "type", QString::fromLatin1( type ) );
    return wire;
}
// Seven string captures of the `value` group.
CaptureDatasetSpec wideSpec()
{
    QVariantList captures;
    for ( int i = 0; i < CaptureDatasetLimits::MaxCaptures; ++i )
        captures.push_back( QVariantMap{ { "capture", "value" },
                                         { "fieldId", QStringLiteral( "c%1" ).arg( i ) },
                                         { "name", QStringLiteral( "C%1" ).arg( i ) },
                                         { "type", "string" } } );
    return spec( { { "schemaVersion", 1 }, { "subpattern", 0 }, { "captures", captures } } );
}
// Retained rows of a fake job; a service cursor "s<n>" resumes at row n.
struct FakeResults {
    QVariantList rows;
    std::vector<int> requests;
    QVariantMap fetch( int offset, int count )
    {
        requests.push_back( count );
        const int end = std::min( offset + count, static_cast<int>( rows.size() ) );
        return results( rows.mid( offset, end - offset ),
                        end < rows.size() ? QStringLiteral( "s%1" ).arg( end ) : QString() );
    }
};
} // namespace

TEST_CASE( "Capture dataset specs round trip and keep their optional members",
           "[data][F01][capturedataset]" )
{
    const auto decoded = spec( jsonRoundTrip( specWire() ) );
    REQUIRE( decoded.captures.size() == 2 );
    CHECK( decoded.captures[ 0 ].capture == QVariant( QStringLiteral( "value" ) ) );
    CHECK( decoded.captures[ 1 ].capture.toInt() == 2 );
    CHECK( decoded.captures[ 1 ].role == DatasetRole::Measure );
    CHECK( decoded.captures[ 1 ].unit == QStringLiteral( "" ) );
    const auto wire = encodeCaptureDatasetSpec( decoded );
    CHECK( captureAt( 1 ).size() == 4 );
    CHECK( wire.value( "captures" ).toList().at( 1 ).toMap().value( "role" ) == "measure" );
    const auto again = spec( jsonRoundTrip( wire ) );
    CHECK( jsonRoundTrip( encodeCaptureDatasetSpec( again ) ) == jsonRoundTrip( wire ) );
}

TEST_CASE( "Capture dataset specs reject malformed members", "[data][F01][capturedataset]" )
{
    const std::vector<SpecCase> cases{
        { []( QVariantMap& w ) { w[ "schemaVersion" ] = 2; }, "unsupported_schema_version",
          "schemaVersion" },
        { []( QVariantMap& w ) { w[ "extra" ] = true; }, "invalid_capture_dataset_spec", "" },
        { []( QVariantMap& w ) { w.remove( "subpattern" ); }, "invalid_capture_dataset_spec",
          "subpattern" },
        { []( QVariantMap& w ) { w[ "subpattern" ] = -1; }, "invalid_subpattern", "subpattern" },
        { []( QVariantMap& w ) { w[ "subpattern" ] = 64; }, "invalid_subpattern", "subpattern" },
        { []( QVariantMap& w ) { w[ "subpattern" ] = 0.5; }, "invalid_subpattern", "subpattern" },
        { []( QVariantMap& w ) { w[ "subpattern" ] = "0"; }, "invalid_subpattern", "subpattern" },
        { []( QVariantMap& w ) { w[ "captures" ] = QVariantList{}; }, "empty_capture_list",
          "captures" },
        { []( QVariantMap& w ) { w[ "captures" ] = QVariantMap{}; }, "invalid_capture_dataset_spec",
          "captures" },
        { []( QVariantMap& w ) { setCapture( w, 0, "capture", 0 ); }, "invalid_capture",
          "captures[0].capture" },
        { []( QVariantMap& w ) { setCapture( w, 0, "capture", 129 ); }, "invalid_capture",
          "captures[0].capture" },
        { []( QVariantMap& w ) { setCapture( w, 0, "capture", true ); }, "invalid_capture",
          "captures[0].capture" },
        { []( QVariantMap& w ) { setCapture( w, 0, "capture", "" ); }, "invalid_capture",
          "captures[0].capture" },
        { []( QVariantMap& w ) { setCapture( w, 1, "fieldId", "physicalLine" ); },
          "reserved_field_id", "captures[1].fieldId" },
        { []( QVariantMap& w ) { setCapture( w, 1, "fieldId", "matched" ); }, "reserved_field_id",
          "captures[1].fieldId" },
        { []( QVariantMap& w ) { setCapture( w, 1, "fieldId", "value" ); }, "duplicate_field_id",
          "captures[1].fieldId" },
        { []( QVariantMap& w ) { setCapture( w, 1, "fieldId", "" ); }, "invalid_field_id",
          "captures[1].fieldId" },
        { []( QVariantMap& w ) { setCapture( w, 0, "name", "" ); }, "invalid_column_name",
          "captures[0].name" },
        { []( QVariantMap& w ) { setCapture( w, 0, "unit", QString( 65, 'u' ) ); },
          "invalid_column_unit", "captures[0].unit" },
        { []( QVariantMap& w ) { setCapture( w, 0, "unit", 1 ); }, "invalid_capture_dataset_spec",
          "captures[0].unit" },
        { []( QVariantMap& w ) { setCapture( w, 0, "type", "bool" ); }, "unsupported_capture_type",
          "captures[0].type" },
        { []( QVariantMap& w ) { setCapture( w, 0, "type", "timestamp" ); },
          "unsupported_capture_type", "captures[0].type" },
        { []( QVariantMap& w ) { setCapture( w, 0, "role", "time" ); }, "invalid_time_column",
          "captures[0].role" },
        { []( QVariantMap& w ) { setCapture( w, 0, "role", "axis" ); }, "unsupported_semantic_role",
          "captures[0].role" },
        { []( QVariantMap& w ) { setCapture( w, 0, "other", 1 ); }, "invalid_capture_dataset_spec",
          "captures[0]" },
    };
    for ( std::size_t i = 0; i < cases.size(); ++i ) {
        auto wire = specWire();
        cases[ i ].change( wire );
        const auto decoded = decodeCaptureDatasetSpec( wire );
        INFO( "case " << i << " " << decoded.error.code.toStdString() << " "
                      << decoded.error.fieldId.toStdString() );
        REQUIRE_FALSE( decoded.value );
        CHECK( decoded.error.code == QLatin1String( cases[ i ].code ) );
        CHECK( decoded.error.fieldId == QLatin1String( cases[ i ].path ) );
    }
    auto wire = specWire();
    QVariantList many;
    for ( int i = 0; i <= CaptureDatasetLimits::MaxCaptures; ++i ) {
        auto column = captureAt( 1 );
        column[ "fieldId" ] = QStringLiteral( "f%1" ).arg( i );
        many.push_back( column );
    }
    wire[ "captures" ] = many;
    CHECK( decodeCaptureDatasetSpec( wire ).error.code == "capture_limit" );
    many.removeLast();
    wire[ "captures" ] = many;
    CHECK( decodeCaptureDatasetSpec( wire ).value );
}

TEST_CASE( "Capture dataset schemas fix the line and matched columns",
           "[data][F01][capturedataset]" )
{
    const auto schema = captureDatasetSchema( spec() );
    REQUIRE( schema.value );
    const auto& columns = schema.value->columns();
    REQUIRE( columns.size() == 4 );
    CHECK( columns[ 0 ].fieldId == "physicalLine" );
    CHECK( columns[ 0 ].type == FieldType::UInt64 );
    CHECK( columns[ 0 ].semanticRole == DatasetRole::Dimension );
    CHECK_FALSE( columns[ 0 ].nullable );
    CHECK( columns[ 1 ].fieldId == "matched" );
    CHECK( columns[ 1 ].type == FieldType::Bool );
    CHECK_FALSE( columns[ 1 ].nullable );
    CHECK( columns[ 2 ].fieldId == "value" );
    CHECK( columns[ 2 ].unit == "ms" );
    CHECK( columns[ 2 ].nullable );
    CHECK( columns[ 3 ].type == FieldType::String );
    for ( const auto& change :
          std::vector<Change>{ []( QVariantMap& w ) { setCapture( w, 0, "type", "decimal" ); },
                               []( QVariantMap& w ) { setCapture( w, 0, "unit", "s" ); },
                               []( QVariantMap& w ) { setCapture( w, 1, "name", "Other" ); } } ) {
        auto wire = specWire();
        change( wire );
        const auto other = captureDatasetSchema( spec( wire ) );
        REQUIRE( other.value );
        CHECK( other.value->schemaId() != schema.value->schemaId() );
    }
    CaptureDatasetSpec invalid;
    CHECK( captureDatasetSchema( invalid ).error.code == "empty_capture_list" );
}

TEST_CASE( "Capture dataset pages convert values exactly and keep physical lines",
           "[data][F01][capturedataset]" )
{
    const QVariantList rows{
        rawRow( 42, QStringLiteral( "18446744073709551615" ), QStringLiteral( "a" ) ),
        rawRow( 43, {}, QStringLiteral( "b" ) ),
        rawRow( 50, QStringLiteral( "12x" ) ),
        rawRow( 60, {}, {}, false ),
    };
    // JSON turns lineNumber into a number of another QVariant type.
    const auto first = page( status(), jsonRoundTrip( results( rows ) ), spec(), true, 5 );
    REQUIRE( first.rows().size() == 4 );
    REQUIRE( first.schema() );
    CHECK( first.rows()[ 0 ].rowId() == "5" );
    CHECK( first.rows()[ 3 ].rowId() == "8" );
    const auto& values = first.rows()[ 0 ].values();
    REQUIRE( values.size() == 4 );
    CHECK( std::get<quint64>( values[ 0 ].payload() ) == 42 );
    CHECK( std::get<bool>( values[ 1 ].payload() ) );
    CHECK( std::get<quint64>( values[ 2 ].payload() ) == 18446744073709551615ULL );
    CHECK( values[ 2 ].rawLexeme() == QStringLiteral( "18446744073709551615" ) );
    CHECK( std::get<QString>( values[ 3 ].payload() ) == "a" );
    CHECK( std::get<quint64>( first.rows()[ 1 ].values()[ 0 ].payload() ) == 43 );
    CHECK( first.rows()[ 1 ].values()[ 2 ].tag() == FieldType::Missing );
    const auto& invalid = first.rows()[ 2 ].values()[ 2 ];
    CHECK( invalid.tag() == FieldType::Invalid );
    CHECK( invalid.rawLexeme() == QStringLiteral( "12x" ) );
    CHECK( std::get<InvalidValue>( invalid.payload() ).reason == "invalid_uint64" );
    CHECK( first.rows()[ 2 ].values()[ 3 ].tag() == FieldType::Missing );
    const auto& unmatched = first.rows()[ 3 ].values();
    CHECK( std::get<quint64>( unmatched[ 0 ].payload() ) == 60 );
    CHECK_FALSE( std::get<bool>( unmatched[ 1 ].payload() ) );
    CHECK( unmatched[ 2 ].tag() == FieldType::Missing );
    CHECK( unmatched[ 3 ].tag() == FieldType::Missing );
    CHECK_FALSE( first.nextCursor() );
    const auto later = page( status(), results( rows ), spec(), false, 0 );
    CHECK_FALSE( later.schema() );
    CHECK( later.rows()[ 0 ].rowId() == "0" );
}

TEST_CASE( "Capture dataset pages bind their cursor to the revision stamp",
           "[data][F01][capturedataset]" )
{
    const auto running = status( QStringLiteral( "running" ), false );
    const auto first
        = page( running, results( { rawRow( 1, QStringLiteral( "1" ) ) }, "token-1" ) );
    REQUIRE( first.nextCursor() );
    const auto token = first.nextCursor()->token();
    CHECK( token.startsWith( QStringLiteral( "token-1|query1:" ) ) );
    CHECK( captureServiceCursor( token, "job-1", spec() ).value == QStringLiteral( "token-1" ) );
    // The stamp covers the columns; the token covers the subpattern and capture groups, which a
    // spec can change while keeping every column.
    auto otherGroup = specWire();
    setCapture( otherGroup, 0, "capture", 1 );
    auto otherSubpattern = specWire();
    otherSubpattern[ "subpattern" ] = 1;
    for ( const auto& other : { spec( otherGroup ), spec( otherSubpattern ) } ) {
        CHECK(
            sameDatasetRevision( *captureDatasetStamp( running, other ).value, first.revision() ) );
        const auto stale = captureServiceCursor( token, "job-1", other );
        CHECK( stale.error.code == "stale_cursor" );
        CHECK( stale.error.fieldId == "cursor" );
        // The selection is public, but swapping it in breaks the MAC.
        auto parts = token.split( QLatin1Char( '|' ) );
        REQUIRE( parts.size() == 3 );
        parts[ 1 ] = describeCaptureDataset( running, other ).value->queryHash();
        const auto forged
            = captureServiceCursor( parts.join( QLatin1Char( '|' ) ), "job-1", other );
        CHECK( forged.error.code == "invalid_cursor" );
        CHECK( forged.error.fieldId == "cursor" );
    }
    // A token is bound to its job, and its MAC to every character.
    CHECK( captureServiceCursor( token, "job-2", spec() ).error.code == "invalid_cursor" );
    auto flipped = token;
    flipped[ flipped.size() - 1 ]
        = flipped.endsWith( QLatin1Char( '0' ) ) ? QLatin1Char( '1' ) : QLatin1Char( '0' );
    CHECK( captureServiceCursor( flipped, "job-1", spec() ).error.code == "invalid_cursor" );
    for ( const auto& malformed :
          { QStringLiteral( "token-1" ), QStringLiteral( "|x" ), QStringLiteral( "token-1|" ),
            QStringLiteral( "a|b|c|d" ), QStringLiteral( "|query1:x|00" ), QString() } )
        CHECK( captureServiceCursor( malformed, "job-1", spec() ).error.code == "invalid_cursor" );
    const auto& stamp = first.revision();
    CHECK( stamp.jobId() == "job-1" );
    CHECK( stamp.requestRevision() == 7 );
    CHECK( stamp.sourceManifestRevision() == 3 );
    CHECK( stamp.datasetRevision() == 1 );
    CHECK( stamp.schemaId() == captureDatasetSchema( spec() ).value->schemaId() );
    const auto current = captureDatasetStamp( running, spec() );
    REQUIRE( current.value );
    CHECK( sameDatasetRevision( *current.value, stamp ) );
    CHECK( checkPageCursor( *first.nextCursor(), *current.value, AcceptAll() ).ok );
    auto otherWire = specWire();
    setCapture( otherWire, 0, "type", "int64" );
    const auto otherSpec = captureDatasetStamp( running, spec( otherWire ) );
    REQUIRE( otherSpec.value );
    CHECK( checkPageCursor( *first.nextCursor(), *otherSpec.value, AcceptAll() ).error.code
           == "stale_cursor" );
    const auto otherJob = captureDatasetStamp(
        status( QStringLiteral( "running" ), false, {}, QStringLiteral( "job-2" ) ), spec() );
    REQUIRE( otherJob.value );
    CHECK( checkPageCursor( *first.nextCursor(), *otherJob.value, AcceptAll() ).error.code
           == "stale_cursor" );
    auto textJob = running;
    textJob.remove( "sourceRevision" );
    CHECK( captureDatasetStamp( textJob, spec() ).value->sourceManifestRevision() == 0 );
}

TEST_CASE( "Capture dataset completion follows the job state", "[data][F01][capturedataset]" )
{
    struct StateCase {
        QVariantMap status;
        DatasetState state;
        bool complete;
        const char* reason;
    };
    auto historical = status();
    historical[ "historical" ] = true;
    const std::vector<StateCase> cases{
        { status( QStringLiteral( "queued" ), false ), DatasetState::Running, false, "queued" },
        { status( QStringLiteral( "running" ), false ), DatasetState::Running, false, "running" },
        { status(), DatasetState::Complete, true, "" },
        { status( QStringLiteral( "completed" ), false, QStringLiteral( "result_limit" ) ),
          DatasetState::Cancelled, false, "result_limit" },
        { status( QStringLiteral( "cancelled" ), false, QStringLiteral( "source_closed" ) ),
          DatasetState::Cancelled, false, "source_closed" },
        { status( QStringLiteral( "failed" ), false, QStringLiteral( "worker_crashed" ) ),
          DatasetState::Failed, false, "worker_crashed" },
        { historical, DatasetState::Historical, true, "" },
    };
    for ( const auto& entry : cases ) {
        const auto described = descriptor( entry.status );
        INFO( datasetStateName( entry.state ).toStdString() );
        CHECK( described.completion().state == entry.state );
        CHECK( described.completion().complete == entry.complete );
        CHECK( described.completion().reason == QLatin1String( entry.reason ) );
        CHECK( described.exactness() == DatasetExactness::Exact );
        CHECK( isQueryHash( described.queryHash() ) );
        const auto typed = page( entry.status, results( {}, {}, "job-1", entry.status ) );
        CHECK( typed.completion().state == entry.state );
    }
    const auto failed
        = descriptor( status( QStringLiteral( "failed" ), false, QStringLiteral( "io_error" ) ) );
    REQUIRE( failed.completion().error );
    CHECK( failed.completion().error->code == "io_error" );
    auto newer = status( QStringLiteral( "running" ), false );
    newer[ "newerDataAvailable" ] = true;
    CHECK( page( newer, results( {}, {}, "job-1", newer ) ).flags().newerDataAvailable );
    CHECK( page( historical, results( {} ) ).flags().historical );
    // The query hash identifies the capture selection.
    auto otherWire = specWire();
    setCapture( otherWire, 0, "capture", 1 );
    CHECK( describeCaptureDataset( status(), spec( otherWire ) ).value->queryHash()
           != descriptor( status() ).queryHash() );
}

TEST_CASE( "Capture datasets refuse expired, value-count and mismatched jobs",
           "[data][F01][capturedataset]" )
{
    const QVariantMap expired{ { "reason", "job_expired" } };
    CHECK( describeCaptureDataset( expired, spec() ).error.code == "job_expired" );
    CHECK( decodeCaptureDatasetPage( expired, results( {} ), spec(), true, 0 ).error.code
           == "job_expired" );
    auto counts = status();
    counts[ "kind" ] = "value_counts";
    CHECK( describeCaptureDataset( counts, spec() ).error.code == "unsupported_dataset_kind" );
    CHECK( decodeCaptureDatasetPage( status(), expired, spec(), true, 0 ).error.code
           == "job_expired" );
    const auto otherJob = decodeCaptureDatasetPage(
        status(), results( {}, {}, QStringLiteral( "job-2" ) ), spec(), true, 0 );
    CHECK( otherJob.error.code == "invalid_results_page" );
    CHECK( otherJob.error.fieldId == "jobId" );
    auto badStatus = status();
    badStatus[ "requestRevision" ] = "07";
    CHECK( describeCaptureDataset( badStatus, spec() ).error.code == "invalid_job_status" );
    auto unknownGroup = specWire();
    setCapture( unknownGroup, 0, "capture", "missing" );
    const auto noGroup
        = decodeCaptureDatasetPage( status(), results( { rawRow( 1, QStringLiteral( "1" ) ) } ),
                                    spec( unknownGroup ), true, 0 );
    CHECK( noGroup.error.code == "unknown_capture_group" );
    CHECK( noGroup.error.fieldId == "rows[0].values[2]" );
    auto secondSubpattern = specWire();
    secondSubpattern[ "subpattern" ] = 1;
    CHECK( decodeCaptureDatasetPage( status(), results( { rawRow( 1, QStringLiteral( "1" ) ) } ),
                                     spec( secondSubpattern ), true, 0 )
               .error.code
           == "unknown_subpattern" );
    auto noLine = rawRow( 1, QStringLiteral( "1" ) );
    noLine[ "lineNumber" ] = 0;
    CHECK( decodeCaptureDatasetPage( status(), results( { noLine } ), spec(), true, 0 ).error.code
           == "invalid_result_row" );
}

TEST_CASE( "Capture dataset rows take the first match of the subpattern found by index",
           "[data][F01][capturedataset]" )
{
    auto second = specWire();
    second[ "subpattern" ] = 1;
    // The chosen subpattern is listed first; its first match is taken.
    const auto row = rowOf( 9, { subpatternOf( 1, { matchOf( QStringLiteral( "11" ) ),
                                                    matchOf( QStringLiteral( "22" ) ) } ),
                                 subpatternOf( 0, { matchOf( QStringLiteral( "33" ) ) } ) } );
    const auto typed = page( status(), results( { row } ), spec( second ) );
    REQUIRE( typed.rows().size() == 1 );
    CHECK( std::get<quint64>( typed.rows()[ 0 ].values()[ 2 ].payload() ) == 11 );
    const auto zero = page( status(), results( { row } ) );
    CHECK( std::get<quint64>( zero.rows()[ 0 ].values()[ 2 ].payload() ) == 33 );
    const auto noMatch = page(
        status(), results( { rowOf( 9, { subpatternOf( 1, {} ), subpatternOf( 0, {} ) } ) } ),
        spec( second ) );
    CHECK( noMatch.rows()[ 0 ].values()[ 2 ].tag() == FieldType::Missing );
}

TEST_CASE( "Capture dataset decimal and float values round trip exactly",
           "[data][F01][capturedataset]" )
{
    const auto decimals = page(
        status(),
        results( { rawRow( 1, QStringLiteral( "1.2300" ) ), rawRow( 2, QStringLiteral( "-1.5e3" ) ),
                   rawRow( 3, QStringLiteral( "1.2.3" ) ) } ),
        spec( typedSpecWire( "decimal" ) ) );
    const auto& trailing = std::get<DecimalValue>( decimals.rows()[ 0 ].values()[ 2 ].payload() );
    CHECK( trailing.coefficient == "12300" );
    CHECK( trailing.scale == 4 );
    const auto& exponent = std::get<DecimalValue>( decimals.rows()[ 1 ].values()[ 2 ].payload() );
    CHECK( exponent.coefficient == "-15" );
    CHECK( exponent.scale == -2 );
    CHECK( decimals.rows()[ 1 ].values()[ 2 ].rawLexeme() == QStringLiteral( "-1.5e3" ) );
    CHECK( decimals.rows()[ 2 ].values()[ 2 ].tag() == FieldType::Invalid );
    const auto floats = page(
        status(),
        results( { rawRow( 1, QStringLiteral( "-0.0" ) ), rawRow( 2, QStringLiteral( "0.1" ) ) } ),
        spec( typedSpecWire( "float64" ) ) );
    const auto negativeZero = std::get<double>( floats.rows()[ 0 ].values()[ 2 ].payload() );
    CHECK( negativeZero == 0.0 );
    CHECK( std::signbit( negativeZero ) );
    const auto tenth = std::get<double>( floats.rows()[ 1 ].values()[ 2 ].payload() );
    quint64 bits = 0;
    std::memcpy( &bits, &tenth, sizeof( bits ) );
    CHECK( bits == 0x3FB999999999999AULL );
    // The F01a wire form carries the exact bits.
    const auto wire = encodeDatasetPage( floats );
    const auto zeroWire
        = wire.value( "rows" ).toList().at( 0 ).toMap().value( "values" ).toList().at( 2 ).toMap();
    CHECK( zeroWire.value( "bits" ) == "8000000000000000" );
}

TEST_CASE( "Capture dataset conversion failures become Invalid values",
           "[data][F01][capturedataset]" )
{
    const auto lone = QString( QChar( 0xD800 ) ) + QStringLiteral( "1" );
    const auto typed
        = page( status(), results( { rawRow( 1, QStringLiteral( "abc" ) ), rawRow( 2, lone ) } ),
                spec( typedSpecWire( "int64" ) ) );
    const auto& text = typed.rows()[ 0 ].values()[ 2 ];
    CHECK( text.tag() == FieldType::Invalid );
    CHECK( text.rawLexeme() == QStringLiteral( "abc" ) );
    CHECK( std::get<InvalidValue>( text.payload() ).reason == "invalid_int64" );
    const auto& surrogate = typed.rows()[ 1 ].values()[ 2 ];
    CHECK( surrogate.tag() == FieldType::Invalid );
    CHECK( std::get<InvalidValue>( surrogate.payload() ).reason == "invalid_utf16" );
    CHECK( surrogate.rawLexeme()
           == QString( QChar( QChar::ReplacementCharacter ) ) + QStringLiteral( "1" ) );
}

TEST_CASE( "Capture dataset pages over the payload budget are split until every row is read",
           "[data][F01][capturedataset]" )
{
    // Seven string captures of one 600,000-unit group: 4.2 Mi units per row, so two rows exceed
    // the 8 Mi page budget and one row fits.
    const auto wide = wideSpec();
    FakeResults job;
    const QString large( 600000, QLatin1Char( 'x' ) );
    for ( quint64 line = 1; line <= 3; ++line )
        job.rows.push_back( rawRow( line * 10, large ) );
    QStringList rowIds;
    int offset = 0;
    bool firstPage = true;
    for ( int pages = 0; pages < 10; ++pages ) {
        const auto start = offset;
        auto typed = readCaptureDatasetPage(
            status(), wide, firstPage, static_cast<quint64>( start ), 1000,
            [ &job, start ]( int count ) { return job.fetch( start, count ); } );
        INFO( typed.error.code.toStdString() );
        REQUIRE( typed.value );
        CHECK( typed.value->rows().size() == 1 );
        CHECK( typed.value->schema().has_value() == firstPage );
        for ( const auto& row : typed.value->rows() )
            rowIds.push_back( row.rowId() );
        if ( !typed.value->nextCursor() )
            break;
        const auto next = captureServiceCursor( typed.value->nextCursor()->token(), "job-1", wide );
        REQUIRE( next.value );
        offset = next.value->mid( 1 ).toInt();
        firstPage = false;
    }
    CHECK( rowIds == QStringList{ "0", "1", "2" } );
    // Each oversized page is fetched again with half its rows; the last one fits as fetched.
    CHECK( job.requests == std::vector<int>{ 1000, 1, 1000, 1, 1000 } );
}

TEST_CASE( "Capture dataset pages take their completion from the results page",
           "[data][F01][capturedataset]" )
{
    // The job finished between the status and the results read: last rows, no next cursor.
    const auto running = status( QStringLiteral( "running" ), false );
    const auto finished = page( running, results( { rawRow( 1, QStringLiteral( "1" ) ) } ) );
    CHECK( finished.completion().state == DatasetState::Complete );
    CHECK( finished.completion().complete );
    CHECK_FALSE( finished.nextCursor() );
    // Historical and newerDataAvailable still come from the status.
    auto newer = running;
    newer[ "newerDataAvailable" ] = true;
    CHECK( page( newer, results( {} ) ).flags().newerDataAvailable );
    auto missingState = results( {} );
    missingState.remove( "state" );
    const auto shape = decodeCaptureDatasetPage( running, missingState, spec(), true, 0 );
    CHECK( shape.error.code == "invalid_results_page" );
    CHECK( shape.error.fieldId == "state" );
    const auto badCursor = decodeCaptureDatasetPage(
        running, QVariantMap{ { "reason", "invalid_cursor" } }, spec(), true, 0 );
    CHECK( badCursor.error.code == "invalid_cursor" );
    CHECK( badCursor.error.fieldId == "cursor" );
    const auto expired = decodeCaptureDatasetPage(
        running, QVariantMap{ { "reason", "job_expired" } }, spec(), true, 0 );
    CHECK( expired.error.fieldId == "jobId" );
}

TEST_CASE( "Capture dataset Invalid lexemes are cut to the text limit",
           "[data][F01][capturedataset]" )
{
    const int limit = FieldValueLimits::MaxTextUnits;
    const QString pair = QString( QChar( 0xD83D ) ) + QChar( 0xDE00 );
    const auto beforePair = QString( limit - 1, QLatin1Char( 'x' ) ) + pair + QStringLiteral( "y" );
    const auto plain = QString( limit + 1, QLatin1Char( 'x' ) );
    const auto typed = page( status(), results( { rawRow( 1, beforePair ), rawRow( 2, plain ) } ),
                             spec( typedSpecWire( "int64" ) ) );
    const auto& cutBefore = typed.rows()[ 0 ].values()[ 2 ];
    CHECK( cutBefore.tag() == FieldType::Invalid );
    CHECK( std::get<InvalidValue>( cutBefore.payload() ).reason == "value_limit" );
    REQUIRE( cutBefore.rawLexeme() );
    CHECK( cutBefore.rawLexeme()->size() == limit - 1 );
    CHECK( *cutBefore.rawLexeme() == QString( limit - 1, QLatin1Char( 'x' ) ) );
    const auto& cutPlain = typed.rows()[ 1 ].values()[ 2 ];
    CHECK( std::get<InvalidValue>( cutPlain.payload() ).reason == "value_limit" );
    REQUIRE( cutPlain.rawLexeme() );
    CHECK( cutPlain.rawLexeme()->size() == limit );
}

TEST_CASE( "Capture dataset pages stay within the JSON byte bound", "[data][F01][capturedataset]" )
{
    const auto wide = wideSpec();
    // 300,000 euro signs: 300,000 units but 900,000 bytes per value, 6.3 MB per row. Two rows
    // stay within the unit budget (4.2 Mi units) but exceed the byte bound.
    const QString euros( 300000, QChar( 0x20AC ) );
    FakeResults job;
    for ( quint64 line = 1; line <= 3; ++line )
        job.rows.push_back( rawRow( line, euros ) );
    QStringList rowIds;
    int offset = 0;
    for ( int pages = 0; pages < 10; ++pages ) {
        const auto start = offset;
        auto typed = readCaptureDatasetPage(
            status(), wide, pages == 0, static_cast<quint64>( start ), 1000,
            [ &job, start ]( int count ) { return job.fetch( start, count ); } );
        INFO( typed.error.code.toStdString() );
        REQUIRE( typed.value );
        CHECK( encodedCapturePageBytes( *typed.value ) <= CaptureDatasetLimits::MaxPageJsonBytes );
        for ( const auto& row : typed.value->rows() )
            rowIds.push_back( row.rowId() );
        if ( !typed.value->nextCursor() )
            break;
        offset = captureServiceCursor( typed.value->nextCursor()->token(), "job-1", wide )
                     .value->mid( 1 )
                     .toInt();
    }
    CHECK( rowIds == QStringList{ "0", "1", "2" } );
    CHECK( job.requests == std::vector<int>{ 1000, 1, 1000, 1, 1000 } );
    // A value whose JSON alone could exceed its share becomes Invalid value_limit, cut to fit,
    // so that a row of seven such values still fits one page.
    const QString huge( 400000, QChar( 0x20AC ) );
    const auto single
        = decodeCaptureDatasetPage( status(), results( { rawRow( 1, huge ) } ), wide, true, 0 );
    REQUIRE( single.value );
    const auto& value = single.value->rows()[ 0 ].values()[ 2 ];
    CHECK( value.tag() == FieldType::Invalid );
    CHECK( std::get<InvalidValue>( value.payload() ).reason == "value_limit" );
    REQUIRE( value.rawLexeme() );
    CHECK( value.rawLexeme()->size() < huge.size() );
    CHECK( value.rawLexeme()->toUtf8().size() + 1024 <= CaptureDatasetLimits::MaxValueJsonBytes );
    CHECK( encodedCapturePageBytes( *single.value ) <= CaptureDatasetLimits::MaxPageJsonBytes );
}

TEST_CASE( "Capture dataset paging stops when a fetch ignores the requested count",
           "[data][F01][capturedataset]" )
{
    struct Case {
        QString text;
        const char* code;
    };
    // Over the byte bound only (non-ASCII), and over the payload unit budget.
    const std::vector<Case> cases{ { QString( 300000, QChar( 0x20AC ) ), "page_byte_limit" },
                                   { QString( 600000, QLatin1Char( 'x' ) ),
                                     "page_payload_limit" } };
    for ( const auto& entry : cases ) {
        FakeResults job;
        for ( quint64 line = 1; line <= 3; ++line )
            job.rows.push_back( rawRow( line, entry.text ) );
        std::vector<int> asked;
        const auto typed = readCaptureDatasetPage( status(), wideSpec(), true, 0, 1000,
                                                   [ &job, &asked ]( int count ) {
                                                       asked.push_back( count );
                                                       return job.fetch( 0, 1000 );
                                                   } );
        CHECK_FALSE( typed.value );
        CHECK( typed.error.code == QLatin1String( entry.code ) );
        CHECK( asked == std::vector<int>{ 1000, 1 } );
    }
}

TEST_CASE( "Capture dataset names select the first matched group of that name",
           "[data][F01][capturedataset]" )
{
    // (?J)(?<v>a)|(?<v>b) on "b": group 1 is unmatched, group 2 matched.
    const QVariantMap match{
        { "startUtf16", 0 },
        { "lengthUtf16", 1 },
        { "groups", QVariantList{ group( 0, {}, QStringLiteral( "7" ) ),
                                  group( 1, QStringLiteral( "v" ), {} ),
                                  group( 2, QStringLiteral( "v" ), QStringLiteral( "7" ) ) } }
    };
    auto byName = specWire();
    setCapture( byName, 0, "capture", "v" );
    const auto typed = page( status(), results( { rowOf( 1, { subpatternOf( 0, { match } ) } ) } ),
                             spec( byName ) );
    CHECK( std::get<quint64>( typed.rows()[ 0 ].values()[ 2 ].payload() ) == 7 );
    // No matched group of the name: Missing.
    auto noneMatched = match;
    noneMatched[ "groups" ] = QVariantList{ group( 0, {}, QStringLiteral( "7" ) ),
                                            group( 1, QStringLiteral( "v" ), {} ),
                                            group( 2, QStringLiteral( "v" ), {} ) };
    const auto missing
        = page( status(), results( { rowOf( 1, { subpatternOf( 0, { noneMatched } ) } ) } ),
                spec( byName ) );
    CHECK( missing.rows()[ 0 ].values()[ 2 ].tag() == FieldType::Missing );
}

TEST_CASE( "Capture dataset JSON byte estimates bound Qt's encoding",
           "[data][F01][capturedataset]" )
{
    const QString pair = QString( QChar( 0xD83D ) ) + QChar( 0xDE00 );
    const std::vector<QString> classes{ QString( QChar( 0x0000 ) ), QString( QChar( 0x001F ) ),
                                        QStringLiteral( "\n" ),     QStringLiteral( "\"" ),
                                        QStringLiteral( "\\" ),     QString( QChar( 0x007F ) ),
                                        QString( QChar( 0x0080 ) ), QString( QChar( 0x07FF ) ),
                                        QString( QChar( 0x0800 ) ), QString( QChar( 0x2028 ) ),
                                        QString( QChar( 0x2029 ) ), pair,
                                        QStringLiteral( "a" ) };
    const auto compact = []( const FieldValue& value ) {
        return static_cast<qint64>(
            QJsonDocument( QJsonObject::fromVariantMap( encodeFieldValue( value ) ) )
                .toJson( QJsonDocument::Compact )
                .size() );
    };
    for ( const auto& unit : classes ) {
        const auto text = unit.repeated( 1000 );
        INFO( "unit " << unit.at( 0 ).unicode() );
        const auto string = makeFieldValue( text );
        REQUIRE( string.value );
        CHECK( captureValueJsonBytes( *string.value ) >= compact( *string.value ) );
        const auto invalid
            = makeFieldValue( InvalidValue{ QStringLiteral( "value_limit" ) }, text );
        REQUIRE( invalid.value );
        CHECK( captureValueJsonBytes( *invalid.value ) >= compact( *invalid.value ) );
    }
    // Seven captures of 1,048,576 control characters (six JSON bytes each) still fit one page.
    const QString controls( FieldValueLimits::MaxTextUnits, QChar( 0x0001 ) );
    const auto typed = decodeCaptureDatasetPage( status(), results( { rawRow( 1, controls ) } ),
                                                 wideSpec(), true, 0 );
    REQUIRE( typed.value );
    CHECK( typed.value->rows()[ 0 ].values()[ 2 ].tag() == FieldType::Invalid );
    CHECK( encodedCapturePageBytes( *typed.value ) <= CaptureDatasetLimits::MaxPageJsonBytes );
}

TEST_CASE( "Capture dataset pages report a retained row too large for any results page",
           "[data][F01][capturedataset]" )
{
    // results() gives no rows and a cursor at the same position when the row there alone
    // exceeds its page byte bound.
    auto three = status();
    three[ "resultRecords" ] = 3;
    std::vector<int> asked;
    const auto stuck
        = readCaptureDatasetPage( three, spec(), false, 1, 50, [ &asked ]( int count ) {
              asked.push_back( count );
              return results( {}, QStringLiteral( "same" ) );
          } );
    CHECK( stuck.error.code == "result_row_too_large" );
    CHECK( stuck.error.fieldId == "cursor" );
    CHECK( asked == std::vector<int>{ 50 } );
    // An ended job has every row retained: an empty page with a cursor is the same case.
    const auto ended = decodeCaptureDatasetPage( status(), results( {}, QStringLiteral( "same" ) ),
                                                 spec(), false, 0 );
    CHECK( ended.error.code == "result_row_too_large" );
    // A running job without new rows still gives an empty page with its cursor.
    auto running = status( QStringLiteral( "running" ), false );
    running[ "resultRecords" ] = 3;
    const auto waiting = page( running, results( {}, QStringLiteral( "same" ), "job-1", running ),
                               spec(), false, 3 );
    CHECK( waiting.rows().empty() );
    CHECK( waiting.nextCursor() );
    // A running job with a retained row at the position: the row is too large, not pending.
    const auto runningStuck
        = readCaptureDatasetPage( running, spec(), false, 1, 50, [ &running ]( int ) {
              return results( {}, QStringLiteral( "same" ), "job-1", running );
          } );
    CHECK( runningStuck.error.code == "result_row_too_large" );
    CHECK( runningStuck.error.fieldId == "cursor" );
    auto noRecords = status();
    noRecords.remove( "resultRecords" );
    const auto shape = describeCaptureDataset( noRecords, spec() );
    CHECK( shape.error.code == "invalid_job_status" );
    CHECK( shape.error.fieldId == "resultRecords" );
}
