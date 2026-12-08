// Copyright (C) 2026 CILogg contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "formatrecognition.h"

#include <QJsonDocument>
#include <QJsonObject>
#include <algorithm>

namespace cilogg::logformat {
namespace {
cilogg::DataStatus failure( const char* code, const char* path )
{
    return { false, DataError{ QString::fromLatin1( code ), {}, QString::fromLatin1( path ), std::nullopt } };
}

// One evaluable candidate's matcher state; only json profiles are judged in-process.
struct JsonMatcher {
    std::size_t candidate = 0;
    QStringList requiredKeys;
};

QString notEvaluatedReason( ParserKind kind )
{
    switch ( kind ) {
    case ParserKind::PlainText:
        return QStringLiteral( "plain_text_profile" );
    case ParserKind::Regex:
        return QStringLiteral( "requires_supervised_worker" );
    case ParserKind::Json:
        return {};
    case ParserKind::Logfmt:
    case ParserKind::Delimited:
    case ParserKind::Syslog:
    case ParserKind::Xml:
        break;
    }
    return QStringLiteral( "parser_unavailable" );
}

void record( CandidateScore& score, quint64 line, const QString* reason )
{
    if ( reason ) {
        ++score.failed;
        if ( score.failedLines.size() < static_cast<std::size_t>( CandidateScore::MaxReportedLines ) ) {
            score.failedLines.push_back( line );
            score.failureReasons.push_back( *reason );
        }
    }
    else {
        ++score.matched;
        if ( score.matchedLines.size() < static_cast<std::size_t>( CandidateScore::MaxReportedLines ) )
            score.matchedLines.push_back( line );
    }
}

bool isBlank( const QString& text )
{
    return std::all_of( text.cbegin(), text.cend(), []( QChar c ) { return c.isSpace(); } );
}
} // namespace

cilogg::DataStatus validateRecognitionPolicy( const RecognitionPolicy& policy )
{
    if ( policy.maxLines < 1 || policy.maxLines > RecognitionPolicy::MaxLinesCeiling )
        return failure( "invalid_recognition_policy", "maxLines" );
    if ( policy.maxDecodedBytes < 1 || policy.maxDecodedBytes > RecognitionPolicy::MaxDecodedBytesCeiling )
        return failure( "invalid_recognition_policy", "maxDecodedBytes" );
    if ( policy.minMatchBasisPoints < 1 || policy.minMatchBasisPoints > RecognitionPolicy::BasisPointsScale )
        return failure( "invalid_recognition_policy", "minMatchFraction" );
    if ( policy.minWinnerMarginBasisPoints > RecognitionPolicy::BasisPointsScale )
        return failure( "invalid_recognition_policy", "minWinnerMargin" );
    return { true, {} };
}

QString detectionOutcomeName( DetectionOutcome outcome )
{
    switch ( outcome ) {
    case DetectionOutcome::Disabled:
        return QStringLiteral( "disabled" );
    case DetectionOutcome::InvalidPolicy:
        return QStringLiteral( "invalid_policy" );
    case DetectionOutcome::EmptySample:
        return QStringLiteral( "empty_sample" );
    case DetectionOutcome::NoMatch:
        return QStringLiteral( "no_match" );
    case DetectionOutcome::Ambiguous:
        return QStringLiteral( "ambiguous" );
    case DetectionOutcome::Detected:
        return QStringLiteral( "detected" );
    }
    return {};
}

QString sampleStopName( SampleStop stop )
{
    switch ( stop ) {
    case SampleStop::None:
        return QStringLiteral( "none" );
    case SampleStop::MaxLines:
        return QStringLiteral( "max_lines" );
    case SampleStop::MaxDecodedBytes:
        return QStringLiteral( "max_decoded_bytes" );
    }
    return {};
}

qint64 utf8Length( QStringView text )
{
    qint64 bytes = 0;
    for ( qsizetype i = 0; i < text.size(); ++i ) {
        const auto unit = text[ i ].unicode();
        if ( unit < 0x80 )
            bytes += 1;
        else if ( unit < 0x800 )
            bytes += 2;
        else if ( QChar::isHighSurrogate( unit ) && i + 1 < text.size()
                  && QChar::isLowSurrogate( text[ i + 1 ].unicode() ) ) {
            bytes += 4;
            ++i;
        }
        else
            bytes += 3; // BMP character, or a lone surrogate written as U+FFFD
    }
    return bytes;
}

DetectionReport recognize( const QVector<AnalysisLine>& sample, const RecognitionPolicy& policy,
                           const LogFormatRegistry& registry, const QString& fileName )
{
    DetectionReport report;
    report.coverage.offeredLines = sample.size();
    report.confidence = QStringLiteral( "none" );
    if ( !policy.enabled ) {
        report.outcome = DetectionOutcome::Disabled;
        report.reason = QStringLiteral( "detection_disabled" );
        return report;
    }
    const auto checked = validateRecognitionPolicy( policy );
    if ( !checked.ok ) {
        report.outcome = DetectionOutcome::InvalidPolicy;
        report.reason = checked.error.code + QLatin1Char( ':' ) + checked.error.fieldId;
        return report;
    }

    std::vector<JsonMatcher> matchers;
    for ( const auto& definition : registry.list() ) {
        CandidateScore score;
        score.profile = { definition->id, definition->revision };
        score.name = definition->name;
        if ( !fileName.isEmpty() )
            score.filenameHintMatched
                = std::any_of( definition->filenameHints.cbegin(), definition->filenameHints.cend(),
                               [ & ]( const QString& glob ) { return matchesFilenameHint( fileName, glob ); } );
        if ( definition->parser == ParserKind::Json ) {
            score.evaluated = true;
            matchers.push_back(
                { report.candidates.size(),
                  definition->parserOptions.value( QStringLiteral( "requiredKeys" ) ).toStringList() } );
        }
        else {
            score.notEvaluatedReason = notEvaluatedReason( definition->parser );
        }
        report.candidates.push_back( std::move( score ) );
    }

    auto& coverage = report.coverage;
    int read = 0;
    for ( const auto& line : sample ) {
        if ( read == policy.maxLines ) {
            coverage.stoppedBy = SampleStop::MaxLines;
            break;
        }
        const auto bytes = utf8Length( line.text );
        if ( coverage.decodedBytes + bytes > policy.maxDecodedBytes ) {
            coverage.stoppedBy = SampleStop::MaxDecodedBytes;
            break;
        }
        coverage.decodedBytes += bytes;
        ++read;
        if ( isBlank( line.text ) ) {
            ++coverage.blankLines;
            continue;
        }
        ++coverage.consideredLines;
        if ( matchers.empty() )
            continue;
        // One bounded parse per line, shared by every json candidate.
        QJsonObject object;
        QString parseFailure;
        if ( !line.text.trimmed().startsWith( QLatin1Char( '{' ) ) )
            parseFailure = QStringLiteral( "not_json_object" );
        else {
            QJsonParseError error;
            const auto document = QJsonDocument::fromJson( line.text.toUtf8(), &error );
            if ( error.error != QJsonParseError::NoError || !document.isObject() )
                parseFailure = QStringLiteral( "invalid_json" );
            else
                object = document.object();
        }
        for ( const auto& matcher : matchers ) {
            auto& score = report.candidates[ matcher.candidate ];
            if ( !parseFailure.isEmpty() ) {
                record( score, line.line, &parseFailure );
                continue;
            }
            const auto missing = std::find_if( matcher.requiredKeys.cbegin(), matcher.requiredKeys.cend(),
                                               [ & ]( const QString& key ) { return !object.contains( key ); } );
            if ( missing != matcher.requiredKeys.cend() ) {
                const auto reason = QStringLiteral( "missing_key:" ) + *missing;
                record( score, line.line, &reason );
            }
            else
                record( score, line.line, nullptr );
        }
    }

    const auto considered = static_cast<quint64>( coverage.consideredLines );
    for ( auto& score : report.candidates ) {
        if ( !score.evaluated || considered == 0 )
            continue;
        const auto matched = static_cast<quint64>( score.matched );
        score.matchBasisPoints = static_cast<quint32>( matched * RecognitionPolicy::BasisPointsScale / considered );
        score.matchFraction = static_cast<double>( matched ) / static_cast<double>( considered );
        score.eligible = matched * RecognitionPolicy::BasisPointsScale >= policy.minMatchBasisPoints * considered;
    }
    std::stable_sort( report.candidates.begin(), report.candidates.end(),
                      []( const CandidateScore& left, const CandidateScore& right ) {
                          if ( left.evaluated != right.evaluated )
                              return left.evaluated;
                          if ( left.matched != right.matched )
                              return left.matched > right.matched;
                          if ( left.name != right.name )
                              return left.name < right.name;
                          return left.profile.id < right.profile.id;
                      } );

    if ( considered == 0 ) {
        report.outcome = DetectionOutcome::EmptySample;
        report.reason = QStringLiteral( "no_nonblank_lines" );
        return report;
    }
    const auto evaluated = std::count_if( report.candidates.cbegin(), report.candidates.cend(),
                                          []( const CandidateScore& score ) { return score.evaluated; } );
    if ( evaluated == 0 ) {
        report.outcome = DetectionOutcome::NoMatch;
        report.reason = QStringLiteral( "no_evaluable_candidate" );
        return report;
    }
    const auto& best = report.candidates.front();
    if ( !best.eligible ) {
        report.outcome = DetectionOutcome::NoMatch;
        report.reason = QStringLiteral( "below_min_match" );
        return report;
    }
    // The margin is measured against the runner-up, eligible or not: a winner never beats an
    // almost-eligible profile by less than the margin.
    const auto lead = evaluated > 1
                          ? static_cast<quint64>( best.matched - report.candidates[ 1 ].matched )
                          : static_cast<quint64>( best.matched );
    const auto margin = static_cast<quint64>( policy.minWinnerMarginBasisPoints ) * considered;
    if ( evaluated > 1 && lead * RecognitionPolicy::BasisPointsScale < margin ) {
        report.outcome = DetectionOutcome::Ambiguous;
        report.confidence = QStringLiteral( "ambiguous" );
        report.reason = QStringLiteral( "below_min_winner_margin" );
        return report;
    }
    report.outcome = DetectionOutcome::Detected;
    report.selected = best.profile;
    report.reason = QStringLiteral( "detected" );
    const bool strongMatch = best.matchBasisPoints >= 9500;
    const bool wideLead = evaluated == 1 || lead * RecognitionPolicy::BasisPointsScale >= 2 * margin;
    report.confidence = strongMatch && wideLead ? QStringLiteral( "high" ) : QStringLiteral( "medium" );
    return report;
}

} // namespace cilogg::logformat
