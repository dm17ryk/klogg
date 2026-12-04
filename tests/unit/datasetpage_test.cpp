// Copyright (C) 2026 CILogg contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "datasetpage.h"
#include <QJsonDocument>
#include <QJsonObject>
#include <catch2/catch.hpp>
#include <functional>
#include <utility>

namespace {
using Change = std::function<void( QVariantMap& )>;
struct DecodeCase {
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
// Column 0: non-nullable UInt64; column 1: nullable String.
DatasetSchema schema()
{
    auto value = makeDatasetSchema( { { QStringLiteral( "line" ),
                                        QStringLiteral( "Line" ),
                                        FieldType::UInt64,
                                        {},
                                        DatasetRole::Dimension,
                                        {},
                                        false,
                                        false },
                                      { QStringLiteral( "message" ),
                                        QStringLiteral( "Message" ),
                                        FieldType::String,
                                        {},
                                        DatasetRole::Unspecified,
                                        {},
                                        true,
                                        false } } );
    REQUIRE( value.value );
    return *value.value;
}
DatasetRevisionStamp stamp( quint64 dataset = 18446744073709551615ULL,
                            QString schemaId = schema().schemaId() )
{
    auto value = makeDatasetRevisionStamp( QStringLiteral( "job-A" ), dataset, 3, 4,
                                           std::move( schemaId ) );
    REQUIRE( value.value );
    return *value.value;
}
FieldValue field( ValuePayload payload, std::optional<QString> raw = {} )
{
    auto result = makeFieldValue( std::move( payload ), std::move( raw ) );
    REQUIRE( result.value );
    return *result.value;
}
DatasetRow row( QString id, std::vector<FieldValue> values )
{
    auto result = makeDatasetRow( std::move( id ), std::move( values ) );
    REQUIRE( result.value );
    return *result.value;
}
std::vector<DatasetRow> rows()
{
    return { row( QStringLiteral( "r1" ),
                  { field( quint64( 18446744073709551615ULL ) ), field( QStringLiteral( "a" ) ) } ),
             row( QStringLiteral( "r2" ), { field( quint64( 0 ) ), field( NullValue{} ) } ) };
}
DatasetReference cursor( DatasetRevisionStamp revision = stamp(),
                         DatasetReferenceKind kind = DatasetReferenceKind::Cursor,
                         QString token = QStringLiteral( "next-1" ) )
{
    auto result = makeDatasetReference( kind, std::move( revision ), std::move( token ) );
    REQUIRE( result.value );
    return *result.value;
}
DatasetCompletion done()
{
    return { DatasetState::Complete, true, {}, {} };
}
DatasetCompletion running()
{
    return { DatasetState::Running, false, QStringLiteral( "scanning" ), {} };
}
DataError failedError( QString code = QStringLiteral( "io_error" ) )
{
    return { std::move( code ), QStringLiteral( "Read failed" ), QStringLiteral( "message" ), {} };
}
DatasetPage page()
{
    auto result = makeDatasetPage( stamp(), rows(), cursor(), done(), { false, true }, schema() );
    REQUIRE( result.value );
    return *result.value;
}
QString hash()
{
    QueryStageDraft draft;
    draft.stageId = QStringLiteral( "s" );
    auto stage = makeQueryStage( draft );
    REQUIRE( stage.value );
    auto spec = makeQuerySpec( QStringLiteral( "q" ), 1, { *stage.value } );
    REQUIRE( spec.value );
    return queryHash( *spec.value );
}
DataResult<DatasetDescriptor> descriptor( DatasetCompletion completion,
                                          DatasetExactness exactness = DatasetExactness::Exact )
{
    return makeDatasetDescriptor( stamp(), schema(), hash(), exactness, std::move( completion ) );
}
struct Owner final : IDatasetReferenceLookup {
    std::optional<cilogg::DataStatus> forced;
    mutable int calls = 0;
    cilogg::DataStatus check( DatasetReferenceKind, const DatasetRevisionStamp&,
                              const QString& token ) const override
    {
        ++calls;
        if ( forced )
            return *forced;
        if ( token == QLatin1String( "next-1" ) )
            return { true, {} };
        return { false, { QStringLiteral( "invalid_cursor" ), {}, {}, {} } };
    }
};
void setRow( QVariantMap& wire, const QString& key, const QVariant& item )
{
    auto list = wire.value( "rows" ).toList();
    auto first = list[ 0 ].toMap();
    first.insert( key, item );
    list[ 0 ] = first;
    wire.insert( "rows", list );
}
void setError( QVariantMap& wire, const QString& key, const QVariant& item )
{
    auto error = wire.value( "error" ).toMap();
    error.insert( key, item );
    wire.insert( "error", error );
}
template <class Decoder>
void checkCases( const QVariantMap& good, const std::vector<DecodeCase>& cases, Decoder decoder )
{
    for ( const auto& item : cases ) {
        auto wire = good;
        item.change( wire );
        const auto result = decoder( jsonRoundTrip( wire ) );
        INFO( item.code << " at " << item.path );
        CHECK_FALSE( result.value );
        CHECK( result.error.code == item.code );
        CHECK( result.error.fieldId == item.path );
    }
}
} // namespace

TEST_CASE( "F01g dataset pages round trip exactly through JSON", "[data][F01][datasetpage]" )
{
    const auto original = page();
    const auto wire = encodeDatasetPage( original );
    CHECK( wire.value( "revision" ).toMap().value( "datasetRevision" ).toString()
           == "18446744073709551615" );
    CHECK( wire.value( "state" ).toString() == "complete" );
    const auto decoded = decodeDatasetPage( jsonRoundTrip( wire ) );
    REQUIRE( decoded.value );
    CHECK( encodeDatasetPage( *decoded.value ) == wire );
    CHECK( sameDatasetRevision( decoded.value->revision(), original.revision() ) );
    REQUIRE( decoded.value->rows().size() == 2 );
    CHECK( std::get<quint64>( decoded.value->rows()[ 0 ].values()[ 0 ].payload() )
           == 18446744073709551615ULL );
    CHECK( decoded.value->rows()[ 1 ].values()[ 1 ].tag() == FieldType::Null );
    REQUIRE( decoded.value->nextCursor() );
    CHECK( decoded.value->nextCursor()->token() == "next-1" );
    REQUIRE( decoded.value->schema() );
    CHECK( decoded.value->schema()->schemaId() == schema().schemaId() );
    CHECK( decoded.value->completion().state == DatasetState::Complete );
    CHECK( decoded.value->completion().complete );
    CHECK_FALSE( decoded.value->flags().historical );
    CHECK( decoded.value->flags().newerDataAvailable );

    auto last = makeDatasetPage( stamp(), {}, {}, running(), { true, false } );
    REQUIRE( last.value );
    const auto bare = encodeDatasetPage( *last.value );
    CHECK_FALSE( bare.contains( "nextCursor" ) );
    CHECK_FALSE( bare.contains( "schema" ) );
    CHECK_FALSE( bare.contains( "error" ) );
    const auto bareDecoded = decodeDatasetPage( jsonRoundTrip( bare ) );
    REQUIRE( bareDecoded.value );
    CHECK( encodeDatasetPage( *bareDecoded.value ) == bare );
    CHECK( bareDecoded.value->completion().reason == "scanning" );
}
TEST_CASE( "F01g an unknown or failed job is not an empty partial page",
           "[data][F01][datasetpage]" )
{
    const DatasetCompletion failed{ DatasetState::Failed, false, QStringLiteral( "job expired" ),
                                    failedError( QStringLiteral( "expired_job" ) ) };
    auto expired = makeDatasetPage( stamp(), {}, {}, failed, {} );
    REQUIRE( expired.value );
    auto partial = makeDatasetPage( stamp(), {}, {}, running(), {} );
    REQUIRE( partial.value );
    const auto expiredWire = encodeDatasetPage( *expired.value );
    CHECK( expiredWire != encodeDatasetPage( *partial.value ) );
    const auto decoded = decodeDatasetPage( jsonRoundTrip( expiredWire ) );
    REQUIRE( decoded.value );
    CHECK( decoded.value->completion().state == DatasetState::Failed );
    REQUIRE( decoded.value->completion().error );
    CHECK( decoded.value->completion().error->code == "expired_job" );
    CHECK( encodeDatasetPage( *decoded.value ) == expiredWire );

    const auto code = []( DatasetCompletion completion ) {
        return makeDatasetPage( stamp(), {}, {}, std::move( completion ), {} ).error.code;
    };
    CHECK( code( { DatasetState::Failed, false, QStringLiteral( "x" ), {} } ) == "missing_error" );
    CHECK( code( { DatasetState::Running, true, {}, {} } ) == "inconsistent_completion" );
    CHECK( code( { DatasetState::Cancelled, false, {}, {} } ) == "missing_reason" );
    CHECK( code( { DatasetState::Complete, true, {}, failedError() } ) == "unexpected_error" );
    CHECK( makeDatasetPage( stamp(), {}, {},
                            { DatasetState::Cancelled, false, QStringLiteral( "cancelled" ),
                              failedError( QStringLiteral( "cancelled" ) ) },
                            {} )
               .value );
}
TEST_CASE( "F01g a page cursor belongs to the page revision", "[data][F01][datasetpage]" )
{
    const auto other = cursor( stamp( 7 ) );
    auto made = makeDatasetPage( stamp(), rows(), other, done(), {} );
    CHECK( made.error.code == "cursor_revision_mismatch" );
    CHECK( made.error.fieldId == "nextCursor" );
    CHECK( makeDatasetPage( stamp(), rows(), cursor( stamp(), DatasetReferenceKind::Lineage ),
                            done(), {} )
               .error.code
           == "invalid_cursor_kind" );
}
TEST_CASE( "F01g page cursor checks keep the owner's own codes", "[data][F01][datasetpage]" )
{
    Owner owner;
    CHECK( checkPageCursor( cursor(), stamp(), owner ).ok );
    CHECK( owner.calls == 1 );
    // Only another revision is stale; the owner is not consulted.
    auto stale = checkPageCursor( cursor( stamp( 7 ) ), stamp(), owner );
    CHECK( stale.error.code == "stale_cursor" );
    CHECK( owner.calls == 1 );
    auto unknown = checkPageCursor(
        cursor( stamp(), DatasetReferenceKind::Cursor, QStringLiteral( "forged" ) ), stamp(),
        owner );
    CHECK_FALSE( unknown.ok );
    CHECK( unknown.error.code == "invalid_cursor" );
    owner.forced = cilogg::DataStatus{
        false, { QStringLiteral( "expired_job" ), QStringLiteral( "Expired" ), {}, {} }
    };
    auto expired = checkPageCursor( cursor(), stamp(), owner );
    CHECK( expired.error.code == "expired_job" );
    CHECK( expired.error.message == "Expired" );
    owner.forced = cilogg::DataStatus{};
    CHECK( checkPageCursor( cursor(), stamp(), owner ).error.code == "invalid_lookup_result" );
    CHECK( checkPageCursor( cursor( stamp(), DatasetReferenceKind::Lineage ), stamp(), owner )
               .error.code
           == "invalid_cursor_kind" );
}
TEST_CASE( "F01g page rows match the schema and each other", "[data][F01][datasetpage]" )
{
    auto narrow = rows();
    narrow.push_back( row( QStringLiteral( "r3" ), { field( quint64( 1 ) ) } ) );
    auto result = makeDatasetPage( stamp(), narrow, {}, done(), {}, schema() );
    CHECK( result.error.code == "row_value_count_mismatch" );
    CHECK( result.error.fieldId == "rows[2].values" );
    // Without a schema the rows still agree with one another.
    CHECK( makeDatasetPage( stamp(), narrow, {}, done(), {} ).error.code
           == "row_value_count_mismatch" );
    std::vector<DatasetRow> single{ row( QStringLiteral( "r" ), { field( true ) } ) };
    CHECK( makeDatasetPage( stamp(), single, {}, done(), {} ).value );
    CHECK( makeDatasetPage( stamp(), single, {}, done(), {}, schema() ).error.code
           == "row_value_count_mismatch" );
    auto duplicate = rows();
    const auto first = duplicate[ 0 ];
    duplicate.push_back( first );
    result = makeDatasetPage( stamp(), duplicate, {}, done(), {} );
    CHECK( result.error.code == "duplicate_row_id" );
    CHECK( result.error.fieldId == "rows[2].rowId" );
    CHECK( makeDatasetPage( stamp( 1, QStringLiteral( "schema-other" ) ), rows(), {}, done(), {},
                            schema() )
               .error.code
           == "schema_revision_mismatch" );
}
TEST_CASE( "F01g page values fit their schema columns", "[data][F01][datasetpage]" )
{
    const auto make = []( FieldValue line, FieldValue message, bool withSchema = true ) {
        std::vector<DatasetRow> list{ rows()[ 0 ],
                                      row( QStringLiteral( "x" ), { line, message } ) };
        return makeDatasetPage( stamp(), list, {}, done(), {},
                                withSchema ? std::optional<DatasetSchema>( schema() )
                                           : std::nullopt );
    };
    const auto invalid
        = field( InvalidValue{ QStringLiteral( "invalid_uint64" ) }, QStringLiteral( "x1" ) );
    // Missing and Invalid fit any column; Null only a nullable one.
    CHECK( make( field( MissingValue{} ), field( MissingValue{} ) ).value );
    CHECK( make( invalid, invalid ).value );
    CHECK( make( field( quint64( 1 ) ), field( NullValue{} ) ).value );
    const std::pair<std::pair<FieldValue, FieldValue>, const char*> mismatches[] = {
        { { field( QStringLiteral( "1" ) ), field( QStringLiteral( "a" ) ) }, "rows[1].values[0]" },
        { { field( NullValue{} ), field( QStringLiteral( "a" ) ) }, "rows[1].values[0]" },
        { { field( qint64( 1 ) ), field( QStringLiteral( "a" ) ) }, "rows[1].values[0]" },
        { { field( quint64( 1 ) ), field( qint64( 2 ) ) }, "rows[1].values[1]" },
        { { field( quint64( 1 ) ), field( true ) }, "rows[1].values[1]" },
    };
    for ( const auto& item : mismatches ) {
        const auto result = make( item.first.first, item.first.second );
        CHECK( result.error.code == "row_value_type_mismatch" );
        CHECK( result.error.fieldId == item.second );
        CHECK( make( item.first.first, item.first.second, false ).value );
    }
}
TEST_CASE( "F01g page limits accept the limit and reject limit plus one",
           "[data][F01][datasetpage]" )
{
    using namespace DatasetPageLimits;
    std::vector<DatasetRow> many;
    for ( int i = 0; i < MaxPageRows; ++i )
        many.push_back( row( QString::number( i ), { field( true ) } ) );
    CHECK( makeDatasetPage( stamp(), many, {}, done(), {} ).value );
    many.push_back( row( QStringLiteral( "extra" ), { field( true ) } ) );
    CHECK( makeDatasetPage( stamp(), many, {}, done(), {} ).error.code == "page_row_limit" );

    std::vector<FieldValue> wide( static_cast<std::size_t>( MaxRowValues ), field( true ) );
    CHECK( makeDatasetRow( QStringLiteral( "r" ), wide ).value );
    wide.push_back( field( true ) );
    CHECK( makeDatasetRow( QStringLiteral( "r" ), wide ).error.code == "row_value_limit" );
    CHECK( makeDatasetRow( QString( MaxRowIdUnits, QLatin1Char( 'r' ) ), {} ).value );
    CHECK( makeDatasetRow( QString( MaxRowIdUnits + 1, QLatin1Char( 'r' ) ), {} ).error.code
           == "invalid_row_id" );
    CHECK( makeDatasetRow( {}, {} ).error.code == "invalid_row_id" );
    CHECK( makeDatasetRow( QStringLiteral( "a\nb" ), {} ).error.code == "invalid_row_id" );

    const auto text = field( QString( FieldValueLimits::MaxTextUnits, QLatin1Char( 'x' ) ) );
    const auto perRow = fieldValuePayloadUnits( text );
    std::vector<DatasetRow> heavy;
    for ( qint64 used = 0; used + perRow <= MaxPagePayloadUnits; used += perRow )
        heavy.push_back( row( QString::number( heavy.size() ), { text } ) );
    CHECK( makeDatasetPage( stamp(), heavy, {}, done(), {} ).value );
    heavy.push_back( row( QStringLiteral( "extra" ), { text } ) );
    CHECK( makeDatasetPage( stamp(), heavy, {}, done(), {} ).error.code == "page_payload_limit" );
}
TEST_CASE( "F01g page decoding enforces the row limits", "[data][F01][datasetpage]" )
{
    using namespace DatasetPageLimits;
    const auto good = encodeDatasetPage( page() );
    const auto template_ = good.value( "rows" ).toList()[ 0 ].toMap();
    // Over the limit, the first element is malformed: only the pre-check can report the limit.
    const auto withRows = [ & ]( int count, bool malformed ) {
        QVariantList list;
        for ( int i = 0; i < count; ++i ) {
            auto item = template_;
            item.insert( "rowId", QString::number( i ) );
            list.push_back( item );
        }
        if ( malformed )
            list[ 0 ] = 1;
        auto wire = good;
        wire.insert( "rows", list );
        return decodeDatasetPage( jsonRoundTrip( wire ) );
    };
    CHECK( withRows( MaxPageRows, false ).value );
    CHECK( withRows( MaxPageRows, true ).error.code == "invalid_dataset_row" );
    const auto over = withRows( MaxPageRows + 1, true );
    CHECK( over.error.code == "page_row_limit" );
    CHECK( over.error.fieldId == "rows" );

    QVariantList values;
    for ( int i = 0; i <= MaxRowValues; ++i )
        values.push_back( encodeFieldValue( field( true ) ) );
    auto wire = good;
    wire.remove( "schema" );
    values[ 0 ] = 1;
    setRow( wire, "values", values );
    const auto wide = decodeDatasetPage( jsonRoundTrip( wire ) );
    CHECK( wide.error.code == "row_value_limit" );
    CHECK( wide.error.fieldId == "rows[0].values" );
}
TEST_CASE( "F01g page decoding rejects loose envelopes with paths", "[data][F01][datasetpage]" )
{
    const auto other = encodeDatasetReference( cursor( stamp( 7 ) ) );
    const std::vector<DecodeCase> cases = {
        { []( QVariantMap& w ) { w.remove( "rows" ); }, "invalid_dataset_page", "rows" },
        { []( QVariantMap& w ) { w.insert( "lineNumber", QStringLiteral( "7" ) ); },
          "invalid_dataset_page", "" },
        { []( QVariantMap& w ) { w.insert( "schemaVersion", 2 ); }, "unsupported_schema_version",
          "schemaVersion" },
        { []( QVariantMap& w ) { w.remove( "schemaVersion" ); }, "invalid_dataset_page",
          "schemaVersion" },
        { []( QVariantMap& w ) { w.insert( "complete", QStringLiteral( "true" ) ); },
          "invalid_dataset_page", "complete" },
        { []( QVariantMap& w ) { w.insert( "historical", 0 ); }, "invalid_dataset_page",
          "historical" },
        { []( QVariantMap& w ) { w.insert( "newerDataAvailable", QVariant() ); },
          "invalid_dataset_page", "newerDataAvailable" },
        { []( QVariantMap& w ) { w.insert( "state", 1 ); }, "invalid_dataset_page", "state" },
        { []( QVariantMap& w ) { w.insert( "state", QStringLiteral( "done" ) ); },
          "unsupported_dataset_state", "state" },
        { []( QVariantMap& w ) { w.insert( "reason", false ); }, "invalid_dataset_page", "reason" },
        { []( QVariantMap& w ) { w.insert( "error", QStringLiteral( "io_error" ) ); },
          "invalid_dataset_page", "error" },
        { []( QVariantMap& w ) { w.insert( "revision", QVariantList{} ); }, "invalid_dataset_page",
          "revision" },
        { []( QVariantMap& w ) {
             auto revision = w.value( "revision" ).toMap();
             revision.insert( "datasetRevision", QStringLiteral( "01" ) );
             w.insert( "revision", revision );
         },
          "invalid_dataset_revision", "revision" },
        { []( QVariantMap& w ) {
             auto nested = w.value( "schema" ).toMap();
             nested.insert( "schemaVersion", 2 );
             w.insert( "schema", nested );
         },
          "unsupported_dataset_schema_version", "schema" },
        { [ other ]( QVariantMap& w ) { w.insert( "nextCursor", other ); },
          "cursor_revision_mismatch", "nextCursor" },
        { []( QVariantMap& w ) { w.insert( "rows", QVariantList{ 1 } ); }, "invalid_dataset_row",
          "rows[0]" },
        { []( QVariantMap& w ) { setRow( w, "lineage", QStringLiteral( "x" ) ); },
          "invalid_dataset_row", "rows[0]" },
        { []( QVariantMap& w ) {
             auto list = w.value( "rows" ).toList();
             auto first = list[ 0 ].toMap();
             first.remove( "values" );
             list[ 0 ] = first;
             w.insert( "rows", list );
         },
          "invalid_dataset_row", "rows[0].values" },
        { []( QVariantMap& w ) { setRow( w, "rowId", 7 ); }, "invalid_dataset_row",
          "rows[0].rowId" },
        { []( QVariantMap& w ) { setRow( w, "values", QVariantList{ 1, 2 } ); },
          "invalid_dataset_row", "rows[0].values[0]" },
        { []( QVariantMap& w ) {
             setRow( w, "values",
                     QVariantList{ QVariantMap{ { "schemaVersion", 1 }, { "type", "regex" } } } );
         },
          "unsupported_value_type", "rows[0].values[0]" },
        { []( QVariantMap& w ) {
             setRow( w, "values", QVariantList{ encodeFieldValue( field( true ) ) } );
         },
          "row_value_count_mismatch", "rows[0].values" },
        { []( QVariantMap& w ) {
             setRow( w, "values",
                     QVariantList{ encodeFieldValue( field( quint64( 1 ) ) ),
                                   encodeFieldValue( field( quint64( 2 ) ) ) } );
         },
          "row_value_type_mismatch", "rows[0].values[1]" },
    };
    checkCases( encodeDatasetPage( page() ), cases,
                []( const QVariantMap& wire ) { return decodeDatasetPage( wire ); } );
}
TEST_CASE( "F01g descriptors round trip every state", "[data][F01][datasetpage]" )
{
    const DatasetCompletion valid[] = {
        running(),
        done(),
        { DatasetState::Complete, true, QStringLiteral( "sampled" ), {} },
        { DatasetState::Cancelled, false, QStringLiteral( "cancelled by user" ), {} },
        { DatasetState::Failed, false, QStringLiteral( "read failed" ), failedError() },
        { DatasetState::Historical, true, {}, {} },
        { DatasetState::Historical, false, QStringLiteral( "superseded" ), failedError() },
    };
    for ( const auto exactness : { DatasetExactness::Exact, DatasetExactness::Approximate } )
        for ( const auto& completion : valid ) {
            const auto made = descriptor( completion, exactness );
            REQUIRE( made.value );
            const auto wire = encodeDatasetDescriptor( *made.value );
            CHECK( wire.value( "state" ).toString() == datasetStateName( completion.state ) );
            CHECK( wire.contains( "error" ) == completion.error.has_value() );
            const auto decoded = decodeDatasetDescriptor( jsonRoundTrip( wire ) );
            REQUIRE( decoded.value );
            CHECK( encodeDatasetDescriptor( *decoded.value ) == wire );
            CHECK( decoded.value->queryHash() == hash() );
            CHECK( decoded.value->exactness() == exactness );
            CHECK( decoded.value->completion().state == completion.state );
            CHECK( decoded.value->revision().datasetRevision() == 18446744073709551615ULL );
            // Optional text is always a string on the wire.
            CHECK_FALSE( decoded.value->completion().reason.isNull() );
        }
    for ( const auto& entry : { std::make_pair( DatasetState::Running, "running" ),
                                std::make_pair( DatasetState::Complete, "complete" ),
                                std::make_pair( DatasetState::Cancelled, "cancelled" ),
                                std::make_pair( DatasetState::Failed, "failed" ),
                                std::make_pair( DatasetState::Historical, "historical" ) } ) {
        CHECK( datasetStateName( entry.first ) == entry.second );
        CHECK( *datasetStateFromName( QString::fromLatin1( entry.second ) ).value == entry.first );
    }
    CHECK( datasetExactnessName( DatasetExactness::Approximate ) == "approximate" );
    CHECK( datasetStateFromName( QStringLiteral( "done" ) ).error.code
           == "unsupported_dataset_state" );
    CHECK( datasetExactnessFromName( QStringLiteral( "fuzzy" ) ).error.code
           == "unsupported_exactness" );
}
TEST_CASE( "F01g descriptors reject inconsistent completion metadata", "[data][F01][datasetpage]" )
{
    const auto error = []( DatasetCompletion completion ) {
        return descriptor( std::move( completion ) ).error;
    };
    const auto code = [ error ]( DatasetCompletion completion ) {
        return error( std::move( completion ) ).code;
    };
    CHECK( code( { DatasetState::Complete, false, QStringLiteral( "x" ), {} } )
           == "inconsistent_completion" );
    CHECK( code( { DatasetState::Running, true, {}, {} } ) == "inconsistent_completion" );
    CHECK( code( { DatasetState::Cancelled, true, {}, {} } ) == "inconsistent_completion" );
    CHECK( code( { DatasetState::Failed, true, {}, failedError() } ) == "inconsistent_completion" );
    CHECK( code( { DatasetState::Running, false, {}, {} } ) == "missing_reason" );
    CHECK( code( { DatasetState::Running, false, QStringLiteral( "a\x01" ), {} } )
           == "invalid_reason" );
    CHECK( code( { DatasetState::Running,
                   false,
                   QString( DatasetPageLimits::MaxReasonUnits + 1, QLatin1Char( 'r' ) ),
                   {} } )
           == "invalid_reason" );
    CHECK( descriptor( { DatasetState::Running,
                         false,
                         QString( DatasetPageLimits::MaxReasonUnits, QLatin1Char( 'r' ) ),
                         {} } )
               .value );
    CHECK( code( { DatasetState::Failed, false, QStringLiteral( "x" ), {} } ) == "missing_error" );
    CHECK( code( { DatasetState::Running, false, QStringLiteral( "x" ), failedError() } )
           == "unexpected_error" );
    CHECK( code( { DatasetState::Complete, true, {}, failedError() } ) == "unexpected_error" );
    const auto noCode
        = error( { DatasetState::Failed, false, QStringLiteral( "x" ), failedError( QString() ) } );
    CHECK( noCode.code == "invalid_error" );
    CHECK( noCode.fieldId == "error.code" );
    auto longField = failedError();
    longField.fieldId = QString( DatasetPageLimits::MaxErrorFieldUnits + 1, QLatin1Char( 'f' ) );
    CHECK( error( { DatasetState::Failed, false, QStringLiteral( "x" ), longField } ).fieldId
           == "error.fieldId" );
    CHECK( code( { static_cast<DatasetState>( 99 ), false, QStringLiteral( "x" ), {} } )
           == "unsupported_dataset_state" );
    CHECK( descriptor( done(), static_cast<DatasetExactness>( 99 ) ).error.code
           == "unsupported_exactness" );
    const auto exact = DatasetExactness::Exact;
    CHECK( makeDatasetDescriptor( stamp(), schema(), hash().toUpper(), exact, done() ).error.code
           == "invalid_query_hash" );
    CHECK( makeDatasetDescriptor( stamp(), schema(), schema().schemaId(), exact, done() ).error.code
           == "invalid_query_hash" );
    CHECK( makeDatasetDescriptor( stamp( 1, QStringLiteral( "schema-other" ) ), schema(), hash(),
                                  exact, done() )
               .error.code
           == "schema_revision_mismatch" );
}
TEST_CASE( "F01g descriptor decoding rejects loose envelopes with paths",
           "[data][F01][datasetpage]" )
{
    const auto made = descriptor(
        { DatasetState::Failed, false, QStringLiteral( "read failed" ), failedError() } );
    REQUIRE( made.value );
    const std::vector<DecodeCase> cases = {
        { []( QVariantMap& w ) { w.insert( "schemaVersion", 2 ); }, "unsupported_schema_version",
          "schemaVersion" },
        { []( QVariantMap& w ) { w.remove( "reason" ); }, "invalid_dataset_descriptor", "reason" },
        { []( QVariantMap& w ) { w.insert( "jobState", 1 ); }, "invalid_dataset_descriptor", "" },
        { []( QVariantMap& w ) { w.insert( "complete", 0 ); }, "invalid_dataset_descriptor",
          "complete" },
        { []( QVariantMap& w ) { w.insert( "queryHash", 7 ); }, "invalid_dataset_descriptor",
          "queryHash" },
        { []( QVariantMap& w ) { w.insert( "exactness", true ); }, "invalid_dataset_descriptor",
          "exactness" },
        { []( QVariantMap& w ) { w.insert( "state", QStringLiteral( "done" ) ); },
          "unsupported_dataset_state", "state" },
        { []( QVariantMap& w ) { w.insert( "exactness", QStringLiteral( "fuzzy" ) ); },
          "unsupported_exactness", "exactness" },
        { []( QVariantMap& w ) { w.insert( "queryHash", QStringLiteral( "query1:00" ) ); },
          "invalid_query_hash", "queryHash" },
        { []( QVariantMap& w ) { w.insert( "schema", QVariantList{} ); },
          "invalid_dataset_descriptor", "schema" },
        { []( QVariantMap& w ) {
             auto revision = w.value( "revision" ).toMap();
             revision.remove( "jobId" );
             w.insert( "revision", revision );
         },
          "invalid_dataset_revision", "revision" },
        { []( QVariantMap& w ) { w.insert( "error", QStringLiteral( "io_error" ) ); },
          "invalid_dataset_descriptor", "error" },
        { []( QVariantMap& w ) { setError( w, "location", QStringLiteral( "line 7" ) ); },
          "invalid_dataset_descriptor", "error" },
        { []( QVariantMap& w ) {
             auto error = w.value( "error" ).toMap();
             error.remove( "code" );
             w.insert( "error", error );
         },
          "invalid_dataset_descriptor", "error.code" },
        { []( QVariantMap& w ) { setError( w, "message", 7 ); }, "invalid_dataset_descriptor",
          "error.message" },
        { []( QVariantMap& w ) { setError( w, "fieldId", true ); }, "invalid_dataset_descriptor",
          "error.fieldId" },
        { []( QVariantMap& w ) { setError( w, "code", QStringLiteral( "" ) ); }, "invalid_error",
          "error.code" },
        { []( QVariantMap& w ) { w.remove( "error" ); }, "missing_error", "error" },
    };
    checkCases( encodeDatasetDescriptor( *made.value ), cases,
                []( const QVariantMap& wire ) { return decodeDatasetDescriptor( wire ); } );
}
TEST_CASE( "F01g nested schema errors point at the schema member", "[data][F01][datasetpage]" )
{
    const auto made = descriptor( done() );
    REQUIRE( made.value );
    const auto descriptorWire = encodeDatasetDescriptor( *made.value );
    const auto pageWire = encodeDatasetPage( page() );
    // Column 1 reuses field ID "line"; column 0 gets a control character in its name.
    const std::pair<const char*, QVariant> changes[]
        = { { "fieldId", QStringLiteral( "line" ) }, { "name", QStringLiteral( "a\tb" ) } };
    const char* const codes[] = { "duplicate_field_id", "invalid_column_name" };
    for ( int i = 0; i < 2; ++i ) {
        for ( const auto* which : { "descriptor", "page" } ) {
            const bool isPage = QLatin1String( which ) == QLatin1String( "page" );
            auto wire = isPage ? pageWire : descriptorWire;
            auto nested = wire.value( "schema" ).toMap();
            auto columns = nested.value( "columns" ).toList();
            const auto index = i == 0 ? 1 : 0;
            auto column = columns[ index ].toMap();
            column.insert( QString::fromLatin1( changes[ i ].first ), changes[ i ].second );
            columns[ index ] = column;
            nested.insert( "columns", columns );
            wire.insert( "schema", nested );
            const auto error = isPage ? decodeDatasetPage( jsonRoundTrip( wire ) ).error
                                      : decodeDatasetDescriptor( jsonRoundTrip( wire ) ).error;
            INFO( which << " " << codes[ i ] );
            CHECK( error.code == codes[ i ] );
            CHECK( error.fieldId == "schema" );
        }
    }
}
TEST_CASE( "F01g error members accept the limit and reject limit plus one",
           "[data][F01][datasetpage]" )
{
    using namespace DatasetPageLimits;
    const DatasetCompletion failed{ DatasetState::Failed, false, QStringLiteral( "read failed" ),
                                    failedError() };
    const auto made = descriptor( failed );
    REQUIRE( made.value );
    const auto failedPage = makeDatasetPage( stamp(), {}, {}, failed, {} );
    REQUIRE( failedPage.value );
    const QVariantMap wires[]
        = { encodeDatasetDescriptor( *made.value ), encodeDatasetPage( *failedPage.value ) };
    const std::pair<const char*, int> limits[] = { { "code", MaxErrorCodeUnits },
                                                   { "message", MaxErrorMessageUnits },
                                                   { "fieldId", MaxErrorFieldUnits } };
    for ( int w = 0; w < 2; ++w )
        for ( const auto& limit : limits ) {
            const auto decodeWith = [ & ]( int units ) {
                auto wire = wires[ w ];
                setError( wire, QString::fromLatin1( limit.first ),
                          QString( units, QLatin1Char( 'e' ) ) );
                return w == 0 ? decodeDatasetDescriptor( jsonRoundTrip( wire ) ).error
                              : decodeDatasetPage( jsonRoundTrip( wire ) ).error;
            };
            INFO( ( w == 0 ? "descriptor " : "page " ) << limit.first );
            CHECK( decodeWith( limit.second ).code.isEmpty() );
            const auto over = decodeWith( limit.second + 1 );
            CHECK( over.code == "invalid_error" );
            CHECK( over.fieldId == QStringLiteral( "error." ) + QLatin1String( limit.first ) );
        }
}
TEST_CASE( "F01g completion errors cannot carry a source location", "[data][F01][datasetpage]" )
{
    const auto life = std::make_shared<SourceLifetime>();
    SourceSnapshot snapshot;
    snapshot.sourceId = QUuid( "813d99f8-c241-450f-9023-e891f2414c83" );
    snapshot.generation = 1;
    snapshot.revision = 1;
    snapshot.indexedBytes = 10;
    snapshot.lineCount = 1_lcount;
    snapshot.completeLineCount = 1_lcount;
    snapshot.available = true;
    snapshot.lifetime = life;
    auto located = failedError();
    located.location = snapshot.location( 0_lnum );
    REQUIRE( located.location );
    const DatasetCompletion failed{ DatasetState::Failed, false, QStringLiteral( "read failed" ),
                                    located };
    const auto fromDescriptor = descriptor( failed ).error;
    CHECK( fromDescriptor.code == "invalid_error" );
    CHECK( fromDescriptor.fieldId == "error.location" );
    const auto fromPage = makeDatasetPage( stamp(), {}, {}, failed, {} ).error;
    CHECK( fromPage.code == "invalid_error" );
    CHECK( fromPage.fieldId == "error.location" );
}
TEST_CASE( "F01g repeated columns are checked against their element type",
           "[data][F01][datasetpage]" )
{
    auto columns = schema().columns();
    columns[ 0 ].repeated = true;
    auto repeated = makeDatasetSchema( columns );
    REQUIRE( repeated.value );
    const auto stampFor = stamp( 1, repeated.value->schemaId() );
    const auto make = [ & ]( FieldValue line ) {
        std::vector<DatasetRow> list{ row(
            QStringLiteral( "r" ), { std::move( line ), field( QStringLiteral( "a" ) ) } ) };
        return makeDatasetPage( stampFor, list, {}, done(), {}, *repeated.value );
    };
    CHECK( make( field( quint64( 18446744073709551615ULL ) ) ).value );
    const auto result = make( field( QStringLiteral( "18446744073709551615" ) ) );
    CHECK( result.error.code == "row_value_type_mismatch" );
    CHECK( result.error.fieldId == "rows[0].values[0]" );
}
TEST_CASE( "F01g page decoding stops at the payload budget", "[data][F01][datasetpage]" )
{
    using namespace DatasetPageLimits;
    // Rows of one maximal text value each; once the budget is exceeded the next element is
    // malformed, so only a check made while decoding reports the budget.
    const auto text = encodeFieldValue( field( QString( FieldValueLimits::MaxTextUnits,
                                                         QLatin1Char( 'x' ) ) ) );
    const auto perRow = qint64( FieldValueLimits::MaxTextUnits );
    const auto fitting = static_cast<int>( MaxPagePayloadUnits / perRow );
    const auto pageWith = [ & ]( int count, bool malformedAfter ) {
        QVariantList list;
        for ( int i = 0; i < count; ++i )
            list.push_back( QVariantMap{ { "rowId", QString::number( i ) },
                                         { "values", QVariantList{ text } } } );
        if ( malformedAfter )
            list.push_back( 1 );
        auto wire = encodeDatasetPage( page() );
        wire.remove( "schema" );
        wire.insert( "rows", list );
        return decodeDatasetPage( wire );
    };
    CHECK( pageWith( fitting, false ).value );
    const auto over = pageWith( fitting + 1, true );
    CHECK( over.error.code == "page_payload_limit" );
    CHECK( over.error.fieldId == QStringLiteral( "rows[%1]" ).arg( fitting ) );
}
TEST_CASE( "F01g a Null-typed column takes Null only when nullable", "[data][F01][datasetpage]" )
{
    for ( const bool nullable : { false, true } ) {
        auto columns = schema().columns();
        columns[ 1 ].type = FieldType::Null;
        columns[ 1 ].nullable = nullable;
        auto nullSchema = makeDatasetSchema( columns );
        REQUIRE( nullSchema.value );
        std::vector<DatasetRow> list{ row( QStringLiteral( "r" ),
                                           { field( quint64( 1 ) ), field( NullValue{} ) } ) };
        const auto made = makeDatasetPage( stamp( 1, nullSchema.value->schemaId() ), list, {},
                                           done(), {}, *nullSchema.value );
        INFO( "nullable=" << nullable );
        if ( nullable ) {
            CHECK( made.value );
        }
        else {
            CHECK( made.error.code == "row_value_type_mismatch" );
            CHECK( made.error.fieldId == "rows[0].values[1]" );
        }
    }
}
