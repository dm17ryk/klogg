// Copyright (C) 2026 CILogg contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "capturedatasetadapter.h"
#include "capturedatasetvalues.h"
#include "datasetwire.h"
#include "log.h"
#include <QJsonDocument>
#include <QMessageAuthenticationCode>
#include <QRandomGenerator>
#include <QSet>
#include <algorithm>
#include <cmath>
#include <utility>

namespace {
using namespace CaptureDatasetLimits;
namespace wire = cilogg::datasetwire;
const char* const SpecShape = "invalid_capture_dataset_spec";
const char* const StatusShape = "invalid_job_status";
const char* const PageShape = "invalid_results_page";
const char* const RowShape = "invalid_result_row";
constexpr FieldType captureTypes[] = { FieldType::Int64, FieldType::UInt64, FieldType::Decimal,
                                       FieldType::Float64, FieldType::String };
constexpr DatasetRole roles[]
    = { DatasetRole::Unspecified,   DatasetRole::Dimension,   DatasetRole::Measure,
        DatasetRole::Time,          DatasetRole::Source,      DatasetRole::Event,
        DatasetRole::LowerBound,    DatasetRole::UpperBound,  DatasetRole::Count,
        DatasetRole::Numerator,     DatasetRole::Denominator, DatasetRole::Duration,
        DatasetRole::HierarchyPath, DatasetRole::EdgeSource,  DatasetRole::EdgeTarget,
        DatasetRole::Lineage };
// Retained rows are append-only and never move, so one revision covers a job's whole life.
// F11 live epochs will raise it.
constexpr quint64 RetainedRowsRevision = 1;
// Identifies the capture query format inside the query hash.
constexpr quint64 CaptureQueryRevision = 1;
constexpr double MaxExactDouble = 9007199254740992.0; // 2^53
// Joins the service cursor and the capture selection hash in a typed cursor token.
constexpr QLatin1Char TokenSeparator( '|' );

template <class T>
DataResult<T> failure( DataError error )
{
    LOG_DEBUG << "F01h capture dataset rejected reason=" << error.code << " path=" << error.fieldId;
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
QString physicalLineId()
{
    return QStringLiteral( "physicalLine" );
}
QString matchedId()
{
    return QStringLiteral( "matched" );
}
// A JSON or in-process non-negative integer: integer variants, or a whole double up to 2^53.
bool unsignedNumber( const QVariant& value, quint64& result )
{
    bool ok = false;
    switch ( value.userType() ) {
    case QMetaType::Int:
    case QMetaType::LongLong: {
        const auto number = value.toLongLong( &ok );
        if ( !ok || number < 0 )
            return false;
        result = static_cast<quint64>( number );
        return true;
    }
    case QMetaType::UInt:
    case QMetaType::ULongLong:
        result = value.toULongLong( &ok );
        return ok;
    case QMetaType::Double: {
        const auto number = value.toDouble( &ok );
        if ( !ok || !std::isfinite( number ) || std::floor( number ) != number || number < 0.0
             || number > MaxExactDouble )
            return false;
        result = static_cast<quint64>( number );
        return true;
    }
    default:
        return false;
    }
}
bool boundedNumber( const QVariant& value, quint64 minimum, quint64 maximum, int& result )
{
    quint64 number = 0;
    if ( !unsignedNumber( value, number ) || number < minimum || number > maximum )
        return false;
    result = static_cast<int>( number );
    return true;
}
bool captureType( FieldType type )
{
    for ( const auto candidate : captureTypes )
        if ( candidate == type )
            return true;
    return false;
}
bool captureName( const QVariant& capture )
{
    return capture.userType() == QMetaType::QString
           && wire::boundedText( capture.toString(), MaxCaptureNameUnits, false );
}
bool captureNumber( const QVariant& capture, int& number )
{
    return boundedNumber( capture, 1, MaxCaptureNumber, number );
}

// ---- Spec validation and codec -------------------------------------------------------------

DataError checkColumn( const CaptureColumnSpec& column, const QString& path,
                       QSet<QString>& fieldIds )
{
    int number = 0;
    if ( !captureName( column.capture ) && !captureNumber( column.capture, number ) )
        return wire::error( "invalid_capture", member( path, "capture" ) );
    if ( !wire::boundedText( column.fieldId, DatasetSchemaLimits::MaxFieldIdUnits, false ) )
        return wire::error( "invalid_field_id", member( path, "fieldId" ) );
    if ( column.fieldId == physicalLineId() || column.fieldId == matchedId() )
        return wire::error( "reserved_field_id", member( path, "fieldId" ) );
    if ( fieldIds.contains( column.fieldId ) )
        return wire::error( "duplicate_field_id", member( path, "fieldId" ) );
    fieldIds.insert( column.fieldId );
    if ( !wire::boundedText( column.name, DatasetSchemaLimits::MaxNameUnits, false ) )
        return wire::error( "invalid_column_name", member( path, "name" ) );
    if ( !wire::boundedText( column.unit, DatasetSchemaLimits::MaxUnitUnits, true ) )
        return wire::error( "invalid_column_unit", member( path, "unit" ) );
    if ( !captureType( column.type ) )
        return wire::error( "unsupported_capture_type", member( path, "type" ) );
    if ( datasetRoleName( column.role ) == QLatin1String( "unsupported" ) )
        return wire::error( "unsupported_semantic_role", member( path, "role" ) );
    // A time column needs a timestamp type, which no capture produces yet.
    if ( column.role == DatasetRole::Time )
        return wire::error( "invalid_time_column", member( path, "role" ) );
    return {};
}
DataError checkSpec( const CaptureDatasetSpec& spec )
{
    if ( spec.subpattern < 0 || spec.subpattern >= MaxSubpatterns )
        return wire::error( "invalid_subpattern", QStringLiteral( "subpattern" ) );
    if ( spec.captures.empty() )
        return wire::error( "empty_capture_list", QStringLiteral( "captures" ) );
    if ( spec.captures.size() > static_cast<std::size_t>( MaxCaptures ) )
        return wire::error( "capture_limit", QStringLiteral( "captures" ) );
    QSet<QString> fieldIds;
    for ( std::size_t i = 0; i < spec.captures.size(); ++i ) {
        auto failed = checkColumn(
            spec.captures[ i ], wire::indexed( "captures", static_cast<qint64>( i ) ), fieldIds );
        if ( !failed.code.isEmpty() )
            return failed;
    }
    return {};
}
DataError decodeType( const QVariantMap& map, FieldType& type )
{
    QString name;
    if ( !wire::stringMember( map, "type", name ) )
        return wire::error( SpecShape, QStringLiteral( "type" ) );
    for ( const auto candidate : captureTypes )
        if ( fieldTypeName( candidate ) == name ) {
            type = candidate;
            return {};
        }
    return wire::error( "unsupported_capture_type", QStringLiteral( "type" ) );
}
DataError decodeRole( const QVariantMap& map, DatasetRole& role )
{
    if ( !map.contains( QStringLiteral( "role" ) ) )
        return {};
    QString name;
    if ( !wire::stringMember( map, "role", name ) )
        return wire::error( SpecShape, QStringLiteral( "role" ) );
    for ( const auto candidate : roles )
        if ( datasetRoleName( candidate ) == name ) {
            role = candidate;
            return {};
        }
    return wire::error( "unsupported_semantic_role", QStringLiteral( "role" ) );
}
// Reads the members; checkColumn applies the value rules afterwards. Paths are relative.
DataError decodeColumn( const QVariantMap& map, CaptureColumnSpec& column )
{
    DataError failed;
    if ( !wire::checkMembers( map, { "capture", "fieldId", "name", "type" }, { "unit", "role" },
                              SpecShape, failed ) )
        return failed;
    const auto capture = map.value( QStringLiteral( "capture" ) );
    int number = 0;
    if ( capture.userType() == QMetaType::QString )
        column.capture = capture.toString();
    else if ( captureNumber( capture, number ) )
        column.capture = number;
    else
        return wire::error( "invalid_capture", QStringLiteral( "capture" ) );
    if ( !wire::stringMember( map, "fieldId", column.fieldId ) )
        return wire::error( SpecShape, QStringLiteral( "fieldId" ) );
    if ( !wire::stringMember( map, "name", column.name ) )
        return wire::error( SpecShape, QStringLiteral( "name" ) );
    if ( map.contains( QStringLiteral( "unit" ) )
         && !wire::stringMember( map, "unit", column.unit ) )
        return wire::error( SpecShape, QStringLiteral( "unit" ) );
    failed = decodeType( map, column.type );
    return failed.code.isEmpty() ? decodeRole( map, column.role ) : failed;
}
DataError decodeColumns( const QVariantMap& map, std::vector<CaptureColumnSpec>& columns )
{
    QVariantList list;
    if ( !wire::listMember( map, "captures", list ) )
        return wire::error( SpecShape, QStringLiteral( "captures" ) );
    if ( list.size() > MaxCaptures )
        return wire::error( "capture_limit", QStringLiteral( "captures" ) );
    for ( int i = 0; i < list.size(); ++i ) {
        const auto path = wire::indexed( "captures", i );
        if ( list.at( i ).userType() != QMetaType::QVariantMap )
            return wire::error( SpecShape, path );
        CaptureColumnSpec column;
        auto failed = decodeColumn( list.at( i ).toMap(), column );
        if ( !failed.code.isEmpty() )
            return wire::nested( std::move( failed ), path );
        columns.push_back( std::move( column ) );
    }
    return {};
}

// ---- Job status ----------------------------------------------------------------------------

struct JobView {
    QString jobId;
    quint64 requestRevision = 0;
    quint64 sourceRevision = 0;
    QString state;
    QString reason;
    bool complete = false;
    bool historical = false;
    bool newerDataAvailable = false;
    // Retained rows when the status was read; they only grow.
    quint64 resultRecords = 0;
};
DataError decodeSourceRevision( const QVariantMap& status, quint64& revision )
{
    // Absent (or empty) when the job has no source provenance.
    const auto value = status.value( QStringLiteral( "sourceRevision" ) );
    if ( !value.isValid() || value.isNull()
         || ( value.userType() == QMetaType::QString && value.toString().isEmpty() ) ) {
        revision = 0;
        return {};
    }
    if ( !wire::u64Member( status, "sourceRevision", revision ) )
        return wire::error( StatusShape, QStringLiteral( "sourceRevision" ) );
    return {};
}
DataResult<JobView> decodeStatus( const QVariantMap& status )
{
    JobView job;
    if ( !status.contains( QStringLiteral( "jobId" ) ) ) {
        // The service reports an unknown, released or expired job only by its reason.
        if ( status.value( QStringLiteral( "reason" ) ) == QLatin1String( "job_expired" ) )
            return failure<JobView>( "job_expired", QStringLiteral( "jobId" ) );
        return failure<JobView>( StatusShape, QStringLiteral( "jobId" ) );
    }
    if ( !wire::stringMember( status, "jobId", job.jobId ) )
        return failure<JobView>( StatusShape, QStringLiteral( "jobId" ) );
    QString kind;
    if ( !wire::stringMember( status, "kind", kind ) )
        return failure<JobView>( StatusShape, QStringLiteral( "kind" ) );
    if ( kind != QLatin1String( "regex" ) )
        return failure<JobView>( "unsupported_dataset_kind", QStringLiteral( "kind" ) );
    if ( !wire::u64Member( status, "requestRevision", job.requestRevision ) )
        return failure<JobView>( StatusShape, QStringLiteral( "requestRevision" ) );
    auto revisionError = decodeSourceRevision( status, job.sourceRevision );
    if ( !revisionError.code.isEmpty() )
        return failure<JobView>( std::move( revisionError ) );
    if ( !unsignedNumber( status.value( QStringLiteral( "resultRecords" ) ), job.resultRecords ) )
        return failure<JobView>( StatusShape, QStringLiteral( "resultRecords" ) );
    struct Flag {
        const char* key;
        bool JobView::* value;
    };
    static constexpr Flag flags[] = { { "complete", &JobView::complete },
                                      { "historical", &JobView::historical },
                                      { "newerDataAvailable", &JobView::newerDataAvailable } };
    for ( const auto& flag : flags )
        if ( !wire::boolMember( status, flag.key, job.*flag.value ) )
            return failure<JobView>( StatusShape, QString::fromLatin1( flag.key ) );
    if ( !wire::stringMember( status, "state", job.state ) )
        return failure<JobView>( StatusShape, QStringLiteral( "state" ) );
    if ( !wire::stringMember( status, "reason", job.reason ) )
        return failure<JobView>( StatusShape, QStringLiteral( "reason" ) );
    return { std::move( job ), {} };
}
// The service reason when it is a valid nonempty reason, otherwise a fixed fallback.
QString reasonOr( const QString& reason, int maximum, const char* fallback )
{
    return wire::boundedText( reason, maximum, false ) ? reason : QString::fromLatin1( fallback );
}
// Service states: queued, running, completed, cancelled, failed. A completed job that stopped at
// a bound (result_limit, scope_limit, ...) has final but incomplete rows: it maps to cancelled
// with the service reason. A completed job of a closed or replaced source is historical.
DataResult<DatasetCompletion> completionOf( const JobView& job )
{
    const auto maximum = DatasetPageLimits::MaxReasonUnits;
    DatasetCompletion completion;
    if ( job.state == QLatin1String( "queued" ) || job.state == QLatin1String( "running" ) ) {
        const bool queued = job.state == QLatin1String( "queued" );
        completion.reason = reasonOr( job.reason, maximum, queued ? "queued" : "running" );
        return { std::move( completion ), {} };
    }
    if ( job.state == QLatin1String( "completed" ) ) {
        completion.complete = job.complete;
        completion.state
            = job.historical ? DatasetState::Historical
                             : ( job.complete ? DatasetState::Complete : DatasetState::Cancelled );
        completion.reason
            = job.complete
                  ? ( wire::boundedText( job.reason, maximum, true ) ? job.reason : QString() )
                  : reasonOr( job.reason, maximum, job.historical ? "historical" : "incomplete" );
        return { std::move( completion ), {} };
    }
    if ( job.state == QLatin1String( "cancelled" ) ) {
        completion.state = DatasetState::Cancelled;
        completion.reason = reasonOr( job.reason, maximum, "cancelled" );
        return { std::move( completion ), {} };
    }
    if ( job.state == QLatin1String( "failed" ) ) {
        completion.state = DatasetState::Failed;
        completion.reason = reasonOr( job.reason, maximum, "failed" );
        const auto code
            = reasonOr( job.reason, DatasetPageLimits::MaxErrorCodeUnits, "analysis_failed" );
        completion.error = DataError{ code,
                                      reasonOr( job.reason, DatasetPageLimits::MaxErrorMessageUnits,
                                                "analysis_failed" ),
                                      QStringLiteral( "" ),
                                      {} };
        return { std::move( completion ), {} };
    }
    return failure<DatasetCompletion>( StatusShape, QStringLiteral( "state" ) );
}

// ---- Query identity ------------------------------------------------------------------------

DataResult<QueryStage> fixedStage( const CaptureDatasetSpec& spec )
{
    QueryStageDraft draft;
    draft.stageId = QStringLiteral( "fixed" );
    draft.kind = QueryStageKind::Project;
    draft.outputs = { { physicalLineId(), FieldType::UInt64 }, { matchedId(), FieldType::Bool } };
    draft.parameters = { { QStringLiteral( "subpattern" ), QString::number( spec.subpattern ) } };
    return makeQueryStage( std::move( draft ) );
}
DataResult<QueryStage> captureStage( const CaptureColumnSpec& column )
{
    QueryStageDraft draft;
    draft.stageId = QStringLiteral( "capture." ) + column.fieldId;
    draft.kind = QueryStageKind::Extend;
    draft.outputs = { { column.fieldId, column.type } };
    if ( column.capture.userType() == QMetaType::QString )
        draft.parameters = { { QStringLiteral( "groupName" ), column.capture.toString() } };
    else
        draft.parameters
            = { { QStringLiteral( "groupNumber" ), QString::number( column.capture.toInt() ) } };
    return makeQueryStage( std::move( draft ) );
}
// The capture selection as a version-1 query: one project stage for the fixed columns and one
// extend stage per capture. Names, units and roles are presentation; the schema ID covers them.
DataResult<QString> captureQueryHash( const CaptureDatasetSpec& spec )
{
    std::vector<QueryStage> stages;
    auto fixed = fixedStage( spec );
    if ( !fixed.value )
        return failure<QString>( std::move( fixed.error ) );
    stages.push_back( std::move( *fixed.value ) );
    for ( const auto& column : spec.captures ) {
        auto stage = captureStage( column );
        if ( !stage.value )
            return failure<QString>( std::move( stage.error ) );
        stages.push_back( std::move( *stage.value ) );
    }
    auto query = makeQuerySpec( QStringLiteral( "cilogg.capture-dataset" ), CaptureQueryRevision,
                                std::move( stages ) );
    if ( !query.value )
        return failure<QString>( std::move( query.error ) );
    return { queryHash( *query.value ), {} };
}

// ---- Result rows ---------------------------------------------------------------------------

// The first match of the chosen subpattern, or an empty list when it did not match this row.
DataError firstMatchGroups( const QVariantMap& row, int subpattern, QVariantList& groups )
{
    QVariantList subpatterns;
    if ( !wire::listMember( row, "subpatterns", subpatterns ) )
        return wire::error( RowShape, QStringLiteral( "subpatterns" ) );
    for ( const auto& entry : subpatterns ) {
        const auto map = entry.toMap();
        int index = -1;
        if ( entry.userType() != QMetaType::QVariantMap
             || !boundedNumber( map.value( QStringLiteral( "index" ) ), 0,
                                static_cast<quint64>( MaxSubpatterns - 1 ), index ) )
            return wire::error( RowShape, QStringLiteral( "subpatterns" ) );
        if ( index != subpattern )
            continue;
        QVariantList matches;
        if ( !wire::listMember( map, "matches", matches ) )
            return wire::error( RowShape, QStringLiteral( "subpatterns" ) );
        if ( matches.isEmpty() )
            return {};
        const auto first = matches.front();
        if ( first.userType() != QMetaType::QVariantMap
             || !wire::listMember( first.toMap(), "groups", groups ) )
            return wire::error( RowShape, QStringLiteral( "subpatterns" ) );
        return {};
    }
    return wire::error( "unknown_subpattern", QStringLiteral( "subpatterns" ) );
}
bool groupSelected( const QVariantMap& group, const QVariant& capture )
{
    if ( capture.userType() == QMetaType::QString )
        return group.value( QStringLiteral( "name" ) ).userType() == QMetaType::QString
               && group.value( QStringLiteral( "name" ) ).toString() == capture.toString();
    int number = 0;
    return boundedNumber( group.value( QStringLiteral( "number" ) ), 0,
                          static_cast<quint64>( MaxCaptureNumber ), number )
           && number == capture.toInt();
}
// Missing when the subpattern or the group did not match; Invalid with the raw text and the
// conversion reason when the captured text does not convert to the requested type, including
// text parseTypedValue refuses outright (invalid_utf16, value_limit) and values whose JSON
// would exceed MaxValueJsonBytes (value_limit, lexeme cut). A name may label several groups
// ((?J) duplicate names): the first matched one is taken, Missing only when none matched.
DataResult<FieldValue> captureValue( const QVariantList& groups, const CaptureColumnSpec& column )
{
    if ( groups.isEmpty() )
        return makeFieldValue( MissingValue{} );
    bool found = false;
    for ( const auto& entry : groups ) {
        const auto group = entry.toMap();
        if ( entry.userType() != QMetaType::QVariantMap || !groupSelected( group, column.capture ) )
            continue;
        found = true;
        bool matched = false;
        if ( !wire::boolMember( group, "matched", matched ) )
            return failure<FieldValue>( RowShape );
        if ( !matched )
            continue;
        QString text;
        if ( !wire::stringMember( group, "value", text ) )
            return failure<FieldValue>( RowShape );
        return convertCaptureText( text, column );
    }
    return found ? makeFieldValue( MissingValue{} )
                 : failure<FieldValue>( "unknown_capture_group" );
}
DataResult<DatasetRow> decodeRow( const QVariantMap& row, const CaptureDatasetSpec& spec,
                                  quint64 position )
{
    quint64 line = 0;
    if ( !unsignedNumber( row.value( QStringLiteral( "lineNumber" ) ), line ) || line == 0 )
        return failure<DatasetRow>( RowShape, QStringLiteral( "lineNumber" ) );
    bool matched = false;
    if ( !wire::boolMember( row, "matched", matched ) )
        return failure<DatasetRow>( RowShape, QStringLiteral( "matched" ) );
    QVariantList groups;
    auto groupError = firstMatchGroups( row, spec.subpattern, groups );
    if ( !groupError.code.isEmpty() )
        return failure<DatasetRow>( std::move( groupError ) );
    auto lineValue = makeFieldValue( line );
    auto matchedValue = makeFieldValue( matched );
    if ( !lineValue.value || !matchedValue.value )
        return failure<DatasetRow>( RowShape );
    std::vector<FieldValue> values{ std::move( *lineValue.value ),
                                    std::move( *matchedValue.value ) };
    for ( std::size_t i = 0; i < spec.captures.size(); ++i ) {
        auto value = captureValue( groups, spec.captures[ i ] );
        if ( !value.value )
            return failure<DatasetRow>(
                wire::at( std::move( value.error ),
                          wire::indexed( "values", static_cast<qint64>( i ) + FixedColumns ) ) );
        values.push_back( std::move( *value.value ) );
    }
    return makeDatasetRow( QString::number( position ), std::move( values ) );
}
DataError decodeRows( const QVariantList& list, const CaptureDatasetSpec& spec, quint64 firstRow,
                      std::vector<DatasetRow>& rows )
{
    if ( list.size() > DatasetPageLimits::MaxPageRows )
        return wire::error( "page_row_limit", QStringLiteral( "rows" ) );
    for ( int i = 0; i < list.size(); ++i ) {
        const auto path = wire::indexed( "rows", i );
        if ( list.at( i ).userType() != QMetaType::QVariantMap )
            return wire::error( RowShape, path );
        auto row = decodeRow( list.at( i ).toMap(), spec, firstRow + static_cast<quint64>( i ) );
        if ( !row.value )
            return wire::nested( std::move( row.error ), path );
        rows.push_back( std::move( *row.value ) );
    }
    return {};
}
// The page must be a results() page of the status's job and request revision. Its state,
// completeness and reason were read under the same lock as its rows and next cursor, so they
// replace the status's (which may predate the job's end); historical and newerDataAvailable
// stay those of the status, the only source of them.
DataError checkResultsPage( const QVariantMap& page, JobView& job )
{
    if ( !page.contains( QStringLiteral( "jobId" ) ) ) {
        const auto reason = page.value( QStringLiteral( "reason" ) ).toString();
        if ( reason == QLatin1String( "invalid_cursor" ) )
            return wire::error( "invalid_cursor", QStringLiteral( "cursor" ) );
        return wire::error( reason == QLatin1String( "job_expired" ) ? "job_expired" : PageShape,
                            QStringLiteral( "jobId" ) );
    }
    QString jobId, nextCursor;
    quint64 requestRevision = 0;
    if ( !wire::stringMember( page, "jobId", jobId ) || jobId != job.jobId )
        return wire::error( PageShape, QStringLiteral( "jobId" ) );
    if ( !wire::u64Member( page, "requestRevision", requestRevision )
         || requestRevision != job.requestRevision )
        return wire::error( PageShape, QStringLiteral( "requestRevision" ) );
    if ( !wire::stringMember( page, "nextCursor", nextCursor ) )
        return wire::error( PageShape, QStringLiteral( "nextCursor" ) );
    if ( !wire::stringMember( page, "state", job.state ) )
        return wire::error( PageShape, QStringLiteral( "state" ) );
    if ( !wire::boolMember( page, "complete", job.complete ) )
        return wire::error( PageShape, QStringLiteral( "complete" ) );
    if ( !wire::stringMember( page, "reason", job.reason ) )
        return wire::error( PageShape, QStringLiteral( "reason" ) );
    return {};
}
// Random per-process key of the cursor MAC: tokens are valid only within this process, as the
// service cursors they carry are.
QByteArray cursorKey()
{
    static const QByteArray key = [] {
        quint32 words[ 8 ];
        QRandomGenerator::system()->fillRange( words );
        return QByteArray( reinterpret_cast<const char*>( words ),
                           static_cast<int>( sizeof( words ) ) );
    }();
    return key;
}
QString cursorMac( const QString& serviceCursor, const QString& selection, const QString& jobId )
{
    QMessageAuthenticationCode mac( QCryptographicHash::Sha256, cursorKey() );
    mac.addData( ( serviceCursor + TokenSeparator + selection + TokenSeparator + jobId ).toUtf8() );
    return QString::fromLatin1( mac.result().toHex() );
}
// Equal-length comparison whose time does not depend on where the texts differ.
bool sameMac( const QString& first, const QString& second )
{
    if ( first.size() != second.size() )
        return false;
    unsigned difference = 0;
    for ( int i = 0; i < first.size(); ++i )
        difference |= static_cast<unsigned>( first.at( i ).unicode() ^ second.at( i ).unicode() );
    return difference == 0;
}
// The token binds the service cursor to the capture selection, which the stamp's schema ID does
// not cover (subpattern, capture groups), and both to the job through a MAC, so that neither part
// can be swapped: "<service cursor>|<selection hash>|<MAC>".
DataResult<std::optional<DatasetReference>>
nextCursorOf( const QVariantMap& page, const DatasetRevisionStamp& stamp, const QString& selection )
{
    const auto next = page.value( QStringLiteral( "nextCursor" ) ).toString();
    if ( next.isEmpty() )
        return { std::optional<DatasetReference>{}, {} };
    if ( next.contains( TokenSeparator ) )
        return failure<std::optional<DatasetReference>>( PageShape,
                                                         QStringLiteral( "nextCursor" ) );
    const auto token = next + TokenSeparator + selection + TokenSeparator
                       + cursorMac( next, selection, stamp.jobId() );
    auto reference = makeDatasetReference( DatasetReferenceKind::Cursor, stamp, token );
    if ( !reference.value )
        return failure<std::optional<DatasetReference>>(
            wire::at( std::move( reference.error ), QStringLiteral( "nextCursor" ) ) );
    return { std::move( reference.value ), {} };
}
bool terminalState( const QString& state )
{
    return state == QLatin1String( "completed" ) || state == QLatin1String( "cancelled" )
           || state == QLatin1String( "failed" );
}
DataResult<DatasetRevisionStamp> stampOf( const JobView& job, const DatasetSchema& schema )
{
    return makeDatasetRevisionStamp( job.jobId, RetainedRowsRevision, job.requestRevision,
                                     job.sourceRevision, schema.schemaId() );
}
} // namespace

DataResult<CaptureDatasetSpec> decodeCaptureDatasetSpec( const QVariantMap& map )
{
    DataError failed;
    if ( !wire::checkVersion( map, SpecShape, failed )
         || !wire::checkMembers( map, { "schemaVersion", "subpattern", "captures" }, {}, SpecShape,
                                 failed ) )
        return failure<CaptureDatasetSpec>( std::move( failed ) );
    CaptureDatasetSpec spec;
    if ( !boundedNumber( map.value( QStringLiteral( "subpattern" ) ), 0,
                         static_cast<quint64>( MaxSubpatterns - 1 ), spec.subpattern ) )
        return failure<CaptureDatasetSpec>( "invalid_subpattern", QStringLiteral( "subpattern" ) );
    failed = decodeColumns( map, spec.captures );
    if ( failed.code.isEmpty() )
        failed = checkSpec( spec );
    if ( !failed.code.isEmpty() )
        return failure<CaptureDatasetSpec>( std::move( failed ) );
    for ( auto& column : spec.captures )
        if ( column.unit.isNull() )
            column.unit = QStringLiteral( "" );
    LOG_DEBUG << "F01h capture dataset spec accepted subpattern=" << spec.subpattern
              << " captures=" << spec.captures.size();
    return { std::move( spec ), {} };
}
QVariantMap encodeCaptureDatasetSpec( const CaptureDatasetSpec& spec )
{
    QVariantList captures;
    for ( const auto& column : spec.captures ) {
        const auto capture = column.capture.userType() == QMetaType::QString
                                 ? QVariant( column.capture.toString() )
                                 : QVariant( column.capture.toInt() );
        captures.push_back(
            QVariantMap{ { "capture", capture },
                         { "fieldId", column.fieldId },
                         { "name", column.name },
                         { "unit", column.unit.isNull() ? QStringLiteral( "" ) : column.unit },
                         { "type", fieldTypeName( column.type ) },
                         { "role", datasetRoleName( column.role ) } } );
    }
    return { { "schemaVersion", 1 }, { "subpattern", spec.subpattern }, { "captures", captures } };
}
DataResult<DatasetSchema> captureDatasetSchema( const CaptureDatasetSpec& spec )
{
    auto failed = checkSpec( spec );
    if ( !failed.code.isEmpty() )
        return failure<DatasetSchema>( std::move( failed ) );
    QVector<DatasetColumn> columns{
        { physicalLineId(), QStringLiteral( "Physical line" ), FieldType::UInt64,
          QStringLiteral( "" ), DatasetRole::Dimension, QStringLiteral( "" ), false, false },
        { matchedId(), QStringLiteral( "Matched" ), FieldType::Bool, QStringLiteral( "" ),
          DatasetRole::Unspecified, QStringLiteral( "" ), false, false }
    };
    for ( const auto& column : spec.captures )
        columns.push_back( { column.fieldId, column.name, column.type, column.unit, column.role,
                             QStringLiteral( "" ), true, false } );
    auto schema = makeDatasetSchema( std::move( columns ) );
    if ( !schema.value )
        return failure<DatasetSchema>(
            wire::at( std::move( schema.error ), QStringLiteral( "captures" ) ) );
    return schema;
}
DataResult<DatasetRevisionStamp> captureDatasetStamp( const QVariantMap& jobStatus,
                                                      const CaptureDatasetSpec& spec )
{
    auto job = decodeStatus( jobStatus );
    if ( !job.value )
        return { {}, std::move( job.error ) };
    auto schema = captureDatasetSchema( spec );
    if ( !schema.value )
        return { {}, std::move( schema.error ) };
    return stampOf( *job.value, *schema.value );
}
DataResult<DatasetDescriptor> describeCaptureDataset( const QVariantMap& jobStatus,
                                                      const CaptureDatasetSpec& spec )
{
    auto job = decodeStatus( jobStatus );
    if ( !job.value )
        return { {}, std::move( job.error ) };
    auto schema = captureDatasetSchema( spec );
    if ( !schema.value )
        return { {}, std::move( schema.error ) };
    auto stamp = stampOf( *job.value, *schema.value );
    auto completion = completionOf( *job.value );
    auto hash = captureQueryHash( spec );
    if ( !stamp.value || !completion.value || !hash.value )
        return { {},
                 !stamp.value        ? std::move( stamp.error )
                 : !completion.value ? std::move( completion.error )
                                     : std::move( hash.error ) };
    LOG_DEBUG << "F01h capture dataset described state=" << job.value->state
              << " captures=" << spec.captures.size();
    return makeDatasetDescriptor( std::move( *stamp.value ), std::move( *schema.value ),
                                  std::move( *hash.value ), DatasetExactness::Exact,
                                  std::move( *completion.value ) );
}
DataResult<DatasetPage> decodeCaptureDatasetPage( const QVariantMap& jobStatus,
                                                  const QVariantMap& resultsPage,
                                                  const CaptureDatasetSpec& spec, bool firstPage,
                                                  quint64 firstRow )
{
    auto job = decodeStatus( jobStatus );
    if ( !job.value )
        return { {}, std::move( job.error ) };
    auto schema = captureDatasetSchema( spec );
    if ( !schema.value )
        return { {}, std::move( schema.error ) };
    auto pageError = checkResultsPage( resultsPage, *job.value );
    if ( !pageError.code.isEmpty() )
        return failure<DatasetPage>( std::move( pageError ) );
    auto stamp = stampOf( *job.value, *schema.value );
    auto completion = completionOf( *job.value );
    auto selection = captureQueryHash( spec );
    if ( !stamp.value || !completion.value || !selection.value )
        return { {},
                 !stamp.value        ? std::move( stamp.error )
                 : !completion.value ? std::move( completion.error )
                                     : std::move( selection.error ) };
    QVariantList list;
    if ( !wire::listMember( resultsPage, "rows", list ) )
        return failure<DatasetPage>( PageShape, QStringLiteral( "rows" ) );
    std::vector<DatasetRow> rows;
    auto rowError = decodeRows( list, spec, firstRow, rows );
    if ( !rowError.code.isEmpty() )
        return failure<DatasetPage>( std::move( rowError ) );
    // results() returns no rows and a cursor at the same position when the retained row there
    // alone exceeds its page byte bound; paging could never advance past it. A running job
    // without new rows also returns an empty page with a cursor, but then no row exists at the
    // position yet.
    if ( rows.empty() && !resultsPage.value( QStringLiteral( "nextCursor" ) ).toString().isEmpty()
         && ( firstRow < job.value->resultRecords || terminalState( job.value->state ) ) )
        return failure<DatasetPage>( "result_row_too_large", QStringLiteral( "cursor" ) );
    auto cursor = nextCursorOf( resultsPage, *stamp.value, *selection.value );
    if ( !cursor.value )
        return { {}, std::move( cursor.error ) };
    LOG_DEBUG << "F01h capture dataset page rows=" << rows.size() << " firstRow=" << firstRow
              << " hasCursor=" << cursor.value->has_value() << " firstPage=" << firstPage;
    std::optional<DatasetSchema> pageSchema;
    if ( firstPage )
        pageSchema = std::move( schema.value );
    return makeDatasetPage( std::move( *stamp.value ), std::move( rows ),
                            std::move( *cursor.value ), std::move( *completion.value ),
                            { job.value->historical, job.value->newerDataAvailable },
                            std::move( pageSchema ) );
}
DataResult<DatasetPage> readCaptureDatasetPage( const QVariantMap& jobStatus,
                                                const CaptureDatasetSpec& spec, bool firstPage,
                                                quint64 firstRow, int pageSize,
                                                const CaptureResultsFetch& fetch )
{
    auto count = std::clamp( pageSize, 1, DatasetPageLimits::MaxPageRows );
    for ( ;; ) {
        const auto results = fetch( count );
        auto page = decodeCaptureDatasetPage( jobStatus, results, spec, firstPage, firstRow );
        const bool overPayload
            = !page.value && page.error.code == QLatin1String( "page_payload_limit" );
        if ( !page.value && !overPayload )
            return page;
        const auto returned = results.value( QStringLiteral( "rows" ) ).toList().size();
        qint64 bytes = 0;
        if ( page.value ) {
            bytes = encodedCapturePageBytes( *page.value );
            if ( bytes <= MaxPageJsonBytes )
                return page;
        }
        // One row always fits both budgets (MaxCaptures, MaxValueJsonBytes): a single-row
        // overflow is a producer error, and so is a fetch that returns more rows than asked once
        // one row was asked. The count never drops below 1.
        const auto next = std::min<qint64>( returned, count ) / 2;
        if ( returned <= 1 || next < 1 )
            return overPayload
                       ? std::move( page )
                       : failure<DatasetPage>( "page_byte_limit", QStringLiteral( "rows" ) );
        count = static_cast<int>( next );
        LOG_DEBUG << "F01h capture dataset page over budget rows=" << returned
                  << " jsonBytes=" << bytes << " retryPageSize=" << count;
    }
}
qint64 encodedCapturePageBytes( const DatasetPage& page )
{
    return static_cast<qint64>( QJsonDocument::fromVariant( encodeDatasetPage( page ) )
                                    .toJson( QJsonDocument::Compact )
                                    .size() );
}
DataResult<QString> captureServiceCursor( const QString& token, const QString& jobId,
                                          const CaptureDatasetSpec& spec )
{
    const auto parts = token.split( TokenSeparator );
    if ( parts.size() != 3 || parts.at( 0 ).isEmpty() || parts.at( 1 ).isEmpty()
         || !sameMac( parts.at( 2 ), cursorMac( parts.at( 0 ), parts.at( 1 ), jobId ) ) )
        return failure<QString>( "invalid_cursor", QStringLiteral( "cursor" ) );
    auto selection = captureQueryHash( spec );
    if ( !selection.value )
        return failure<QString>( std::move( selection.error ) );
    if ( parts.at( 1 ) != *selection.value )
        return failure<QString>( "stale_cursor", QStringLiteral( "cursor" ) );
    return { parts.at( 0 ), {} };
}
