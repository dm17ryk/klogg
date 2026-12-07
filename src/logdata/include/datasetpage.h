// Copyright (C) 2026 CILogg contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// F01g: retained dataset metadata and result pages. These live in their own header rather than
// datasetreference.h because they compose the schema, value and query contracts; keeping them
// apart leaves the small cursor/lineage reference codec free of those dependencies. No job
// owner, page store or service is implemented here (F07 owns the dataset service).
#include "datasetreference.h"
#include "datasetschema.h"
#include "queryspec.h"
#include <vector>

enum class DatasetState { Running, Complete, Cancelled, Failed, Historical };
enum class DatasetExactness { Exact, Approximate };

namespace DatasetPageLimits {
constexpr int MaxRowIdUnits = 256;
constexpr int MaxPageRows = 1000;
constexpr int MaxRowValues = DatasetSchemaLimits::MaxColumns;
// Sum of fieldValuePayloadUnits over every value of a page.
constexpr qint64 MaxPagePayloadUnits = 8 * 1024 * 1024;
constexpr int MaxReasonUnits = 1024;
constexpr int MaxErrorCodeUnits = 128;
constexpr int MaxErrorMessageUnits = 1024;
constexpr int MaxErrorFieldUnits = 256;
} // namespace DatasetPageLimits

// Row IDs are opaque and stable within one published dataset revision. Lineage handles are not
// carried yet (F10 adds them through the reference contract).
class DatasetRow {
public:
    const QString& rowId() const
    {
        return rowId_;
    }
    const std::vector<FieldValue>& values() const
    {
        return values_;
    }

private:
    DatasetRow( QString, std::vector<FieldValue> );
    QString rowId_;
    std::vector<FieldValue> values_;
    friend DataResult<DatasetRow> makeDatasetRow( QString, std::vector<FieldValue> );
};

// Job state shared by descriptors and pages, so that an unknown, expired, cancelled or failed
// job is never mistaken for an empty partial result. Unchecked input for the factories.
struct DatasetCompletion {
    DatasetState state = DatasetState::Running;
    bool complete = false;
    QString reason;
    std::optional<DataError> error;
};

class DatasetDescriptor {
public:
    const DatasetRevisionStamp& revision() const
    {
        return revision_;
    }
    const DatasetSchema& schema() const
    {
        return schema_;
    }
    const QString& queryHash() const
    {
        return queryHash_;
    }
    DatasetExactness exactness() const
    {
        return exactness_;
    }
    const DatasetCompletion& completion() const
    {
        return completion_;
    }

private:
    DatasetDescriptor( DatasetRevisionStamp, DatasetSchema, QString, DatasetExactness,
                       DatasetCompletion );
    DatasetRevisionStamp revision_;
    DatasetSchema schema_;
    QString queryHash_;
    DatasetExactness exactness_;
    DatasetCompletion completion_;
    friend DataResult<DatasetDescriptor> makeDatasetDescriptor( DatasetRevisionStamp, DatasetSchema,
                                                                QString, DatasetExactness,
                                                                DatasetCompletion );
};

struct DatasetPageFlags {
    bool historical = false;
    bool newerDataAvailable = false;
};

// Every page belongs to exactly one revision: its cursor and schema are bound to it.
class DatasetPage {
public:
    const DatasetRevisionStamp& revision() const
    {
        return revision_;
    }
    const std::vector<DatasetRow>& rows() const
    {
        return rows_;
    }
    const std::optional<DatasetReference>& nextCursor() const
    {
        return nextCursor_;
    }
    const DatasetCompletion& completion() const
    {
        return completion_;
    }
    const DatasetPageFlags& flags() const
    {
        return flags_;
    }
    // Supplied on the first page only; describe() supplies it otherwise.
    const std::optional<DatasetSchema>& schema() const
    {
        return schema_;
    }

private:
    DatasetPage( DatasetRevisionStamp, std::vector<DatasetRow>, std::optional<DatasetReference>,
                 DatasetCompletion, DatasetPageFlags, std::optional<DatasetSchema> );
    DatasetRevisionStamp revision_;
    std::vector<DatasetRow> rows_;
    std::optional<DatasetReference> nextCursor_;
    DatasetCompletion completion_;
    DatasetPageFlags flags_;
    std::optional<DatasetSchema> schema_;
    friend DataResult<DatasetPage> makeDatasetPage( DatasetRevisionStamp, std::vector<DatasetRow>,
                                                    std::optional<DatasetReference>,
                                                    DatasetCompletion, DatasetPageFlags,
                                                    std::optional<DatasetSchema> );
};

QString datasetStateName( DatasetState );
DataResult<DatasetState> datasetStateFromName( const QString& );
QString datasetExactnessName( DatasetExactness );
DataResult<DatasetExactness> datasetExactnessFromName( const QString& );

DataResult<DatasetRow> makeDatasetRow( QString rowId, std::vector<FieldValue> values );
DataResult<DatasetDescriptor> makeDatasetDescriptor( DatasetRevisionStamp revision,
                                                     DatasetSchema schema, QString hash,
                                                     DatasetExactness exactness,
                                                     DatasetCompletion completion );
// A nextCursor bound to another revision is a malformed producer page:
// cursor_revision_mismatch. With a schema, each row value must fit its column.
DataResult<DatasetPage> makeDatasetPage( DatasetRevisionStamp revision,
                                         std::vector<DatasetRow> rows,
                                         std::optional<DatasetReference> nextCursor,
                                         DatasetCompletion completion, DatasetPageFlags flags,
                                         std::optional<DatasetSchema> schema = {} );
// stale_cursor when the cursor is not bound to the current pinned revision; otherwise the
// unchanged result of validateDatasetReference (owner codes such as expired_job,
// invalid_cursor or invalid_lookup_result pass through). invalid_cursor_kind for a lineage
// reference. Owner exceptions propagate.
cilogg::DataStatus checkPageCursor( const DatasetReference& cursor,
                                    const DatasetRevisionStamp& current,
                                    const IDatasetReferenceLookup& );

// Rows are encoded only inside a page, which carries the schema version.
QVariantMap encodeDatasetDescriptor( const DatasetDescriptor& );
DataResult<DatasetDescriptor> decodeDatasetDescriptor( const QVariantMap& );
QVariantMap encodeDatasetPage( const DatasetPage& );
DataResult<DatasetPage> decodeDatasetPage( const QVariantMap& );
