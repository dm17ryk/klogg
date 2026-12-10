// Copyright (C) 2026 CILogg contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "sourceformat.h"

#include <QJsonDocument>
#include <QJsonValue>
#include <catch2/catch.hpp>
#include <limits>

using namespace cilogg::logformat;

namespace {
const QString Id = QStringLiteral( "5c2a9e10-3f4b-4d6c-9a8e-7b1c2d3e4f50" );

LogFormatDefinition jsonProfile( const QString& description = {} )
{
    LogFormatDefinition definition;
    definition.id = Id;
    definition.name = QStringLiteral( "JSON lines" );
    definition.description = description;
    definition.parser = ParserKind::Json;
    definition.parserOptions = { { QStringLiteral( "requiredKeys" ), QStringList{ QStringLiteral( "ts" ) } } };
    definition.fields = { { QStringLiteral( "ts" ), QStringLiteral( "Time" ), QStringLiteral( "ts" ), {}, FieldType::String } };
    definition.roles.timestampField = QStringLiteral( "ts" );
    return definition;
}

QString reason( const FormatCommandResult& result )
{
    REQUIRE_FALSE( result.ok );
    return result.payload.value( QStringLiteral( "reason" ) ).toString() + QLatin1Char( '@' )
           + result.payload.value( QStringLiteral( "fieldId" ) ).toString();
}

QString parseFailure( const QVariantMap& arguments )
{
    FormatCommandResult failure;
    const auto parsed = parseDetectRequest( arguments, &failure );
    REQUIRE_FALSE( parsed );
    return reason( failure );
}

// A UTF-8 source: one raw byte per UTF-8 byte plus a one-byte terminator, so the reader honours
// maxRawBytes the way LogData::linesFittingBytes does. Records every request it gets.
struct FakeSource {
    std::vector<QString> lines;
    std::vector<qint64> budgets;
    quint64 linesRead = 0;
    bool closed = false;

    ReadSourceLines reader()
    {
        return [ this ]( quint64 first, quint64 count,
                         qint64 maxRawBytes ) -> std::optional<std::vector<QString>> {
            budgets.push_back( maxRawBytes );
            if ( closed || first >= lines.size() )
                return std::nullopt;
            std::vector<QString> read;
            qint64 used = 0;
            for ( auto line = first; line < lines.size() && read.size() < count; ++line ) {
                const auto raw = static_cast<qint64>( lines[ line ].toUtf8().size() ) + 1;
                if ( used + raw > maxRawBytes )
                    break;
                used += raw;
                read.push_back( lines[ line ] );
            }
            linesRead += read.size();
            return read;
        };
    }
};
} // namespace

TEST_CASE( "detect_format arguments are bounded integers", "[data][F02]" )
{
    FormatCommandResult failure;
    const auto defaults = parseDetectRequest( {}, &failure );
    REQUIRE( defaults );
    CHECK( defaults->firstLine == 1 );
    CHECK( defaults->policy.maxLines == RecognitionPolicy{}.maxLines );
    CHECK( defaults->policy.maxDecodedBytes == RecognitionPolicy{}.maxDecodedBytes );

    // JSON numbers arrive as qlonglong (CLI) or double (MCP); both are accepted when integral.
    const auto set = parseDetectRequest( { { "maxLines", 7 },
                                           { "maxDecodedBytes", 4096.0 },
                                           { "minMatchBasisPoints", qlonglong( 9000 ) },
                                           { "minWinnerMarginBasisPoints", 0 },
                                           { "firstLine", 12.0 } },
                                         &failure );
    REQUIRE( set );
    CHECK( set->policy.maxLines == 7 );
    CHECK( set->policy.maxDecodedBytes == 4096 );
    CHECK( set->policy.minMatchBasisPoints == 9000 );
    CHECK( set->policy.minWinnerMarginBasisPoints == 0 );
    CHECK( set->firstLine == 12 );
    CHECK( validateRecognitionPolicy( set->policy ).ok );

    CHECK( parseFailure( { { "colour", 1 } } ) == "invalid_request@colour" );
    CHECK( parseFailure( { { "maxLines", 0 } } ) == "invalid_request@maxLines" );
    // The command reads on the GUI thread: its ceilings are below detection's own.
    CHECK( parseDetectRequest( { { "maxLines", DetectRequest::MaxLinesCeiling },
                                 { "maxDecodedBytes", DetectRequest::MaxDecodedBytesCeiling } },
                               &failure ) );
    CHECK( parseFailure( { { "maxLines", DetectRequest::MaxLinesCeiling + 1 } } )
           == "invalid_request@maxLines" );
    CHECK( parseFailure( { { "maxDecodedBytes", DetectRequest::MaxDecodedBytesCeiling + 1 } } )
           == "invalid_request@maxDecodedBytes" );
    CHECK( DetectRequest::MaxLinesCeiling <= RecognitionPolicy::MaxLinesCeiling );
    CHECK( DetectRequest::MaxDecodedBytesCeiling <= RecognitionPolicy::MaxDecodedBytesCeiling );
    CHECK( parseFailure( { { "maxLines", true } } ) == "invalid_request@maxLines" );
    CHECK( parseFailure( { { "maxLines", "5" } } ) == "invalid_request@maxLines" );
    CHECK( parseFailure( { { "maxLines", 2.5 } } ) == "invalid_request@maxLines" );
    CHECK( parseFailure( { { "maxDecodedBytes", RecognitionPolicy::MaxDecodedBytesCeiling + 1 } } )
           == "invalid_request@maxDecodedBytes" );
    CHECK( parseFailure( { { "minMatchBasisPoints", 0 } } ) == "invalid_request@minMatchBasisPoints" );
    CHECK( parseFailure( { { "minWinnerMarginBasisPoints", 10001 } } )
           == "invalid_request@minWinnerMarginBasisPoints" );
    CHECK( parseFailure( { { "firstLine", 0 } } ) == "invalid_request@firstLine" );
    CHECK( parseFailure( { { "firstLine", std::numeric_limits<double>::infinity() } } )
           == "invalid_request@firstLine" );

    // A start past the last line is a bad request, not an empty sample.
    DetectRequest start;
    start.firstLine = 10;
    CHECK_FALSE( checkDetectStart( start, 10 ) );
    REQUIRE( checkDetectStart( start, 9 ) );
    CHECK( reason( *checkDetectStart( start, 9 ) ) == "invalid_request@firstLine" );
    start.firstLine = 1;
    CHECK_FALSE( checkDetectStart( start, 0 ) ); // an empty source is an empty sample
    start.firstLine = 2;
    CHECK( checkDetectStart( start, 0 ) );
}

TEST_CASE( "The detection sample stops at the line and byte bounds", "[data][F02]" )
{
    LogFormatRegistry registry;
    REQUIRE( registry.put( jsonProfile(), std::nullopt ).value );
    FakeSource source;
    for ( int i = 0; i < 600; ++i )
        source.lines.push_back( QStringLiteral( R"({"ts":"%1"})" ).arg( i ) );

    SECTION( "One line past maxLines lets detection report the line bound" )
    {
        DetectRequest request;
        request.policy.maxLines = 300;
        const auto sample = readDetectionSample( source.lines.size(), request, source.reader() );
        CHECK( sample.lines.size() == 301 );
        CHECK( source.linesRead == 301 );
        CHECK_FALSE( sample.stoppedByBudget );
        CHECK( sample.lines.front().line == 0 );
        CHECK( sample.lines.back().line == 300 );
        const auto report = detectSourceFormat( sample, request.policy, registry, {} );
        CHECK( report.outcome == DetectionOutcome::Detected );
        CHECK( report.coverage.consideredLines == 300 );
        CHECK( report.coverage.stoppedBy == SampleStop::MaxLines );
        // Every request stays within 4 raw bytes per decoded byte left plus the terminators.
        for ( const auto budget : source.budgets )
            CHECK( budget <= 4 * request.policy.maxDecodedBytes + 8 * 256 );
    }
    SECTION( "firstLine starts the sample further down" )
    {
        DetectRequest request;
        request.firstLine = 591;
        const auto sample = readDetectionSample( source.lines.size(), request, source.reader() );
        REQUIRE( sample.lines.size() == 10 );
        CHECK( sample.lines.front().line == 590 );
        CHECK( sample.lines.front().text == QStringLiteral( R"({"ts":"590"})" ) );
        const auto report = detectSourceFormat( sample, request.policy, registry, {} );
        CHECK( report.coverage.stoppedBy == SampleStop::None );
        request.firstLine = 601;
        CHECK( readDetectionSample( source.lines.size(), request, source.reader() ).lines.isEmpty() );
    }
    SECTION( "The line that crosses maxDecodedBytes ends the sample" )
    {
        DetectRequest request;
        request.policy.maxDecodedBytes = 30; // {"ts":"0"} is 10 bytes
        const auto sample = readDetectionSample( source.lines.size(), request, source.reader() );
        CHECK( sample.lines.size() == 4 );
        CHECK_FALSE( sample.stoppedByBudget );
        const auto report = detectSourceFormat( sample, request.policy, registry, {} );
        CHECK( report.coverage.consideredLines == 3 );
        CHECK( report.coverage.decodedBytes == 30 );
        CHECK( report.coverage.stoppedBy == SampleStop::MaxDecodedBytes );
    }
    SECTION( "A first line too long to read is reported, not loaded" )
    {
        // Raw 5001 bytes: over 4 x 100 decoded bytes plus 8 per requested line (2448).
        source.lines.insert( source.lines.begin(), QString( 5000, QLatin1Char( 'x' ) ) );
        DetectRequest request;
        request.policy.maxDecodedBytes = 100;
        const auto sample = readDetectionSample( source.lines.size(), request, source.reader() );
        CHECK( sample.lines.isEmpty() );
        CHECK( sample.stoppedByBudget );
        CHECK( source.linesRead == 0 );
        const auto report = detectSourceFormat( sample, request.policy, registry, {} );
        CHECK( report.outcome == DetectionOutcome::EmptySample );
        CHECK( report.reason == QStringLiteral( "first_line_exceeds_max_decoded_bytes" ) );
        CHECK( report.coverage.stoppedBy == SampleStop::MaxDecodedBytes );
    }
    SECTION( "A later line too long to read ends the sample at the byte bound" )
    {
        source.lines.insert( source.lines.begin() + 2, QString( 5000, QLatin1Char( 'x' ) ) );
        DetectRequest request;
        request.policy.maxDecodedBytes = 100;
        const auto sample = readDetectionSample( source.lines.size(), request, source.reader() );
        CHECK( sample.lines.size() == 2 );
        CHECK( sample.stoppedByBudget );
        const auto report = detectSourceFormat( sample, request.policy, registry, {} );
        CHECK( report.coverage.consideredLines == 2 );
        CHECK( report.coverage.stoppedBy == SampleStop::MaxDecodedBytes );
        CHECK( report.reason != QStringLiteral( "first_line_exceeds_max_decoded_bytes" ) );
    }
    SECTION( "A line longer than one bounded read ends the sample at the read limit" )
    {
        // 1 MiB + 1 raw bytes would fit the decoded budget (16 MiB) but not one read.
        const QString huge( static_cast<int>( DetectRequest::MaxReadBytes ), QLatin1Char( 'x' ) );
        DetectRequest request;
        request.policy.maxDecodedBytes = DetectRequest::MaxDecodedBytesCeiling;
        source.lines.insert( source.lines.begin() + 2, huge );
        auto sample = readDetectionSample( source.lines.size(), request, source.reader() );
        CHECK( sample.lines.size() == 2 );
        CHECK( sample.stoppedByReadLimit );
        CHECK_FALSE( sample.stoppedByBudget );
        for ( const auto budget : source.budgets )
            CHECK( budget <= DetectRequest::MaxReadBytes );
        auto report = detectSourceFormat( sample, request.policy, registry, {} );
        CHECK( report.coverage.consideredLines == 2 );
        CHECK( report.coverage.stoppedBy == SampleStop::MaxReadBytes );
        CHECK( detectionReportMap( report )
                   .value( QStringLiteral( "coverage" ) )
                   .toMap()
                   .value( QStringLiteral( "stoppedBy" ) )
                   .toString()
               == QStringLiteral( "max_read_bytes" ) );

        request.firstLine = 3; // the huge line first: nothing read
        sample = readDetectionSample( source.lines.size(), request, source.reader() );
        CHECK( sample.lines.isEmpty() );
        CHECK( sample.stoppedByReadLimit );
        report = detectSourceFormat( sample, request.policy, registry, {} );
        CHECK( report.outcome == DetectionOutcome::EmptySample );
        CHECK( report.reason == QStringLiteral( "first_line_exceeds_max_read_bytes" ) );
        CHECK( report.coverage.stoppedBy == SampleStop::MaxReadBytes );
    }
    SECTION( "A lookahead line too long to read keeps the line bound" )
    {
        // The sample is full at maxLines: the unread lookahead line must not turn the line
        // bound into a byte-budget stop, as recognize() checks the line bound first.
        source.lines.insert( source.lines.begin() + 1, QString( 5000, QLatin1Char( 'x' ) ) );
        DetectRequest request;
        request.policy.maxLines = 1;
        request.policy.maxDecodedBytes = 100;
        const auto sample = readDetectionSample( source.lines.size(), request, source.reader() );
        CHECK( sample.lines.size() == 1 );
        CHECK_FALSE( sample.stoppedByBudget );
        CHECK( sample.stoppedByLineLimit );
        const auto report = detectSourceFormat( sample, request.policy, registry, {} );
        CHECK( report.coverage.consideredLines == 1 );
        CHECK( report.coverage.stoppedBy == SampleStop::MaxLines );
    }
    SECTION( "A source that can no longer be read ends the sample without a bound" )
    {
        source.closed = true;
        const auto sample = readDetectionSample( source.lines.size(), DetectRequest{}, source.reader() );
        CHECK( sample.lines.isEmpty() );
        CHECK_FALSE( sample.stoppedByBudget );
        const auto report = detectSourceFormat( sample, RecognitionPolicy{}, registry, {} );
        CHECK( report.outcome == DetectionOutcome::EmptySample );
        CHECK( report.coverage.stoppedBy == SampleStop::None );
    }
}

TEST_CASE( "The detection payload names the winner and 1-based lines", "[data][F02]" )
{
    LogFormatRegistry registry;
    REQUIRE( registry.put( jsonProfile(), std::nullopt ).value );
    FakeSource source;
    for ( int i = 0; i < 20; ++i )
        source.lines.push_back( QStringLiteral( R"({"ts":"%1"})" ).arg( i ) );
    source.lines.push_back( QStringLiteral( "plain" ) );
    DetectRequest request;
    const auto sample = readDetectionSample( source.lines.size(), request, source.reader() );
    const auto report = detectSourceFormat( sample, request.policy, registry, QStringLiteral( "a.jsonl" ) );
    const auto payload = detectionReportMap( report );

    CHECK( payload.value( "outcome" ) == "detected" );
    const auto selected = payload.value( "selected" ).toMap();
    CHECK( selected.value( "id" ) == Id );
    CHECK( selected.value( "revision" ) == "1" );
    CHECK( selected.value( "name" ) == "JSON lines" );
    const auto candidates = payload.value( "candidates" ).toList();
    REQUIRE( candidates.size() == 1 );
    const auto winner = candidates.front().toMap();
    CHECK( winner.value( "evaluated" ).toBool() );
    CHECK( winner.value( "matched" ).toInt() == 20 );
    CHECK( winner.value( "failed" ).toInt() == 1 );
    CHECK( winner.value( "matchBasisPoints" ).toUInt() == 9523 );
    CHECK( winner.value( "matchedLines" ).toList().front().toULongLong() == 1 );
    const auto failed = winner.value( "failedLines" ).toList();
    REQUIRE( failed.size() == 1 );
    CHECK( failed.front().toMap().value( "line" ).toULongLong() == 21 );
    CHECK( failed.front().toMap().value( "reason" ) == "not_json_object" );
    const auto coverage = payload.value( "coverage" ).toMap();
    CHECK( coverage.value( "consideredLines" ).toInt() == 21 );
    CHECK( coverage.value( "stoppedBy" ) == "none" );
    // The payload is plain JSON: it survives the transport unchanged.
    const auto json = QJsonDocument::fromVariant( payload ).toJson( QJsonDocument::Compact );
    CHECK( QJsonDocument::fromJson( json ).toVariant().toMap().value( "outcome" ) == "detected" );
}

TEST_CASE( "A source's format choice is pinned, stored and validated", "[data][F02]" )
{
    LogFormatRegistry registry;
    REQUIRE( registry.put( jsonProfile(), std::nullopt ).value );
    REQUIRE( registry.put( jsonProfile( QStringLiteral( "v2" ) ), quint64{ 1 } ).value );

    std::optional<SourceFormatChoice> choice;
    REQUIRE( resolveSourceFormatChoice( registry, { { "id", Id } }, &choice ).ok );
    REQUIRE( choice );
    CHECK( *choice == SourceFormatChoice{ Id, 2 } ); // the latest when no revision is given
    REQUIRE( resolveSourceFormatChoice( registry, { { "id", Id }, { "revision", "1" } }, &choice ).ok );
    CHECK( *choice == SourceFormatChoice{ Id, 1 } );

    const auto unchanged = choice;
    CHECK( reason( resolveSourceFormatChoice( registry, { { "id", QStringLiteral( "missing" ) } }, &choice ) )
           == "unknown_format@id" );
    CHECK( reason( resolveSourceFormatChoice( registry, { { "id", Id }, { "revision", "3" } }, &choice ) )
           == "unknown_revision@revision" );
    CHECK( reason( resolveSourceFormatChoice( registry, { { "id", Id }, { "revision", 1 } }, &choice ) )
           == "invalid_request@revision" );
    CHECK( reason( resolveSourceFormatChoice( registry, {}, &choice ) ) == "invalid_request@id" );
    CHECK( reason( resolveSourceFormatChoice( registry, { { "clear", false } }, &choice ) )
           == "invalid_request@clear" );
    CHECK( reason( resolveSourceFormatChoice( registry, { { "clear", true }, { "id", Id } }, &choice ) )
           == "invalid_request@clear" );
    CHECK( reason( resolveSourceFormatChoice( registry, { { "name", "x" } }, &choice ) )
           == "invalid_request@name" );
    CHECK( choice == unchanged ); // a refused request leaves the choice alone
    REQUIRE( resolveSourceFormatChoice( registry, { { "clear", true } }, &choice ).ok );
    CHECK_FALSE( choice );

    // The view-context form round-trips; anything damaged is no choice at all.
    const SourceFormatChoice stored{ Id, 2 };
    CHECK( decodeSourceFormatChoice( encodeSourceFormatChoice( stored ) ) == stored );
    const auto json = QJsonDocument::fromVariant( encodeSourceFormatChoice( stored ) ).toJson();
    CHECK( decodeSourceFormatChoice( QJsonDocument::fromJson( json ).toVariant() ) == stored );
    CHECK_FALSE( decodeSourceFormatChoice( QVariant() ) );
    CHECK_FALSE( decodeSourceFormatChoice( QStringLiteral( "x" ) ) );
    CHECK_FALSE( decodeSourceFormatChoice( QVariantMap{ { "id", Id }, { "revision", "0" } } ) );
    CHECK_FALSE( decodeSourceFormatChoice( QVariantMap{ { "id", Id }, { "revision", 2 } } ) );
    CHECK_FALSE( decodeSourceFormatChoice( QVariantMap{ { "id", "" }, { "revision", "2" } } ) );
    CHECK_FALSE( decodeSourceFormatChoice(
        QVariantMap{ { "id", QString( 129, QLatin1Char( 'a' ) ) }, { "revision", "2" } } ) );
    CHECK_FALSE( decodeSourceFormatChoice(
        QVariantMap{ { "id", Id }, { "revision", "2" }, { "extra", true } } ) );

    // The reported choice: null without one; a revision gone from the registry stays chosen.
    CHECK( sourceFormatMap( registry, std::nullopt ).userType() == QMetaType::Nullptr );
    CHECK( QJsonValue::fromVariant( sourceFormatMap( registry, std::nullopt ) ).isNull() );
    const auto current = sourceFormatMap( registry, SourceFormatChoice{ Id, 1 } ).toMap();
    CHECK( current.value( "revision" ) == "1" );
    CHECK( current.value( "available" ).toBool() );
    CHECK( current.value( "name" ) == "JSON lines" );
    CHECK( current.value( "latestRevision" ) == "2" );
    const auto gone = sourceFormatMap( registry, SourceFormatChoice{ Id, 9 } ).toMap();
    CHECK_FALSE( gone.value( "available" ).toBool() );
    CHECK( gone.value( "name" ) == "JSON lines" );
    const auto foreign = sourceFormatMap( registry, SourceFormatChoice{ QStringLiteral( "other" ), 1 } ).toMap();
    CHECK_FALSE( foreign.value( "available" ).toBool() );
    CHECK_FALSE( foreign.contains( "name" ) );
    CHECK_FALSE( foreign.contains( "latestRevision" ) );
}
