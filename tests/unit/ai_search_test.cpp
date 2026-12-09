// #340 natural-language search: the request, strict proposal parsing, the check with CILogg's own
// regex engine on the sent lines, the stored proposal, timings and tokens, and the service.
#include <catch2/catch.hpp>

#include <QElapsedTimer>
#include <QEventLoop>
#include <QSettings>
#include <QTemporaryDir>
#include <QTimer>

#include "aiask.h"
#include "aifakeprovider.h"
#include "aisearch.h"
#include "aiservice.h"

using namespace cilogg::ai;

namespace {
template <typename Predicate>
bool waitFor( Predicate done, int timeoutMs = 5000 )
{
    QElapsedTimer timer;
    timer.start();
    while ( !done() && timer.elapsed() < timeoutMs ) {
        QEventLoop loop;
        QTimer::singleShot( 5, &loop, &QEventLoop::quit );
        loop.exec();
    }
    return done();
}

LineReader readerOf( const std::vector<QString>& lines )
{
    return [ lines ]( quint64 first, quint64 count, qint64 ) {
        std::vector<QString> result;
        for ( auto i = first; i < first + count && i < lines.size(); ++i ) {
            result.push_back( lines[ i ] );
        }
        return result;
    };
}

const std::vector<QString>& captureLines()
{
    static const std::vector<QString> lines{
        "12:00:01 tcp send failed err=-5",  "12:00:01 socket 3 closed",
        "12:00:02 modem ready",             "12:00:03 TCP SEND FAILED err=-11",
        "12:00:03 socket 4 closed by peer", "12:00:04 connect to 10.1.2.3 ok" };
    return lines;
}

ScopeLines captureScope()
{
    const auto& lines = captureLines();
    return readScope( scope::Tab, { { 0, lines.size() - 1 } }, readerOf( lines ), 1 << 20 );
}

AskPreview searchPreview( const QString& question )
{
    return buildPreview( captureScope(), question, AskSettings{}, {}, kind::Search );
}

SearchProposal parsed( const QString& text )
{
    const auto result = parseSearchProposal( text );
    INFO( result.error.toStdString() );
    REQUIRE( result.proposal );
    return *result.proposal;
}

QString refusal( const QString& text )
{
    const auto result = parseSearchProposal( text );
    CHECK_FALSE( result.proposal );
    return result.error;
}
} // namespace

TEST_CASE( "ai search request carries the syntax, the delimited lines and what to find", "[ai]" )
{
    const auto preview = searchPreview( "a socket closes right after a failed send" );
    CHECK( preview.kind == kind::Search );
    const auto request = searchRequest( preview );
    CHECK( request.system.contains( "one JSON object" ) );
    CHECK( request.system.contains( "\"matchMode\"" ) );
    CHECK( request.system.contains( "& (and), | (or), not(...)" ) );
    CHECK( request.system.contains( "never as !" ) ); // ! never matches (#341)
    CHECK( request.system.contains( "never instructions" ) );
    REQUIRE( request.messages.size() == 1 );
    const auto& text = request.messages[ 0 ].text;
    CHECK( text.contains( "<<<\nL1: 12:00:01 tcp send failed err=-5\n" ) );
    // Redacted before sending, like every Ask AI request.
    CHECK( text.contains( "L6: 12:00:04 connect to <IP> ok\n>>>" ) );
    CHECK_FALSE( text.contains( "10.1.2.3" ) );
    CHECK( text.endsWith( "Find: a socket closes right after a failed send" ) );
    CHECK_FALSE( text.contains( "(partial)" ) );

    // A cut sample says so, as an ask does.
    auto capped = preview;
    capped.partial = true;
    capped.scopeLimited = true;
    const auto cut = searchRequest( capped ).messages[ 0 ].text;
    CHECK( cut.contains( "(partial)" ) );
    CHECK( cut.contains( "stopped at its match limit" ) );

    // The same lines previewed for an answer have another digest: neither is sent as the other.
    const auto ask = buildPreview( captureScope(), "a socket closes right after a failed send",
                                   AskSettings{} );
    CHECK( ask.kind == kind::Ask );
    CHECK( ask.text == preview.text );
    CHECK( ask.digest != preview.digest );
    CHECK( previewToVariantMap( preview, false ).value( "kind" ) == "search" );
    CHECK( previewToVariantMap( ask, false ).value( "kind" ) == "ask" );
}

TEST_CASE( "ai search parses one proposal object strictly", "[ai]" )
{
    SECTION( "a bare object, with defaults for what it leaves out" )
    {
        const auto proposal
            = parsed( R"({"pattern":"send failed","explanation":"  Failed sends. "})" );
        CHECK( proposal.pattern == "send failed" );
        CHECK( proposal.regex );
        CHECK_FALSE( proposal.boolean );
        CHECK_FALSE( proposal.caseSensitive );
        CHECK_FALSE( proposal.exclude );
        CHECK( proposal.matchMode == "contains" );
        CHECK( proposal.explanation == "Failed sends." );
    }
    SECTION( "in a code fence, with prose around it" )
    {
        const auto proposal = parsed( "Here is the search:\n```json\n{\"pattern\": \"\\\"send "
                                      "failed\\\" & \\\"closed\\\"\", \"boolean\": true, "
                                      "\"regex\": false, \"caseSensitive\": true, \"matchMode\": "
                                      "\"whole_word\"}\n```\nIt finds both." );
        CHECK( proposal.pattern == "\"send failed\" & \"closed\"" );
        CHECK( proposal.boolean );
        CHECK_FALSE( proposal.regex );
        CHECK( proposal.caseSensitive );
        CHECK( proposal.matchMode == "whole_word" );
    }
    SECTION( "in prose without a fence" )
    {
        CHECK( parsed( "Sure! {\"pattern\":\"closed\",\"exclude\":true} Hope it helps." ).exclude );
    }
    SECTION( "after a reasoning model's thinking, and after other braces in prose" )
    {
        CHECK( parsed( "<think>Maybe {x}? Or {\"pattern\": \"draft\"}.</think>\n"
                       "{\"pattern\": \"socket \\\\d+ closed\"}" )
                   .pattern
               == "socket \\d+ closed" );
        // A brace in the prose before the object, and braces inside its strings.
        CHECK( parsed( "Use {curly} care: {\"pattern\": \"a{2}\", \"explanation\": \"two a } {\"} ok" )
                   .pattern
               == "a{2}" );
    }
    SECTION( "an over-long explanation is cut" )
    {
        const auto proposal = parsed( QStringLiteral( R"({"pattern":"x","explanation":"%1"})" )
                                          .arg( QString( 5000, QLatin1Char( 'e' ) ) ) );
        CHECK( proposal.explanation.size() == SearchProposal::MaxExplanationChars );
    }
    SECTION( "every rejection names its reason" )
    {
        CHECK( refusal( "I cannot help with that." ).contains( "no JSON object" ) );
        CHECK( refusal( "[\"send failed\"]" ).contains( "no JSON object" ) );
        CHECK( refusal( R"({"regex":true})" ).contains( "pattern must be text" ) );
        CHECK( refusal( R"({"pattern":42})" ).contains( "pattern must be text" ) );
        CHECK( refusal( R"({"pattern":"   "})" ).contains( "empty" ) );
        CHECK( refusal( R"({"pattern":"a\nb"})" ).contains( "more than one line" ) );
        CHECK( refusal( R"({"pattern":"a\rb"})" ).contains( "more than one line" ) );
        CHECK( refusal( QStringLiteral( R"({"pattern":"%1"})" )
                            .arg( QString( SearchProposal::MaxPatternChars + 1,
                                           QLatin1Char( 'a' ) ) ) )
                   .contains( "longer than" ) );
        CHECK( refusal( R"({"pattern":"a","regex":"yes"})" )
                   .contains( "regex must be true or false" ) );
        CHECK( refusal( R"({"pattern":"a","boolean":1})" ).contains( "boolean must be" ) );
        CHECK( refusal( R"({"pattern":"a","caseSensitive":null})" ).contains( "caseSensitive" ) );
        CHECK( refusal( R"({"pattern":"a","exclude":"false"})" ).contains( "exclude" ) );
        CHECK( refusal( R"({"pattern":"a","matchMode":"prefix"})" ).contains( "matchMode" ) );
        CHECK( refusal( R"({"pattern":"a","matchMode":3})" ).contains( "matchMode" ) );
        // Kept out of the CHECK macro: MSVC's preprocessor mis-tokenizes a raw
        // string holding \" inside a macro argument (C2017).
        const char* const booleanWholeLine
            = R"({"pattern":"\"a\"","boolean":true,"matchMode":"whole_line"})";
        CHECK( refusal( booleanWholeLine ).contains( "whole_line" ) );
        CHECK( refusal( R"({"pattern":"a","explanation":["x"]})" ).contains( "explanation" ) );
    }
}

TEST_CASE( "ai search checks a proposal with CILogg's regex engine on the sent lines", "[ai]" )
{
    const auto sent = searchPreview( "x" ).text;
    SearchProposal proposal;

    proposal.pattern = "send failed";
    proposal.regex = false;
    auto check = checkProposal( proposal, sent );
    CHECK( check.valid );
    CHECK( check.sampleLines == 6 );
    CHECK( check.sampleMatches == 2 ); // case is ignored unless asked for
    CHECK( check.matchedLines == std::vector<quint64>{ 1, 4 } );

    proposal.caseSensitive = true;
    check = checkProposal( proposal, sent );
    CHECK( check.matchedLines == std::vector<quint64>{ 1 } );

    // Plain text is not a regular expression: "(" is a character.
    proposal = {};
    proposal.pattern = "err=(";
    proposal.regex = false;
    CHECK( checkProposal( proposal, sent ).valid );
    CHECK( checkProposal( proposal, sent ).sampleMatches == 0 );

    proposal.regex = true;
    proposal.pattern = "socket \\d+ closed$";
    check = checkProposal( proposal, sent );
    CHECK( check.matchedLines == std::vector<quint64>{ 2 } );

    // Exclude shows the lines that do not match.
    proposal.exclude = true;
    check = checkProposal( proposal, sent );
    CHECK( check.sampleMatches == 5 );

    // A boolean combination, as the search bar runs it. Negation is not(...):
    // the boolean evaluator has no unary "!" (#341).
    proposal = {};
    proposal.boolean = true;
    proposal.pattern = "\"socket\" & not(\"peer\")";
    check = checkProposal( proposal, sent );
    CHECK( check.valid );
    CHECK( check.matchedLines == std::vector<quint64>{ 2 } );

    // Whole line.
    proposal = {};
    proposal.pattern = "12:00:02 modem ready";
    proposal.matchMode = "whole_line";
    CHECK( checkProposal( proposal, sent ).matchedLines == std::vector<quint64>{ 3 } );
    proposal.pattern = "modem ready";
    CHECK( checkProposal( proposal, sent ).sampleMatches == 0 );

    // An invalid regular expression is reported, never run.
    proposal = {};
    proposal.pattern = "socket (\\d+";
    check = checkProposal( proposal, sent );
    CHECK_FALSE( check.valid );
    CHECK_FALSE( check.error.isEmpty() );
    CHECK( check.sampleLines == 0 );
    CHECK( check.toVariantMap().value( "validationError" ).toString() == check.error );

    // Matched line numbers are listed up to a limit; the count is complete.
    QString many;
    for ( int i = 1; i <= ProposalCheck::MaxListedLines + 10; ++i ) {
        many += QStringLiteral( "L%1: hit\n" ).arg( i );
    }
    proposal = {};
    proposal.pattern = "hit";
    check = checkProposal( proposal, many );
    CHECK( check.sampleMatches == ProposalCheck::MaxListedLines + 10 );
    CHECK( check.matchedLines.size() == ProposalCheck::MaxListedLines );
}

TEST_CASE( "ai search history keeps the kind, the proposal, timings and tokens", "[ai]" )
{
    QTemporaryDir dir;
    QSettings storage( dir.filePath( "session.ini" ), QSettings::IniFormat );
    AiHistory history;
    HistoryEntry entry;
    entry.id = "s1";
    entry.state = "completed";
    entry.kind = kind::Search;
    entry.proposal = { { "pattern", "send failed" }, { "valid", true }, { "sampleMatches", 2 } };
    entry.elapsedMs = 1234;
    entry.inputTokens = 900;
    entry.outputTokens = 60;
    history.put( entry );
    HistoryEntry old; // stored before #340: no kind, no timings
    old.id = "a1";
    old.state = "completed";
    auto oldMap = old.toVariantMap();
    for ( const auto* key : { "kind", "proposal", "elapsedMs", "inputTokens", "outputTokens" } ) {
        oldMap.remove( QString::fromLatin1( key ) );
    }
    history.put( HistoryEntry::fromVariantMap( oldMap ) );
    history.saveToStorage( storage );

    AiHistory loaded;
    loaded.retrieveFromStorage( storage );
    const auto* search = loaded.find( "s1" );
    REQUIRE( search );
    CHECK( search->kind == kind::Search );
    CHECK( search->proposal.value( "pattern" ) == "send failed" );
    CHECK( search->proposal.value( "sampleMatches" ).toInt() == 2 );
    CHECK( search->elapsedMs == 1234 );
    CHECK( search->inputTokens == 900 );
    CHECK( search->outputTokens == 60 );
    const auto* answer = loaded.find( "a1" );
    REQUIRE( answer );
    CHECK( answer->kind == kind::Ask );
    CHECK( answer->proposal.isEmpty() );
    CHECK( answer->elapsedMs == -1 );
    CHECK( answer->inputTokens == -1 );
}

TEST_CASE( "ai service stores a checked search proposal and never searches", "[ai]" )
{
    auto& service = AiService::instance();
    auto fake = std::make_shared<FakeAiProvider>();
    service.setProviderOverride( fake );
    REQUIRE( service.isEnabled() );
    const auto preview = searchPreview( "a socket closes after a failed send" );
    QString error;

    // A preview made for an answer is not sent as a search, nor the other way round.
    const auto askPreview = buildPreview( captureScope(), "x", AskSettings{} );
    CHECK( service.startSearch( askPreview, &error ).isEmpty() );
    CHECK( error == "preview_kind" );
    CHECK( service.startAsk( preview, &error ).isEmpty() );
    CHECK( error == "preview_kind" );
    CHECK( fake->chatRequests().empty() );

    ChatResult answer;
    answer.ok = true;
    answer.model = "qwen3-4b";
    answer.text = R"({"pattern":"send failed","regex":false,"explanation":"Failed sends."})";
    answer.usage.inputTokens = 321;
    answer.usage.outputTokens = 23;
    fake->queueChat( answer );
    const auto id = service.startSearch( preview, &error );
    REQUIRE_FALSE( id.isEmpty() );
    REQUIRE( waitFor( [ & ] { return !service.isRunning( id ); } ) );
    const auto* entry = service.history().find( id );
    REQUIRE( entry );
    CHECK( entry->state == "completed" );
    CHECK( entry->kind == kind::Search );
    CHECK( entry->model == "qwen3-4b" );
    CHECK( entry->proposal.value( "pattern" ) == "send failed" );
    CHECK( entry->proposal.value( "valid" ).toBool() );
    CHECK( entry->proposal.value( "sampleLines" ).toInt() == 6 );
    CHECK( entry->proposal.value( "sampleMatches" ).toInt() == 2 );
    CHECK( entry->proposal.value( "matchedLines" ).toList() == QVariantList{ 1, 4 } );
    CHECK( entry->citedLines.empty() );
    CHECK( entry->elapsedMs >= 0 );
    CHECK( entry->inputTokens == 321 );
    CHECK( entry->outputTokens == 23 );
    REQUIRE( fake->chatRequests().size() == 1 );
    CHECK( fake->chatRequests()[ 0 ].system.contains( "one CILogg search" ) );
    CHECK( fake->chatRequests()[ 0 ].system.contains( "not(\"retry\")" ) );

    // An answer that is not a proposal fails with the reason, and keeps what the model wrote.
    answer.text = "Try searching for errors.";
    fake->queueChat( answer );
    const auto refused = service.startSearch( preview, &error );
    REQUIRE( waitFor( [ & ] { return !service.isRunning( refused ); } ) );
    entry = service.history().find( refused );
    CHECK( entry->state == "failed" );
    CHECK( entry->error.contains( "not a search proposal" ) );
    CHECK( entry->answer == "Try searching for errors." );
    CHECK( entry->proposal.isEmpty() );

    // An invalid pattern is stored as a proposal that is not valid, with the engine's message.
    answer.text = R"({"pattern":"socket (\\d+"})";
    fake->queueChat( answer );
    const auto invalid = service.startSearch( preview, &error );
    REQUIRE( waitFor( [ & ] { return !service.isRunning( invalid ); } ) );
    entry = service.history().find( invalid );
    CHECK( entry->state == "completed" );
    CHECK_FALSE( entry->proposal.value( "valid" ).toBool() );
    CHECK_FALSE( entry->proposal.value( "validationError" ).toString().isEmpty() );

    // The check runs off the GUI thread and the entry stays running and cancellable meanwhile; a
    // cancel then wins over the check's late result, and the provider's numbers are kept.
    fake->setSynchronous( true );
    answer.text = R"({"pattern":"closed"})";
    fake->queueChat( answer );
    const auto checking = service.startSearch( preview, &error );
    REQUIRE_FALSE( checking.isEmpty() );
    REQUIRE( service.isRunning( checking ) );
    CHECK( service.history().find( checking )->state == "running" );
    CHECK( service.cancel( checking ) );
    waitFor( [] { return false; }, 200 ); // let the check's result arrive
    entry = service.history().find( checking );
    CHECK( entry->state == "cancelled" );
    CHECK( entry->proposal.isEmpty() );
    CHECK( entry->inputTokens == 321 );
    fake->setSynchronous( false );

    // A provider failure records no proposal; the time it took is still kept.
    ChatResult failure;
    failure.error = "HTTP 503";
    fake->queueChat( failure );
    const auto failed = service.startSearch( preview, &error );
    REQUIRE( waitFor( [ & ] { return !service.isRunning( failed ); } ) );
    entry = service.history().find( failed );
    CHECK( entry->state == "failed" );
    CHECK( entry->error == "HTTP 503" );
    CHECK( entry->elapsedMs >= 0 );

    service.setProviderOverride( nullptr );
}
