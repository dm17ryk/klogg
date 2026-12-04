// Copyright (C) 2026 CILogg contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "queryspec.h"
#include "datasetwire.h"
#include "log.h"
#include <QCryptographicHash>
#include <QSet>
#include <QtEndian>
#include <utility>

namespace {
using namespace QuerySpecLimits;
namespace wire = cilogg::datasetwire;
constexpr QueryStageKind kinds[]
    = { QueryStageKind::Filter,   QueryStageKind::Project, QueryStageKind::Extend,
        QueryStageKind::Group,    QueryStageKind::Order,   QueryStageKind::Window,
        QueryStageKind::Pivot,    QueryStageKind::Top,     QueryStageKind::Limit,
        QueryStageKind::Transform };
constexpr FieldType fieldTypes[]
    = { FieldType::Missing, FieldType::Null,      FieldType::Bool,     FieldType::Int64,
        FieldType::UInt64,  FieldType::Decimal,   FieldType::Float64,  FieldType::String,
        FieldType::Bytes,   FieldType::Timestamp, FieldType::Duration, FieldType::Array,
        FieldType::Object,  FieldType::Invalid };
constexpr int HashHexDigits = 64;
template <class T>
DataResult<T> failure( const char* code, QString path = {} )
{
    auto error = wire::error( code, std::move( path ) );
    LOG_DEBUG << "F01g query rejected reason=" << error.code << " path=" << error.fieldId;
    return { {}, std::move( error ) };
}
template <class T>
DataResult<T> failure( DataError error )
{
    LOG_DEBUG << "F01g query rejected reason=" << error.code << " path=" << error.fieldId;
    return { {}, std::move( error ) };
}
bool parameterKey( const QString& key )
{
    if ( key.isEmpty() || key.size() > MaxParameterKeyUnits )
        return false;
    for ( int i = 0; i < key.size(); ++i ) {
        const auto ch = key.at( i ).unicode();
        const bool letter = ( ch >= 'a' && ch <= 'z' ) || ( ch >= 'A' && ch <= 'Z' );
        const bool tail = ( ch >= '0' && ch <= '9' ) || ch == '_';
        if ( !letter && ( i == 0 || !tail ) )
            return false;
    }
    return true;
}
DataError checkFieldIds( const QStringList& ids, const char* member )
{
    if ( ids.size() > MaxStageFields )
        return wire::error( "stage_field_limit", QString::fromLatin1( member ) );
    QSet<QString> seen;
    for ( int i = 0; i < ids.size(); ++i ) {
        if ( !wire::boundedText( ids.at( i ), MaxFieldIdUnits, false ) )
            return wire::error( "invalid_field_id", wire::indexed( member, i ) );
        if ( seen.contains( ids.at( i ) ) )
            return wire::error( "duplicate_field_id", wire::indexed( member, i ) );
        seen.insert( ids.at( i ) );
    }
    return {};
}
DataError checkParameters( QVariantMap& parameters )
{
    const auto prefix = QStringLiteral( "parameters" );
    if ( parameters.size() > MaxParameters )
        return wire::error( "parameter_limit", prefix );
    for ( auto it = parameters.begin(); it != parameters.end(); ++it ) {
        if ( !parameterKey( it.key() ) )
            return wire::error( "invalid_parameter_key", prefix );
        const auto path = prefix + QLatin1Char( '.' ) + it.key();
        if ( it.value().userType() == QMetaType::Bool )
            continue;
        if ( it.value().userType() != QMetaType::QString
             || !wire::boundedText( it.value().toString(), MaxParameterValueUnits, true ) )
            return wire::error( "invalid_parameter_value", path );
        // A null QString can become JSON null; optional text is always a string.
        if ( it.value().toString().isNull() )
            it.value() = QStringLiteral( "" );
    }
    return {};
}
DataError checkKindRules( const QueryStageDraft& draft )
{
    switch ( draft.kind ) {
    case QueryStageKind::Top:
    case QueryStageKind::Limit: {
        const auto key = QStringLiteral( "count" );
        const auto path = QStringLiteral( "parameters.count" );
        if ( !draft.parameters.contains( key ) )
            return wire::error( "missing_parameter", path );
        const auto value = draft.parameters.value( key );
        quint64 count = 0;
        if ( value.userType() != QMetaType::QString
             || !wire::canonicalU64( value.toString(), count ) || count == 0
             || count > MaxRowCount )
            return wire::error( "invalid_parameter_value", path );
        break;
    }
    default:
        break;
    }
    return {};
}
DataError checkOutputs( const std::vector<QueryStageOutput>& outputs )
{
    if ( outputs.size() > static_cast<std::size_t>( MaxStageFields ) )
        return wire::error( "stage_field_limit", QStringLiteral( "outputs" ) );
    QSet<QString> seen;
    for ( std::size_t i = 0; i < outputs.size(); ++i ) {
        const auto path = wire::indexed( "outputs", static_cast<qint64>( i ) );
        const auto& output = outputs[ i ];
        if ( !wire::boundedText( output.fieldId, MaxFieldIdUnits, false ) )
            return wire::error( "invalid_field_id", path + QStringLiteral( ".fieldId" ) );
        if ( seen.contains( output.fieldId ) )
            return wire::error( "duplicate_field_id", path + QStringLiteral( ".fieldId" ) );
        seen.insert( output.fieldId );
        if ( !isQueryOutputType( output.type ) )
            return wire::error( "invalid_output_type", path + QStringLiteral( ".type" ) );
    }
    return {};
}
QVariantList stringList( const QStringList& values )
{
    QVariantList list;
    for ( const auto& value : values )
        list.push_back( value );
    return list;
}
DataError decodeFieldIds( const QVariantMap& map, const char* member, QStringList& result )
{
    QVariantList list;
    if ( !wire::listMember( map, member, list ) )
        return wire::error( "invalid_query_stage", QString::fromLatin1( member ) );
    if ( list.size() > MaxStageFields )
        return wire::error( "stage_field_limit", QString::fromLatin1( member ) );
    for ( int i = 0; i < list.size(); ++i ) {
        if ( list.at( i ).userType() != QMetaType::QString )
            return wire::error( "invalid_query_stage", wire::indexed( member, i ) );
        result.push_back( list.at( i ).toString() );
    }
    return {};
}
DataError decodeOutput( const QVariantMap& map, QueryStageOutput& output )
{
    DataError failed;
    if ( !wire::checkMembers( map, { "fieldId", "type" }, {}, "invalid_query_stage", failed ) )
        return failed;
    QString type;
    if ( !wire::stringMember( map, "fieldId", output.fieldId ) )
        return wire::error( "invalid_query_stage", QStringLiteral( "fieldId" ) );
    if ( !wire::stringMember( map, "type", type ) )
        return wire::error( "invalid_query_stage", QStringLiteral( "type" ) );
    for ( const auto candidate : fieldTypes )
        if ( fieldTypeName( candidate ) == type ) {
            output.type = candidate;
            return {};
        }
    return wire::error( "unsupported_value_type", QStringLiteral( "type" ) );
}
DataError decodeOutputs( const QVariantMap& map, std::vector<QueryStageOutput>& result )
{
    QVariantList list;
    if ( !wire::listMember( map, "outputs", list ) )
        return wire::error( "invalid_query_stage", QStringLiteral( "outputs" ) );
    if ( list.size() > MaxStageFields )
        return wire::error( "stage_field_limit", QStringLiteral( "outputs" ) );
    for ( int i = 0; i < list.size(); ++i ) {
        const auto path = wire::indexed( "outputs", i );
        if ( list.at( i ).userType() != QMetaType::QVariantMap )
            return wire::error( "invalid_query_stage", path );
        QueryStageOutput output;
        auto failed = decodeOutput( list.at( i ).toMap(), output );
        if ( !failed.code.isEmpty() )
            return wire::nested( std::move( failed ), path );
        result.push_back( std::move( output ) );
    }
    return {};
}
DataError decodeLiterals( const QVariantMap& map, std::vector<FieldValue>& result )
{
    QVariantList list;
    if ( !wire::listMember( map, "literals", list ) )
        return wire::error( "invalid_query_stage", QStringLiteral( "literals" ) );
    if ( list.size() > MaxStageLiterals )
        return wire::error( "literal_limit", QStringLiteral( "literals" ) );
    for ( int i = 0; i < list.size(); ++i ) {
        const auto path = wire::indexed( "literals", i );
        if ( list.at( i ).userType() != QMetaType::QVariantMap )
            return wire::error( "invalid_query_stage", path );
        auto literal = decodeFieldValue( list.at( i ).toMap() );
        if ( !literal.value )
            return wire::at( std::move( literal.error ), path );
        // Checked as each literal is decoded, so an oversized query never retains more than
        // one value beyond the literal budget.
        if ( fieldValuePayloadUnits( *literal.value ) > MaxLiteralUnits )
            return wire::error( "literal_limit", path );
        result.push_back( std::move( *literal.value ) );
    }
    return {};
}
void frame( QCryptographicHash& hash, const QByteArray& bytes )
{
    // Every framed value is bounded by the query limits, far below 4 GiB.
    const auto length = qToBigEndian<quint32>( static_cast<quint32>( bytes.size() ) );
    hash.addData( QByteArray( reinterpret_cast<const char*>( &length ),
                              static_cast<int>( sizeof( length ) ) ) );
    hash.addData( bytes );
}
// Canonical, type-tagged and length-framed walk over the encoded spec. QVariantMap iterates in
// key order, so the framing is independent of insertion order and of the JSON text form.
void frameVariant( QCryptographicHash& hash, const QVariant& value )
{
    switch ( value.userType() ) {
    case QMetaType::QVariantMap: {
        const auto map = value.toMap();
        frame( hash, QByteArrayLiteral( "m" ) );
        frame( hash, QByteArray::number( static_cast<qint64>( map.size() ) ) );
        for ( auto it = map.cbegin(); it != map.cend(); ++it ) {
            frame( hash, it.key().toUtf8() );
            frameVariant( hash, it.value() );
        }
        break;
    }
    case QMetaType::QVariantList: {
        const auto list = value.toList();
        frame( hash, QByteArrayLiteral( "l" ) );
        frame( hash, QByteArray::number( static_cast<qint64>( list.size() ) ) );
        for ( const auto& item : list )
            frameVariant( hash, item );
        break;
    }
    case QMetaType::QString:
        frame( hash, QByteArrayLiteral( "s" ) );
        frame( hash, value.toString().toUtf8() );
        break;
    case QMetaType::Bool:
        frame( hash, QByteArrayLiteral( "b" ) );
        frame( hash, value.toBool() ? QByteArrayLiteral( "1" ) : QByteArrayLiteral( "0" ) );
        break;
    default:
        // Only small integers (schema versions, decimal scales) remain in the encoding.
        frame( hash, QByteArrayLiteral( "n" ) );
        frame( hash, value.toString().toUtf8() );
        break;
    }
}
} // namespace

QString queryStageKindName( QueryStageKind kind )
{
    switch ( kind ) {
    case QueryStageKind::Filter:
        return QStringLiteral( "filter" );
    case QueryStageKind::Project:
        return QStringLiteral( "project" );
    case QueryStageKind::Extend:
        return QStringLiteral( "extend" );
    case QueryStageKind::Group:
        return QStringLiteral( "group" );
    case QueryStageKind::Order:
        return QStringLiteral( "order" );
    case QueryStageKind::Window:
        return QStringLiteral( "window" );
    case QueryStageKind::Pivot:
        return QStringLiteral( "pivot" );
    case QueryStageKind::Top:
        return QStringLiteral( "top" );
    case QueryStageKind::Limit:
        return QStringLiteral( "limit" );
    case QueryStageKind::Transform:
        return QStringLiteral( "transform" );
    }
    return QStringLiteral( "unsupported" );
}
DataResult<QueryStageKind> queryStageKindFromName( const QString& name )
{
    for ( const auto candidate : kinds )
        if ( queryStageKindName( candidate ) == name )
            return { candidate, {} };
    return failure<QueryStageKind>( "unsupported_stage_kind", QStringLiteral( "kind" ) );
}
bool isQueryOutputType( FieldType type )
{
    if ( type == FieldType::Missing || type == FieldType::Invalid )
        return false;
    for ( const auto candidate : fieldTypes )
        if ( type == candidate )
            return true;
    return false;
}
qint64 fieldValuePayloadUnits( const FieldValue& value )
{
    qint64 units = value.rawLexeme() ? static_cast<qint64>( value.rawLexeme()->size() ) : 0;
    const auto& payload = value.payload();
    if ( const auto* text = std::get_if<QString>( &payload ) )
        units += static_cast<qint64>( text->size() );
    else if ( const auto* bytes = std::get_if<QByteArray>( &payload ) )
        units += static_cast<qint64>( bytes->size() );
    else if ( const auto* decimal = std::get_if<DecimalValue>( &payload ) )
        units += static_cast<qint64>( decimal->coefficient.size() );
    else if ( const auto* invalid = std::get_if<InvalidValue>( &payload ) )
        units += static_cast<qint64>( invalid->reason.size() );
    return units;
}
QueryStage::QueryStage( QueryStageDraft draft )
    : stageId_( std::move( draft.stageId ) )
    , kind_( draft.kind )
    , inputFieldIds_( std::move( draft.inputFieldIds ) )
    , outputs_( std::move( draft.outputs ) )
    , literals_( std::move( draft.literals ) )
    , parameters_( std::move( draft.parameters ) )
{
}
DataResult<QueryStage> makeQueryStage( QueryStageDraft draft )
{
    if ( !wire::boundedText( draft.stageId, MaxIdUnits, false ) )
        return failure<QueryStage>( "invalid_stage_id", QStringLiteral( "stageId" ) );
    if ( queryStageKindName( draft.kind ) == QLatin1String( "unsupported" ) )
        return failure<QueryStage>( "unsupported_stage_kind", QStringLiteral( "kind" ) );
    auto fieldError = checkFieldIds( draft.inputFieldIds, "inputFieldIds" );
    if ( fieldError.code.isEmpty() )
        fieldError = checkOutputs( draft.outputs );
    if ( !fieldError.code.isEmpty() )
        return failure<QueryStage>( std::move( fieldError ) );
    if ( draft.literals.size() > static_cast<std::size_t>( MaxStageLiterals ) )
        return failure<QueryStage>( "literal_limit", QStringLiteral( "literals" ) );
    for ( std::size_t i = 0; i < draft.literals.size(); ++i )
        if ( fieldValuePayloadUnits( draft.literals[ i ] ) > MaxLiteralUnits )
            return failure<QueryStage>( "literal_limit",
                                        wire::indexed( "literals", static_cast<qint64>( i ) ) );
    auto parameterError = checkParameters( draft.parameters );
    if ( !parameterError.code.isEmpty() )
        return failure<QueryStage>( std::move( parameterError ) );
    auto kindError = checkKindRules( draft );
    if ( !kindError.code.isEmpty() )
        return failure<QueryStage>( std::move( kindError ) );
    LOG_DEBUG << "F01g stage accepted kind=" << queryStageKindName( draft.kind )
              << " inputs=" << draft.inputFieldIds.size() << " outputs=" << draft.outputs.size()
              << " literals=" << draft.literals.size() << " parameters=" << draft.parameters.size();
    return { QueryStage( std::move( draft ) ), {} };
}
QuerySpec::QuerySpec( QString id, quint64 number, std::vector<QueryStage> stages )
    : queryId_( std::move( id ) )
    , revision_( number )
    , stages_( std::move( stages ) )
{
}
DataResult<QuerySpec> makeQuerySpec( QString queryId, quint64 revision,
                                     std::vector<QueryStage> stages )
{
    if ( !wire::boundedText( queryId, MaxIdUnits, false ) )
        return failure<QuerySpec>( "invalid_query_id", QStringLiteral( "queryId" ) );
    if ( stages.empty() )
        return failure<QuerySpec>( "empty_query", QStringLiteral( "stages" ) );
    if ( stages.size() > static_cast<std::size_t>( MaxStages ) )
        return failure<QuerySpec>( "query_stage_limit", QStringLiteral( "stages" ) );
    QSet<QString> ids;
    std::size_t literals = 0;
    for ( std::size_t i = 0; i < stages.size(); ++i ) {
        const auto path = wire::indexed( "stages", static_cast<qint64>( i ) );
        if ( ids.contains( stages[ i ].stageId() ) )
            return failure<QuerySpec>( "duplicate_stage_id", path + QStringLiteral( ".stageId" ) );
        ids.insert( stages[ i ].stageId() );
        literals += stages[ i ].literals().size();
        if ( literals > static_cast<std::size_t>( MaxQueryLiterals ) )
            return failure<QuerySpec>( "literal_limit", path + QStringLiteral( ".literals" ) );
    }
    LOG_DEBUG << "F01g query accepted stages=" << stages.size() << " literals=" << literals
              << " revision=" << revision;
    return { QuerySpec( std::move( queryId ), revision, std::move( stages ) ), {} };
}
QVariantMap encodeQueryStage( const QueryStage& stage )
{
    QVariantList literals;
    for ( const auto& literal : stage.literals() )
        literals.push_back( encodeFieldValue( literal ) );
    QVariantList outputs;
    for ( const auto& output : stage.outputs() )
        outputs.push_back( QVariantMap{ { "fieldId", output.fieldId },
                                        { "type", fieldTypeName( output.type ) } } );
    return { { "schemaVersion", 1 },
             { "stageId", stage.stageId() },
             { "kind", queryStageKindName( stage.kind() ) },
             { "inputFieldIds", stringList( stage.inputFieldIds() ) },
             { "outputs", outputs },
             { "literals", literals },
             { "parameters", stage.parameters() } };
}
DataResult<QueryStage> decodeQueryStage( const QVariantMap& map )
{
    DataError shapeError;
    if ( !wire::checkVersion( map, "invalid_query_stage", shapeError ) )
        return failure<QueryStage>( std::move( shapeError ) );
    if ( !wire::checkMembers( map,
                              { "schemaVersion", "stageId", "kind", "inputFieldIds", "outputs",
                                "literals", "parameters" },
                              {}, "invalid_query_stage", shapeError ) )
        return failure<QueryStage>( std::move( shapeError ) );
    QueryStageDraft draft;
    QString kind;
    if ( !wire::stringMember( map, "stageId", draft.stageId ) )
        return failure<QueryStage>( "invalid_query_stage", QStringLiteral( "stageId" ) );
    if ( !wire::stringMember( map, "kind", kind ) )
        return failure<QueryStage>( "invalid_query_stage", QStringLiteral( "kind" ) );
    auto tag = queryStageKindFromName( kind );
    if ( !tag.value )
        return { {}, std::move( tag.error ) };
    draft.kind = *tag.value;
    auto memberError = decodeFieldIds( map, "inputFieldIds", draft.inputFieldIds );
    if ( memberError.code.isEmpty() )
        memberError = decodeOutputs( map, draft.outputs );
    if ( memberError.code.isEmpty() )
        memberError = decodeLiterals( map, draft.literals );
    if ( !memberError.code.isEmpty() )
        return failure<QueryStage>( std::move( memberError ) );
    if ( !wire::mapMember( map, "parameters", draft.parameters ) )
        return failure<QueryStage>( "invalid_query_stage", QStringLiteral( "parameters" ) );
    return makeQueryStage( std::move( draft ) );
}
QVariantMap encodeQuerySpec( const QuerySpec& spec )
{
    QVariantList stages;
    for ( const auto& stage : spec.stages() )
        stages.push_back( encodeQueryStage( stage ) );
    return { { "schemaVersion", 1 },
             { "queryId", spec.queryId() },
             { "revision", QString::number( spec.revision() ) },
             { "stages", stages } };
}
DataResult<QuerySpec> decodeQuerySpec( const QVariantMap& map )
{
    DataError shapeError;
    if ( !wire::checkVersion( map, "invalid_query_spec", shapeError ) )
        return failure<QuerySpec>( std::move( shapeError ) );
    if ( !wire::checkMembers( map, { "schemaVersion", "queryId", "revision", "stages" }, {},
                              "invalid_query_spec", shapeError ) )
        return failure<QuerySpec>( std::move( shapeError ) );
    QString queryId;
    quint64 revision = 0;
    QVariantList list;
    if ( !wire::stringMember( map, "queryId", queryId ) )
        return failure<QuerySpec>( "invalid_query_spec", QStringLiteral( "queryId" ) );
    if ( !wire::u64Member( map, "revision", revision ) )
        return failure<QuerySpec>( "invalid_query_revision", QStringLiteral( "revision" ) );
    if ( !wire::listMember( map, "stages", list ) )
        return failure<QuerySpec>( "invalid_query_spec", QStringLiteral( "stages" ) );
    if ( list.size() > MaxStages )
        return failure<QuerySpec>( "query_stage_limit", QStringLiteral( "stages" ) );
    std::vector<QueryStage> stages;
    for ( int i = 0; i < list.size(); ++i ) {
        const auto path = wire::indexed( "stages", i );
        if ( list.at( i ).userType() != QMetaType::QVariantMap )
            return failure<QuerySpec>( "invalid_query_stage", path );
        auto stage = decodeQueryStage( list.at( i ).toMap() );
        if ( !stage.value )
            return failure<QuerySpec>( wire::nested( std::move( stage.error ), path ) );
        stages.push_back( std::move( *stage.value ) );
    }
    return makeQuerySpec( std::move( queryId ), revision, std::move( stages ) );
}
QString queryHash( const QuerySpec& spec )
{
    QCryptographicHash hash( QCryptographicHash::Sha256 );
    frame( hash, QByteArrayLiteral( "cilogg.query-spec.v1" ) );
    frameVariant( hash, encodeQuerySpec( spec ) );
    return QStringLiteral( "query1:" ) + QString::fromLatin1( hash.result().toHex() );
}
bool isQueryHash( const QString& value )
{
    const auto prefix = QStringLiteral( "query1:" );
    if ( value.size() != prefix.size() + HashHexDigits || !value.startsWith( prefix ) )
        return false;
    for ( int i = static_cast<int>( prefix.size() ); i < value.size(); ++i ) {
        const auto ch = value.at( i );
        if ( !( ch >= QLatin1Char( '0' ) && ch <= QLatin1Char( '9' ) )
             && !( ch >= QLatin1Char( 'a' ) && ch <= QLatin1Char( 'f' ) ) )
            return false;
    }
    return true;
}
