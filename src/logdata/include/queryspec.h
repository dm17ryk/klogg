// Copyright (C) 2026 CILogg contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// F01g: the versioned query envelope only. F08 owns the expression/predicate grammar, the
// operator semantics and any further rule of each stage kind; F09 extends stages with
// aggregation. Their structured payloads arrive as stage schemaVersion 2, which this version-1
// codec rejects by design. Nothing here
// evaluates a query, and no stage member can carry executable text (no JavaScript, SQL, shell
// or callback): field references are stable field IDs, literals are typed FieldValues and
// stage options are a flat map of string/bool scalars.
#include "datasetschema.h"
#include <QStringList>
#include <vector>

enum class QueryStageKind {
    Filter,
    Project,
    Extend,
    Group,
    Order,
    Window,
    Pivot,
    Top,
    Limit,
    Transform
};

namespace QuerySpecLimits {
constexpr int MaxIdUnits = 256; // queryId and stageId
constexpr int MaxFieldIdUnits = DatasetSchemaLimits::MaxFieldIdUnits;
constexpr int MaxStages = 64;
constexpr int MaxStageFields = DatasetSchemaLimits::MaxColumns; // inputs and outputs, each
constexpr int MaxStageLiterals = 64;
constexpr int MaxQueryLiterals = 1024;
// Payload units of one literal: string/raw-lexeme/decimal/reason UTF-16 units plus bytes.
constexpr int MaxLiteralUnits = 4096;
constexpr int MaxParameters = 32;
constexpr int MaxParameterKeyUnits = 64;
constexpr int MaxParameterValueUnits = 1024;
// Upper bound of the Limit/Top "count" parameter.
constexpr quint64 MaxRowCount = 1000000000ULL;
} // namespace QuerySpecLimits

// A field a stage produces or keeps, with its declared type. Missing and Invalid describe a
// value's state, not a column type, so they are refused as output types.
struct QueryStageOutput {
    QString fieldId;
    FieldType type = FieldType::String;
};

// Unchecked input for makeQueryStage.
struct QueryStageDraft {
    QString stageId;
    QueryStageKind kind = QueryStageKind::Filter;
    QStringList inputFieldIds;
    std::vector<QueryStageOutput> outputs;
    std::vector<FieldValue> literals;
    QVariantMap parameters;
};

// Checked immutable stage. As with other checked value objects, a moved-from value may only be
// destroyed or assigned.
class QueryStage {
public:
    const QString& stageId() const
    {
        return stageId_;
    }
    QueryStageKind kind() const
    {
        return kind_;
    }
    const QStringList& inputFieldIds() const
    {
        return inputFieldIds_;
    }
    const std::vector<QueryStageOutput>& outputs() const
    {
        return outputs_;
    }
    const std::vector<FieldValue>& literals() const
    {
        return literals_;
    }
    const QVariantMap& parameters() const
    {
        return parameters_;
    }

private:
    explicit QueryStage( QueryStageDraft );
    QString stageId_;
    QueryStageKind kind_;
    QStringList inputFieldIds_;
    std::vector<QueryStageOutput> outputs_;
    std::vector<FieldValue> literals_;
    QVariantMap parameters_;
    friend DataResult<QueryStage> makeQueryStage( QueryStageDraft );
};

class QuerySpec {
public:
    quint32 schemaVersion() const
    {
        return 1;
    }
    const QString& queryId() const
    {
        return queryId_;
    }
    quint64 revision() const
    {
        return revision_;
    }
    const std::vector<QueryStage>& stages() const
    {
        return stages_;
    }

private:
    QuerySpec( QString, quint64, std::vector<QueryStage> );
    QString queryId_;
    quint64 revision_;
    std::vector<QueryStage> stages_;
    friend DataResult<QuerySpec> makeQuerySpec( QString, quint64, std::vector<QueryStage> );
};

QString queryStageKindName( QueryStageKind );
DataResult<QueryStageKind> queryStageKindFromName( const QString& );
// Output types: every FieldType except Missing and Invalid.
bool isQueryOutputType( FieldType );
// UTF-16 units / bytes a literal carries; used for the literal and page payload budgets.
qint64 fieldValuePayloadUnits( const FieldValue& );

DataResult<QueryStage> makeQueryStage( QueryStageDraft );
DataResult<QuerySpec> makeQuerySpec( QString queryId, quint64 revision,
                                     std::vector<QueryStage> stages );
QVariantMap encodeQueryStage( const QueryStage& );
DataResult<QueryStage> decodeQueryStage( const QVariantMap& );
QVariantMap encodeQuerySpec( const QuerySpec& );
DataResult<QuerySpec> decodeQuerySpec( const QVariantMap& );
// "query1:" + lowercase hex SHA-256 over the canonical framing of encodeQuerySpec. It identifies
// the exact submitted query (the descriptor's identity): it covers every member, including
// queryId and revision. A content-only hash for scan sharing or caching is F11's to add. Stage
// schema version 2 (F08/F09 payloads) will use a new prefix, query2:.
QString queryHash( const QuerySpec& );
bool isQueryHash( const QString& );
