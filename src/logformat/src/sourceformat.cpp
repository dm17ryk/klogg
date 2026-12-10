// Copyright (C) 2026 CILogg contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "sourceformat.h"

#include <algorithm>
#include <cmath>
#include <initializer_list>
#include <limits>

namespace cilogg::logformat {
namespace {
// Lines asked of the source per read, so one oversized request never allocates the whole sample.
constexpr quint64 ReadBatchLines = 256;
// Raw bytes a text encoding may spend per decoded UTF-8 byte (UTF-32), and per line terminator.
constexpr qint64 RawBytesPerDecodedByte = 4;
constexpr qint64 RawTerminatorBytes = 8;
// firstLine stays exact in a JSON number.
constexpr qint64 MaxFirstLine = 1LL << 53;
// A stored profile id is a UUID; anything far longer is damage, not an id.
constexpr int MaxStoredIdLength = 128;

std::optional<FormatCommandResult> unknownArgument( const QVariantMap& arguments,
                                                    std::initializer_list<const char*> allowed )
{
    for ( auto it = arguments.cbegin(); it != arguments.cend(); ++it ) {
        const bool known = std::any_of( allowed.begin(), allowed.end(), [ &it ]( const char* name ) {
            return it.key() == QLatin1String( name );
        } );
        if ( !known )
            return formatCommandFailure( QStringLiteral( "invalid_request" ), it.key(),
                                         QStringLiteral( "unknown argument" ) );
    }
    return std::nullopt;
}

// An integral JSON number in [minimum, maximum]; booleans and strings are refused.
std::optional<qint64> integerArgument( const QVariant& value, qint64 minimum, qint64 maximum )
{
    qint64 number = 0;
    switch ( value.userType() ) {
    case QMetaType::Int:
    case QMetaType::LongLong:
        number = value.toLongLong();
        break;
    case QMetaType::UInt:
    case QMetaType::ULongLong:
        if ( value.toULongLong() > static_cast<qulonglong>( std::numeric_limits<qint64>::max() ) )
            return std::nullopt;
        number = value.toLongLong();
        break;
    case QMetaType::Double: {
        const auto real = value.toDouble();
        if ( !std::isfinite( real ) || std::trunc( real ) != real
             || std::fabs( real ) > static_cast<double>( MaxFirstLine ) )
            return std::nullopt;
        number = static_cast<qint64>( real );
        break;
    }
    default:
        return std::nullopt;
    }
    if ( number < minimum || number > maximum )
        return std::nullopt;
    return number;
}

QVariantMap profileRevisionMap( const ProfileRevision& profile )
{
    return { { QStringLiteral( "id" ), profile.id },
             { QStringLiteral( "revision" ), QString::number( profile.revision ) } };
}

QVariantMap candidateMap( const CandidateScore& candidate )
{
    auto map = profileRevisionMap( candidate.profile );
    map.insert( QStringLiteral( "name" ), candidate.name );
    map.insert( QStringLiteral( "evaluated" ), candidate.evaluated );
    map.insert( QStringLiteral( "filenameHintMatched" ), candidate.filenameHintMatched );
    if ( !candidate.evaluated ) {
        map.insert( QStringLiteral( "notEvaluatedReason" ), candidate.notEvaluatedReason );
        return map;
    }
    map.insert( QStringLiteral( "matched" ), candidate.matched );
    map.insert( QStringLiteral( "failed" ), candidate.failed );
    map.insert( QStringLiteral( "matchBasisPoints" ), candidate.matchBasisPoints );
    map.insert( QStringLiteral( "matchFraction" ), candidate.matchFraction );
    map.insert( QStringLiteral( "eligible" ), candidate.eligible );
    QVariantList matched;
    for ( const auto line : candidate.matchedLines )
        matched.push_back( static_cast<qulonglong>( line + 1 ) );
    map.insert( QStringLiteral( "matchedLines" ), matched );
    QVariantList failed;
    for ( std::size_t i = 0; i < candidate.failedLines.size(); ++i ) {
        failed.push_back( QVariantMap{
            { QStringLiteral( "line" ), static_cast<qulonglong>( candidate.failedLines[ i ] + 1 ) },
            { QStringLiteral( "reason" ),
              i < candidate.failureReasons.size() ? candidate.failureReasons[ i ] : QString() } } );
    }
    map.insert( QStringLiteral( "failedLines" ), failed );
    return map;
}

void applyBound( DetectRequest& request, const QString& key, qint64 number )
{
    if ( key == QLatin1String( "maxLines" ) )
        request.policy.maxLines = static_cast<int>( number );
    else if ( key == QLatin1String( "maxDecodedBytes" ) )
        request.policy.maxDecodedBytes = number;
    else if ( key == QLatin1String( "minMatchBasisPoints" ) )
        request.policy.minMatchBasisPoints = static_cast<quint32>( number );
    else if ( key == QLatin1String( "minWinnerMarginBasisPoints" ) )
        request.policy.minWinnerMarginBasisPoints = static_cast<quint32>( number );
    else
        request.firstLine = static_cast<quint64>( number );
}
} // namespace

std::optional<DetectRequest> parseDetectRequest( const QVariantMap& arguments,
                                                 FormatCommandResult* failure )
{
    if ( auto unknown = unknownArgument( arguments, { "maxLines", "maxDecodedBytes",
                                                      "minMatchBasisPoints",
                                                      "minWinnerMarginBasisPoints", "firstLine" } ) ) {
        *failure = *unknown;
        return std::nullopt;
    }
    struct Bound {
        const char* name;
        qint64 minimum;
        qint64 maximum;
    };
    const Bound bounds[] = {
        { "maxLines", 1, DetectRequest::MaxLinesCeiling },
        { "maxDecodedBytes", 1, DetectRequest::MaxDecodedBytesCeiling },
        { "minMatchBasisPoints", 1, RecognitionPolicy::BasisPointsScale },
        { "minWinnerMarginBasisPoints", 0, RecognitionPolicy::BasisPointsScale },
        { "firstLine", 1, MaxFirstLine },
    };
    DetectRequest request;
    for ( const auto& bound : bounds ) {
        const auto key = QString::fromLatin1( bound.name );
        if ( !arguments.contains( key ) )
            continue;
        const auto number = integerArgument( arguments.value( key ), bound.minimum, bound.maximum );
        if ( !number ) {
            *failure = formatCommandFailure( QStringLiteral( "invalid_request" ), key,
                                             QStringLiteral( "an integer from %1 to %2" )
                                                 .arg( bound.minimum )
                                                 .arg( bound.maximum ) );
            return std::nullopt;
        }
        applyBound( request, key, *number );
    }
    return request;
}

std::optional<FormatCommandResult> checkDetectStart( const DetectRequest& request,
                                                     quint64 sourceLines )
{
    if ( request.firstLine <= std::max<quint64>( sourceLines, 1 ) )
        return std::nullopt;
    return formatCommandFailure( QStringLiteral( "invalid_request" ), QStringLiteral( "firstLine" ),
                                 QStringLiteral( "past the last line (%1)" ).arg( sourceLines ) );
}

SourceSample readDetectionSample( quint64 sourceLines, const DetectRequest& request,
                                  const ReadSourceLines& read )
{
    SourceSample sample;
    const auto first = request.firstLine - 1;
    if ( first >= sourceLines )
        return sample;
    const auto& policy = request.policy;
    const auto wanted
        = std::min<quint64>( sourceLines - first, static_cast<quint64>( policy.maxLines ) + 1 );
    qint64 decoded = 0;
    auto next = first;
    while ( static_cast<quint64>( sample.lines.size() ) < wanted ) {
        const auto remaining = policy.maxDecodedBytes - decoded;
        const auto count = std::min<quint64>(
            ReadBatchLines, wanted - static_cast<quint64>( sample.lines.size() ) );
        // Enough raw bytes for `remaining` decoded bytes in any encoding, plus the terminators,
        // within one bounded read.
        const auto budgetBytes = RawBytesPerDecodedByte * remaining
                                 + RawTerminatorBytes * static_cast<qint64>( count );
        const auto rawBudget = std::min( budgetBytes, DetectRequest::MaxReadBytes );
        const auto lines = read( next, count, rawBudget );
        if ( !lines )
            break; // the source can no longer be read there (closed or truncated)
        if ( lines->empty() ) {
            if ( sample.lines.size() >= policy.maxLines )
                sample.stoppedByLineLimit = true;
            else if ( rawBudget < budgetBytes )
                sample.stoppedByReadLimit = true;
            else
                sample.stoppedByBudget = true;
            break;
        }
        bool overflow = false;
        for ( const auto& text : *lines ) {
            if ( static_cast<quint64>( sample.lines.size() ) == wanted )
                break;
            sample.lines.push_back( AnalysisLine{ next++, text, {} } );
            // Measured as recognize() measures it: a line longer than the rest of the budget is
            // over it without being measured.
            const auto left = policy.maxDecodedBytes - decoded;
            decoded += text.size() > left ? left + 1 : utf8Length( text );
            if ( decoded > policy.maxDecodedBytes ) {
                overflow = true;
                break;
            }
        }
        if ( overflow )
            break;
    }
    return sample;
}

DetectionReport detectSourceFormat( const SourceSample& sample, const RecognitionPolicy& policy,
                                    const LogFormatRegistry& registry, const QString& fileName )
{
    auto report = recognize( sample.lines, policy, registry, fileName );
    // The stop the reader saw when it could not load the next line. The line bound comes first,
    // as recognize() checks it before a line's size.
    const auto readerStop = sample.stoppedByLineLimit  ? SampleStop::MaxLines
                            : sample.stoppedByReadLimit ? SampleStop::MaxReadBytes
                            : sample.stoppedByBudget    ? SampleStop::MaxDecodedBytes
                                                        : SampleStop::None;
    if ( readerStop == SampleStop::None || report.coverage.stoppedBy != SampleStop::None
         || report.outcome == DetectionOutcome::Disabled
         || report.outcome == DetectionOutcome::InvalidPolicy )
        return report;
    report.coverage.stoppedBy = readerStop;
    if ( readerStop != SampleStop::MaxLines && report.outcome == DetectionOutcome::EmptySample
         && report.coverage.consideredLines + report.coverage.blankLines == 0 )
        report.reason = readerStop == SampleStop::MaxReadBytes
                            ? QStringLiteral( "first_line_exceeds_max_read_bytes" )
                            : QStringLiteral( "first_line_exceeds_max_decoded_bytes" );
    return report;
}

QVariantMap detectionReportMap( const DetectionReport& report )
{
    QVariantMap map{ { QStringLiteral( "outcome" ), detectionOutcomeName( report.outcome ) },
                     { QStringLiteral( "confidence" ), report.confidence },
                     { QStringLiteral( "reason" ), report.reason } };
    if ( report.selected ) {
        auto selected = profileRevisionMap( *report.selected );
        const auto found = std::find_if(
            report.candidates.begin(), report.candidates.end(), [ &report ]( const auto& candidate ) {
                return candidate.profile.id == report.selected->id
                       && candidate.profile.revision == report.selected->revision;
            } );
        if ( found != report.candidates.end() )
            selected.insert( QStringLiteral( "name" ), found->name );
        map.insert( QStringLiteral( "selected" ), selected );
    }
    QVariantList candidates;
    for ( const auto& candidate : report.candidates )
        candidates.push_back( candidateMap( candidate ) );
    map.insert( QStringLiteral( "candidates" ), candidates );
    const auto& coverage = report.coverage;
    map.insert( QStringLiteral( "coverage" ),
                QVariantMap{ { QStringLiteral( "offeredLines" ), coverage.offeredLines },
                             { QStringLiteral( "consideredLines" ), coverage.consideredLines },
                             { QStringLiteral( "blankLines" ), coverage.blankLines },
                             { QStringLiteral( "decodedBytes" ), coverage.decodedBytes },
                             { QStringLiteral( "stoppedBy" ), sampleStopName( coverage.stoppedBy ) } } );
    return map;
}

QVariantMap encodeSourceFormatChoice( const SourceFormatChoice& choice )
{
    return { { QStringLiteral( "id" ), choice.id },
             { QStringLiteral( "revision" ), QString::number( choice.revision ) } };
}

std::optional<SourceFormatChoice> decodeSourceFormatChoice( const QVariant& value )
{
    if ( value.userType() != QMetaType::QVariantMap )
        return std::nullopt;
    const auto map = value.toMap();
    if ( map.size() != 2 )
        return std::nullopt;
    const auto id = map.value( QStringLiteral( "id" ) );
    if ( id.userType() != QMetaType::QString || id.toString().isEmpty()
         || id.toString().size() > MaxStoredIdLength )
        return std::nullopt;
    const auto revision = parseRevisionArgument( map.value( QStringLiteral( "revision" ) ) );
    if ( !revision )
        return std::nullopt;
    return SourceFormatChoice{ id.toString(), *revision };
}

FormatCommandResult resolveSourceFormatChoice( const LogFormatRegistry& registry,
                                               const QVariantMap& arguments,
                                               std::optional<SourceFormatChoice>* choice )
{
    if ( auto unknown = unknownArgument( arguments, { "id", "revision", "clear" } ) )
        return *unknown;
    if ( arguments.contains( QStringLiteral( "clear" ) ) ) {
        const auto clear = arguments.value( QStringLiteral( "clear" ) );
        if ( clear.userType() != QMetaType::Bool || !clear.toBool() )
            return formatCommandFailure( QStringLiteral( "invalid_request" ), QStringLiteral( "clear" ),
                                         QStringLiteral( "clear must be true" ) );
        if ( arguments.size() != 1 )
            return formatCommandFailure( QStringLiteral( "invalid_request" ), QStringLiteral( "clear" ),
                                         QStringLiteral( "clear takes no id or revision" ) );
        choice->reset();
        return { true, {} };
    }
    const auto id = arguments.value( QStringLiteral( "id" ) );
    if ( id.userType() != QMetaType::QString || id.toString().isEmpty() )
        return formatCommandFailure( QStringLiteral( "invalid_request" ), QStringLiteral( "id" ),
                                     QStringLiteral( "a profile id, or clear: true" ) );
    const auto latest = registry.latest( id.toString() );
    if ( !latest )
        return formatCommandFailure( QStringLiteral( "unknown_format" ), QStringLiteral( "id" ) );
    auto revision = latest->revision;
    if ( arguments.contains( QStringLiteral( "revision" ) ) ) {
        const auto requested = parseRevisionArgument( arguments.value( QStringLiteral( "revision" ) ) );
        if ( !requested )
            return formatCommandFailure( QStringLiteral( "invalid_request" ),
                                         QStringLiteral( "revision" ),
                                         QStringLiteral( "a positive decimal string" ) );
        if ( !registry.find( id.toString(), *requested ) )
            return formatCommandFailure( QStringLiteral( "unknown_revision" ),
                                         QStringLiteral( "revision" ) );
        revision = *requested;
    }
    *choice = SourceFormatChoice{ latest->id, revision };
    return { true, {} };
}

QVariant sourceFormatMap( const LogFormatRegistry& registry,
                          const std::optional<SourceFormatChoice>& choice )
{
    if ( !choice )
        return QVariant::fromValue( nullptr );
    auto map = encodeSourceFormatChoice( *choice );
    const auto found = registry.find( choice->id, choice->revision );
    const auto latest = registry.latest( choice->id );
    map.insert( QStringLiteral( "available" ), found != nullptr );
    if ( found )
        map.insert( QStringLiteral( "name" ), found->name );
    else if ( latest )
        map.insert( QStringLiteral( "name" ), latest->name );
    if ( latest )
        map.insert( QStringLiteral( "latestRevision" ), QString::number( latest->revision ) );
    return map;
}

} // namespace cilogg::logformat
