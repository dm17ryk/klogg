// Copyright (C) 2026 CILogg contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "queryspec.h"
#include <QJsonDocument>
#include <QJsonObject>
#include <QSet>
#include <catch2/catch.hpp>
#include <functional>
#include <tuple>
#include <utility>

namespace {
QVariantMap jsonRoundTrip( const QVariantMap& value )
{
    return QJsonDocument::fromJson( QJsonDocument( QJsonObject::fromVariantMap( value ) ).toJson() )
        .object()
        .toVariantMap();
}
FieldValue literal( ValuePayload payload, std::optional<QString> raw = {} )
{
    auto value = makeFieldValue( std::move( payload ), std::move( raw ) );
    REQUIRE( value.value );
    return *value.value;
}
std::vector<FieldValue> everyTag()
{
    return { literal( MissingValue{} ),
             literal( NullValue{} ),
             literal( false ),
             literal( qint64( -9007199254740993LL ) ),
             literal( quint64( 18446744073709551615ULL ) ),
             literal( DecimalValue{ QStringLiteral( "1234567890123456789000100" ), 5 },
                      QStringLiteral( "12345678901234567890.00100" ) ),
             literal( 0.1 ),
             literal( QStringLiteral( "" ) ),
             literal( QByteArray( "\x00\xff", 2 ) ),
             literal( InvalidValue{ QStringLiteral( "invalid_int64" ) }, QStringLiteral( "1x" ) ) };
}
QueryStageDraft draft( QueryStageKind kind, QString id = QStringLiteral( "s" ) )
{
    QueryStageDraft result;
    result.stageId = std::move( id );
    result.kind = kind;
    if ( kind == QueryStageKind::Limit || kind == QueryStageKind::Top )
        result.parameters.insert( QStringLiteral( "count" ), QStringLiteral( "100" ) );
    return result;
}
QueryStage stage( QueryStageDraft input )
{
    auto value = makeQueryStage( std::move( input ) );
    REQUIRE( value.value );
    return *value.value;
}
QString stageError( QueryStageDraft input )
{
    auto value = makeQueryStage( std::move( input ) );
    CHECK_FALSE( value.value );
    return value.error.code;
}
std::vector<QueryStage> sampleStages()
{
    auto filter = draft( QueryStageKind::Filter, QStringLiteral( "filter-1" ) );
    filter.inputFieldIds = QStringList{ QStringLiteral( "level" ), QStringLiteral( "latency" ) };
    filter.literals = everyTag();
    filter.parameters.insert( QStringLiteral( "caseSensitive" ), true );
    filter.parameters.insert( QStringLiteral( "operator" ), QStringLiteral( "equals" ) );
    auto project = draft( QueryStageKind::Project, QStringLiteral( "project-1" ) );
    project.inputFieldIds = QStringList{ QStringLiteral( "level" ), QStringLiteral( "message" ) };
    project.outputs = { { QStringLiteral( "level" ), FieldType::String },
                        { QStringLiteral( "message" ), FieldType::String } };
    return { stage( filter ), stage( project ),
             stage( draft( QueryStageKind::Top, QStringLiteral( "top-1" ) ) ),
             stage( draft( QueryStageKind::Limit, QStringLiteral( "limit-1" ) ) ) };
}
QuerySpec spec( quint64 revision = 18446744073709551615ULL,
                std::vector<QueryStage> stages = sampleStages() )
{
    auto value = makeQuerySpec( QStringLiteral( "query-A" ), revision, std::move( stages ) );
    REQUIRE( value.value );
    return *value.value;
}
DataResult<QuerySpec> decodeAfter( std::function<void( QVariantMap& )> change )
{
    auto wire = encodeQuerySpec( spec() );
    change( wire );
    return decodeQuerySpec( wire );
}
void setStage( QVariantMap& wire, const QString& key, const QVariant& value )
{
    auto stages = wire.value( "stages" ).toList();
    auto first = stages[ 0 ].toMap();
    first.insert( key, value );
    stages[ 0 ] = first;
    wire.insert( "stages", stages );
}
} // namespace

TEST_CASE( "F01g query spec round trips exactly through JSON", "[data][F01][queryspec]" )
{
    const auto original = spec();
    const auto wire = encodeQuerySpec( original );
    CHECK( wire.value( "revision" ).toString() == "18446744073709551615" );
    CHECK( wire.value( "schemaVersion" ).toInt() == 1 );
    const auto decoded = decodeQuerySpec( jsonRoundTrip( wire ) );
    REQUIRE( decoded.value );
    CHECK( encodeQuerySpec( *decoded.value ) == wire );
    CHECK( decoded.value->revision() == 18446744073709551615ULL );
    CHECK( decoded.value->queryId() == "query-A" );
    REQUIRE( decoded.value->stages().size() == 4 );
    const auto& literals = decoded.value->stages()[ 0 ].literals();
    const auto expected = everyTag();
    REQUIRE( literals.size() == expected.size() );
    for ( std::size_t i = 0; i < literals.size(); ++i ) {
        CHECK( literals[ i ].tag() == expected[ i ].tag() );
        CHECK( encodeFieldValue( literals[ i ] ) == encodeFieldValue( expected[ i ] ) );
    }
    CHECK( std::get<quint64>( literals[ 4 ].payload() ) == 18446744073709551615ULL );
    CHECK( decoded.value->stages()[ 0 ].parameters().value( "caseSensitive" ).toBool() );
    const auto& outputs = decoded.value->stages()[ 1 ].outputs();
    REQUIRE( outputs.size() == 2 );
    CHECK( outputs[ 1 ].fieldId == "message" );
    CHECK( outputs[ 1 ].type == FieldType::String );
    CHECK( queryHash( *decoded.value ) == queryHash( original ) );
}
TEST_CASE( "F01g stage kinds have stable wire names", "[data][F01][queryspec]" )
{
    const std::pair<QueryStageKind, const char*> names[]
        = { { QueryStageKind::Filter, "filter" }, { QueryStageKind::Project, "project" },
            { QueryStageKind::Extend, "extend" }, { QueryStageKind::Group, "group" },
            { QueryStageKind::Order, "order" },   { QueryStageKind::Window, "window" },
            { QueryStageKind::Pivot, "pivot" },   { QueryStageKind::Top, "top" },
            { QueryStageKind::Limit, "limit" },   { QueryStageKind::Transform, "transform" } };
    for ( const auto& entry : names ) {
        CHECK( queryStageKindName( entry.first ) == entry.second );
        const auto parsed = queryStageKindFromName( QString::fromLatin1( entry.second ) );
        REQUIRE( parsed.value );
        CHECK( *parsed.value == entry.first );
        const auto decoded = decodeQueryStage(
            jsonRoundTrip( encodeQueryStage( stage( draft( entry.first ) ) ) ) );
        REQUIRE( decoded.value );
        CHECK( decoded.value->kind() == entry.first );
    }
    CHECK( queryStageKindFromName( QStringLiteral( "Filter" ) ).error.code
           == "unsupported_stage_kind" );
    CHECK( queryStageKindFromName( QStringLiteral( "sql" ) ).error.code
           == "unsupported_stage_kind" );
    CHECK( stageError( draft( static_cast<QueryStageKind>( 99 ) ) ) == "unsupported_stage_kind" );
}
TEST_CASE( "F01g query decoding rejects loose envelopes with paths", "[data][F01][queryspec]" )
{
    struct Case {
        std::function<void( QVariantMap& )> change;
        const char* code;
        const char* path;
    };
    const Case cases[] = {
        { []( QVariantMap& w ) { w.remove( "stages" ); }, "invalid_query_spec", "stages" },
        { []( QVariantMap& w ) { w.insert( "sql", QStringLiteral( "select" ) ); },
          "invalid_query_spec", "" },
        { []( QVariantMap& w ) { w.remove( "schemaVersion" ); }, "invalid_query_spec",
          "schemaVersion" },
        { []( QVariantMap& w ) { w.insert( "schemaVersion", 2 ); }, "unsupported_schema_version",
          "schemaVersion" },
        { []( QVariantMap& w ) { w.insert( "schemaVersion", QStringLiteral( "1" ) ); },
          "unsupported_schema_version", "schemaVersion" },
        { []( QVariantMap& w ) { w.insert( "queryId", 7 ); }, "invalid_query_spec", "queryId" },
        { []( QVariantMap& w ) { w.insert( "queryId", QStringLiteral( "a\tb" ) ); },
          "invalid_query_id", "queryId" },
        { []( QVariantMap& w ) { w.insert( "revision", 7 ); }, "invalid_query_revision",
          "revision" },
        { []( QVariantMap& w ) { w.insert( "revision", QStringLiteral( "07" ) ); },
          "invalid_query_revision", "revision" },
        { []( QVariantMap& w ) { w.insert( "revision", QStringLiteral( "-1" ) ); },
          "invalid_query_revision", "revision" },
        { []( QVariantMap& w ) {
             w.insert( "revision", QStringLiteral( "18446744073709551616" ) );
         },
          "invalid_query_revision", "revision" },
        { []( QVariantMap& w ) { w.insert( "stages", QVariantMap{} ); }, "invalid_query_spec",
          "stages" },
        { []( QVariantMap& w ) { w.insert( "stages", QVariantList{} ); }, "empty_query", "stages" },
        { []( QVariantMap& w ) { w.insert( "stages", QVariantList{ 7 } ); }, "invalid_query_stage",
          "stages[0]" },
        { []( QVariantMap& w ) { setStage( w, "kind", QStringLiteral( "javascript" ) ); },
          "unsupported_stage_kind", "stages[0].kind" },
        { []( QVariantMap& w ) { setStage( w, "kind", true ); }, "invalid_query_stage",
          "stages[0].kind" },
        { []( QVariantMap& w ) { setStage( w, "callback", QStringLiteral( "x" ) ); },
          "invalid_query_stage", "stages[0]" },
        { []( QVariantMap& w ) { setStage( w, "schemaVersion", 2 ); }, "unsupported_schema_version",
          "stages[0].schemaVersion" },
        { []( QVariantMap& w ) { setStage( w, "inputFieldIds", QVariantList{ 1 } ); },
          "invalid_query_stage", "stages[0].inputFieldIds[0]" },
        { []( QVariantMap& w ) { setStage( w, "outputs", QStringLiteral( "x" ) ); },
          "invalid_query_stage", "stages[0].outputs" },
        { []( QVariantMap& w ) {
             auto stages = w.value( "stages" ).toList();
             auto first = stages[ 0 ].toMap();
             first.remove( "literals" );
             stages[ 0 ] = first;
             w.insert( "stages", stages );
         },
          "invalid_query_stage", "stages[0].literals" },
        { []( QVariantMap& w ) { setStage( w, "outputs", QVariantList{ 1 } ); },
          "invalid_query_stage", "stages[0].outputs[0]" },
        { []( QVariantMap& w ) {
             setStage( w, "outputs", QVariantList{ QVariantMap{ { "fieldId", "a" } } } );
         },
          "invalid_query_stage", "stages[0].outputs[0].type" },
        { []( QVariantMap& w ) {
             setStage( w, "outputs",
                       QVariantList{ QVariantMap{
                           { "fieldId", "a" }, { "type", "string" }, { "unit", "ms" } } } );
         },
          "invalid_query_stage", "stages[0].outputs[0]" },
        { []( QVariantMap& w ) {
             setStage( w, "outputs",
                       QVariantList{ QVariantMap{ { "fieldId", "a" }, { "type", 3 } } } );
         },
          "invalid_query_stage", "stages[0].outputs[0].type" },
        { []( QVariantMap& w ) {
             setStage( w, "outputs",
                       QVariantList{ QVariantMap{ { "fieldId", "a" }, { "type", "regex" } } } );
         },
          "unsupported_value_type", "stages[0].outputs[0].type" },
        { []( QVariantMap& w ) {
             setStage( w, "outputs",
                       QVariantList{ QVariantMap{ { "fieldId", "a" }, { "type", "missing" } } } );
         },
          "invalid_output_type", "stages[0].outputs[0].type" },
        { []( QVariantMap& w ) {
             setStage( w, "outputs",
                       QVariantList{ QVariantMap{ { "fieldId", "a" }, { "type", "string" } },
                                     QVariantMap{ { "fieldId", "a" }, { "type", "bool" } } } );
         },
          "duplicate_field_id", "stages[0].outputs[1].fieldId" },
        { []( QVariantMap& w ) {
             setStage( w, "literals",
                       QVariantList{ QVariantMap{ { "schemaVersion", 1 }, { "type", "regex" } } } );
         },
          "unsupported_value_type", "stages[0].literals[0]" },
        { []( QVariantMap& w ) { setStage( w, "literals", QVariantList{ 1 } ); },
          "invalid_query_stage", "stages[0].literals[0]" },
        { []( QVariantMap& w ) { setStage( w, "parameters", QVariantList{} ); },
          "invalid_query_stage", "stages[0].parameters" },
        { []( QVariantMap& w ) {
             setStage( w, "parameters", QVariantMap{ { "script", QVariantMap{} } } );
         },
          "invalid_parameter_value", "stages[0].parameters.script" },
        { []( QVariantMap& w ) {
             auto stages = w.value( "stages" ).toList();
             stages.push_back( stages[ 0 ] );
             w.insert( "stages", stages );
         },
          "duplicate_stage_id", "stages[4].stageId" },
    };
    for ( const auto& item : cases ) {
        const auto result = decodeAfter( item.change );
        CHECK_FALSE( result.value );
        CHECK( result.error.code == item.code );
        CHECK( result.error.fieldId == item.path );
    }
}
TEST_CASE( "F01g query limits accept the limit and reject limit plus one",
           "[data][F01][queryspec]" )
{
    using namespace QuerySpecLimits;
    std::vector<QueryStage> stages;
    for ( int i = 0; i < MaxStages; ++i )
        stages.push_back( stage( draft( QueryStageKind::Filter, QString::number( i ) ) ) );
    CHECK( makeQuerySpec( QStringLiteral( "q" ), 1, stages ).value );
    auto wire = encodeQuerySpec( spec( 1, stages ) );
    stages.push_back( stage( draft( QueryStageKind::Filter, QStringLiteral( "extra" ) ) ) );
    CHECK( makeQuerySpec( QStringLiteral( "q" ), 1, stages ).error.code == "query_stage_limit" );
    CHECK( decodeQuerySpec( jsonRoundTrip( wire ) ).value );
    auto list = wire.value( "stages" ).toList();
    list.push_back( encodeQueryStage( stages.back() ) );
    // A malformed first element: only the pre-check can report the limit.
    list[ 0 ] = 1;
    wire.insert( "stages", list );
    const auto overStages = decodeQuerySpec( jsonRoundTrip( wire ) );
    CHECK( overStages.error.code == "query_stage_limit" );
    CHECK( overStages.error.fieldId == "stages" );
    CHECK( makeQuerySpec( {}, 1, sampleStages() ).error.code == "invalid_query_id" );
    CHECK( makeQuerySpec( QString( MaxIdUnits, QLatin1Char( 'q' ) ), 1, sampleStages() ).value );
    CHECK(
        makeQuerySpec( QString( MaxIdUnits + 1, QLatin1Char( 'q' ) ), 1, sampleStages() ).error.code
        == "invalid_query_id" );
    CHECK( makeQuerySpec( QStringLiteral( "q" ), 1, {} ).error.code == "empty_query" );

    CHECK(
        makeQueryStage( draft( QueryStageKind::Filter, QString( MaxIdUnits, QLatin1Char( 'x' ) ) ) )
            .value );
    CHECK(
        stageError( draft( QueryStageKind::Filter, QString( MaxIdUnits + 1, QLatin1Char( 'x' ) ) ) )
        == "invalid_stage_id" );
    CHECK( stageError( draft( QueryStageKind::Filter, {} ) ) == "invalid_stage_id" );
    CHECK( stageError( draft( QueryStageKind::Filter, QStringLiteral( "a\nb" ) ) )
           == "invalid_stage_id" );
    CHECK( stageError( draft( QueryStageKind::Filter, QString( QChar( 0xdc00 ) ) ) )
           == "invalid_stage_id" );

    auto fields = draft( QueryStageKind::Extend );
    for ( int i = 0; i < MaxStageFields; ++i )
        fields.inputFieldIds.push_back( QStringLiteral( "f%1" ).arg( i ) );
    for ( const auto& id : fields.inputFieldIds )
        fields.outputs.push_back( { id, FieldType::Int64 } );
    CHECK( makeQueryStage( fields ).value );
    fields.outputs.push_back( { QStringLiteral( "extra" ), FieldType::Int64 } );
    CHECK( stageError( fields ) == "stage_field_limit" );
    auto ids = draft( QueryStageKind::Extend );
    ids.inputFieldIds = QStringList{ QString( MaxFieldIdUnits, QLatin1Char( 'f' ) ) };
    CHECK( makeQueryStage( ids ).value );
    ids.inputFieldIds
        = QStringList{ QStringLiteral( "a" ), QString( MaxFieldIdUnits + 1, QLatin1Char( 'f' ) ) };
    auto failed = makeQueryStage( ids );
    CHECK( failed.error.code == "invalid_field_id" );
    CHECK( failed.error.fieldId == "inputFieldIds[1]" );
    ids.inputFieldIds = QStringList{ QStringLiteral( "a" ), QStringLiteral( "a" ) };
    CHECK( stageError( ids ) == "duplicate_field_id" );

    auto literals = draft( QueryStageKind::Filter );
    literals.literals.assign( static_cast<std::size_t>( MaxStageLiterals ), literal( true ) );
    CHECK( makeQueryStage( literals ).value );
    literals.literals.push_back( literal( true ) );
    CHECK( stageError( literals ) == "literal_limit" );
    auto big = draft( QueryStageKind::Filter );
    big.literals = { literal( QString( MaxLiteralUnits, QLatin1Char( 'x' ) ) ) };
    CHECK( makeQueryStage( big ).value );
    big.literals
        = { literal( QString( MaxLiteralUnits - 1, QLatin1Char( 'x' ) ), QStringLiteral( "xx" ) ) };
    CHECK( stageError( big ) == "literal_limit" );

    std::vector<QueryStage> full;
    auto many = draft( QueryStageKind::Filter );
    many.literals.assign( static_cast<std::size_t>( MaxStageLiterals ), literal( true ) );
    for ( int i = 0; i < MaxQueryLiterals / MaxStageLiterals; ++i ) {
        many.stageId = QString::number( i );
        full.push_back( stage( many ) );
    }
    CHECK( makeQuerySpec( QStringLiteral( "q" ), 1, full ).value );
    auto one = draft( QueryStageKind::Filter, QStringLiteral( "one-more" ) );
    one.literals = { literal( true ) };
    full.push_back( stage( one ) );
    CHECK( makeQuerySpec( QStringLiteral( "q" ), 1, full ).error.code == "literal_limit" );

    auto parameters = draft( QueryStageKind::Extend );
    for ( int i = 0; i < MaxParameters; ++i )
        parameters.parameters.insert( QStringLiteral( "p%1" ).arg( i ), true );
    CHECK( makeQueryStage( parameters ).value );
    parameters.parameters.insert( QStringLiteral( "extra" ), true );
    CHECK( stageError( parameters ) == "parameter_limit" );
}
TEST_CASE( "F01g stage parameters are bounded flat scalars", "[data][F01][queryspec]" )
{
    using namespace QuerySpecLimits;
    const auto withParameter = []( const QString& key, const QVariant& value ) {
        auto input = draft( QueryStageKind::Transform );
        input.parameters.insert( key, value );
        return makeQueryStage( input );
    };
    CHECK( withParameter( QStringLiteral( "mode_2" ), QStringLiteral( "x" ) ).value );
    CHECK( withParameter( QString( MaxParameterKeyUnits, QLatin1Char( 'k' ) ), true ).value );
    for ( const auto& key :
          { QStringLiteral( "" ), QStringLiteral( "1abc" ), QStringLiteral( "a-b" ),
            QStringLiteral( "_a" ), QStringLiteral( "a b" ),
            QString( MaxParameterKeyUnits + 1, QLatin1Char( 'k' ) ) } )
        CHECK( withParameter( key, true ).error.code == "invalid_parameter_key" );
    for ( const QVariant& value :
          { QVariant( 5 ), QVariant( 1.5 ), QVariant( QVariantMap{} ), QVariant( QVariantList{} ),
            QVariant(), QVariant( QStringLiteral( "a\x01" ) ),
            QVariant( QString( MaxParameterValueUnits + 1, QLatin1Char( 'v' ) ) ) } ) {
        const auto result = withParameter( QStringLiteral( "mode" ), value );
        CHECK( result.error.code == "invalid_parameter_value" );
        CHECK( result.error.fieldId == "parameters.mode" );
    }
    CHECK( withParameter( QStringLiteral( "mode" ),
                          QString( MaxParameterValueUnits, QLatin1Char( 'v' ) ) )
               .value );
    const auto normalized = withParameter( QStringLiteral( "mode" ), QString() );
    REQUIRE( normalized.value );
    CHECK_FALSE( normalized.value->parameters().value( "mode" ).toString().isNull() );
}
TEST_CASE( "F01g kind rules stay minimal and explicit", "[data][F01][queryspec]" )
{
    for ( const auto kind : { QueryStageKind::Limit, QueryStageKind::Top } ) {
        auto missing = draft( kind );
        missing.parameters.clear();
        const auto result = makeQueryStage( missing );
        CHECK( result.error.code == "missing_parameter" );
        CHECK( result.error.fieldId == "parameters.count" );
        for ( const QVariant& count :
              { QVariant( QStringLiteral( "0" ) ), QVariant( QStringLiteral( "01" ) ),
                QVariant( QStringLiteral( "-1" ) ), QVariant( QStringLiteral( "+1" ) ),
                QVariant( QStringLiteral( "1000000001" ) ), QVariant( true ), QVariant( 5 ) } ) {
            auto bad = draft( kind );
            bad.parameters.insert( QStringLiteral( "count" ), count );
            CHECK( stageError( bad ) == "invalid_parameter_value" );
        }
        for ( const auto& count : { QStringLiteral( "1" ), QStringLiteral( "1000000000" ) } ) {
            auto good = draft( kind );
            good.parameters.insert( QStringLiteral( "count" ), count );
            CHECK( makeQueryStage( good ).value );
        }
    }
    // Every other rule of a kind is F08/F09's: any bounded field lists are accepted for now.
    for ( const auto kind :
          { QueryStageKind::Filter, QueryStageKind::Project, QueryStageKind::Extend,
            QueryStageKind::Group, QueryStageKind::Order, QueryStageKind::Window,
            QueryStageKind::Pivot, QueryStageKind::Transform } ) {
        CHECK( makeQueryStage( draft( kind ) ).value );
        auto withOutput = draft( kind );
        withOutput.outputs = { { QStringLiteral( "level" ), FieldType::String } };
        CHECK( makeQueryStage( withOutput ).value );
    }
}
TEST_CASE( "F01g query hash is stable and covers every member", "[data][F01][queryspec]" )
{
    const auto base = queryHash( spec() );
    // Pinned: a change here changes every retained descriptor identity.
    CHECK( base.toStdString()
           == "query1:e61442fc9d4aadbf442859334ab83baff0135ce1532e88f738124481480c21e5" );
    CHECK( isQueryHash( base ) );
    CHECK( base.startsWith( "query1:" ) );
    CHECK( queryHash( spec() ) == base );
    const auto decoded = decodeQuerySpec( jsonRoundTrip( encodeQuerySpec( spec() ) ) );
    REQUIRE( decoded.value );
    CHECK( queryHash( *decoded.value ) == base );

    QSet<QString> hashes{ base };
    const auto changedStage = [ & ]( std::function<void( QueryStageDraft& )> change ) {
        auto stages = sampleStages();
        auto changed = draft( QueryStageKind::Filter, QStringLiteral( "filter-1" ) );
        changed.inputFieldIds = stages[ 0 ].inputFieldIds();
        changed.literals = stages[ 0 ].literals();
        changed.parameters = stages[ 0 ].parameters();
        change( changed );
        stages[ 0 ] = stage( changed );
        return queryHash( spec( 18446744073709551615ULL, stages ) );
    };
    CHECK( changedStage( []( QueryStageDraft& ) {} ) == base );
    const QString variants[] = {
        queryHash( spec( 18446744073709551614ULL ) ),
        queryHash(
            *makeQuerySpec( QStringLiteral( "query-B" ), 18446744073709551615ULL, sampleStages() )
                 .value ),
        changedStage( []( QueryStageDraft& d ) { d.stageId = QStringLiteral( "filter-2" ); } ),
        changedStage( []( QueryStageDraft& d ) { d.kind = QueryStageKind::Extend; } ),
        changedStage( []( QueryStageDraft& d ) { d.inputFieldIds.swapItemsAt( 0, 1 ); } ),
        changedStage( []( QueryStageDraft& d ) { d.inputFieldIds.removeLast(); } ),
        changedStage( []( QueryStageDraft& d ) { d.literals[ 2 ] = literal( true ); } ),
        changedStage(
            []( QueryStageDraft& d ) { d.literals[ 7 ] = literal( QString(), QString() ); } ),
        changedStage( []( QueryStageDraft& d ) { d.literals.pop_back(); } ),
        changedStage( []( QueryStageDraft& d ) {
            d.parameters.insert( QStringLiteral( "caseSensitive" ), QStringLiteral( "true" ) );
        } ),
        changedStage( []( QueryStageDraft& d ) {
            d.parameters.insert( QStringLiteral( "extra" ), QStringLiteral( "" ) );
        } ),
        changedStage( []( QueryStageDraft& d ) {
            d.outputs = { { QStringLiteral( "level" ), FieldType::String } };
        } ),
        changedStage( []( QueryStageDraft& d ) {
            d.outputs = { { QStringLiteral( "level" ), FieldType::Int64 } };
        } ),
    };
    for ( const auto& hash : variants ) {
        CHECK( isQueryHash( hash ) );
        CHECK_FALSE( hashes.contains( hash ) );
        hashes.insert( hash );
    }
    auto reordered = sampleStages();
    std::swap( reordered[ 2 ], reordered[ 3 ] );
    CHECK( queryHash( spec( 18446744073709551615ULL, reordered ) ) != base );

    CHECK_FALSE( isQueryHash( base.toUpper() ) );
    CHECK_FALSE( isQueryHash( QStringLiteral( "schema1:" ) + base.mid( 7 ) ) );
    CHECK_FALSE( isQueryHash( base.left( base.size() - 1 ) ) );
    CHECK_FALSE( isQueryHash( base.left( base.size() - 1 ) + QLatin1Char( 'g' ) ) );
}
TEST_CASE( "F01g stage outputs are typed and exclude value states", "[data][F01][queryspec]" )
{
    for ( const auto type :
          { FieldType::Null, FieldType::Bool, FieldType::Int64, FieldType::UInt64,
            FieldType::Decimal, FieldType::Float64, FieldType::String, FieldType::Bytes,
            FieldType::Timestamp, FieldType::Duration, FieldType::Array, FieldType::Object } ) {
        auto input = draft( QueryStageKind::Extend );
        input.outputs = { { QStringLiteral( "out" ), type } };
        const auto made = makeQueryStage( input );
        REQUIRE( made.value );
        const auto decoded = decodeQueryStage( jsonRoundTrip( encodeQueryStage( *made.value ) ) );
        REQUIRE( decoded.value );
        CHECK( decoded.value->outputs()[ 0 ].type == type );
        CHECK( isQueryOutputType( type ) );
    }
    for ( const auto type :
          { FieldType::Missing, FieldType::Invalid, static_cast<FieldType>( 99 ) } ) {
        auto input = draft( QueryStageKind::Extend );
        input.outputs = { { QStringLiteral( "out" ), type } };
        const auto result = makeQueryStage( input );
        CHECK( result.error.code == "invalid_output_type" );
        CHECK( result.error.fieldId == "outputs[0].type" );
    }
    auto duplicate = draft( QueryStageKind::Project );
    duplicate.outputs = { { QStringLiteral( "a" ), FieldType::String },
                          { QStringLiteral( "a" ), FieldType::Int64 } };
    const auto result = makeQueryStage( duplicate );
    CHECK( result.error.code == "duplicate_field_id" );
    CHECK( result.error.fieldId == "outputs[1].fieldId" );
    duplicate.outputs = { { QString(), FieldType::String } };
    CHECK( stageError( duplicate ) == "invalid_field_id" );
}
TEST_CASE( "F01g query decoding enforces the limits before building values",
           "[data][F01][queryspec]" )
{
    using namespace QuerySpecLimits;
    QVariantList inputs, outputs, literals;
    for ( int i = 0; i <= MaxStageFields; ++i ) {
        inputs.push_back( QStringLiteral( "f%1" ).arg( i ) );
        outputs.push_back(
            QVariantMap{ { "fieldId", QStringLiteral( "f%1" ).arg( i ) }, { "type", "string" } } );
    }
    for ( int i = 0; i <= MaxStageLiterals; ++i )
        literals.push_back( encodeFieldValue( literal( true ) ) );
    const auto decodeWith = []( const char* key, QVariantList list, int count ) {
        while ( list.size() > count )
            list.removeLast();
        auto wire = encodeQuerySpec( spec() );
        setStage( wire, QString::fromLatin1( key ), list );
        return decodeQuerySpec( jsonRoundTrip( wire ) );
    };
    const std::tuple<const char*, QVariantList, int, const char*> cases[]
        = { { "inputFieldIds", inputs, MaxStageFields, "stage_field_limit" },
            { "outputs", outputs, MaxStageFields, "stage_field_limit" },
            { "literals", literals, MaxStageLiterals, "literal_limit" } };
    for ( const auto& item : cases ) {
        CHECK( decodeWith( std::get<0>( item ), std::get<1>( item ), std::get<2>( item ) ).value );
        // A malformed first element: only the pre-check can report the limit.
        auto malformed = std::get<1>( item );
        malformed[ 0 ] = 1;
        const auto over = decodeWith( std::get<0>( item ), malformed, std::get<2>( item ) + 1 );
        CHECK( over.error.code == std::get<3>( item ) );
        CHECK( over.error.fieldId == QStringLiteral( "stages[0]." ) + std::get<0>( item ) );
    }
}
TEST_CASE( "F01g query decoding stops at an oversized literal", "[data][F01][queryspec]" )
{
    using namespace QuerySpecLimits;
    // An oversized literal followed by a malformed one: only a check made as each literal is
    // decoded reports the literal budget before reaching the malformed element.
    auto wire = encodeQuerySpec( spec() );
    setStage( wire, "literals",
              QVariantList{ encodeFieldValue( literal( QString( MaxLiteralUnits + 1,
                                                                QLatin1Char( 'x' ) ) ) ),
                            1 } );
    const auto decoded = decodeQuerySpec( jsonRoundTrip( wire ) );
    CHECK( decoded.error.code == "literal_limit" );
    CHECK( decoded.error.fieldId == "stages[0].literals[0]" );
    setStage( wire, "literals",
              QVariantList{ encodeFieldValue( literal( QString( MaxLiteralUnits,
                                                                QLatin1Char( 'x' ) ) ) ) } );
    CHECK( decodeQuerySpec( jsonRoundTrip( wire ) ).value );
}
