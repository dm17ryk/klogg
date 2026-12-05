// Copyright (C) 2026 CILogg contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "datasetpage.h"
#include "datasetwire.h"
#include "log.h"
#include <QSet>
#include <utility>

namespace {
using namespace DatasetPageLimits;
namespace wire = cilogg::datasetwire;
constexpr DatasetState states[]
    = { DatasetState::Running, DatasetState::Complete, DatasetState::Cancelled,
        DatasetState::Failed, DatasetState::Historical };
template <class T>
DataResult<T> failure( DataError error )
{
    LOG_DEBUG << "F01g dataset rejected reason=" << error.code << " path=" << error.fieldId;
    return { {}, std::move( error ) };
}
template <class T>
DataResult<T> failure( const char* code, QString path = {} )
{
    return failure<T>( wire::error( code, std::move( path ) ) );
}
QString member( const QString& path, const char* name )
{
    return path + QLatin1Char( '.' ) + QString::fromLatin1( name );
}
void normalize( QString& text )
{
    // A null QString can become JSON null; optional text is always a string.
    if ( text.isNull() )
        text = QStringLiteral( "" );
}
DataError checkError( DataError& error )
{
    const auto path = QStringLiteral( "error" );
    if ( !wire::boundedText( error.code, MaxErrorCodeUnits, false ) )
        return wire::error( "invalid_error", member( path, "code" ) );
    if ( !wire::boundedText( error.message, MaxErrorMessageUnits, true ) )
        return wire::error( "invalid_error", member( path, "message" ) );
    if ( !wire::boundedText( error.fieldId, MaxErrorFieldUnits, true ) )
        return wire::error( "invalid_error", member( path, "fieldId" ) );
    // The wire form has no source location; refuse one rather than drop it.
    if ( error.location )
        return wire::error( "invalid_error", member( path, "location" ) );
    normalize( error.message );
    normalize( error.fieldId );
    return {};
}
DataError checkCompletion( DatasetCompletion& completion )
{
    const auto state = completion.state;
    if ( datasetStateName( state ) == QLatin1String( "unsupported" ) )
        return wire::error( "unsupported_dataset_state", QStringLiteral( "state" ) );
    // Complete means complete; running, cancelled and failed never are; historical may be.
    if ( ( state == DatasetState::Complete && !completion.complete )
         || ( ( state == DatasetState::Running || state == DatasetState::Cancelled
                || state == DatasetState::Failed )
              && completion.complete ) )
        return wire::error( "inconsistent_completion", QStringLiteral( "complete" ) );
    if ( !completion.complete && completion.reason.isEmpty() )
        return wire::error( "missing_reason", QStringLiteral( "reason" ) );
    if ( !wire::boundedText( completion.reason, MaxReasonUnits, true ) )
        return wire::error( "invalid_reason", QStringLiteral( "reason" ) );
    normalize( completion.reason );
    const auto errorPath = QStringLiteral( "error" );
    if ( state == DatasetState::Failed && !completion.error )
        return wire::error( "missing_error", errorPath );
    if ( ( state == DatasetState::Running || state == DatasetState::Complete ) && completion.error )
        return wire::error( "unexpected_error", errorPath );
    return completion.error ? checkError( *completion.error ) : DataError{};
}
// Missing and Invalid describe a value's state and fit any column; Null needs a nullable column.
// Repeated columns are checked against their element type until array payloads exist.
bool fitsColumn( const FieldValue& value, const DatasetColumn& column )
{
    const auto tag = value.tag();
    if ( tag == FieldType::Missing || tag == FieldType::Invalid )
        return true;
    // Before the tag comparison: a Null-typed column that is not nullable takes no Null either.
    if ( tag == FieldType::Null )
        return column.nullable;
    return tag == column.type;
}
DataError checkRow( const DatasetRow& row, const std::optional<DatasetSchema>& schema,
                    const QString& path )
{
    if ( !schema )
        return {};
    const auto& columns = schema->columns();
    for ( std::size_t j = 0; j < row.values().size(); ++j )
        if ( !fitsColumn( row.values()[ j ], columns[ static_cast<int>( j ) ] ) )
            return wire::error( "row_value_type_mismatch",
                                path + QLatin1Char( '.' )
                                    + wire::indexed( "values", static_cast<qint64>( j ) ) );
    return {};
}
DataError checkRows( const std::vector<DatasetRow>& rows,
                     const std::optional<DatasetSchema>& schema )
{
    if ( rows.size() > static_cast<std::size_t>( MaxPageRows ) )
        return wire::error( "page_row_limit", QStringLiteral( "rows" ) );
    std::optional<std::size_t> width;
    if ( schema )
        width = static_cast<std::size_t>( schema->columns().size() );
    QSet<QString> ids;
    qint64 units = 0;
    for ( std::size_t i = 0; i < rows.size(); ++i ) {
        const auto path = wire::indexed( "rows", static_cast<qint64>( i ) );
        const auto& row = rows[ i ];
        if ( !width )
            width = row.values().size();
        if ( row.values().size() != *width )
            return wire::error( "row_value_count_mismatch", member( path, "values" ) );
        auto typeError = checkRow( row, schema, path );
        if ( !typeError.code.isEmpty() )
            return typeError;
        if ( ids.contains( row.rowId() ) )
            return wire::error( "duplicate_row_id", member( path, "rowId" ) );
        ids.insert( row.rowId() );
        for ( const auto& value : row.values() )
            units += fieldValuePayloadUnits( value );
        if ( units > MaxPagePayloadUnits )
            return wire::error( "page_payload_limit", path );
    }
    return {};
}
QVariantMap encodeRow( const DatasetRow& row )
{
    QVariantList values;
    for ( const auto& value : row.values() )
        values.push_back( encodeFieldValue( value ) );
    return { { "rowId", row.rowId() }, { "values", values } };
}
// `units` is the payload already decoded for the page; decoding stops as soon as the page budget
// is exceeded, so an oversized page never retains more than one value beyond it.
DataResult<DatasetRow> decodeRow( const QVariantMap& map, qint64& units )
{
    DataError shapeError;
    if ( !wire::checkMembers( map, { "rowId", "values" }, {}, "invalid_dataset_row", shapeError ) )
        return failure<DatasetRow>( std::move( shapeError ) );
    QString rowId;
    QVariantList list;
    if ( !wire::stringMember( map, "rowId", rowId ) )
        return failure<DatasetRow>( "invalid_dataset_row", QStringLiteral( "rowId" ) );
    if ( !wire::listMember( map, "values", list ) )
        return failure<DatasetRow>( "invalid_dataset_row", QStringLiteral( "values" ) );
    if ( list.size() > MaxRowValues )
        return failure<DatasetRow>( "row_value_limit", QStringLiteral( "values" ) );
    std::vector<FieldValue> values;
    for ( int i = 0; i < list.size(); ++i ) {
        const auto path = wire::indexed( "values", i );
        if ( list.at( i ).userType() != QMetaType::QVariantMap )
            return failure<DatasetRow>( "invalid_dataset_row", path );
        auto value = decodeFieldValue( list.at( i ).toMap() );
        if ( !value.value )
            return failure<DatasetRow>( wire::at( std::move( value.error ), path ) );
        units += fieldValuePayloadUnits( *value.value );
        if ( units > MaxPagePayloadUnits )
            return failure<DatasetRow>( wire::error( "page_payload_limit" ) );
        values.push_back( std::move( *value.value ) );
    }
    return makeDatasetRow( std::move( rowId ), std::move( values ) );
}
void encodeCompletion( const DatasetCompletion& completion, QVariantMap& map )
{
    map.insert( "state", datasetStateName( completion.state ) );
    map.insert( "complete", completion.complete );
    map.insert( "reason", completion.reason );
    if ( completion.error )
        map.insert( "error", QVariantMap{ { "code", completion.error->code },
                                          { "message", completion.error->message },
                                          { "fieldId", completion.error->fieldId } } );
}
DataError decodeError( const QVariantMap& map, const char* shapeCode, DataError& result )
{
    const auto path = QStringLiteral( "error" );
    QVariantMap object;
    if ( !wire::mapMember( map, "error", object ) )
        return wire::error( shapeCode, path );
    DataError failed;
    if ( !wire::checkMembers( object, { "code", "message", "fieldId" }, {}, shapeCode, failed ) )
        return wire::nested( std::move( failed ), path );
    struct ErrorMember {
        const char* key;
        QString DataError::*text;
    };
    static constexpr ErrorMember members[] = { { "code", &DataError::code },
                                               { "message", &DataError::message },
                                               { "fieldId", &DataError::fieldId } };
    for ( const auto& entry : members )
        if ( !wire::stringMember( object, entry.key, result.*entry.text ) )
            return wire::error( shapeCode, member( path, entry.key ) );
    return {};
}
// Reads state, complete, reason and the optional error; the caller has checked the member set.
DataError decodeCompletion( const QVariantMap& map, const char* shapeCode,
                            DatasetCompletion& completion )
{
    QString state;
    if ( !wire::stringMember( map, "state", state ) )
        return wire::error( shapeCode, QStringLiteral( "state" ) );
    auto tag = datasetStateFromName( state );
    if ( !tag.value )
        return std::move( tag.error );
    completion.state = *tag.value;
    if ( !wire::boolMember( map, "complete", completion.complete ) )
        return wire::error( shapeCode, QStringLiteral( "complete" ) );
    if ( !wire::stringMember( map, "reason", completion.reason ) )
        return wire::error( shapeCode, QStringLiteral( "reason" ) );
    if ( !map.contains( QStringLiteral( "error" ) ) )
        return {};
    DataError error;
    auto failed = decodeError( map, shapeCode, error );
    if ( failed.code.isEmpty() )
        completion.error = std::move( error );
    return failed;
}
// Decodes a nested member with its own F01 codec. Its errors point at the nested object: the
// inner fieldId is replaced, never joined, because it may hold caller data.
template <class T, class Decoder>
DataError decodeNested( const QVariantMap& map, const char* key, const char* shapeCode,
                        Decoder decoder, std::optional<T>& result )
{
    const auto path = QString::fromLatin1( key );
    QVariantMap nestedMap;
    if ( !wire::mapMember( map, key, nestedMap ) )
        return wire::error( shapeCode, path );
    auto decoded = decoder( nestedMap );
    if ( !decoded.value )
        return wire::at( std::move( decoded.error ), path );
    result = std::move( decoded.value );
    return {};
}
DataError decodeRows( const QVariantMap& map, std::vector<DatasetRow>& rows )
{
    QVariantList list;
    if ( !wire::listMember( map, "rows", list ) )
        return wire::error( "invalid_dataset_page", QStringLiteral( "rows" ) );
    if ( list.size() > MaxPageRows )
        return wire::error( "page_row_limit", QStringLiteral( "rows" ) );
    qint64 units = 0;
    for ( int i = 0; i < list.size(); ++i ) {
        const auto path = wire::indexed( "rows", i );
        if ( list.at( i ).userType() != QMetaType::QVariantMap )
            return wire::error( "invalid_dataset_row", path );
        auto row = decodeRow( list.at( i ).toMap(), units );
        if ( !row.value )
            return wire::nested( std::move( row.error ), path );
        rows.push_back( std::move( *row.value ) );
    }
    return {};
}
} // namespace

QString datasetStateName( DatasetState state )
{
    switch ( state ) {
    case DatasetState::Running:
        return QStringLiteral( "running" );
    case DatasetState::Complete:
        return QStringLiteral( "complete" );
    case DatasetState::Cancelled:
        return QStringLiteral( "cancelled" );
    case DatasetState::Failed:
        return QStringLiteral( "failed" );
    case DatasetState::Historical:
        return QStringLiteral( "historical" );
    }
    return QStringLiteral( "unsupported" );
}
DataResult<DatasetState> datasetStateFromName( const QString& name )
{
    for ( const auto candidate : states )
        if ( datasetStateName( candidate ) == name )
            return { candidate, {} };
    return failure<DatasetState>( "unsupported_dataset_state", QStringLiteral( "state" ) );
}
QString datasetExactnessName( DatasetExactness exactness )
{
    switch ( exactness ) {
    case DatasetExactness::Exact:
        return QStringLiteral( "exact" );
    case DatasetExactness::Approximate:
        return QStringLiteral( "approximate" );
    }
    return QStringLiteral( "unsupported" );
}
DataResult<DatasetExactness> datasetExactnessFromName( const QString& name )
{
    for ( const auto candidate : { DatasetExactness::Exact, DatasetExactness::Approximate } )
        if ( datasetExactnessName( candidate ) == name )
            return { candidate, {} };
    return failure<DatasetExactness>( "unsupported_exactness", QStringLiteral( "exactness" ) );
}
DatasetRow::DatasetRow( QString id, std::vector<FieldValue> items )
    : rowId_( std::move( id ) )
    , values_( std::move( items ) )
{
}
DataResult<DatasetRow> makeDatasetRow( QString rowId, std::vector<FieldValue> values )
{
    if ( !wire::boundedText( rowId, MaxRowIdUnits, false ) )
        return failure<DatasetRow>( "invalid_row_id", QStringLiteral( "rowId" ) );
    if ( values.size() > static_cast<std::size_t>( MaxRowValues ) )
        return failure<DatasetRow>( "row_value_limit", QStringLiteral( "values" ) );
    return { DatasetRow( std::move( rowId ), std::move( values ) ), {} };
}
DatasetDescriptor::DatasetDescriptor( DatasetRevisionStamp stamp, DatasetSchema columns,
                                      QString hash, DatasetExactness quality,
                                      DatasetCompletion status )
    : revision_( std::move( stamp ) )
    , schema_( std::move( columns ) )
    , queryHash_( std::move( hash ) )
    , exactness_( quality )
    , completion_( std::move( status ) )
{
}
DataResult<DatasetDescriptor> makeDatasetDescriptor( DatasetRevisionStamp revision,
                                                     DatasetSchema schema, QString hash,
                                                     DatasetExactness exactness,
                                                     DatasetCompletion completion )
{
    if ( schema.schemaId() != revision.schemaId() )
        return failure<DatasetDescriptor>( "schema_revision_mismatch", QStringLiteral( "schema" ) );
    if ( !isQueryHash( hash ) )
        return failure<DatasetDescriptor>( "invalid_query_hash", QStringLiteral( "queryHash" ) );
    if ( datasetExactnessName( exactness ) == QLatin1String( "unsupported" ) )
        return failure<DatasetDescriptor>( "unsupported_exactness", QStringLiteral( "exactness" ) );
    auto completionError = checkCompletion( completion );
    if ( !completionError.code.isEmpty() )
        return failure<DatasetDescriptor>( std::move( completionError ) );
    LOG_DEBUG << "F01g descriptor accepted state=" << datasetStateName( completion.state )
              << " complete=" << completion.complete
              << " datasetRevision=" << revision.datasetRevision();
    return { DatasetDescriptor( std::move( revision ), std::move( schema ), std::move( hash ),
                                exactness, std::move( completion ) ),
             {} };
}
DatasetPage::DatasetPage( DatasetRevisionStamp stamp, std::vector<DatasetRow> items,
                          std::optional<DatasetReference> cursor, DatasetCompletion status,
                          DatasetPageFlags pageFlags, std::optional<DatasetSchema> columns )
    : revision_( std::move( stamp ) )
    , rows_( std::move( items ) )
    , nextCursor_( std::move( cursor ) )
    , completion_( std::move( status ) )
    , flags_( pageFlags )
    , schema_( std::move( columns ) )
{
}
DataResult<DatasetPage> makeDatasetPage( DatasetRevisionStamp revision,
                                         std::vector<DatasetRow> rows,
                                         std::optional<DatasetReference> nextCursor,
                                         DatasetCompletion completion, DatasetPageFlags flags,
                                         std::optional<DatasetSchema> schema )
{
    if ( schema && schema->schemaId() != revision.schemaId() )
        return failure<DatasetPage>( "schema_revision_mismatch", QStringLiteral( "schema" ) );
    auto completionError = checkCompletion( completion );
    if ( !completionError.code.isEmpty() )
        return failure<DatasetPage>( std::move( completionError ) );
    auto rowError = checkRows( rows, schema );
    if ( !rowError.code.isEmpty() )
        return failure<DatasetPage>( std::move( rowError ) );
    if ( nextCursor ) {
        if ( nextCursor->kind() != DatasetReferenceKind::Cursor )
            return failure<DatasetPage>( "invalid_cursor_kind", QStringLiteral( "nextCursor" ) );
        // A producer never hands out a cursor into another revision.
        if ( !sameDatasetRevision( nextCursor->revision(), revision ) )
            return failure<DatasetPage>( "cursor_revision_mismatch",
                                         QStringLiteral( "nextCursor" ) );
    }
    LOG_DEBUG << "F01g page accepted rows=" << rows.size()
              << " hasCursor=" << nextCursor.has_value()
              << " state=" << datasetStateName( completion.state )
              << " historical=" << flags.historical
              << " datasetRevision=" << revision.datasetRevision();
    return { DatasetPage( std::move( revision ), std::move( rows ), std::move( nextCursor ),
                          std::move( completion ), flags, std::move( schema ) ),
             {} };
}
cilogg::DataStatus checkPageCursor( const DatasetReference& cursor,
                                    const DatasetRevisionStamp& current,
                                    const IDatasetReferenceLookup& owner )
{
    if ( cursor.kind() != DatasetReferenceKind::Cursor )
        return { false, wire::error( "invalid_cursor_kind", QStringLiteral( "cursor" ) ) };
    if ( !sameDatasetRevision( cursor.revision(), current ) ) {
        LOG_DEBUG << "F01g page cursor from another revision refused";
        return { false, wire::error( "stale_cursor", QStringLiteral( "cursor" ) ) };
    }
    return validateDatasetReference( cursor, current, owner );
}
QVariantMap encodeDatasetDescriptor( const DatasetDescriptor& descriptor )
{
    QVariantMap map{ { "schemaVersion", 1 },
                     { "revision", encodeDatasetRevision( descriptor.revision() ) },
                     { "schema", encodeDatasetSchema( descriptor.schema() ) },
                     { "queryHash", descriptor.queryHash() },
                     { "exactness", datasetExactnessName( descriptor.exactness() ) } };
    encodeCompletion( descriptor.completion(), map );
    return map;
}
DataResult<DatasetDescriptor> decodeDatasetDescriptor( const QVariantMap& map )
{
    const char* shape = "invalid_dataset_descriptor";
    DataError failed;
    if ( !wire::checkVersion( map, shape, failed )
         || !wire::checkMembers( map,
                                 { "schemaVersion", "revision", "schema", "queryHash", "state",
                                   "complete", "reason", "exactness" },
                                 { "error" }, shape, failed ) )
        return failure<DatasetDescriptor>( std::move( failed ) );
    std::optional<DatasetRevisionStamp> revision;
    std::optional<DatasetSchema> schema;
    failed = decodeNested<DatasetRevisionStamp>( map, "revision", shape, decodeDatasetRevision,
                                                 revision );
    if ( failed.code.isEmpty() )
        failed = decodeNested<DatasetSchema>( map, "schema", shape, decodeDatasetSchema, schema );
    QString hash, exactness;
    if ( failed.code.isEmpty() && !wire::stringMember( map, "queryHash", hash ) )
        failed = wire::error( shape, QStringLiteral( "queryHash" ) );
    if ( failed.code.isEmpty() && !wire::stringMember( map, "exactness", exactness ) )
        failed = wire::error( shape, QStringLiteral( "exactness" ) );
    DatasetCompletion completion;
    if ( failed.code.isEmpty() )
        failed = decodeCompletion( map, shape, completion );
    if ( !failed.code.isEmpty() )
        return failure<DatasetDescriptor>( std::move( failed ) );
    auto quality = datasetExactnessFromName( exactness );
    if ( !quality.value )
        return { {}, std::move( quality.error ) };
    return makeDatasetDescriptor( std::move( *revision ), std::move( *schema ), std::move( hash ),
                                  *quality.value, std::move( completion ) );
}
QVariantMap encodeDatasetPage( const DatasetPage& page )
{
    QVariantList rows;
    for ( const auto& row : page.rows() )
        rows.push_back( encodeRow( row ) );
    QVariantMap map{ { "schemaVersion", 1 },
                     { "revision", encodeDatasetRevision( page.revision() ) },
                     { "rows", rows },
                     { "historical", page.flags().historical },
                     { "newerDataAvailable", page.flags().newerDataAvailable } };
    encodeCompletion( page.completion(), map );
    if ( page.nextCursor() )
        map.insert( "nextCursor", encodeDatasetReference( *page.nextCursor() ) );
    if ( page.schema() )
        map.insert( "schema", encodeDatasetSchema( *page.schema() ) );
    return map;
}
DataResult<DatasetPage> decodeDatasetPage( const QVariantMap& map )
{
    const char* shape = "invalid_dataset_page";
    DataError failed;
    if ( !wire::checkVersion( map, shape, failed )
         || !wire::checkMembers( map,
                                 { "schemaVersion", "revision", "rows", "state", "complete",
                                   "reason", "historical", "newerDataAvailable" },
                                 { "error", "nextCursor", "schema" }, shape, failed ) )
        return failure<DatasetPage>( std::move( failed ) );
    DatasetPageFlags flags;
    if ( !wire::boolMember( map, "historical", flags.historical ) )
        return failure<DatasetPage>( shape, QStringLiteral( "historical" ) );
    if ( !wire::boolMember( map, "newerDataAvailable", flags.newerDataAvailable ) )
        return failure<DatasetPage>( shape, QStringLiteral( "newerDataAvailable" ) );
    DatasetCompletion completion;
    failed = decodeCompletion( map, shape, completion );
    std::optional<DatasetRevisionStamp> revision;
    std::optional<DatasetReference> cursor;
    std::optional<DatasetSchema> schema;
    if ( failed.code.isEmpty() )
        failed = decodeNested<DatasetRevisionStamp>( map, "revision", shape, decodeDatasetRevision,
                                                     revision );
    if ( failed.code.isEmpty() && map.contains( QStringLiteral( "nextCursor" ) ) )
        failed = decodeNested<DatasetReference>( map, "nextCursor", shape, decodeDatasetReference,
                                                 cursor );
    if ( failed.code.isEmpty() && map.contains( QStringLiteral( "schema" ) ) )
        failed = decodeNested<DatasetSchema>( map, "schema", shape, decodeDatasetSchema, schema );
    std::vector<DatasetRow> rows;
    if ( failed.code.isEmpty() )
        failed = decodeRows( map, rows );
    if ( !failed.code.isEmpty() )
        return failure<DatasetPage>( std::move( failed ) );
    return makeDatasetPage( std::move( *revision ), std::move( rows ), std::move( cursor ),
                            std::move( completion ), flags, std::move( schema ) );
}
