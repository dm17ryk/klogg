// Copyright (C) 2026 CILogg contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "formatrecognition.h"

#include <catch2/catch.hpp>

using namespace cilogg::logformat;

namespace {
const QString ProfileA = QStringLiteral( "1d1e5a10-0000-4000-8000-00000000000a" );
const QString ProfileB = QStringLiteral( "1d1e5a10-0000-4000-8000-00000000000b" );

LogFormatDefinition profile( const QString& id, const QString& name, ParserKind kind,
                             const QStringList& requiredKeys = {} )
{
    LogFormatDefinition definition;
    definition.id = id;
    definition.name = name;
    definition.parser = kind;
    if ( kind == ParserKind::Json && !requiredKeys.isEmpty() )
        definition.parserOptions = { { QStringLiteral( "requiredKeys" ), requiredKeys } };
    if ( kind == ParserKind::Regex )
        definition.parserOptions = { { QStringLiteral( "pattern" ), QStringLiteral( "^x" ) } };
    definition.filenameHints = { QStringLiteral( "*.jsonl" ) };
    return definition;
}

// Lines in order: `both` JSON objects with keys a and b, `onlyA` with key a, then `plain` text.
QVector<AnalysisLine> sample( int both, int onlyA, int plain )
{
    QVector<AnalysisLine> lines;
    quint64 number = 0;
    for ( int i = 0; i < both; ++i )
        lines.push_back( { number++, QStringLiteral( R"({"a":%1,"b":"x"})" ).arg( i ), std::nullopt } );
    for ( int i = 0; i < onlyA; ++i )
        lines.push_back( { number++, QStringLiteral( R"({"a":%1})" ).arg( i ), std::nullopt } );
    for ( int i = 0; i < plain; ++i )
        lines.push_back( { number++, QStringLiteral( "plain text line %1" ).arg( i ), std::nullopt } );
    return lines;
}

const CandidateScore& candidate( const DetectionReport& report, const QString& id )
{
    for ( const auto& score : report.candidates )
        if ( score.profile.id == id )
            return score;
    FAIL( "candidate missing" );
    return report.candidates.front();
}
} // namespace

TEST_CASE( "F02_detection_is_bounded_and_explained", "[data][F02]" )
{
    const RecognitionPolicy policy; // maxLines 1000, 4 MiB, 0.80, 0.10

    SECTION( "800 of 1,000 rows meet 0.80; 790 do not" )
    {
        LogFormatRegistry registry;
        REQUIRE( registry.put( profile( ProfileA, QStringLiteral( "JSON" ), ParserKind::Json ), std::nullopt ).value );
        const auto met = recognize( sample( 800, 0, 200 ), policy, registry );
        CHECK( met.outcome == DetectionOutcome::Detected );
        REQUIRE( met.selected );
        CHECK( met.selected->id == ProfileA );
        CHECK( met.selected->revision == 1 );
        const auto& score = candidate( met, ProfileA );
        CHECK( score.matched == 800 );
        CHECK( score.failed == 200 );
        CHECK( score.matchBasisPoints == 8000 );
        CHECK( score.eligible );
        CHECK( met.coverage.consideredLines == 1000 );

        const auto missed = recognize( sample( 790, 0, 210 ), policy, registry );
        CHECK( missed.outcome == DetectionOutcome::NoMatch );
        CHECK_FALSE( missed.selected );
        CHECK( missed.reason == QStringLiteral( "below_min_match" ) );
        CHECK( candidate( missed, ProfileA ).matchBasisPoints == 7900 );
    }

    SECTION( "equal 0.90 candidates stay ambiguous" )
    {
        LogFormatRegistry registry;
        REQUIRE( registry.put( profile( ProfileA, QStringLiteral( "A" ), ParserKind::Json, { QStringLiteral( "a" ) } ), std::nullopt ).value );
        REQUIRE( registry.put( profile( ProfileB, QStringLiteral( "B" ), ParserKind::Json, { QStringLiteral( "b" ) } ), std::nullopt ).value );
        const auto report = recognize( sample( 900, 0, 100 ), policy, registry );
        CHECK( report.outcome == DetectionOutcome::Ambiguous );
        CHECK( report.confidence == QStringLiteral( "ambiguous" ) );
        CHECK_FALSE( report.selected );
        CHECK( candidate( report, ProfileA ).matched == 900 );
        CHECK( candidate( report, ProfileB ).matched == 900 );
    }

    SECTION( "a 0.05 winning margin stays ambiguous; 0.10 is enough" )
    {
        LogFormatRegistry registry;
        REQUIRE( registry.put( profile( ProfileA, QStringLiteral( "A" ), ParserKind::Json, { QStringLiteral( "a" ) } ), std::nullopt ).value );
        REQUIRE( registry.put( profile( ProfileB, QStringLiteral( "B" ), ParserKind::Json, { QStringLiteral( "b" ) } ), std::nullopt ).value );
        const auto close = recognize( sample( 850, 50, 100 ), policy, registry ); // 0.90 vs 0.85
        CHECK( close.outcome == DetectionOutcome::Ambiguous );
        CHECK( close.reason == QStringLiteral( "below_min_winner_margin" ) );
        CHECK_FALSE( close.selected );

        const auto clear = recognize( sample( 800, 100, 100 ), policy, registry ); // 0.90 vs 0.80
        CHECK( clear.outcome == DetectionOutcome::Detected );
        REQUIRE( clear.selected );
        CHECK( clear.selected->id == ProfileA );
        CHECK( clear.confidence == QStringLiteral( "medium" ) );
        // The losing profile explains its failures.
        const auto& loser = candidate( clear, ProfileB );
        CHECK( loser.failed == 200 );
        REQUIRE( loser.failureReasons.size() == static_cast<std::size_t>( CandidateScore::MaxReportedLines ) );
        CHECK( loser.failureReasons.front() == QStringLiteral( "missing_key:b" ) );
        CHECK( loser.failedLines.front() == 800 );
        CHECK( candidate( clear, ProfileA ).matchedLines.size()
               == static_cast<std::size_t>( CandidateScore::MaxReportedLines ) );
    }

    SECTION( "maxDecodedBytes stops reads at or below 4 MiB and reports the coverage" )
    {
        LogFormatRegistry registry;
        REQUIRE( registry.put( profile( ProfileA, QStringLiteral( "JSON" ), ParserKind::Json ), std::nullopt ).value );
        auto bytesPolicy = policy;
        bytesPolicy.maxLines = RecognitionPolicy::MaxLinesCeiling;
        QVector<AnalysisLine> lines;
        const auto body = QString( 1000, QLatin1Char( 'x' ) );
        for ( quint64 i = 0; i < 5000; ++i ) // about 5 MB
            lines.push_back( { i, QStringLiteral( R"({"k":"%1"})" ).arg( body ), std::nullopt } );
        const auto report = recognize( lines, bytesPolicy, registry );
        CHECK( report.coverage.stoppedBy == SampleStop::MaxDecodedBytes );
        CHECK( report.coverage.decodedBytes <= bytesPolicy.maxDecodedBytes );
        CHECK( report.coverage.decodedBytes > bytesPolicy.maxDecodedBytes - 1010 );
        CHECK( report.coverage.offeredLines == 5000 );
        CHECK( report.coverage.consideredLines < 5000 );
        CHECK( report.outcome == DetectionOutcome::Detected );

        const auto lineBound = recognize( sample( 1200, 0, 0 ), policy, registry );
        CHECK( lineBound.coverage.stoppedBy == SampleStop::MaxLines );
        CHECK( lineBound.coverage.consideredLines == 1000 );
    }

    SECTION( "disabled detection reads nothing; blank lines are not judged" )
    {
        LogFormatRegistry registry;
        REQUIRE( registry.put( profile( ProfileA, QStringLiteral( "JSON" ), ParserKind::Json ), std::nullopt ).value );
        auto off = policy;
        off.enabled = false;
        const auto disabled = recognize( sample( 10, 0, 0 ), off, registry );
        CHECK( disabled.outcome == DetectionOutcome::Disabled );
        CHECK( disabled.coverage.consideredLines == 0 );
        CHECK( disabled.coverage.decodedBytes == 0 );
        CHECK( disabled.candidates.empty() );

        auto lines = sample( 4, 0, 1 );
        lines.push_back( { 5, QStringLiteral( "   " ), std::nullopt } );
        lines.push_back( { 6, QString{}, std::nullopt } );
        const auto report = recognize( lines, policy, registry );
        CHECK( report.coverage.blankLines == 2 );
        CHECK( report.coverage.consideredLines == 5 );
        CHECK( report.outcome == DetectionOutcome::Detected ); // 4 of 5 = 0.80

        QVector<AnalysisLine> blanks{ { 0, QStringLiteral( " " ), std::nullopt } };
        CHECK( recognize( blanks, policy, registry ).outcome == DetectionOutcome::EmptySample );

        auto invalid = policy;
        invalid.minMatchBasisPoints = 10001;
        const auto refused = recognize( sample( 10, 0, 0 ), invalid, registry );
        CHECK( refused.outcome == DetectionOutcome::InvalidPolicy );
        CHECK( refused.coverage.decodedBytes == 0 );
    }

    SECTION( "a filename hint never selects, and unevaluable kinds explain themselves" )
    {
        LogFormatRegistry registry;
        REQUIRE( registry.put( profile( ProfileA, QStringLiteral( "Regex" ), ParserKind::Regex ), std::nullopt ).value );
        REQUIRE( registry.put( profile( ProfileB, QStringLiteral( "Plain" ), ParserKind::PlainText ), std::nullopt ).value );
        const auto report = recognize( sample( 10, 0, 0 ), policy, registry, QStringLiteral( "app.jsonl" ) );
        CHECK( report.outcome == DetectionOutcome::NoMatch );
        CHECK( report.reason == QStringLiteral( "no_evaluable_candidate" ) );
        CHECK_FALSE( report.selected );
        const auto& regex = candidate( report, ProfileA );
        CHECK_FALSE( regex.evaluated );
        CHECK( regex.notEvaluatedReason == QStringLiteral( "requires_supervised_worker" ) );
        CHECK( regex.filenameHintMatched );
        CHECK( candidate( report, ProfileB ).notEvaluatedReason == QStringLiteral( "plain_text_profile" ) );

        // An ambiguous JSON tie stays plain text even when one profile's hint matches.
        LogFormatRegistry tied;
        auto hinted = profile( ProfileA, QStringLiteral( "A" ), ParserKind::Json );
        auto other = profile( ProfileB, QStringLiteral( "B" ), ParserKind::Json );
        other.filenameHints = { QStringLiteral( "*.log" ) };
        REQUIRE( tied.put( hinted, std::nullopt ).value );
        REQUIRE( tied.put( other, std::nullopt ).value );
        const auto tie = recognize( sample( 10, 0, 0 ), policy, tied, QStringLiteral( "a.jsonl" ) );
        CHECK( tie.outcome == DetectionOutcome::Ambiguous );
        CHECK( candidate( tie, ProfileA ).filenameHintMatched );
        CHECK_FALSE( candidate( tie, ProfileB ).filenameHintMatched );
    }
}

TEST_CASE( "UTF-8 length of decoded text is exact", "[data][F02]" )
{
    CHECK( utf8Length( u"abc" ) == 3 );
    CHECK( utf8Length( u"é" ) == 2 );
    CHECK( utf8Length( u"€" ) == 3 );
    CHECK( utf8Length( u"\U0001F600" ) == 4 );
    const QChar lone( static_cast<ushort>( 0xD800 ) );
    CHECK( utf8Length( QString( lone ) ) == 3 );
}
