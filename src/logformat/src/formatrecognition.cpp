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

constexpr auto ReportedLines = static_cast<std::size_t>( CandidateScore::MaxReportedLines );

void recordMatch( CandidateScore& score, quint64 line )
{
    ++score.matched;
    if ( score.matchedLines.size() < ReportedLines )
        score.matchedLines.push_back( line );
}
// The reason text is built only for the lines that are reported.
template <typename Reason>
void recordFailure( CandidateScore& score, quint64 line, const Reason& reason )
{
    ++score.failed;
    if ( score.failedLines.size() < ReportedLines ) {
        score.failedLines.push_back( line );
        score.failureReasons.push_back( reason() );
    }
}

// The judged part of a line: without a leading byte order mark and surrounding white space.
QStringView judgedText( QStringView view )
{
    if ( view.startsWith( QChar( 0xfeff ) ) )
        view = view.mid( 1 );
    return view.trimmed();
}

// One bounded parse of a judged nonblank line as a JSON object: nullptr and the object, or the
// failure reason.
const char* parseJsonObject( QStringView judged, QJsonObject& object )
{
    if ( !judged.startsWith( QLatin1Char( '{' ) ) )
        return "not_json_object";
    QJsonParseError error;
    const auto document = QJsonDocument::fromJson( judged.toUtf8(), &error );
    if ( error.error != QJsonParseError::NoError || !document.isObject() )
        return "invalid_json";
    object = document.object();
    return nullptr;
}

QStringList::const_iterator firstMissingKey( const QStringList& requiredKeys, const QJsonObject& object )
{
    return std::find_if( requiredKeys.cbegin(), requiredKeys.cend(),
                         [ & ]( const QString& key ) { return !object.contains( key ); } );
}

// The last component of a path: hints name files, never directories.
QString baseName( const QString& fileName )
{
    const auto separator = std::max( fileName.lastIndexOf( QLatin1Char( '/' ) ),
                                     fileName.lastIndexOf( QLatin1Char( '\\' ) ) );
    return fileName.mid( separator + 1 );
}
} // namespace

cilogg::DataStatus validateRecognitionPolicy( const RecognitionPolicy& policy )
{
    if ( policy.maxLines < 1 || policy.maxLines > RecognitionPolicy::MaxLinesCeiling )
        return failure( "invalid_recognition_policy", "maxLines" );
    if ( policy.maxDecodedBytes < 1 || policy.maxDecodedBytes > RecognitionPolicy::MaxDecodedBytesCeiling )
        return failure( "invalid_recognition_policy", "maxDecodedBytes" );
    if ( policy.minMatchBasisPoints < 1 || policy.minMatchBasisPoints > RecognitionPolicy::BasisPointsScale )
        return failure( "invalid_recognition_policy", "minMatchBasisPoints" );
    if ( policy.minWinnerMarginBasisPoints > RecognitionPolicy::BasisPointsScale )
        return failure( "invalid_recognition_policy", "minWinnerMarginBasisPoints" );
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
    case SampleStop::MaxReadBytes:
        return QStringLiteral( "max_read_bytes" );
    }
    return {};
}

QString judgeJsonLine( QStringView line, const QStringList& requiredKeys )
{
    const auto judged = judgedText( line );
    if ( judged.isEmpty() )
        return QStringLiteral( "blank_line" );
    QJsonObject object;
    if ( const auto* failure = parseJsonObject( judged, object ) )
        return QString::fromLatin1( failure );
    const auto missing = firstMissingKey( requiredKeys, object );
    return missing == requiredKeys.cend() ? QString{} : QStringLiteral( "missing_key:" ) + *missing;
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
    const auto hintedName = baseName( fileName );
    for ( const auto& definition : registry.list() ) {
        CandidateScore score;
        score.profile = { definition->id, definition->revision };
        score.name = definition->name;
        if ( !hintedName.isEmpty() )
            score.filenameHintMatched
                = std::any_of( definition->filenameHints.cbegin(), definition->filenameHints.cend(),
                               [ & ]( const QString& glob ) { return matchesFilenameHint( hintedName, glob ); } );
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
        // Every UTF-16 unit is at least one UTF-8 byte, so a line longer than the remaining budget
        // cannot fit and is not measured: the work per line stays within the budget.
        const auto remaining = policy.maxDecodedBytes - coverage.decodedBytes;
        const auto bytes = line.text.size() > remaining ? remaining + 1 : utf8Length( line.text );
        if ( bytes > remaining ) {
            coverage.stoppedBy = SampleStop::MaxDecodedBytes;
            break;
        }
        coverage.decodedBytes += bytes;
        ++read;
        const auto judged = judgedText( line.text );
        if ( judged.isEmpty() ) {
            ++coverage.blankLines;
            continue;
        }
        ++coverage.consideredLines;
        if ( matchers.empty() )
            continue;
        // One bounded parse per line, shared by every json candidate.
        QJsonObject object;
        const char* parseFailure = parseJsonObject( judged, object );
        for ( const auto& matcher : matchers ) {
            auto& score = report.candidates[ matcher.candidate ];
            if ( parseFailure ) {
                recordFailure( score, line.line, [ & ] { return QString::fromLatin1( parseFailure ); } );
                continue;
            }
            const auto missing = firstMissingKey( matcher.requiredKeys, object );
            if ( missing != matcher.requiredKeys.cend() )
                recordFailure( score, line.line, [ & ] { return QStringLiteral( "missing_key:" ) + *missing; } );
            else
                recordMatch( score, line.line );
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
        // A bound that stops before the first line is the cause, not a blank sample.
        report.reason = read == 0 && coverage.stoppedBy == SampleStop::MaxDecodedBytes
                            ? QStringLiteral( "first_line_exceeds_max_decoded_bytes" )
                            : QStringLiteral( "no_nonblank_lines" );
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
