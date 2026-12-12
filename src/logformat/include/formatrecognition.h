// Copyright (C) 2026 CILogg contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// F02: bounded, explainable format detection over a sample of decoded lines. Detection never
// selects a profile by file name, and an ambiguous result stays plain text until the user chooses.
//
// Only parser kinds that can be judged in-process within a bound are evaluated here (json). A regex
// profile is judged by the supervised worker (F02c); other kinds wait for their F03 parsers. Such
// candidates are listed as not evaluated, with the reason.

#include "analysisjob.h"
#include "logformatregistry.h"
#include <QVector>

namespace cilogg::logformat {

struct RecognitionPolicy {
    static constexpr int MaxLinesCeiling = 100000;
    static constexpr qint64 MaxDecodedBytesCeiling = 64LL * 1024 * 1024;
    static constexpr quint32 BasisPointsScale = 10000;

    bool enabled = true;
    int maxLines = 1000;
    qint64 maxDecodedBytes = 4LL * 1024 * 1024; // UTF-8 bytes of the decoded lines
    // Thresholds in basis points (1/10000) so every comparison is exact integer arithmetic.
    quint32 minMatchBasisPoints = 8000;  // 0.80
    quint32 minWinnerMarginBasisPoints = 1000; // 0.10
};

cilogg::DataStatus validateRecognitionPolicy( const RecognitionPolicy& policy );

enum class DetectionOutcome {
    Disabled,      // detection off: no line was read
    InvalidPolicy, // the policy is out of range: no line was read
    EmptySample,   // nothing but blank lines within the bounds
    NoMatch,       // no candidate reached minMatch: plain text
    Ambiguous,     // the best candidate is within minWinnerMargin of the runner-up: plain text
    Detected,
};
QString detectionOutcomeName( DetectionOutcome outcome );

// MaxReadBytes is set only by a source reader (detect_format): the next line is longer than one
// bounded read, whatever the decoded budget. recognize() itself never reports it.
enum class SampleStop { None, MaxLines, MaxDecodedBytes, MaxReadBytes };
QString sampleStopName( SampleStop stop );

struct SampleCoverage {
    qint64 offeredLines = 0;
    int consideredLines = 0; // nonblank lines judged
    int blankLines = 0;      // read but not judged
    qint64 decodedBytes = 0; // UTF-8 bytes read, never above maxDecodedBytes
    SampleStop stoppedBy = SampleStop::None;
};

struct CandidateScore {
    static constexpr int MaxReportedLines = 16;

    ProfileRevision profile;
    QString name;
    bool evaluated = false;
    QString notEvaluatedReason; // when not evaluated
    int matched = 0;
    int failed = 0;
    quint32 matchBasisPoints = 0; // floor(matched * 10000 / considered)
    double matchFraction = 0;
    bool eligible = false; // reached minMatch
    bool filenameHintMatched = false;
    // The first MaxReportedLines matched and failed lines (AnalysisLine::line values), and the
    // reason of each failed one.
    std::vector<quint64> matchedLines;
    std::vector<quint64> failedLines;
    std::vector<QString> failureReasons;
};

struct DetectionReport {
    DetectionOutcome outcome = DetectionOutcome::Disabled;
    // "none" (no detection), "ambiguous", "medium" or "high" (a detected winner).
    QString confidence;
    QString reason; // a short machine-readable explanation of the outcome
    std::optional<ProfileRevision> selected;
    // Evaluated candidates first, by matched lines descending, then name and id; then the rest.
    std::vector<CandidateScore> candidates;
    SampleCoverage coverage;
};

// fileName (no path) only marks candidates whose filename hint matches; it never selects one.
DetectionReport recognize( const QVector<AnalysisLine>& sample, const RecognitionPolicy& policy,
                           const LogFormatRegistry& registry, const QString& fileName = {} );

// How detection judges one line for a json profile: an empty string when the line is accepted,
// else the reason (blank_line, not_json_object, invalid_json or missing_key:<key>).
QString judgeJsonLine( QStringView line, const QStringList& requiredKeys );

// Exact UTF-8 length of decoded text (a lone surrogate counts as the 3-byte replacement).
qint64 utf8Length( QStringView text );

} // namespace cilogg::logformat
