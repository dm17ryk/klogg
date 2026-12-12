// Copyright (C) 2026 CILogg contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// F02b2: format detection on an open source and the per-source format choice, behind the
// detect_format, set_source_format and get_source_format commands. The window resolves the tab and
// reads its lines; everything else is here, so Commander, the CLI, the native MCP and the Python
// client get the same payload.
//
// Detection only reports. The choice is the user's: set_source_format stores it with the tab, and
// an ambiguous or failed detection never changes it.

#include "formatoperations.h"
#include "formatrecognition.h"
#include <functional>
#include <optional>

namespace cilogg::logformat {

// detect_format {maxLines?, maxDecodedBytes?, minMatchBasisPoints?, minWinnerMarginBasisPoints?,
// firstLine?}. Integers are JSON numbers; firstLine is 1-based. The command reads on the GUI
// thread, so its sample is bounded below RecognitionPolicy's ceilings; larger samples wait for the
// analysis-job path.
struct DetectRequest {
    static constexpr int MaxLinesCeiling = 20000;
    static constexpr qint64 MaxDecodedBytesCeiling = 16LL * 1024 * 1024;
    // One read never asks for more raw bytes than this (the source's bounded block read), so a
    // line longer than it ends the sample at max_read_bytes.
    static constexpr qint64 MaxReadBytes = 1024 * 1024;

    RecognitionPolicy policy;
    quint64 firstLine = 1;
};
// nullopt with *failure set when an argument is unknown or out of range.
std::optional<DetectRequest> parseDetectRequest( const QVariantMap& arguments,
                                                 FormatCommandResult* failure );
// invalid_request at firstLine when it is past the last line (line 1 of an empty source is fine).
std::optional<FormatCommandResult> checkDetectStart( const DetectRequest& request,
                                                     quint64 sourceLines );

// Reads up to `count` lines from 0-based `first` of the request's snapshot, never more raw bytes
// than `maxRawBytes` (sized and read under one index lock, with line ends frozen to the snapshot).
// Lines are the source text as stored, without the display prefilter, and without terminators.
// Fewer lines may come back; none means the line at `first` does not fit maxRawBytes. nullopt
// means the source can no longer be read there (closed, reloaded, truncated or a failed read).
using ReadSourceLines = std::function<std::optional<std::vector<QString>>(
    quint64 first, quint64 count, qint64 maxRawBytes )>;

struct SourceSample {
    QVector<AnalysisLine> lines; // AnalysisLine::line is the 0-based physical line
    // The next line could not be read within the decoded-byte budget, so the sample ends there.
    bool stoppedByBudget = false;
    // The sample already holds policy.maxLines lines and the lookahead line could not be read
    // within the budget: the line limit still ends it, as recognize() checks that bound first.
    bool stoppedByLineLimit = false;
    // The next line is longer than DetectRequest::MaxReadBytes, which bound the read before the
    // decoded budget did.
    bool stoppedByReadLimit = false;
};

// The sample detection judges: from firstLine, at most policy.maxLines + 1 lines (the extra line
// lets recognize() report the line bound) and about policy.maxDecodedBytes of decoded text. Raw
// bytes are bounded too: any text encoding needs at most 4 raw bytes per decoded UTF-8 byte, plus
// the line terminator, so a line that does not fit 4x the remaining budget cannot fit decoded.
// Each read is also capped at DetectRequest::MaxReadBytes.
SourceSample readDetectionSample( quint64 sourceLines, const DetectRequest& request,
                                  const ReadSourceLines& read );

// recognize() over a sample read by readDetectionSample, with the budget stop it saw applied.
DetectionReport detectSourceFormat( const SourceSample& sample, const RecognitionPolicy& policy,
                                    const LogFormatRegistry& registry, const QString& fileName );

// The detect_format payload: outcome, confidence, reason, selected?, candidates, coverage. Line
// numbers are 1-based.
QVariantMap detectionReportMap( const DetectionReport& report );

// A source's chosen profile, pinned to one revision.
struct SourceFormatChoice {
    QString id;
    quint64 revision = 0;

    bool operator==( const SourceFormatChoice& other ) const
    {
        return id == other.id && revision == other.revision;
    }
};

// The view-context form: {"id": uuid, "revision": "<decimal>"}. Anything else decodes to nullopt
// (no choice), so a damaged session entry never selects a profile.
QVariantMap encodeSourceFormatChoice( const SourceFormatChoice& choice );
std::optional<SourceFormatChoice> decodeSourceFormatChoice( const QVariant& value );

// set_source_format {id, revision?} or {clear: true}. The profile must be registered; without a
// revision the latest is pinned. On success *choice holds the new choice (nullopt when cleared).
FormatCommandResult resolveSourceFormatChoice( const LogFormatRegistry& registry,
                                               const QVariantMap& arguments,
                                               std::optional<SourceFormatChoice>* choice );

// The "format" member of get_source_format and set_source_format: null without a choice, else
// {id, revision, available, name?, latestRevision?}. available is false when that revision is no
// longer in the registry (the choice is kept; the user decides).
QVariant sourceFormatMap( const LogFormatRegistry& registry,
                          const std::optional<SourceFormatChoice>& choice );

} // namespace cilogg::logformat
