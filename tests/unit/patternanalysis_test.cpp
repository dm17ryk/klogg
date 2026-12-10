// Workbench I01a (#364): message templates from raw log lines.

#include <catch2/catch.hpp>

#include <QElapsedTimer>
#include <QJsonArray>
#include <QJsonDocument>
#include <QStringList>

#include <cstdint>
#include <cstring>

#include "patternanalysis.h"

using namespace klogg::patterns;

namespace {

// Feeds the lines with line numbers 0, 1, 2, ...
PatternResult analyze( const QStringList& lines, PatternRequest request = {} )
{
    PatternAnalyzer analyzer( std::move( request ) );
    for ( qsizetype i = 0; i < lines.size(); ++i ) {
        analyzer.addLine( static_cast<std::int64_t>( i ), lines.at( i ) );
    }
    return analyzer.result();
}

const PatternRow* findRow( const std::vector<PatternRow>& rows, const QString& templateText )
{
    for ( const auto& row : rows ) {
        if ( row.templateText == templateText ) {
            return &row;
        }
    }
    return nullptr;
}

// Whether a raw line fits a template: same token count, and every token that is not a
// wildcard is the line's masked token.
bool fits( const QString& templateText, const QString& rawLine )
{
    const Masker masker( defaultMaskProfile() );
    const auto masked = masker.maskedText( rawLine ).split( QLatin1Char( ' ' ), Qt::SkipEmptyParts );
    const auto parts = templateText.split( QLatin1Char( ' ' ), Qt::SkipEmptyParts );
    if ( masked.size() != parts.size() ) {
        return false;
    }
    for ( qsizetype i = 0; i < parts.size(); ++i ) {
        if ( parts.at( i ) != QStringLiteral( "<*>" ) && parts.at( i ) != masked.at( i ) ) {
            return false;
        }
    }
    return true;
}

// A fake credential built from two parts at run time: no complete key appears in the source,
// so secret scanners do not take the test data for a leaked key.
QString joined( const char* head, const char* tail )
{
    return QString::fromLatin1( head ) + QString::fromLatin1( tail );
}

std::int64_t eventsIn( const std::vector<PatternRow>& rows )
{
    std::int64_t total = 0;
    for ( const auto& row : rows ) {
        total += row.count;
    }
    return total;
}

} // namespace

TEST_CASE( "pattern masking defaults are privacy-safe", "[patterns][I01]" )
{
    const Masker masker( defaultMaskProfile() );
    // Every default rule compiles: a rule that does not is dropped, and its values go unmasked.
    REQUIRE( masker.invalidRuleIds().isEmpty() );
    REQUIRE( static_cast<size_t>( masker.activeRuleIds().size() )
             == defaultMaskProfile().rules.size() );

    SECTION( "a secret field keeps its name and loses its value" )
    {
        CHECK( masker.maskedText( QStringLiteral( "login user=bob password=hunter2 ok" ) )
               == QStringLiteral( "login user=bob password=<SECRET> ok" ) );
        CHECK( masker.maskedText( QStringLiteral( "{\"client_secret\": \"a b c\"}" ) )
               == QStringLiteral( "{\"client_secret\": <SECRET>}" ) );
        CHECK( masker.maskedText( QStringLiteral( "Authorization: Basic dXNlcjpwYXNz" ) )
               == QStringLiteral( "Authorization: <SECRET>" ) );
        CHECK( masker.maskedText( QStringLiteral( "sent with bearer abc.def" ) )
               == QStringLiteral( "sent with bearer <SECRET>" ) );
        CHECK( masker.maskedText( QStringLiteral( "mysql --password hunter2 -h db" ) )
               == QStringLiteral( "mysql --password <SECRET> -h db" ) );
        CHECK( masker.maskedText( QStringLiteral( "open postgres://app:hunter2@db/x" ) )
               == QStringLiteral( "open postgres://app:<SECRET>@db/x" ) );
        CHECK( masker.maskedText( QStringLiteral( "auth_enabled=true" ) )
               == QStringLiteral( "auth_enabled=true" ) );
    }

    SECTION( "secret names in any spelling lose their values" )
    {
        const auto masked = [ & ]( const char* line ) {
            return masker.maskedText( QString::fromUtf8( line ) );
        };
        CHECK( masked( "set accessToken=abc1 ok" ) == QStringLiteral( "set accessToken=<SECRET> ok" ) );
        CHECK( masked( "{\"clientSecret\":\"s3\"}" ) == QStringLiteral( "{\"clientSecret\":<SECRET>}" ) );
        CHECK( masked( "dbpassword=x1 ok" ) == QStringLiteral( "dbpassword=<SECRET> ok" ) );
        CHECK( masked( "passwordHash=x1 ok" ) == QStringLiteral( "passwordHash=<SECRET> ok" ) );
        CHECK( masked( "pass=x1 pw=x2 ok" ) == QStringLiteral( "pass=<SECRET> pw=<SECRET> ok" ) );
        CHECK( masked( "passphrase=x1 ok" ) == QStringLiteral( "passphrase=<SECRET> ok" ) );
        CHECK( masked( "private_key=x1 access_key=x2" )
               == QStringLiteral( "private_key=<SECRET> access_key=<SECRET>" ) );
        CHECK( masked( "session_id=x1 sessionid=x2" )
               == QStringLiteral( "session_id=<SECRET> sessionid=<SECRET>" ) );
        CHECK( masked( "Cookie: a=b; c=d" ) == QStringLiteral( "Cookie: <SECRET>" ) );
        CHECK( masked( "Set-Cookie: sid=1; Path=/" ) == QStringLiteral( "Set-Cookie: <SECRET>" ) );
        // A short word inside a longer one is not a secret name.
        CHECK( masked( "author=bob bypass=1" ) == QStringLiteral( "author=bob bypass=<NUM>" ) );
    }

    SECTION( "escaped, unterminated and query-string secrets are masked" )
    {
        CHECK( masker.maskedText( QStringLiteral( "msg {\\\"password\\\":\\\"hunter 2\\\"} end" ) )
               == QStringLiteral( "msg {\\\"password\\\":<SECRET>} end" ) );
        CHECK( masker.maskedText( QStringLiteral( "login password=\"abc def" ) )
               == QStringLiteral( "login password=<SECRET>" ) );
        CHECK( masker.maskedText( QStringLiteral( "GET /cb?access_token=abc&user=bob" ) )
               == QStringLiteral( "GET /cb?access_token=<SECRET>&user=bob" ) );
    }

    SECTION( "URL passwords with an empty user or an at sign are masked" )
    {
        CHECK( masker.maskedText( QStringLiteral( "cache redis://:s3cr3tpw@cache:6379 up" ) )
               == QStringLiteral( "cache redis://:<SECRET>@cache:<NUM> up" ) );
        CHECK( masker.maskedText( QStringLiteral( "open postgres://app:p@ss@db/x" ) )
               == QStringLiteral( "open postgres://app:<SECRET>@db/x" ) );
        CHECK( masker.maskedText( QStringLiteral( "GET http://host:8080/path ok" ) )
               == QStringLiteral( "GET http://host:<NUM>/path ok" ) );
    }

    SECTION( "a private key block is masked with its body" )
    {
        CHECK( masker.maskedText(
                   QStringLiteral( "key \"-----BEGIN PRIVATE KEY-----\\nMIIEv+QIB/AD==\\n"
                                   "-----END PRIVATE KEY-----\" end" ) )
               == QStringLiteral( "key \"<KEY>\" end" ) );
    }

    SECTION( "more key shapes are masked, identifiers are not" )
    {
        CHECK( masker.maskedText( QStringLiteral( "sig=Ab3dE5gH7jK9mN1pQ3sT5vW7yZ9bC1dE3 ok" ) )
               == QStringLiteral( "sig=<KEY> ok" ) );
        CHECK( masker.maskedText(
                   joined( "aws_secret_access_key=wJalrXUtnFEMI/K7MD", "ENG/bPxRfiCYEXAMPLEKEY" ) )
               == QStringLiteral( "aws_secret_access_key=<SECRET>" ) );
        CHECK( masker.maskedText( joined( "aws wJalrXUtnFEMI/K7MD", "ENG/bPxRfiCY3XAMPLEKEY" ) )
               == QStringLiteral( "aws <KEY>" ) );
        // A relative path with one digit and no extension is not a key.
        CHECK( masker.maskedText(
                   QStringLiteral( "load Assets/Textures/Env2/SkyboxHDR/CloudLayerTop" ) )
               == QStringLiteral( "load Assets/Textures/Env2/SkyboxHDR/CloudLayerTop" ) );
        CHECK( masker.maskedText( joined( "stripe sk_li", "ve_abcdefghijklmnop1234" ) )
               == QStringLiteral( "stripe <KEY>" ) );
        CHECK( masker.maskedText( joined( "gcp AIzaSyA1b2C3d4E5f6", "G7h8I9j0K1l2M3n4O5p6Q" ) )
               == QStringLiteral( "gcp <KEY>" ) );
        CHECK( masker.maskedText( QStringLiteral( "run testShouldReturnErrorWhenUserDoesNotExist1" ) )
               == QStringLiteral( "run testShouldReturnErrorWhenUserDoesNotExist1" ) );
        CHECK( masker.maskedText(
                   QStringLiteral( "open src/Gui/Widgets2/LongFolderName/FileName.cpp" ) )
               == QStringLiteral( "open src/Gui/Widgets2/LongFolderName/FileName.cpp" ) );
    }

    SECTION( "e-mail addresses outside ASCII are masked whole" )
    {
        // UTF-8 bytes, so the test does not depend on the compiler's source encoding.
        CHECK( masker.maskedText( QString::fromUtf8( "to jos\xC3\xA9@example.com" ) )
               == QStringLiteral( "to <EMAIL>" ) );
        CHECK( masker.maskedText( QString::fromUtf8( "to m\xC3\xBCller@b\xC3\xBC"
                                                     "cher.de" ) )
               == QStringLiteral( "to <EMAIL>" ) );
    }

    SECTION( "a lone surrogate does not stop masking" )
    {
        const auto line = QString( QChar( 0xD800 ) ) + QStringLiteral( " password=x1" );
        CHECK( masker.maskedText( line ).endsWith( QStringLiteral( " password=<SECRET>" ) ) );
    }

    SECTION( "a long quoted secret is masked whole" )
    {
        const QString value( 200 * 1024, QLatin1Char( 'x' ) );
        const auto line = QStringLiteral( "password=\"" ) + value + QStringLiteral( "\\\"y\" end" );
        CHECK( masker.maskedText( line ) == QStringLiteral( "password=<SECRET> end" ) );
    }

    SECTION( "values that look like keys are masked on their own" )
    {
        CHECK( masker.maskedText( joined( "key AKIAABCD", "EFGHIJKLMNOP used" ) )
               == QStringLiteral( "key <KEY> used" ) );
        CHECK( masker.maskedText( joined( "pat ghp_abcdefghij", "klmnopqrstuvwxyz0123 set" ) )
               == QStringLiteral( "pat <KEY> set" ) );
        CHECK( masker.maskedText( joined( "jwt eyJhbGciOi.eyJzdWIiOi", ".c2lnbmF0dXJl" ) )
               == QStringLiteral( "jwt <KEY>" ) );
        CHECK( masker.maskedText(
                   QStringLiteral( "blob QWxhZGRpbjpvcGVuIHNlc2FtZQ0aB1c2Vy4OkMjAyNg== end" ) )
               == QStringLiteral( "blob <KEY> end" ) );
        CHECK( masker.maskedText( QStringLiteral( "-----BEGIN RSA PRIVATE KEY-----" ) )
               == QStringLiteral( "<KEY>" ) );
        CHECK( masker.maskedText( QStringLiteral( "mail to a.b@example.com" ) )
               == QStringLiteral( "mail to <EMAIL>" ) );
        // Plain hex is an identifier or a hash, not a key.
        CHECK( masker.maskedText( QStringLiteral(
                   "sha 0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef" ) )
               == QStringLiteral( "sha <HEX>" ) );
        CHECK( masker.maskedText( QStringLiteral( "key Ab3dE5gH7jK9mN1pQ3sT5vW7yZ9bC1dE3 set" ) )
               == QStringLiteral( "key <KEY> set" ) );
        // Paths and hyphenated or underscored names are not keys.
        CHECK( masker.maskedText( QStringLiteral( "GET /api/v1/organizations/members/list" ) )
               == QStringLiteral( "GET /api/v1/organizations/members/list" ) );
        CHECK( masker.maskedText( QStringLiteral( "pod kube-system-coredns-5d78c9869d-abcde" ) )
               == QStringLiteral( "pod kube-system-coredns-<HEX>-abcde" ) );
        CHECK( masker.maskedText(
                   QStringLiteral( "flag very_long_configuration_option_name_2_enabled" ) )
               == QStringLiteral( "flag very_long_configuration_option_name_2_enabled" ) );
    }

    SECTION( "status and error codes are kept" )
    {
        CHECK( masker.maskedText( QStringLiteral( "done status=200 in 12ms" ) )
               == QStringLiteral( "done status=200 in <NUM>ms" ) );
        CHECK( masker.maskedText( QStringLiteral( "HTTP/1.1 404 Not Found" ) )
               == QStringLiteral( "HTTP/1.1 404 Not Found" ) );
        CHECK( masker.maskedText( QStringLiteral( "send failed err -5" ) )
               == QStringLiteral( "send failed err -5" ) );
    }

    SECTION( "a code word before an address, date or id does not swallow it" )
    {
        CHECK( masker.maskedText( QStringLiteral( "error 10.0.0.5 refused" ) )
               == QStringLiteral( "error <IP> refused" ) );
        CHECK( masker.maskedText( QStringLiteral( "Error: 2026-12-10 10:00:01 failed" ) )
               == QStringLiteral( "Error: <TS> failed" ) );
        CHECK( masker.maskedText( QStringLiteral( "result 12:30:45" ) )
               == QStringLiteral( "result <TS>" ) );
        CHECK( masker.maskedText( QStringLiteral( "err 12345678-aaaa-bbbb-cccc-0123456789ab" ) )
               == QStringLiteral( "err <UUID>" ) );
        CHECK( masker.maskedText( QStringLiteral( "status=404." ) )
               == QStringLiteral( "status=404." ) );
        // A long number after a code word is a value (a one-time code, a count), not a code.
        CHECK( masker.maskedText( QStringLiteral( "verify code 482913 sent" ) )
               == QStringLiteral( "verify code <NUM> sent" ) );
    }

    SECTION( "scoped names and long versions are not addresses" )
    {
        CHECK( masker.maskedText( QStringLiteral( "call Face::Add done" ) )
               == QStringLiteral( "call Face::Add done" ) );
        CHECK( masker.maskedText( QStringLiteral( "version 1.2.3.45.6 up" ) )
               == QStringLiteral( "version <NUM> up" ) );
    }

    SECTION( "dates, identifiers, addresses and numbers are masked" )
    {
        CHECK( masker.maskedText( QStringLiteral( "2026-12-10T10:00:01.123Z boot" ) )
               == QStringLiteral( "<TS> boot" ) );
        CHECK( masker.maskedText( QStringLiteral( "Dec 10 10:00:01 host boot" ) )
               == QStringLiteral( "<TS> host boot" ) );
        CHECK( masker.maskedText( QStringLiteral( "at 10:00:01.5 tick" ) )
               == QStringLiteral( "at <TS> tick" ) );
        CHECK( masker.maskedText( QStringLiteral( "req 4f1c2a9e-0b1c-4d2e-8f3a-0123456789ab" ) )
               == QStringLiteral( "req <UUID>" ) );
        CHECK( masker.maskedText( QStringLiteral( "from 10.0.0.1 and fe80::1" ) )
               == QStringLiteral( "from <IP> and <IP>" ) );
        CHECK( masker.maskedText( QStringLiteral( "peer ::ffff:192.168.1.5 up" ) )
               == QStringLiteral( "peer <IP> up" ) );
        CHECK( masker.maskedText( QStringLiteral( "at 2001:db8::1." ) )
               == QStringLiteral( "at <IP>." ) );
        CHECK( masker.maskedText( QStringLiteral( "mac 00:1a:2b:3c:4d:5e up" ) )
               == QStringLiteral( "mac <MAC> up" ) );
        CHECK( masker.maskedText( QStringLiteral( "reg 0x1F at deadbeef01" ) )
               == QStringLiteral( "reg <HEX> at <HEX>" ) );
        CHECK( masker.maskedText( QStringLiteral( "retry 3 of v2 in 1.5s" ) )
               == QStringLiteral( "retry <NUM> of v2 in <NUM>s" ) );
    }
}

TEST_CASE( "pattern masking stays linear on long hostile lines", "[patterns][I01]" )
{
    const Masker masker( defaultMaskProfile() );
    const auto repeat = []( const QString& unit, qsizetype length ) {
        QString text;
        while ( text.size() < length ) {
            text += unit;
        }
        return text;
    };
    const QStringList lines = {
        repeat( QStringLiteral( "AB-" ), 65536 ),
        repeat( QStringLiteral( "password-" ), 65536 ),
        QStringLiteral( "error" ) + QString( 65536, QLatin1Char( ' ' ) ) + QStringLiteral( "x" ),
        repeat( QStringLiteral( "a." ), 65536 ),
        repeat( QStringLiteral( "aB3" ), 65536 ),
        repeat( QStringLiteral( "Face::" ), 65536 ),
    };
    for ( const auto& line : lines ) {
        QElapsedTimer timer;
        timer.start();
        const auto masked = masker.maskedText( line );
        // A backtracking blow-up takes minutes on these lines; linear matching takes far less
        // than this bound, even in a debug build.
        CHECK( timer.elapsed() < 5000 );
        CHECK_FALSE( masked.isEmpty() );
    }
    // No separator, so nothing to mask: the line comes back whole.
    CHECK( masker.maskedText( lines.at( 1 ) ) == lines.at( 1 ) );

    // A quoted secret with many escapes is still masked: the match must not run out of stack.
    const auto escapes = repeat( QStringLiteral( "\\n" ), 120000 );
    CHECK( masker.maskedText( QStringLiteral( "password=\"" ) + escapes + QStringLiteral( "\" end" ) )
           == QStringLiteral( "password=<SECRET> end" ) );
    CHECK( masker.maskedText( QStringLiteral( "{\\\"token\\\":\\\"" ) + escapes
                              + QStringLiteral( "\\\"} end" ) )
           == QStringLiteral( "{\\\"token\\\":<SECRET>} end" ) );
}

TEST_CASE( "patterns_keep_semantics: request ids group, status codes stay apart", "[patterns][I01]" )
{
    const QStringList lines = {
        QStringLiteral( "GET /api/items req=4f1c2a9e-0b1c-4d2e-8f3a-0123456789ab status=200 in 12ms" ),
        QStringLiteral( "GET /api/items req=9b2d3c4e-1a2b-4c3d-9e8f-abcdefabcdef status=200 in 15ms" ),
        QStringLiteral( "GET /api/items req=0a0b0c0d-1111-4222-8333-444455556666 status=500 in 3ms" ),
    };

    for ( const auto operation : { GroupingOperation::Exact, GroupingOperation::Similarity } ) {
        PatternRequest request;
        request.operation = operation;
        const auto result = analyze( lines, request );

        REQUIRE( result.rows.size() == 2 );
        CHECK_FALSE( result.partial );
        const auto* ok = findRow(
            result.rows, QStringLiteral( "GET /api/items req=<UUID> status=200 in <NUM>ms" ) );
        const auto* failed = findRow(
            result.rows, QStringLiteral( "GET /api/items req=<UUID> status=500 in <NUM>ms" ) );
        REQUIRE( ok );
        REQUIRE( failed );
        CHECK( ok->count == 2 );
        CHECK( ok->firstLine == 0 );
        CHECK( ok->lastLine == 1 );
        CHECK( ok->exampleLines == std::vector<std::int64_t>{ 0, 1 } );
        CHECK( failed->count == 1 );
        CHECK( failed->exampleLines == std::vector<std::int64_t>{ 2 } );
        CHECK( ok->templateId != failed->templateId );
        CHECK( ok->ruleIds.contains( QStringLiteral( "uuid" ) ) );
        CHECK( ok->ruleIds.contains( QStringLiteral( "status-code" ) ) );
        CHECK( ok->ruleIds.contains( QStringLiteral( "number" ) ) );

        // Every example resolves to its own raw line.
        for ( const auto* row : { ok, failed } ) {
            for ( const auto line : row->exampleLines ) {
                CHECK( fits( row->templateText, lines.at( static_cast<qsizetype>( line ) ) ) );
            }
        }

        // The request ids are kept as values of their slot.
        REQUIRE( ok->variableSlots.size() == 2 );
        CHECK( ok->variableSlots.front().position == 2 );
        CHECK( ok->variableSlots.front().placeholder == QStringLiteral( "req=<UUID>" ) );
        CHECK( ok->variableSlots.front().values.size() == 2 );
        CHECK_FALSE( ok->variableSlots.front().sensitive );
    }
}

TEST_CASE( "exact deduplication and similarity grouping are separate operations",
           "[patterns][I01]" )
{
    const QStringList lines = {
        QStringLiteral( "login user alice ok" ), QStringLiteral( "login user alice ok" ),
        QStringLiteral( "login user alice ok" ), QStringLiteral( "login user bob ok" ),
    };

    PatternRequest exact;
    exact.operation = GroupingOperation::Exact;
    const auto exactResult = analyze( lines, exact );
    REQUIRE( exactResult.rows.size() == 2 );
    CHECK( exactResult.rows[ 0 ].templateText == QStringLiteral( "login user alice ok" ) );
    CHECK( exactResult.rows[ 0 ].count == 3 );
    CHECK( exactResult.rows[ 1 ].templateText == QStringLiteral( "login user bob ok" ) );
    CHECK( exactResult.lineage.value( QStringLiteral( "operation" ) ).toString()
           == QStringLiteral( "exact" ) );

    const auto similar = analyze( lines );
    REQUIRE( similar.rows.size() == 1 );
    const auto& row = similar.rows.front();
    CHECK( row.templateText == QStringLiteral( "login user <*> ok" ) );
    CHECK( row.count == 4 );
    CHECK( row.share == Approx( 1.0 ) );
    // The word became a wildcard on the fourth line; the first three still count exactly.
    REQUIRE( row.variableSlots.size() == 1 );
    CHECK( row.variableSlots.front().placeholder == QStringLiteral( "<*>" ) );
    REQUIRE( row.variableSlots.front().values.size() == 2 );
    CHECK( row.variableSlots.front().values[ 0 ].value == QStringLiteral( "alice" ) );
    CHECK( row.variableSlots.front().values[ 0 ].count == 3 );
    CHECK( row.variableSlots.front().values[ 1 ].value == QStringLiteral( "bob" ) );
    CHECK( row.variableSlots.front().values[ 1 ].count == 1 );
    CHECK( similar.lineage.value( QStringLiteral( "operation" ) ).toString()
           == QStringLiteral( "similarity" ) );
}

TEST_CASE( "patterns_capped_and_new: capped rows are partial, rare and new are not lost",
           "[patterns][I01]" )
{
    const QStringList words = {
        QStringLiteral( "alpha" ), QStringLiteral( "beta" ),  QStringLiteral( "gamma" ),
        QStringLiteral( "delta" ), QStringLiteral( "eps" ),   QStringLiteral( "zeta" ),
        QStringLiteral( "eta" ),   QStringLiteral( "theta" ), QStringLiteral( "iota" ),
        QStringLiteral( "kappa" ),
    };
    QStringList lines;
    for ( int repeat = 0; repeat < 5; ++repeat ) {
        for ( const auto& word : words ) {
            lines.append( word + QStringLiteral( " event happened" ) );
        }
    }
    lines.append( QStringLiteral( "watchdog reset requested" ) ); // line 50: new and rare

    PatternRequest request;
    request.maxPatterns = 3;
    request.newFromLine = 50;
    const auto result = analyze( lines, request );

    CHECK( result.linesAnalyzed == 51 );
    CHECK( result.templateCount == 11 );
    REQUIRE( result.rows.size() == 3 );
    CHECK( result.partial );
    CHECK( result.partialReasons.contains( QStringLiteral( "max_patterns" ) ) );
    CHECK( result.omittedTemplates == 8 );
    // Counts stay exact: the rows and the omitted events add up to every line.
    CHECK( eventsIn( result.rows ) + result.omittedEvents == result.linesAnalyzed );

    REQUIRE_FALSE( result.rare.empty() );
    const auto& rarest = result.rare.front();
    CHECK( rarest.templateText == QStringLiteral( "watchdog reset requested" ) );
    CHECK( rarest.count == 1 );
    CHECK( rarest.firstLine == 50 );
    CHECK( rarest.rare );
    CHECK( rarest.isNew );

    REQUIRE( result.newTemplates.size() == 1 );
    CHECK( result.newTemplates.front().templateId == rarest.templateId );
}

TEST_CASE( "sensitive values are never stored in a distribution", "[patterns][I01]" )
{
    const QStringList lines = {
        QStringLiteral( "login password=hunter2 done" ),
        QStringLiteral( "login password=letmein done" ),
        QStringLiteral( "login password=hunter2 done" ),
    };
    const auto result = analyze( lines );
    REQUIRE( result.rows.size() == 1 );
    const auto& row = result.rows.front();
    CHECK( row.templateText == QStringLiteral( "login password=<SECRET> done" ) );
    REQUIRE( row.variableSlots.size() == 1 );
    CHECK( row.variableSlots.front().sensitive );
    CHECK( row.variableSlots.front().values.empty() );
    CHECK( row.variableSlots.front().otherCount == 3 );
}

TEST_CASE( "pattern template ids are stable and depend on the profile", "[patterns][I01]" )
{
    const QStringList lines = { QStringLiteral( "tick 1" ), QStringLiteral( "tick 2" ),
                                QStringLiteral( "boot done" ) };
    const auto first = analyze( lines );
    const auto second = analyze( lines );
    REQUIRE( first.rows.size() == 2 );
    REQUIRE( second.rows.size() == 2 );
    CHECK( first.rows[ 0 ].templateId == second.rows[ 0 ].templateId );
    CHECK( first.rows[ 1 ].templateId == second.rows[ 1 ].templateId );
    CHECK( first.rows[ 0 ].templateId.startsWith( QLatin1Char( 't' ) ) );
    CHECK( first.rows[ 0 ].templateId.size() == 17 );

    PatternRequest other;
    other.profile.id = QStringLiteral( "custom" );
    const auto third = analyze( lines, other );
    REQUIRE( third.rows.size() == 2 );
    CHECK( third.rows[ 0 ].templateId != first.rows[ 0 ].templateId );
}

TEST_CASE( "pattern caps are bounded and reported", "[patterns][I01]" )
{
    SECTION( "the template cap counts the rest as unmatched" )
    {
        PatternRequest request;
        request.maxTemplates = 2;
        const auto result = analyze( { QStringLiteral( "one a" ), QStringLiteral( "two b" ),
                                       QStringLiteral( "three c" ), QStringLiteral( "one a" ) },
                                     request );
        CHECK( result.templateCount == 2 );
        CHECK( result.unmatchedEvents == 1 );
        CHECK( result.unmatchedExamples == std::vector<std::int64_t>{ 2 } );
        CHECK( result.partialReasons.contains( QStringLiteral( "template_limit" ) ) );
        CHECK( eventsIn( result.rows ) + result.unmatchedEvents == result.linesAnalyzed );
    }

    SECTION( "a new message past the template cap is counted and located" )
    {
        PatternRequest request;
        request.maxTemplates = 1;
        request.newFromLine = 2;
        const auto result = analyze( { QStringLiteral( "one a" ), QStringLiteral( "two b" ),
                                       QStringLiteral( "watchdog reset" ) },
                                     request );
        CHECK( result.unmatchedEvents == 2 );
        CHECK( result.unmatchedNewEvents == 1 );
        CHECK( result.unmatchedNewExamples == std::vector<std::int64_t>{ 2 } );
    }

    SECTION( "the token character cap bounds a token and its value" )
    {
        PatternRequest request;
        request.maxTokenChars = 8;
        const auto result = analyze( { QStringLiteral( "abcdefghijklmnop x" ) }, request );
        REQUIRE( result.rows.size() == 1 );
        CHECK( result.rows.front().templateText == QStringLiteral( "abcdefgh<...> x" ) );
        CHECK( result.partialReasons.contains( QStringLiteral( "token_limit" ) ) );
    }

    SECTION( "the line cap masks and groups only the start of a long line" )
    {
        PatternRequest request;
        request.maxLineChars = 7;
        const auto result = analyze( { QStringLiteral( "boot ok and more text" ) }, request );
        REQUIRE( result.rows.size() == 1 );
        CHECK( result.rows.front().templateText == QStringLiteral( "boot ok" ) );
        CHECK( result.partialReasons.contains( QStringLiteral( "line_limit" ) ) );
    }

    SECTION( "the token cap folds the rest of a line into one token" )
    {
        PatternRequest request;
        request.maxTokens = 4;
        const auto result = analyze( { QStringLiteral( "a b c d e f g h" ) }, request );
        REQUIRE( result.rows.size() == 1 );
        CHECK( result.rows.front().templateText == QStringLiteral( "a b c <...>" ) );
        CHECK( result.partialReasons.contains( QStringLiteral( "token_limit" ) ) );
    }

    SECTION( "the slot cap counts untracked values as other" )
    {
        PatternRequest request;
        request.maxValuesPerSlot = 2;
        const auto result = analyze( { QStringLiteral( "n 1" ), QStringLiteral( "n 2" ),
                                       QStringLiteral( "n 3" ), QStringLiteral( "n 3" ) },
                                     request );
        REQUIRE( result.rows.size() == 1 );
        REQUIRE( result.rows.front().variableSlots.size() == 1 );
        const auto& slot = result.rows.front().variableSlots.front();
        CHECK( slot.values.size() == 2 );
        CHECK( slot.otherCount == 2 );
    }

    SECTION( "rows under the minimum count are left out and counted" )
    {
        PatternRequest request;
        request.minCount = 2;
        const auto result = analyze(
            { QStringLiteral( "a x" ), QStringLiteral( "a x" ), QStringLiteral( "b y" ) },
            request );
        REQUIRE( result.rows.size() == 1 );
        CHECK( result.omittedTemplates == 1 );
        CHECK( result.omittedEvents == 1 );
        CHECK( result.partialReasons.contains( QStringLiteral( "min_count" ) ) );
    }
}

TEST_CASE( "a custom mask profile reports invalid rules in the lineage", "[patterns][I01]" )
{
    PatternRequest request;
    request.profile.id = QStringLiteral( "custom" );
    request.profile.version = 3;
    request.profile.rules = {
        { QStringLiteral( "slot" ), QStringLiteral( "\\bslot\\d+\\b" ), QStringLiteral( "<SLOT>" ),
          MaskAction::Mask, false, true },
        { QStringLiteral( "broken" ), QStringLiteral( "(" ), QStringLiteral( "<X>" ),
          MaskAction::Mask, false, true },
        { QStringLiteral( "off" ), QStringLiteral( "radio" ), QStringLiteral( "<R>" ),
          MaskAction::Mask, false, false },
    };
    const auto result
        = analyze( { QStringLiteral( "radio slot1 up" ), QStringLiteral( "radio slot7 up" ) },
                   request );
    REQUIRE( result.rows.size() == 1 );
    CHECK( result.rows.front().templateText == QStringLiteral( "radio <SLOT> up" ) );
    CHECK( result.lineage.value( QStringLiteral( "profileId" ) ).toString()
           == QStringLiteral( "custom" ) );
    CHECK( result.lineage.value( QStringLiteral( "profileVersion" ) ).toInt() == 3 );
    CHECK( result.lineage.value( QStringLiteral( "invalidRules" ) ).toArray().size() == 1 );
    CHECK( result.lineage.value( QStringLiteral( "rules" ) ).toArray().size() == 1 );
}

TEST_CASE( "no raw secret reaches any part of a result", "[patterns][I01]" )
{
    const QStringList secrets = { QStringLiteral( "hunter2" ), QStringLiteral( "s3cr3tpw" ),
                                  QStringLiteral( "bob@example.com" ),
                                  QStringLiteral( "Ab3dE5gH7jK9mN1pQ3sT5vW7yZ9bC1dE3" ) };
    const QStringList lines = {
        QStringLiteral( "login alice password=hunter2 ok" ),
        QStringLiteral( "login carol password=hunter2 ok" ),
        QStringLiteral( "cache redis://:s3cr3tpw@cache:6379 up" ),
        QStringLiteral( "mail bob@example.com sent" ),
        QStringLiteral( "mail bob@example.com queued" ),
        QStringLiteral( "sig=Ab3dE5gH7jK9mN1pQ3sT5vW7yZ9bC1dE3 ok" ),
    };
    PatternRequest request;
    request.newFromLine = 0;
    // One routing token and a low threshold: the user names next to the secret become a
    // wildcard slot, whose earlier values are seeded.
    request.treeDepth = 1;
    request.similarityThreshold = 0.3;
    const auto result = analyze( lines, request );

    QStringList seen;
    for ( const auto* list : { &result.rows, &result.rare, &result.newTemplates } ) {
        for ( const auto& row : *list ) {
            seen.append( row.templateText );
            for ( const auto& slot : row.variableSlots ) {
                seen.append( slot.placeholder );
                for ( const auto& value : slot.values ) {
                    seen.append( value.value );
                }
            }
        }
    }
    seen.append( QString::fromUtf8( QJsonDocument( result.lineage ).toJson() ) );
    const auto all = seen.join( QLatin1Char( '\n' ) );
    REQUIRE_FALSE( result.rows.empty() );
    for ( const auto& secret : secrets ) {
        CHECK_FALSE( all.contains( secret ) );
    }
}

TEST_CASE( "pattern analysis edge cases", "[patterns][I01]" )
{
    SECTION( "the token cap never splits a surrogate pair" )
    {
        PatternRequest request;
        request.maxTokenChars = 4;
        const auto emoji = QString::fromUtf8( "\xF0\x9F\x98\x80" ); // two UTF-16 units
        const auto result = analyze( { QStringLiteral( "abc" ) + emoji + QStringLiteral( "d x" ) },
                                     request );
        REQUIRE( result.rows.size() == 1 );
        CHECK( result.rows.front().templateText == QStringLiteral( "abc<...> x" ) );
    }

    SECTION( "the line cap never splits a surrogate pair" )
    {
        PatternRequest request;
        request.maxLineChars = 4;
        const auto emoji = QString::fromUtf8( "\xF0\x9F\x98\x80" );
        const auto result = analyze( { QStringLiteral( "ab " ) + emoji + QStringLiteral( "z" ) },
                                     request );
        REQUIRE( result.rows.size() == 1 );
        CHECK( result.rows.front().templateText == QStringLiteral( "ab" ) );
    }

    SECTION( "exact grouping keeps token lists apart even with separator characters" )
    {
        PatternRequest request;
        request.operation = GroupingOperation::Exact;
        const QChar unit( 0x1f );
        const auto result = analyze( { QStringLiteral( "a" ) + unit + QStringLiteral( "b c" ),
                                       QStringLiteral( "a b" ) + unit + QStringLiteral( "c" ) },
                                     request );
        CHECK( result.rows.size() == 2 );
    }

    SECTION( "the new list has its own cap" )
    {
        PatternRequest request;
        request.newFromLine = 0;
        request.maxNew = 1;
        request.maxRare = 10;
        const auto result = analyze( { QStringLiteral( "one a" ), QStringLiteral( "two b c" ) },
                                     request );
        CHECK( result.newTemplates.size() == 1 );
        CHECK( result.rare.size() == 2 );
        CHECK( result.partialReasons.contains( QStringLiteral( "max_new" ) ) );
        CHECK_FALSE( result.partialReasons.contains( QStringLiteral( "max_rare" ) ) );
    }

    SECTION( "a threshold that is not finite is clamped" )
    {
        PatternRequest request;
        // Built from bits: a NaN or infinity constant is an error under fast floating-point
        // math (-Wnan-infinity-disabled with -Werror).
        const auto fromBits = []( std::uint64_t bits ) {
            double value = 0;
            std::memcpy( &value, &bits, sizeof value );
            return value;
        };
        request.similarityThreshold = fromBits( 0x7ff8000000000000ULL ); // NaN
        const auto strict = analyze( { QStringLiteral( "a b x" ), QStringLiteral( "a b y" ) },
                                     request );
        CHECK( strict.rows.size() == 2 );
        request.similarityThreshold = fromBits( 0xfff0000000000000ULL ); // -infinity
        const auto loose = analyze( { QStringLiteral( "a b x" ), QStringLiteral( "a b y" ) },
                                    request );
        CHECK( loose.rows.size() == 1 );
    }

    SECTION( "empty and blank lines form one empty template" )
    {
        const auto result = analyze( { QString(), QStringLiteral( "   " ) } );
        REQUIRE( result.rows.size() == 1 );
        CHECK( result.rows.front().templateText.isEmpty() );
        CHECK( result.rows.front().count == 2 );
    }
}

TEST_CASE( "a keep rule cannot be sensitive", "[patterns][I01]" )
{
    MaskProfile profile;
    profile.id = QStringLiteral( "custom" );
    profile.rules = { { QStringLiteral( "kept-secret" ), QStringLiteral( "pin\\d+" ), QString(),
                        MaskAction::Keep, true, true } };
    const Masker masker( profile );
    CHECK( masker.invalidRuleIds() == QStringList{ QStringLiteral( "kept-secret" ) } );
    CHECK( masker.activeRuleIds().isEmpty() );
}
