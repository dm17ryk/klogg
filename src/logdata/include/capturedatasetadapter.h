// Copyright (C) 2026 CILogg contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// F01h1: the early P06 path. Pure functions that translate the status and retained result pages
// of an existing AnalysisJobService regex job into the typed F01 dataset descriptor and page.
// They submit, store and schedule nothing (submission, paging, cancel and release stay on the
// existing operations) and need no klogg_analysis target. F07 replaces the submission side with
// its dataset service; F11 adds live epochs.
//
// The job status does not expose the compiled pattern's subpatterns or capture group names, so
// the selection is checked against the rows only: describe succeeds for any valid spec, and a
// page fails with unknown_subpattern / unknown_capture_group as soon as one of its rows lacks the
// chosen subpattern, or a match of it lacks the chosen group. Rows without a match of the chosen
// subpattern never fail (their captures are Missing), so a page of a running job can succeed
// before its first match and fail on a later page.
#include "datasetpage.h"
#include <QVariant>
#include <functional>
#include <vector>

namespace CaptureDatasetLimits {
// Two fixed columns (physicalLine, matched) precede the captures.
constexpr int FixedColumns = 2;
// One row must always fit a page's payload budget, so that paging can always advance. A capture
// value carries at most MaxTextUnits (1,048,576) units of raw lexeme or string text (longer text
// becomes Invalid with a cut lexeme) plus at most 256 units of decimal coefficient or Invalid
// reason; the fixed columns carry none. 7 x 1,048,832 = 7,341,824 <= 8,388,608
// (MaxPagePayloadUnits); 8 captures could reach 8,390,656.
constexpr int MaxCaptures = 7;
static_assert( MaxCaptures * ( FieldValueLimits::MaxTextUnits + 256 )
                   <= DatasetPageLimits::MaxPagePayloadUnits,
               "one capture row must fit one page" );
// Bound of a typed page's compact UTF-8 JSON: the 8 MiB the untyped results pages and the MCP
// output buffer use, less 64 KiB for the transport wrapper.
constexpr qint64 MaxPageJsonBytes = 8 * 1024 * 1024 - 64 * 1024;
// Page envelope and one row's ID and fixed columns stay well below this. makeDatasetSchema bounds
// the column text (field IDs, names, units, type and role names, clock domains) to 32 KiB of
// UTF-8 bytes and refuses control characters; Qt writes non-ASCII as raw UTF-8 (already counted)
// and escapes only quote and backslash (1 byte -> 2), so that text is at most 64 KiB of JSON,
// plus about 150 bytes of member names per column (at most 9 columns), the revision and cursor.
constexpr qint64 PageEnvelopeJsonBytes = 128 * 1024;
// A capture value whose JSON could exceed this becomes Invalid value_limit with a lexeme cut to
// fit, so that one row always fits MaxPageJsonBytes: 7 x 1,170,285 + 131,072 <= 8,323,072.
// Text of at most MaxTextUnits ASCII units (1,048,576 + 130 bytes) is never affected.
constexpr qint64 MaxValueJsonBytes = ( MaxPageJsonBytes - PageEnvelopeJsonBytes ) / MaxCaptures;
static_assert( FieldValueLimits::MaxTextUnits + 2 + 258 + 128 <= MaxValueJsonBytes,
               "an ASCII lexeme of the full text limit keeps its value" );
// The service's booleanSubpatterns and captureGroups limits.
constexpr int MaxSubpatterns = 64;
constexpr int MaxCaptureNumber = 128;
constexpr int MaxCaptureNameUnits = DatasetSchemaLimits::MaxFieldIdUnits;
} // namespace CaptureDatasetLimits

// One typed column taken from a capture group of the chosen subpattern's first match.
struct CaptureColumnSpec {
    // A group name (QString) or a 1-based group number (int).
    QVariant capture;
    QString fieldId;
    QString name;
    QString unit;
    // Int64, UInt64, Decimal, Float64 or String.
    FieldType type = FieldType::String;
    DatasetRole role = DatasetRole::Measure;
};

struct CaptureDatasetSpec {
    // Zero-based index of the subpattern, as in the result row's subpatterns[].index.
    int subpattern = 0;
    std::vector<CaptureColumnSpec> captures;
};

// Strict version-1 codec: exact members (unit and role optional), bounded counts and lengths, no
// field ID equal to a fixed column. Errors carry the JSON path in fieldId.
DataResult<CaptureDatasetSpec> decodeCaptureDatasetSpec( const QVariantMap& );
QVariantMap encodeCaptureDatasetSpec( const CaptureDatasetSpec& );

// physicalLine (uint64 dimension, the row's 1-based line number), matched (bool), then one
// nullable column per capture. Its schemaId changes whenever a column changes.
DataResult<DatasetSchema> captureDatasetSchema( const CaptureDatasetSpec& );
// Stamp of the current retained rows: job ID, request revision and source revision from the
// status, the spec's schema ID and dataset revision 1 (retained rows are append-only).
DataResult<DatasetRevisionStamp> captureDatasetStamp( const QVariantMap& jobStatus,
                                                      const CaptureDatasetSpec& );

DataResult<DatasetDescriptor> describeCaptureDataset( const QVariantMap& jobStatus,
                                                      const CaptureDatasetSpec& );
// `resultsPage` is one AnalysisJobService::results() page of the same job, read right after
// `jobStatus`. Row IDs are the decimal positions of the rows in the job's retained results,
// starting at `firstRow` (the position the page's request cursor resumes from). The schema is
// supplied only when `firstPage`. Completion (state, complete, reason) is the results page's,
// read with its rows and next cursor; historical and newerDataAvailable are the status's. The
// next cursor's token is "<service cursor>|<selection>|<MAC>": the selection is the spec's
// query hash (subpattern and capture groups included) and the MAC an HMAC-SHA256, under a random
// per-process key, of "<service cursor>|<selection>|<job ID>". An empty results page with a next
// cursor while a row exists at `firstRow` (that row alone exceeds the service page byte bound,
// so paging cannot advance) is result_row_too_large at "cursor".
DataResult<DatasetPage> decodeCaptureDatasetPage( const QVariantMap& jobStatus,
                                                  const QVariantMap& resultsPage,
                                                  const CaptureDatasetSpec&, bool firstPage,
                                                  quint64 firstRow );
// Reads one results() page of at most `pageSize` rows from the same service cursor.
using CaptureResultsFetch = std::function<QVariantMap( int pageSize )>;
// decodeCaptureDatasetPage over fetched pages: when the typed page exceeds the page payload
// budget or its compact JSON exceeds MaxPageJsonBytes, it fetches again from the same cursor with
// half the rows, until it fits. A single row always fits both, so every row stays reachable
// (page_byte_limit would report a single row past the byte bound, a producer error).
DataResult<DatasetPage> readCaptureDatasetPage( const QVariantMap& jobStatus,
                                                const CaptureDatasetSpec&, bool firstPage,
                                                quint64 firstRow, int pageSize,
                                                const CaptureResultsFetch& fetch );
// Upper bound of a capture value's compact UTF-8 JSON (encodeFieldValue), as Qt writes it.
qint64 captureValueJsonBytes( const FieldValue& );
// Size of the page's compact UTF-8 JSON (encodeDatasetPage), as the transports write it.
qint64 encodedCapturePageBytes( const DatasetPage& );
// The service cursor of a typed cursor token of job `jobId`: invalid_cursor for a malformed or
// forged token (MAC mismatch, including a token of another job or process), stale_cursor when a
// genuine token was issued for another capture selection.
DataResult<QString> captureServiceCursor( const QString& token, const QString& jobId,
                                          const CaptureDatasetSpec& );
