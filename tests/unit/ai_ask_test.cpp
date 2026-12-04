// #261 Ask AI: scope reading, redaction before send, size cap, citations, history and the service.
#include <catch2/catch.hpp>

#include <QElapsedTimer>
#include <QEventLoop>
#include <QSettings>
#include <QTemporaryDir>
#include <QTimer>

#include <algorithm>

#include "aiask.h"
#include "aifakeprovider.h"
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

std::vector<QString> fileLines( int count )
{
    std::vector<QString> lines;
    for ( int i = 1; i <= count; ++i ) {
        lines.push_back( QStringLiteral( "line %1 from 10.0.0.%1" ).arg( i ) );
    }
    return lines;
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

QString redact( const QString& text )
{
    return Redactor( defaultRedactionRules() ).apply( text, nullptr );
}
} // namespace

TEST_CASE( "ai ask reads the ranges of a scope up to a byte budget", "[ai]" )
{
    const auto lines = fileLines( 2000 );
    auto scope = readScope( scope::Selection, { { 2, 4 }, { 9, 9 } }, readerOf( lines ), 1 << 20 );
    REQUIRE( scope.lines.size() == 4 );
    CHECK( scope.totalLines == 4 );
    CHECK( scope.lines[ 0 ].lineNumber == 3 );
    CHECK( scope.lines[ 0 ].text == lines[ 2 ] );
    CHECK( scope.lines[ 3 ].lineNumber == 10 );

    scope = readScope( scope::Tab, { { 0, 1999 } }, readerOf( lines ), 100 );
    CHECK( scope.totalLines == 2000 );
    CHECK( scope.lines.size() < 10 );
    CHECK( scope.lines.front().lineNumber == 1 );

    scope = readScope( scope::Tab, {}, readerOf( lines ), 100 );
    CHECK( scope.lines.empty() );
    CHECK( scope.totalLines == 0 );

    // Huge lines are read a few at a time: what is read never goes far past the budget, because
    // every read is sized from the longest line seen so far.
    const std::vector<QString> huge( 512, QString( 100 * 1024, QLatin1Char( 'x' ) ) );
    std::vector<quint64> requested;
    const auto hugeReader = readerOf( huge );
    const auto counting = [ & ]( quint64 first, quint64 count, qint64 budget ) {
        requested.push_back( count );
        return hugeReader( first, count, budget );
    };
    scope = readScope( scope::Tab, { { 0, 511 } }, counting, 400 * 1024 );
    CHECK( scope.lines.size() == 3 ); // the fourth line crosses the budget
    quint64 readLines = 0;
    for ( const auto count : requested ) {
        readLines += count;
    }
    CHECK( readLines <= 5 );
    CHECK( requested.front() == 1 );

    // Short lines still go in full chunks.
    requested.clear();
    const auto manyReader = readerOf( fileLines( 2000 ) );
    const auto countingMany = [ & ]( quint64 first, quint64 count, qint64 budget ) {
        requested.push_back( count );
        return manyReader( first, count, budget );
    };
    scope = readScope( scope::Tab, { { 0, 1999 } }, countingMany, 1 << 20 );
    CHECK( scope.lines.size() == 2000 );
    CHECK( requested.size() < 10 );
    // A reader that sizes reads from the line index (as the GUI's does) never materializes more
    // than the budget left, even when a short first line is followed by huge ones.
    std::vector<QString> mixed{ QStringLiteral( "short" ) };
    mixed.insert( mixed.end(), 511, QString( 100 * 1024, QLatin1Char( 'y' ) ) );
    qint64 materialized = 0;
    const auto indexed = [ & ]( quint64 first, quint64 count, qint64 budget ) {
        std::vector<QString> result;
        qint64 used = 0;
        for ( auto i = first; i < first + count && i < mixed.size(); ++i ) {
            const auto size = static_cast<qint64>( mixed[ i ].size() ) + 1;
            if ( used + size > budget ) {
                break;
            }
            used += size;
            result.push_back( mixed[ i ] );
        }
        materialized += used;
        return result;
    };
    scope = readScope( scope::Tab, { { 0, 511 } }, indexed, 400 * 1024 );
    CHECK( scope.lines.size() == 4 );
    CHECK( materialized <= 400 * 1024 );
}

TEST_CASE( "ai ask redaction rules", "[ai]" )
{
    CHECK( redact( "connect 192.168.1.20:5060 failed" ) == "connect <IP>:5060 failed" );
    CHECK( redact( "mac 00:1A:2b:3C:4d:5E up" ) == "mac <MAC> up" );
    CHECK( redact( "addr fe80::1ff:fe23:4567:890a" ) == "addr <IPV6>" );
    CHECK( redact( "bind ::1 port 80" ) == "bind <IPV6> port 80" );
    CHECK( redact( "peer=::abcd:1," ) == "peer=<IPV6>," );
    CHECK( redact( "mapped ::ffff:10.0.0.1 ok" ) == "mapped <IPV6> ok" );
    CHECK( redact( "in Foo::bar() and std::map" ) == "in Foo::bar() and std::map" );
    CHECK( redact( "full 2001:0db8:85a3:0000:0000:8a2e:0370:7334 x" ) == "full <IPV6> x" );
    CHECK( redact( "tail 2001:db8:0:0:0:ffff:192.0.2.1 x" ) == "tail <IPV6> x" );
    CHECK( redact( "tail 2001:db8::192.0.2.1 x" ) == "tail <IPV6> x" );
    CHECK( redact( "at fe80::1." ) == "at <IPV6>." );
    CHECK( redact( "net 2001:db8:1:2:3:4:5:: up" ) == "net <IPV6> up" );
    CHECK( redact( "net 2001:db8:: up" ) == "net <IPV6> up" );
    CHECK( redact( "IMEI 356938035643809" ) == "IMEI <IMEI>" );
    CHECK( redact( "ICCID 8944501234567890123" ) == "ICCID <ICCID>" );
    CHECK( redact( "call +972 54-123-4567 now" ) == "call <PHONE> now" );
    CHECK( redact( "mail john.doe@example.com" ) == "mail <EMAIL>" );
    CHECK( redact( "password=hunter2, user=bob" ) == "password=<SECRET>, user=bob" );
    CHECK( redact( R"(password="correct horse battery staple" user=bob)" )
           == "password=<SECRET> user=bob" );
    CHECK( redact( "token: 'a b c' next" ) == "token: <SECRET> next" );
    // Kept out of the CHECK macro: MSVC 2022 mis-tokenizes a raw string holding \" or \'
    // inside a macro argument (C2017).
    const QString escapedDouble = R"(password="correct \"horse\" battery" next)";
    const QString escapedSingle = R"(token='it\'s secret' next)";
    CHECK( redact( escapedDouble ) == "password=<SECRET> next" );
    CHECK( redact( escapedSingle ) == "token=<SECRET> next" );
    CHECK( redact( R"({"password": "a b", "user": "bob"})" )
           == R"({"password": <SECRET>, "user": "bob"})" );
    CHECK( redact( R"({"token":"abc"})" ) == R"({"token":<SECRET>})" );
    CHECK( redact( "Authorization: Bearer abc.def-ghi" ) == "Authorization: <SECRET>" );
    // An unquoted authorization value runs to the end of the line: every parameter is secret.
    CHECK( redact( "Authorization: Basic dXNlcjpwYXNz next" ) == "Authorization: <SECRET>" );
    const QString digestAuth
        = R"(GET / Authorization: Digest username="alice", nonce="n0nce", response="abcdef")";
    CHECK( redact( digestAuth ) == "GET / Authorization: <SECRET>" );
    CHECK( redact( R"({"authorization": "Digest a=1, b=2", "user": "bob"})" )
           == R"({"authorization": <SECRET>, "user": "bob"})" );
    CHECK( redact( "Proxy-Authorization: Negotiate YIIF next" ) == "Proxy-Authorization: <SECRET>" );
    // Six groups of an IPv6 address are not a MAC: the whole address is redacted.
    CHECK( redact( "route fd00:aaaa:12:34:56:78:9a:bc up" ) == "route <IPV6> up" );
    CHECK( redact( "mac 00-1a-2b-3c-4d-5e, next" ) == "mac <MAC>, next" );
    // A MAC right after a label is still a MAC.
    CHECK( redact( "MAC:00:1a:2b:3c:4d:5e up" ) == "MAC:<MAC> up" );
    CHECK( redact( "MAC:00-1a-2b-3c-4d-5e up" ) == "MAC:<MAC> up" );
    // An address right before a MAC stays whole, and a hex dump is not a MAC.
    CHECK( redact( "peer=10.20.30.40:00:1a:2b:3c:4d:5e" ) == "peer=<IP>:<MAC>" );
    CHECK( redact( "dump de:ad:be:ef:00:01:02 end" ) == "dump de:ad:be:ef:00:01:02 end" );
    CHECK( redact( "auth=Basic dXNlcjpwYXNz next" ) == "auth=<SECRET> next" );
    CHECK( redact( "header Bearer abc.def-ghi" ) == "header Bearer <SECRET>" );
    CHECK( redact( "call +1 (555) 123-4567 now" ) == "call <PHONE> now" );
    CHECK( redact( "call +44 20 7946 0958 now" ) == "call <PHONE> now" );
    // National forms too; dates and plain numbers stay.
    CHECK( redact( "call (555) 123-4567 now" ) == "call <PHONE> now" );
    CHECK( redact( "call 555-123-4567 now" ) == "call <PHONE> now" );
    CHECK( redact( "on 2026-12-03 id 5551234567890 v1.2-345-6789x" )
           == "on 2026-12-03 id 5551234567890 v1.2-345-6789x" );
    // Compound secret field names (OAuth and API logs).
    CHECK( redact( R"(access_token="abc.def" refresh_token=xyz)" )
           == "access_token=<SECRET> refresh_token=<SECRET>" );
    CHECK( redact( "client_secret: s3cr3t, x-api-key=k1" )
           == "client_secret: <SECRET>, x-api-key=<SECRET>" );
    CHECK( redact( "author: Bob" ) == "author: Bob" );
    // Ordinary log content stays.
    CHECK( redact( "22:58:01.123 RSSI -71 dBm len 1500" ) == "22:58:01.123 RSSI -71 dBm len 1500" );
    CHECK( redact( "version 1.2.3" ) == "version 1.2.3" );

    QMap<QString, int> counts;
    Redactor( defaultRedactionRules() ).apply( "1.1.1.1 and 2.2.2.2", &counts );
    CHECK( counts.value( "ipv4" ) == 2 );

    auto rules = defaultRedactionRules();
    for ( auto& rule : rules ) {
        rule.enabled = rule.name != "ipv4";
    }
    rules.push_back( { "custom 1", "(", "<X>", true } );
    const Redactor partial( rules );
    CHECK( partial.apply( "10.0.0.1", nullptr ) == "10.0.0.1" );
    CHECK( partial.invalidRules() == QStringList{ "custom 1" } );
}

TEST_CASE( "ai ask preview is exactly what is sent, redacted and capped", "[ai]" )
{
    const auto lines = fileLines( 50 );
    const auto scope = readScope( scope::Tab, { { 0, 49 } }, readerOf( lines ), 1 << 20 );
    AskSettings settings;
    auto preview = buildPreview( scope, "  why?  ", settings );
    CHECK( preview.question == "why?" );
    CHECK_FALSE( preview.partial );
    CHECK( preview.sentLines.size() == 50 );
    CHECK( preview.text.startsWith( "L1: line 1 from <IP>\n" ) );
    CHECK_FALSE( preview.text.contains( "10.0.0." ) );
    CHECK( preview.redactions.value( "ipv4" ) == 50 );
    CHECK( preview.bytes == preview.text.toUtf8().size() );

    settings.maxSendBytes = AskSettings::MinMaxSendBytes;
    preview = buildPreview( scope, "why?", settings );
    CHECK( preview.partial );
    CHECK( preview.bytes <= AskSettings::MinMaxSendBytes );
    CHECK( preview.sentLines.size() < 50 );
    CHECK( preview.partialNote.contains( "of 50" ) );

    const auto request = askRequest( preview );
    REQUIRE( request.messages.size() == 1 );
    CHECK( request.messages[ 0 ].text.contains( preview.text ) );
    CHECK( request.messages[ 0 ].text.contains( "(partial)" ) );
    CHECK( request.messages[ 0 ].text.endsWith( "Question: why?" ) );
    CHECK( request.system.contains( "[L42]" ) );

    // The digest names exactly this text of this scope.
    CHECK( preview.digest.size() == 64 );
    CHECK( buildPreview( scope, "other question", settings ).digest == preview.digest );
    auto changed = scope;
    changed.lines[ 0 ].text = "something else";
    CHECK( buildPreview( changed, "why?", settings ).digest != preview.digest );
    auto noIpRule = settings;
    noIpRule.redactionRules.erase(
        std::remove_if( noIpRule.redactionRules.begin(), noIpRule.redactionRules.end(),
                        []( const RedactionRule& rule ) { return rule.name == "ipv4"; } ),
        noIpRule.redactionRules.end() );
    CHECK( buildPreview( scope, "why?", noIpRule ).digest != preview.digest );
    // The tab context the request carries is part of the digest too.
    auto renamed = scope;
    renamed.tabName = "renamed";
    CHECK( buildPreview( renamed, "why?", settings ).digest != preview.digest );
    // The tab name is sent as context, so it is redacted like the lines.
    auto personal = scope;
    personal.tabName = "alice@example.com 10.1.2.3.log";
    const auto named = buildPreview( personal, "why?", settings );
    CHECK( named.tabName == "<EMAIL> <IP>.log" );
    CHECK( named.redactions.value( "email" ) == 1 );
    CHECK_FALSE( askRequest( named ).messages[ 0 ].text.contains( "alice" ) );
    // A preview approved for one destination is not valid for another.
    CHECK( buildPreview( scope, "why?", settings, "local|http://127.0.0.1:8000|openai|qwen3" ).digest
           != buildPreview( scope, "why?", settings, "cloud|https://api.anthropic.com|anthropic|m" )
                  .digest );

    // The cap applies after redaction: a long secret that shrinks to <SECRET> still fits.
    const std::vector<QString> secretLine{ "password=" + QString( 3000, QLatin1Char( 'x' ) ) };
    AskSettings small;
    small.maxSendBytes = AskSettings::MinMaxSendBytes;
    const auto secretPreview = buildPreview(
        readScope( scope::Tab, { { 0, 0 } }, readerOf( secretLine ),
                   readBudgetFor( small.maxSendBytes ) ),
        "why?", small );
    CHECK( secretPreview.sentLines.size() == 1 );
    CHECK( secretPreview.text == "L1: password=<SECRET>\n" );
    CHECK( readBudgetFor( small.maxSendBytes ) > small.maxSendBytes );

    // A search that stopped at its match limit makes the scope partial, says so to the user and
    // to the model, and is part of the digest.
    auto limited = scope;
    limited.scopeLimited = true;
    const auto limitedPreview = buildPreview( limited, "why?", AskSettings{} );
    CHECK( limitedPreview.partial );
    CHECK( limitedPreview.partialNote.contains( "match limit" ) );
    CHECK( askRequest( limitedPreview ).messages[ 0 ].text.contains( "match limit" ) );
    CHECK( limitedPreview.digest != buildPreview( scope, "why?", AskSettings{} ).digest );
    CHECK( previewToVariantMap( limitedPreview, false ).value( "scopeLimited" ).toBool() );

    const auto map = previewToVariantMap( preview, false );
    CHECK_FALSE( map.contains( "text" ) );
    CHECK( map.value( "partial" ).toBool() );
    CHECK( previewToVariantMap( preview, true ).value( "text" ).toString() == preview.text );
}

TEST_CASE( "ai ask finds cited lines and links them", "[ai]" )
{
    const std::vector<quint64> sent{ 3, 4, 5, 9 };
    CHECK( citedLines( "See [L4] and [L3-L5], also [L9]; [L100] was not sent.", sent )
           == std::vector<quint64>{ 3, 4, 5, 9 } );
    CHECK( citedLines( "Range [L8 - L10]", sent ) == std::vector<quint64>{ 9 } );
    CHECK( citedLines( "No citations, L4 alone does not count.", sent ).empty() );

    const auto html = answerHtml( "<b>x</b> at [L4]\nnext [L100]", sent );
    CHECK( html.contains( "&lt;b&gt;x&lt;/b&gt;" ) );
    CHECK( html.contains( "<a href=\"cilogg-line:4\">[L4]</a>" ) );
    CHECK( html.contains( "[L100]" ) );
    CHECK_FALSE( html.contains( "cilogg-line:100" ) );
    CHECK( html.contains( "<br>" ) );
}

TEST_CASE( "ai ask history persists and keeps never-send tabs", "[ai]" )
{
    QTemporaryDir dir;
    QSettings storage( dir.filePath( "session.ini" ), QSettings::IniFormat );
    AiHistory history;
    for ( int i = 0; i < AiHistory::MaxEntries + 5; ++i ) {
        HistoryEntry entry;
        entry.id = QString::number( i );
        entry.state = i == 0 ? "running" : "completed";
        entry.question = "q";
        entry.answer = QString( AiHistory::MaxAnswerChars + 10, QLatin1Char( 'a' ) );
        entry.citedLines = { 1, 2 };
        entry.sourceId = "source-" + QString::number( i );
        entry.sourceGeneration = static_cast<quint64>( i ) + 7;
        entry.partial = true;
        entry.partialNote = "cut at the match limit";
        history.put( entry );
    }
    CHECK( history.entries().size() == AiHistory::MaxEntries );
    CHECK( history.entries().front().id == QString::number( AiHistory::MaxEntries + 4 ) );
    CHECK( history.entries().front().answer.size() == AiHistory::MaxAnswerChars );
    history.setNeverSend( "C:/logs/private.log", true );
    history.saveToStorage( storage );

    AiHistory loaded;
    loaded.retrieveFromStorage( storage );
    REQUIRE( loaded.entries().size() == AiHistory::MaxEntries );
    const auto* entry = loaded.find( "10" );
    REQUIRE( entry );
    CHECK( entry->citedLines == std::vector<quint64>{ 1, 2 } );
    // The source load the citations belong to is kept, so a reloaded log is noticed later.
    CHECK( entry->sourceId == "source-10" );
    CHECK( entry->sourceGeneration == 17 );
    CHECK( entry->partial );
    CHECK( entry->partialNote == "cut at the match limit" );
    CHECK( loaded.isNeverSend( "C:/logs/private.log" ) );
    CHECK_FALSE( loaded.isNeverSend( "C:/logs/other.log" ) );
}

TEST_CASE( "ai service sends only through a configured provider and records the answer",
           "[ai]" )
{
    auto& service = AiService::instance();
    service.setProviderOverride( nullptr );
    const auto lines = fileLines( 5 );
    const auto preview
        = buildPreview( readScope( scope::Tab, { { 0, 4 } }, readerOf( lines ), 1 << 20 ),
                        "What happened?", AskSettings{} );

    if ( !service.isEnabled() ) {
        QString error;
        CHECK( service.startAsk( preview, &error ).isEmpty() );
        CHECK( error == "ai_disabled" );
    }

    auto fake = std::make_shared<FakeAiProvider>();
    ChatResult answer;
    answer.ok = true;
    answer.text = "Line [L2] shows it; see also [L4-L5] and [L99].";
    fake->queueChat( answer );
    service.setProviderOverride( fake );
    REQUIRE( service.isEnabled() );

    QString error;
    const auto id = service.startAsk( preview, &error );
    REQUIRE_FALSE( id.isEmpty() );
    CHECK( service.history().find( id )->state == "running" );
    REQUIRE( waitFor( [ & ] { return service.history().find( id )->state != "running"; } ) );
    const auto* entry = service.history().find( id );
    CHECK( entry->state == "completed" );
    CHECK( entry->citedLines == std::vector<quint64>{ 2, 4, 5 } );
    CHECK( entry->sentLineCount == 5 );
    REQUIRE( fake->chatRequests().size() == 1 );
    const auto sent = fake->chatRequests()[ 0 ].messages[ 0 ].text;
    CHECK( sent.contains( "<IP>" ) );
    CHECK_FALSE( sent.contains( "10.0.0.1" ) );

    // Cancel while running.
    const auto running = service.startAsk( preview, &error );
    REQUIRE( service.isRunning( running ) );
    CHECK( service.cancel( running ) );
    CHECK( service.history().find( running )->state == "cancelled" );
    CHECK_FALSE( service.cancel( running ) );

    // A failure is stored with its reason.
    ChatResult overloaded;
    overloaded.error = "HTTP 500: overloaded";
    fake->queueChat( overloaded );
    const auto failed = service.startAsk( preview, &error );
    REQUIRE( waitFor( [ & ] { return !service.isRunning( failed ); } ) );
    CHECK( service.history().find( failed )->state == "failed" );
    CHECK( service.history().find( failed )->error == "HTTP 500: overloaded" );

    // While Preferences writes a key, an ask waits: it never builds a provider with the old key.
    {
        struct CountingStore final : AiKeyStore {
            int reads = 0;
            void read( const QString&, ReadDone done ) override
            {
                ++reads;
                done( QByteArray( "new-key" ), {} );
            }
            void write( const QString&, const QByteArray&, Done done ) override
            {
                done( {} );
            }
            void remove( const QString&, Done done ) override
            {
                done( {} );
            }
        };
        auto& configuration = AiConfiguration::isInitialized() ? AiConfiguration::get()
                                                               : AiConfiguration::getSynced();
        const auto savedSettings = configuration.settings();
        ProviderSettings local;
        local.kind = ProviderKind::LocalEndpoint;
        local.localBaseUrl = QStringLiteral( "http://127.0.0.1:1" ); // nothing listens
        local.localModel = QStringLiteral( "m" );
        local.timeoutSeconds = ProviderSettings::MinTimeoutSeconds;
        configuration.setSettings( local );
        service.setProviderOverride( nullptr );
        auto store = std::make_unique<CountingStore>();
        auto* counting = store.get();
        service.setKeyStore( std::move( store ) );

        service.beginKeyUpdate();
        const auto waiting = service.startAsk( preview, &error );
        REQUIRE_FALSE( waiting.isEmpty() );
        waitFor( [] { return false; }, 50 );
        CHECK( counting->reads == 0 );
        CHECK( service.isRunning( waiting ) );
        service.endKeyUpdate( AiKeyStore::slotFor( local, ProviderKind::LocalEndpoint ) );
        CHECK( counting->reads == 1 );
        REQUIRE( waitFor( [ & ] { return !service.isRunning( waiting ); }, 15000 ) );
        CHECK( service.history().find( waiting )->state == "failed" ); // nothing listens there

        // A failed write releases the waiting ask with an error and blocks later asks until a
        // key is stored: the old key is never sent with the new settings.
        const auto slot = AiKeyStore::slotFor( local, ProviderKind::LocalEndpoint );
        service.beginKeyUpdate();
        const auto blocked = service.startAsk( preview, &error );
        service.endKeyUpdate( slot, QStringLiteral( "denied" ) );
        REQUIRE( waitFor( [ & ] { return !service.isRunning( blocked ); } ) );
        CHECK( service.history().find( blocked )->error.contains( "not stored" ) );
        const auto later = service.startAsk( preview, &error );
        REQUIRE( waitFor( [ & ] { return !service.isRunning( later ); } ) );
        CHECK( service.history().find( later )->error.contains( "not stored" ) );
        CHECK( counting->reads == 1 );
        service.beginKeyUpdate();
        service.endKeyUpdate( slot );
        const auto unblocked = service.startAsk( preview, &error );
        waitFor( [] { return false; }, 50 );
        CHECK( counting->reads == 2 );
        service.cancel( unblocked );

        // An ask that waited for a key is not sent when the destination changed meanwhile.
        service.beginKeyUpdate();
        const auto moved = service.startAsk( preview, &error );
        auto elsewhere = local;
        elsewhere.localModel = QStringLiteral( "another-model" );
        configuration.setSettings( elsewhere );
        service.endKeyUpdate( AiKeyStore::slotFor( elsewhere, ProviderKind::LocalEndpoint ) );
        REQUIRE( waitFor( [ & ] { return !service.isRunning( moved ); } ) );
        CHECK( service.history().find( moved )->error.contains( "changed after the preview" ) );

        // An ask that waited for a key is not sent when its tab was marked "never send" meanwhile.
        configuration.setSettings( local );
        auto privatePreview = preview;
        privatePreview.sourcePath = QStringLiteral( "C:/logs/queued-private.log" );
        service.beginKeyUpdate();
        const auto queued = service.startAsk( privatePreview, &error );
        REQUIRE_FALSE( queued.isEmpty() );
        service.history().setNeverSend( privatePreview.sourcePath, true );
        service.endKeyUpdate( AiKeyStore::slotFor( local, ProviderKind::LocalEndpoint ) );
        REQUIRE( waitFor( [ & ] { return !service.isRunning( queued ); } ) );
        CHECK( service.history().find( queued )->error.contains( "never send" ) );
        service.history().setNeverSend( privatePreview.sourcePath, false );

        // A key read that finishes after a key rotation started is not used: the ask waits for
        // the write and reads the new key.
        struct DeferredReads final : AiKeyStore {
            std::vector<ReadDone> reads;
            void read( const QString&, ReadDone done ) override
            {
                reads.push_back( std::move( done ) );
            }
            void write( const QString&, const QByteArray&, Done done ) override
            {
                done( {} );
            }
            void remove( const QString&, Done done ) override
            {
                done( {} );
            }
        };
        configuration.setSettings( local );
        auto deferred = std::make_unique<DeferredReads>();
        auto* pending = deferred.get();
        service.setKeyStore( std::move( deferred ) );
        const auto rotating = service.startAsk( preview, &error );
        REQUIRE( pending->reads.size() == 1 );
        service.beginKeyUpdate();
        pending->reads[ 0 ]( QByteArray( "old-key" ), {} );
        CHECK( pending->reads.size() == 1 ); // waits for the write, the old key is not used
        CHECK( service.isRunning( rotating ) );
        service.endKeyUpdate( AiKeyStore::slotFor( local, ProviderKind::LocalEndpoint ) );
        CHECK( pending->reads.size() == 2 ); // reads the new key
        service.cancel( rotating );

        configuration.setSettings( savedSettings );
        service.setKeyStore( std::make_unique<MemoryAiKeyStore>() );
        service.reloadSettings();
        service.setProviderOverride( fake );
    }

    AskPreview empty = preview;
    empty.sentLines.clear();
    CHECK( service.startAsk( empty, &error ).isEmpty() );
    CHECK( error == "empty_scope" );

    service.setProviderOverride( nullptr );
}
