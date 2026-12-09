// SPDX-License-Identifier: GPL-3.0-or-later
#include "previewassembly.h"
#include <QCryptographicHash>
#include <QElapsedTimer>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <catch2/catch.hpp>
#include <iostream>

namespace {
QString wrapped( const QString& text )
{
    return QStringLiteral( "01/11/2026 09:51:00.175 [RX] - " ) + text;
}
void chunk( QStringList& rows, const QStringList& payload, qint64 bytes, int port = 5975 )
{
    for ( const auto& line : payload )
        rows << wrapped( line );
    rows << wrapped( QString( "#12 100 INFO:NET Send message command: %1" ).arg( port ) );
    rows << wrapped( QString() );
    rows << wrapped(
        QString( "#12 101 DETAILS:NET SendTCPData pRemoteIp(0x1) pBuff(0x2) Len(%1) Port(%2)" )
            .arg( bytes )
            .arg( port ) );
    rows << wrapped(
        QString( "#12 102 INFO:NET TCP message was sent successfully Len(%1)" ).arg( bytes ) );
    rows << wrapped( "#12 103 DETAILS:NET return value:0" );
}
const QString Host = QStringLiteral( "Host: assembly.example" );
QStringList headers( qint64 length, const QString& host )
{
    QStringList fields{ "PUT sample.dat HTTP/1.1", QString( "Content-Length: %1" ).arg( length ),
                        "Content-Type: application/octet-stream", "" };
    if ( !host.isEmpty() )
        fields.insert( 1, host );
    return fields;
}
const QString Message = QStringLiteral( "EHCI001INF00000004TESTCRC0000" );
QStringList firstChunk( qint64 advertised = Message.size(), int bytesDelta = 0,
                        const QString& host = Host )
{
    auto payload = headers( advertised, host );
    const auto headerBytes = payload.join( "\r\n" ).toUtf8().size() + 2;
    payload << Message.left( 15 );
    QStringList rows;
    chunk( rows, payload, headerBytes + 15 + bytesDelta );
    return rows;
}
} // namespace

TEST_CASE( "NET log chunks assemble only their declared EHCI body", "[previewassembly]" )
{
    auto rows = firstChunk();
    rows << wrapped( "#22 99 INFO:unrelated diagnostic" );
    chunk( rows, { "other socket" }, 12, 7000 );
    const auto lastPayload = static_cast<int>( rows.size() );
    chunk( rows, { Message.mid( 15 ) }, Message.size() - 15 );
    for ( int target : { 5, lastPayload } ) {
        const auto result = assemblePreviewMessage( rows, target, 100 );
        CHECK( result.state == "complete" );
        CHECK( result.text == Message );
        CHECK( result.expectedBytes == Message.toUtf8().size() );
        CHECK( result.receivedBytes == result.expectedBytes );
        REQUIRE( result.physicalLines.size() == 2 );
        CHECK( result.physicalLines.front() == 105 );
        CHECK( result.physicalLines.back() == static_cast<quint64>( 100 + lastPayload ) );
        CHECK_FALSE( result.metadata().value( "checksumVerified" ).toBool() );
    }
}

TEST_CASE( "NET partial and inconsistent dumps never become complete", "[previewassembly]" )
{
    SECTION( "missing continuation" )
    {
        const auto result = assemblePreviewMessage( firstChunk(), 5 );
        CHECK( result.state == "incomplete" );
        CHECK( result.receivedBytes == 15 );
    }
    SECTION( "UART bytes disagree with the send count" )
    {
        auto rows = firstChunk( Message.size(), 1 );
        chunk( rows, { Message.mid( 15 ) }, Message.size() - 15 );
        const auto result = assemblePreviewMessage( rows, 5 );
        CHECK( result.state != "complete" );
        CHECK( result.reason == "fragment_length_mismatch" );
    }
    SECTION( "same port reused for another connection" )
    {
        auto rows = firstChunk();
        rows << wrapped( "#12 99 INFO:NET TCP connect Lport:5975 Rport:5666" );
        chunk( rows, { Message.mid( 15 ) }, Message.size() - 15 );
        const auto result = assemblePreviewMessage( rows, 5 );
        CHECK( result.state == "incomplete" );
        CHECK( result.reason == "connection_changed" );
    }
    SECTION( "context and body limits" )
    {
        QStringList many;
        for ( int i = 0; i < 1025; ++i )
            many << "line";
        CHECK( assemblePreviewMessage( many, 0 ).reason == "context_limit" );
        CHECK( assemblePreviewMessage( firstChunk( 1024 * 1024 ), 5 ).reason == "message_limit" );
    }
}

TEST_CASE( "An HTTP request starts a new payload after unrelated raw log text",
           "[previewassembly]" )
{
    auto rows = firstChunk();
    rows.prepend( wrapped( "ordinary earlier row" ) );
    chunk( rows, { Message.mid( 15 ) }, Message.size() - 15 );
    const auto result = assemblePreviewMessage( rows, 6 );
    CHECK( result.state == "complete" );
    CHECK( result.text == Message );
}

TEST_CASE( "Byte counts identify a unique continuation after an unrelated raw reply",
           "[previewassembly]" )
{
    auto rows = firstChunk();
    chunk( rows, { "OK", Message.mid( 15 ) }, Message.size() - 15 );
    const auto result = assemblePreviewMessage( rows, 5 );
    CHECK( result.state == "complete" );
    CHECK( result.text == Message );
    CHECK( result.excludedPrefixRows == 1 );
    REQUIRE( result.physicalLines.size() == 2 );
    CHECK( result.physicalLines.back() == static_cast<quint64>( rows.size() - 6 ) );
}

TEST_CASE( "The EHCI body keeps the row and UTF-16 units of every byte (MD02a)",
           "[previewassembly][MD02]" )
{
    constexpr quint64 PayloadColumn = 31; // after "dd/MM/yyyy HH:mm:ss.zzz [RX] - "

    SECTION( "a body split over two chunks" )
    {
        auto rows = firstChunk();
        const auto secondRow = static_cast<quint64>( rows.size() );
        chunk( rows, { Message.mid( 15 ) }, Message.size() - 15 );
        const auto result = assemblePreviewMessage( rows, 5, 100 );
        REQUIRE( result.state == "complete" );
        REQUIRE( result.body.bytes() == Message.toUtf8() );
        const auto& origins = result.body.origins();
        REQUIRE( origins.size() == static_cast<size_t>( Message.size() ) );
        for ( size_t i = 0; i < origins.size(); ++i ) {
            CAPTURE( i );
            const bool head = i < 15;
            CHECK( origins[ i ].line == ( head ? 105u : 100u + secondRow ) );
            CHECK( origins[ i ].text.start == PayloadColumn + ( head ? i : i - 15 ) );
            CHECK( origins[ i ].text.length == 1u );
        }
        CHECK( result.body.lines() == std::vector<quint64>{ 105u, 100u + secondRow } );
    }

    SECTION( "a body of two rows joined by the line ending the byte count implies" )
    {
        const QString head = Message.left( 10 );
        const QString tail = Message.mid( 10 );
        const auto body = ( head + "\r\n" + tail ).toUtf8();
        auto payload = headers( body.size(), Host );
        const auto headerBytes = payload.join( "\r\n" ).toUtf8().size() + 2;
        payload << head << tail;
        QStringList rows;
        chunk( rows, payload, headerBytes + body.size() );
        const auto result = assemblePreviewMessage( rows, 5 );
        REQUIRE( result.state == "complete" );
        REQUIRE( result.body.bytes() == body );
        const auto& origins = result.body.origins();
        // The CR LF between the rows: an empty span at the end of the first row's text.
        for ( size_t i = 10; i < 12; ++i ) {
            CAPTURE( i );
            CHECK( origins[ i ].line == 5u );
            CHECK( origins[ i ].text.start == PayloadColumn + 10 );
            CHECK( origins[ i ].text.length == 0u );
        }
        CHECK( origins[ 12 ].line == 6u );
        CHECK( origins[ 12 ].text.start == PayloadColumn );
        CHECK( origins[ 12 ].text.length == 1u );
    }
}

TEST_CASE( "Equal-byte continuation candidates with different physical rows remain ambiguous",
           "[previewassembly]" )
{
    auto rows = firstChunk();
    chunk( rows, { "OK", "", Message.mid( 15 ) }, Message.size() - 15 );
    const auto result = assemblePreviewMessage( rows, 5 );
    CHECK( result.state == "incomplete" );
    CHECK( result.reason == "ambiguous_fragment" );
    CHECK( result.receivedBytes == 15 );
}

TEST_CASE( "A configured HTTP host list selects the carrier requests", "[previewassembly]" )
{
    const auto assembled = []( const QString& host, const QStringList& hosts ) {
        auto rows = firstChunk( Message.size(), 0, host );
        chunk( rows, { Message.mid( 15 ) }, Message.size() - 15 );
        const auto target = static_cast<int>( rows.indexOf( wrapped( Message.left( 15 ) ) ) );
        REQUIRE( target >= 0 );
        return assemblePreviewMessage( rows, target, 0, hosts );
    };
    SECTION( "an empty list accepts any host" )
    {
        CHECK( assembled( "Host: other.example", {} ).state == "complete" );
    }
    SECTION( "listed hosts match without regard to case or surrounding blanks" )
    {
        const QStringList hosts{ "first.example", "ASSEMBLY.EXAMPLE" };
        CHECK( assembled( Host, hosts ).state == "complete" );
        CHECK( assembled( "host:\tassembly.example ", hosts ).state == "complete" );
    }
    SECTION( "other hosts and requests without a host are not carriers" )
    {
        CHECK( assembled( Host, { "other.example" } ).state == "unavailable" );
        CHECK( assembled( "Host: assembly.example.test", { "assembly.example" } ).state
               == "unavailable" );
        CHECK( assembled( QString(), {} ).state == "unavailable" );
    }
}

TEST_CASE( "Ordinary log rows and diagnostics are not payload fragments", "[previewassembly]" )
{
    CHECK( assemblePreviewMessage( { "ordinary", "EHCP unrelated" }, 0 ).state == "unavailable" );
    CHECK( assemblePreviewMessage( firstChunk(), 6 ).state == "unavailable" );
}

TEST_CASE( "Explicit private log snapshot reassembly qualification", "[.private-preview-fixture]" )
{
    const auto path = qEnvironmentVariable( "CILOGG_PREVIEW_LOG_FIXTURE" );
    REQUIRE_FALSE( path.isEmpty() );
    QFile file( path );
    REQUIRE( file.open( QIODevice::ReadOnly ) );
    const auto bytes = file.read( 1024 * 1024 );
    const auto all = QString::fromUtf8( bytes ).split( '\n' );
    int target = -1;
    for ( int i = 0; i < all.size(); ++i )
        if ( all[ i ].contains( "EHCI001" ) ) {
            target = i;
            break;
        }
    REQUIRE( target >= 0 );
    const auto first = qMax( 0, target - 128 );
    const auto result = assemblePreviewMessage( all.mid( first, 640 ), target - first,
                                                static_cast<quint64>( first ) );
    QFile output( qEnvironmentVariable( "CILOGG_PREVIEW_FIXTURE_RESULT" ) );
    REQUIRE( output.open( QIODevice::WriteOnly ) );
    auto metadata = result.metadata();
    metadata[ "inputPrefixSha256" ] = QString::fromLatin1(
        QCryptographicHash::hash( bytes, QCryptographicHash::Sha256 ).toHex() );
    metadata[ "assembledSha256" ] = QString::fromLatin1(
        QCryptographicHash::hash( result.text.toUtf8(), QCryptographicHash::Sha256 ).toHex() );
    output.write( QJsonDocument( QJsonObject::fromVariantMap( metadata ) ).toJson() );
    INFO( result.reason.toStdString() );
    CHECK( result.state == "complete" );
    CHECK( result.expectedBytes == 3242 );
    CHECK( result.receivedBytes == 3242 );
}

namespace {
// A synthetic stream carrier: writes start with "@<writer>" (an optional blank follows), and
// the request line follows the writer's marker.
QVariantMap streamCarrier()
{
    return { { "name", "stream" },
             { "start", R"(@(?<writer>[0-9]+) (?<request>.*))" },
             { "writeMarker", R"(@(?<writer>[0-9]+) ?)" },
             { "protocol", "SAMPLE" },
             { "bodyPrefix", "MSG" },
             { "trailer", "END[0-9]{4}" } };
}
const QString StreamBody = QStringLiteral( "MSG001 first partsecondpart continuedEND1234" );
// Writer @3 sends the request; writer @9 interleaves; "@5" is an empty write of another writer
// that ends the last row.
QStringList streamRows( qint64 length = StreamBody.size(),
                        const QString& host = QStringLiteral( "Host: example.host" ),
                        const QString& lengthField = QStringLiteral( "Content-Length: %1" ) )
{
    QStringList payload{ "@3 PUT file.dat HTTP/1.1" };
    if ( !host.isEmpty() )
        payload << host;
    if ( !lengthField.isEmpty() )
        payload << lengthField.arg( length, 6, 10, QLatin1Char( '0' ) );
    payload << "" << "MSG001 first part" << "@9 unrelated diagnostic" << "@3 second@3 part"
            << " continued" << "@9 noise" << "@3 END1234@5";
    QStringList rows;
    for ( const auto& line : payload )
        rows << wrapped( line );
    return rows;
}
} // namespace

TEST_CASE( "A stream carrier joins one writer's writes across interleaved rows",
           "[previewassembly]" )
{
    const auto rows = streamRows();
    const QVariantList carriers{ streamCarrier() };
    const QVector<quint64> bodyRows{ 104, 106, 107, 109 };
    for ( const auto target : bodyRows ) {
        const auto result = assemblePreviewMessage( rows, static_cast<int>( target - 100 ), 100,
                                                    { "example.host" }, carriers );
        INFO( result.reason.toStdString() );
        CHECK( result.state == "complete" );
        CHECK( result.text == StreamBody );
        CHECK( result.protocol == "SAMPLE" );
        CHECK( result.flow == "stream:3" );
        CHECK( result.expectedBytes == StreamBody.toUtf8().size() );
        CHECK( result.receivedBytes == result.expectedBytes );
        CHECK( result.physicalLines == bodyRows );
    }
    // The header and the other writer's rows are not part of the message.
    CHECK( assemblePreviewMessage( rows, 5, 100, {}, carriers ).state == "unavailable" );
    CHECK( assemblePreviewMessage( rows, 0, 100, {}, carriers ).state == "unavailable" );
    // The carriers' protocols follow the built-in ones.
    CHECK( assembledPreviewProtocols( carriers )
           == assembledPreviewProtocols() + QStringList{ "SAMPLE" } );
    CHECK_FALSE( assembledPreviewProtocols().contains( "SAMPLE" ) );
}

TEST_CASE( "Stream carrier messages that do not fit never become complete", "[previewassembly]" )
{
    const QVariantList carriers{ streamCarrier() };
    const auto at = []( const QStringList& rows, const QVariantList& list,
                        const QStringList& hosts = {} ) {
        return assemblePreviewMessage( rows, static_cast<int>( rows.size() ) - 1, 0, hosts, list );
    };
    SECTION( "a longer Content-Length leaves the message incomplete" )
    {
        const auto result = at( streamRows( StreamBody.size() + 6 ), carriers );
        CHECK( result.state == "incomplete" );
        CHECK( result.receivedBytes == StreamBody.size() );
    }
    SECTION( "a shorter Content-Length is an overrun" )
    {
        const auto result = at( streamRows( StreamBody.size() - 4 ), carriers );
        CHECK( result.state == "incomplete" );
        CHECK( result.reason == "message_overrun" );
    }
    SECTION( "a request without a single Content-Length is no message" )
    {
        CHECK( at( streamRows( 0, "Host: example.host", {} ), carriers ).state == "unavailable" );
        auto twice = streamRows();
        twice.insert( 2, wrapped( "Content-Length: 44" ) );
        CHECK( at( twice, carriers ).state == "unavailable" );
    }
    SECTION( "the Host rule applies" )
    {
        CHECK( at( streamRows(), carriers, { "other.host" } ).state == "unavailable" );
        CHECK( at( streamRows( StreamBody.size(), {} ), carriers ).state == "unavailable" );
        CHECK( at( streamRows(), carriers, { "EXAMPLE.HOST" } ).state == "complete" );
    }
    SECTION( "the body prefix and the trailer are checked" )
    {
        auto prefix = streamCarrier();
        prefix[ "bodyPrefix" ] = "XYZ";
        const auto wrongPrefix = at( streamRows(), { prefix } );
        CHECK( wrongPrefix.state == "incomplete" );
        CHECK( wrongPrefix.reason == "invalid_message_prefix" );
        auto trailer = streamCarrier();
        trailer[ "trailer" ] = "END[0-9]{5}";
        const auto wrongTrailer = at( streamRows(), { trailer } );
        CHECK( wrongTrailer.state == "incomplete" );
        CHECK( wrongTrailer.reason == "invalid_message_trailer" );
        // Without both checks the length alone completes the message.
        auto plain = streamCarrier();
        plain.remove( "bodyPrefix" );
        plain.remove( "trailer" );
        CHECK( at( streamRows(), { plain } ).state == "complete" );
    }
    SECTION( "rows of the other direction do not continue a stream" )
    {
        auto rows = streamRows();
        for ( int row = 5; row < rows.size(); ++row )
            rows[ row ].replace( "[RX]", "[TX]" );
        const auto result = assemblePreviewMessage( rows, 4, 0, {}, carriers );
        CHECK( result.state == "incomplete" );
        CHECK( result.text == "MSG001 first part" );
        CHECK( at( rows, carriers ).state == "unavailable" );
    }
    SECTION( "a second start ends the stream" )
    {
        auto rows = streamRows();
        rows.insert( 7, wrapped( "@3 PUT other.dat HTTP/1.1" ) );
        const auto result = assemblePreviewMessage( rows, 4, 0, {}, carriers );
        CHECK( result.state == "incomplete" );
        CHECK( result.reason == "new_message" );
    }
    SECTION( "a request line must be HTTP" )
    {
        auto rows = streamRows();
        rows[ 0 ] = wrapped( "@3 PUT file.dat" );
        CHECK( at( rows, carriers ).state == "unavailable" );
    }
}

TEST_CASE( "Without valid stream carriers the stream rows are not assembled", "[previewassembly]" )
{
    const auto rows = streamRows();
    const auto last = static_cast<int>( rows.size() ) - 1;
    CHECK( assemblePreviewMessage( rows, last ).state == "unavailable" );
    auto broken = streamCarrier();
    broken[ "start" ] = "(unclosed";
    auto empty = streamCarrier();
    empty[ "writeMarker" ] = "(?<writer>[0-9]*)";
    const auto result = assemblePreviewMessage( rows, last, 0, {}, { broken, empty, 7 } );
    CHECK( result.state == "unavailable" );
    CHECK( assembledPreviewProtocols( { broken } ) == assembledPreviewProtocols() );
}

namespace {
QVariantMap carrierWith( const QString& key, const QString& value )
{
    auto carrier = streamCarrier();
    carrier[ key ] = value;
    return carrier;
}
} // namespace

TEST_CASE( "Stream carrier patterns that backtrack without bound are refused", "[previewassembly]" )
{
    CHECK( validAssemblyCarrier( streamCarrier() ) );
    CHECK_FALSE( validAssemblyCarrier( carrierWith( "writeMarker", R"((?<writer>(a+)+)\d)" ) ) );
    CHECK_FALSE(
        validAssemblyCarrier( carrierWith( "start", R"(@(?<writer>(\w*)*) (?<request>.*))" ) ) );
    CHECK_FALSE( validAssemblyCarrier( carrierWith( "trailer", R"((?:x+)*END)" ) ) );
    CHECK_FALSE( validAssemblyCarrier( carrierWith( "trailer", R"((?:[a-z]+|x){2,}END)" ) ) );
    // Bounded inner repeats, possessive and atomic groups do not backtrack without bound.
    CHECK( validAssemblyCarrier( carrierWith( "trailer", R"((?:[A-Z]{3}[0-9]+)?END[0-9]{4})" ) ) );
    CHECK( validAssemblyCarrier( carrierWith( "trailer", R"((?:x{1,3})+END)" ) ) );
    CHECK( validAssemblyCarrier( carrierWith( "trailer", R"((?>x+)+END)" ) ) );
    CHECK( validAssemblyCarrier( carrierWith( "trailer", R"((?:x++)*END)" ) ) );
    CHECK( validAssemblyCarrier(
        carrierWith( "start", R"([(+*]?@(?<writer>[0-9]+) (?<request>.*))" ) ) );
}

TEST_CASE( "A stream carrier scan stops at its time budget", "[previewassembly]" )
{
    // Past validation (the engine is called directly), a pattern that backtracks on every row:
    // nested repeats with no required character after them, on rows that almost match.
    const auto slow = carrierWith( "start", R"((?<writer>(a+)+)(?<request>))" );
    QStringList rows;
    for ( int i = 0; i < 1024; ++i )
        rows << wrapped( QString( 30, QLatin1Char( 'a' ) ) + '!' );
    QElapsedTimer timer;
    timer.start();
    const auto result = assemblePreviewMessage( rows, 5, 0, {}, { slow } );
    CHECK( timer.elapsed() < 3000 );
    CHECK( result.state == "limited" );
    CHECK( result.reason == "assembly_time_limit" );
}

TEST_CASE( "A row too long for carrier patterns ends the streams of its direction",
           "[previewassembly]" )
{
    const auto longRow = wrapped( "@3 " + QString( 70000, QLatin1Char( 'x' ) ) );
    auto rows = streamRows();
    rows.insert( 5, longRow );
    // Its writer and text cannot be read, so the message cannot be known complete.
    const auto before = assemblePreviewMessage( rows, 4, 0, {}, { streamCarrier() } );
    CHECK( before.state == "incomplete" );
    CHECK( before.reason == "row_limit" );
    const auto atRow = assemblePreviewMessage( rows, 5, 0, {}, { streamCarrier() } );
    CHECK( atRow.state == "incomplete" );
    CHECK( atRow.reason == "row_limit" );
    // A later short row of the writer never completes a message the long row may belong to.
    QStringList skipped;
    for ( const auto& line :
          { QStringLiteral( "@3 PUT file.dat HTTP/1.1" ), QStringLiteral( "Host: example.host" ),
            QStringLiteral( "Content-Length: 3" ), QString() } )
        skipped << wrapped( line );
    skipped << longRow << wrapped( "@3 abc" );
    const auto last = assemblePreviewMessage( skipped, 5, 0, {}, { streamCarrier() } );
    CHECK( last.state != "complete" );
    CHECK( last.text != "abc" );
    // A long row of the other direction leaves the stream alone.
    auto other = streamRows();
    other.insert( 5, QString( longRow ).replace( "[RX]", "[TX]" ) );
    CHECK( assemblePreviewMessage( other, 4, 0, {}, { streamCarrier() } ).state == "complete" );
}

TEST_CASE( "Alternatives under an unbounded repeat are refused", "[previewassembly]" )
{
    for ( const auto& [ key, pattern ] :
          { std::pair<QString, QString>{ "trailer", R"((?:a|a)*b)" },
            std::pair<QString, QString>{ "trailer", R"((?:a|ab)*c)" },
            std::pair<QString, QString>{ "trailer", R"((\w|\d)*x)" },
            std::pair<QString, QString>{ "trailer", R"(([a-z]|a)+b)" },
            std::pair<QString, QString>{ "trailer", R"((?:(?:a|b)c){2,}d)" },
            std::pair<QString, QString>{ "writeMarker", R"(@(?<writer>(?:[0-9]|1)+))" },
            std::pair<QString, QString>{ "start",
                                         R"(@(?<writer>[0-9]+) (?<request>(?:.|x)*))" } } ) {
        INFO( pattern.toStdString() );
        CHECK_FALSE( validAssemblyCarrier( carrierWith( key, pattern ) ) );
    }
    // Atomic, bounded or unrepeated alternatives do not backtrack without bound.
    for ( const auto& trailer : { R"((?>a|ab)*c)", R"((?:ab|cd)?END)", R"((?:ab|cd){1,3}END)",
                                  R"(END|FIN)", R"((?:a|b)*+c)" } ) {
        INFO( trailer );
        CHECK( validAssemblyCarrier( carrierWith( "trailer", trailer ) ) );
    }
}

TEST_CASE( "A match PCRE2 gives up on ends the stream of its row", "[previewassembly]" )
{
    // Past validation: a marker whose alternatives backtrack until PCRE2's match limit.
    auto rows = streamRows();
    rows.insert( 5, wrapped( QString( 200, QLatin1Char( '1' ) ) + "!x" ) );
    QElapsedTimer timer;
    timer.start();
    const auto result = assemblePreviewMessage(
        rows, 4, 0, {}, { carrierWith( "writeMarker", R"((?<writer>(?:1|1)*)!$)" ) } );
    const auto elapsed = timer.elapsed();
    INFO( "elapsed_ms=" << elapsed );
    CHECK( result.state == "incomplete" );
    CHECK( result.reason == "pattern_limit" );
    CHECK( elapsed < 2000 );
}

TEST_CASE( "The scan budget also holds within one row", "[previewassembly]" )
{
    // Past validation: each marker match backtracks a while before it succeeds, many per row.
    QStringList rows;
    for ( int i = 0; i < 5; ++i )
        rows << streamRows().at( i );
    QString row;
    for ( int i = 0; i < 1000; ++i )
        row += "@3" + QString( 18, QLatin1Char( 'a' ) ) + "!";
    rows << wrapped( row );
    QElapsedTimer timer;
    timer.start();
    const auto result = assemblePreviewMessage(
        rows, 4, 0, {}, { carrierWith( "writeMarker", R"(@(?<writer>[0-9]+)(?:(?:a|a)*b)?)" ) } );
    const auto elapsed = timer.elapsed();
    INFO( "elapsed_ms=" << elapsed );
    CHECK( result.reason == "assembly_time_limit" );
    CHECK( elapsed < 1500 );
}

TEST_CASE( "The scan budget holds for overlapping alternatives on every row", "[previewassembly]" )
{
    // Past validation: a start pattern that backtracks on every row until PCRE2 gives up.
    const auto slow = carrierWith( "start", R"((?<writer>(?:a|a)*)(?<request>))" );
    QStringList rows;
    for ( int i = 0; i < 1024; ++i )
        rows << wrapped( QString( 40, QLatin1Char( 'a' ) ) + '!' );
    QElapsedTimer timer;
    timer.start();
    const auto result = assemblePreviewMessage( rows, 5, 0, {}, { slow } );
    const auto elapsed = timer.elapsed();
    INFO( "elapsed_ms=" << elapsed );
    CHECK( result.reason == "assembly_time_limit" );
    CHECK( elapsed < 1000 );
}

TEST_CASE( "Measure single carrier pattern matches", "[.][previewassembly-measure]" )
{
    // Not a check: prints how long one match of an accepted pattern takes on long rows that
    // almost match (the required characters are there, the end is not).
    struct Case {
        QString pattern;
        QString unit;
        QString tail;
    };
    const QVector<Case> cases{
        { R"((?:a|a)*b)", "a", "b!" },   { R"((?:a|ab)*c)", "ab", "c!" },
        { R"((\w|\d)*x)", "1", "x!" },   { R"(.*.*.*x)", "x", "!" },
        { R"(\w*\w*\w*x)", "x", "!" },   { R"((?:a|b|ab)*c)", "ab", "c!" },
        { R"(([a-z]|a)*b)", "a", "b!" }, { R"(@(?<w>[0-9]+) ?)", "@1", "!" },
        { R"((a+)+b)", "a", "b!" },
    };
    for ( const auto& item : cases ) {
        bool slow = false;
        for ( const int length : { 256, 1024, 4096, 16384, 65536 } ) {
            if ( slow )
                break;
            QString row;
            while ( row.size() < length )
                row += item.unit;
            row.truncate( length - item.tail.size() );
            row += item.tail;
            const QRegularExpression anchored(
                QRegularExpression::anchoredPattern( item.pattern ) );
            const QRegularExpression plain( item.pattern );
            QElapsedTimer timer;
            timer.start();
            const auto whole = anchored.match( row );
            const auto anchoredMs = timer.elapsed();
            timer.restart();
            auto matches = plain.globalMatch( row );
            int count = 0;
            while ( matches.hasNext() && count < 100000 ) {
                matches.next();
                ++count;
            }
            const auto globalMs = timer.elapsed();
            slow = anchoredMs + globalMs > 20000;
            std::cout << "MEASURE length=" << length << " pattern=" << item.pattern.toStdString()
                      << " anchored_ms=" << anchoredMs << " anchored_match=" << whole.hasMatch()
                      << " anchored_valid=" << whole.isValid() << " global_ms=" << globalMs
                      << " global_matches=" << count << std::endl;
        }
    }
}

TEST_CASE( "A start in the other direction leaves a stream running", "[previewassembly]" )
{
    auto rows = streamRows();
    rows.insert( 7, QStringLiteral( "01/11/2026 09:51:00.175 [TX] - @9 PUT other.dat HTTP/1.1" ) );
    const auto result = assemblePreviewMessage( rows, 4, 0, {}, { streamCarrier() } );
    INFO( result.reason.toStdString() );
    CHECK( result.state == "complete" );
    CHECK( result.text == StreamBody );
}

TEST_CASE( "Every Content-Length field of a stream request counts", "[previewassembly]" )
{
    const auto at = []( const QStringList& rows ) {
        return assemblePreviewMessage( rows, static_cast<int>( rows.size() ) - 1, 0, {},
                                       { streamCarrier() } );
    };
    for ( const auto& extra :
          { QStringLiteral( "Content-Length: invalid" ), QStringLiteral( "content-length: 44" ),
            QStringLiteral( "CONTENT-LENGTH : 44" ), QStringLiteral( "Content-Length:" ) } ) {
        auto rows = streamRows();
        rows.insert( 3, wrapped( extra ) );
        INFO( extra.toStdString() );
        CHECK( at( rows ).state == "unavailable" );
    }
    auto malformed = streamRows( StreamBody.size(), "Host: example.host",
                                 QStringLiteral( "Content-Length: 4%1x" ) );
    CHECK( at( malformed ).state == "unavailable" );
    auto spaced = streamRows( StreamBody.size(), "Host: example.host",
                              QStringLiteral( "content-length : %1" ) );
    CHECK( at( spaced ).state == "complete" );
}

TEST_CASE( "An oversized stream keeps its rows and says so", "[previewassembly]" )
{
    const auto rows = streamRows( 70000 );
    const auto result = assemblePreviewMessage( rows, 6, 0, {}, { streamCarrier() } );
    CHECK( result.state == "limited" );
    CHECK( result.reason == "message_limit" );
    CHECK( result.physicalLines.contains( 6 ) );
    CHECK( result.expectedBytes == 70000 );
    CHECK( result.text.isEmpty() );
}

TEST_CASE( "A rejected stream request keeps its reason on its rows", "[previewassembly]" )
{
    const auto last = []( const QStringList& rows, const QStringList& hosts = {} ) {
        return assemblePreviewMessage( rows, static_cast<int>( rows.size() ) - 1, 0, hosts,
                                       { streamCarrier() } );
    };
    const auto missing = last( streamRows( 0, "Host: example.host", {} ) );
    CHECK( missing.state == "unavailable" );
    CHECK( missing.reason == "missing_content_length" );
    CHECK( missing.flow == "stream:3" );
    auto twice = streamRows();
    twice.insert( 3, wrapped( "Content-Length: invalid" ) );
    CHECK( last( twice ).reason == "invalid_content_length" );
    const auto host = last( streamRows(), { "other.host" } );
    CHECK( host.state == "unavailable" );
    CHECK( host.reason == "host_not_accepted" );
    // Such rows are no carrier message: they decode as they are.
    CHECK_FALSE( assemblyBlocksDecoding( host.metadata() ) );
    // The header rows of a rejected request carry the reason too.
    CHECK(
        assemblePreviewMessage( streamRows(), 1, 0, { "other.host" }, { streamCarrier() } ).reason
        == "host_not_accepted" );
    // A rejected request is not where a text preview starts.
    QStringList raw;
    for ( const auto& row : streamRows() )
        raw << row.mid( row.indexOf( "] - " ) + 4 );
    CHECK( previewMessageStartRow( raw, { "other.host" }, { streamCarrier() } ) == -1 );
}

TEST_CASE( "Reaching the message limit leaves kept streams assembling", "[previewassembly]" )
{
    const auto tx = []( const QString& line ) {
        return QString( wrapped( line ) ).replace( "[RX]", "[TX]" );
    };
    const auto txMessage = [ &tx ]( QStringList& rows ) {
        for ( const auto& line :
              { QStringLiteral( "@3 PUT file.dat HTTP/1.1" ),
                QStringLiteral( "Host: example.host" ), QStringLiteral( "Content-Length: 10" ),
                QString(), QStringLiteral( "@3 MSGEND1234" ) } )
            rows << tx( line );
        return static_cast<int>( rows.size() ) - 1;
    };
    // 63 TX messages, then the 64th message (RX) opens, then the 65th (TX) comes while the RX
    // message is still open, then the rest of the RX body.
    QStringList rows;
    for ( int i = 0; i < 63; ++i )
        txMessage( rows );
    for ( const auto& line :
          { QStringLiteral( "@3 PUT file.dat HTTP/1.1" ), QStringLiteral( "Host: example.host" ),
            QStringLiteral( "Content-Length: 10" ), QString(), QStringLiteral( "@3 MSG" ) } )
        rows << wrapped( line );
    const auto rxFirst = static_cast<int>( rows.size() ) - 1;
    const auto txLast = txMessage( rows );
    rows << wrapped( "@3 END1234" );
    const auto rxLast = static_cast<int>( rows.size() ) - 1;
    const QVariantList carriers{ streamCarrier() };
    for ( const int target : { rxFirst, rxLast } ) {
        INFO( "target=" << target );
        const auto rx = assemblePreviewMessage( rows, target, 0, {}, carriers );
        CHECK( rx.state == "complete" );
        CHECK( rx.text == "MSGEND1234" );
    }
    const auto over = assemblePreviewMessage( rows, txLast, 0, {}, carriers );
    CHECK( over.state == "limited" );
    CHECK( over.reason == "message_count_limit" );
}

TEST_CASE( "Refused and cut-off requests do not use up the message limit", "[previewassembly]" )
{
    const auto validMessage = []( QStringList& rows ) {
        for ( const auto& line :
              { QStringLiteral( "@3 PUT file.dat HTTP/1.1" ),
                QStringLiteral( "Host: example.host" ), QStringLiteral( "Content-Length: 10" ),
                QString(), QStringLiteral( "@3 MSGEND1234" ) } )
            rows << wrapped( line );
        return static_cast<int>( rows.size() ) - 1;
    };
    SECTION( "requests refused for a missing Content-Length" )
    {
        QStringList rows;
        for ( int i = 0; i < 70; ++i ) {
            for ( const auto& line : { QStringLiteral( "@3 PUT file.dat HTTP/1.1" ),
                                       QStringLiteral( "Host: example.host" ), QString() } )
                rows << wrapped( line );
        }
        const auto body = validMessage( rows );
        const auto result = assemblePreviewMessage( rows, body, 0, {}, { streamCarrier() } );
        INFO( result.reason.toStdString() );
        CHECK( result.state == "complete" );
        CHECK( result.text == "MSGEND1234" );
        // The first refusals still say why.
        CHECK( assemblePreviewMessage( rows, 1, 0, {}, { streamCarrier() } ).reason
               == "missing_content_length" );
    }
    SECTION( "requests cut off in their header by the next start" )
    {
        QStringList rows;
        for ( int i = 0; i < 70; ++i ) {
            for ( const auto& line : { QStringLiteral( "@3 PUT file.dat HTTP/1.1" ),
                                       QStringLiteral( "Host: example.host" ) } )
                rows << wrapped( line );
        }
        const auto body = validMessage( rows );
        const auto result = assemblePreviewMessage( rows, body, 0, {}, { streamCarrier() } );
        INFO( result.reason.toStdString() );
        CHECK( result.state == "complete" );
        CHECK( assemblePreviewMessage( rows, 1, 0, {}, { streamCarrier() } ).reason
               == "new_message" );
    }
    SECTION( "a refusal after 64 messages does not end the scan" )
    {
        QStringList rows;
        for ( int i = 0; i < 64; ++i )
            validMessage( rows );
        for ( const auto& line : { QStringLiteral( "@3 PUT file.dat HTTP/1.1" ),
                                   QStringLiteral( "Host: example.host" ), QString() } )
            rows << wrapped( line );
        const auto refused = static_cast<int>( rows.size() ) - 2;
        CHECK( assemblePreviewMessage( rows, refused, 0, {}, { streamCarrier() } ).reason
               == "missing_content_length" );
    }
}

TEST_CASE( "One framing's message limit does not hide the other framing", "[previewassembly]" )
{
    // 70 built-in fragment frames (past their limit of 64), then one carrier message.
    QStringList rows;
    QVector<int> frameBodies;
    for ( int i = 0; i < 70; ++i ) {
        auto payload = headers( Message.size(), Host );
        const auto headerBytes = payload.join( "\r\n" ).toUtf8().size() + 2;
        payload << Message;
        frameBodies << static_cast<int>( rows.size() ) + static_cast<int>( payload.size() ) - 1;
        chunk( rows, payload, headerBytes + Message.size(), 5000 + i );
    }
    const auto carrierBody = static_cast<int>( rows.size() ) + 4;
    for ( const auto& line :
          { QStringLiteral( "@3 PUT file.dat HTTP/1.1" ), QStringLiteral( "Host: example.host" ),
            QStringLiteral( "Content-Length: 10" ), QString(), QStringLiteral( "@3 MSGEND1234" ) } )
        rows << wrapped( line );
    REQUIRE( rows.size() <= 1024 );
    const QVariantList carriers{ streamCarrier() };

    const auto carrier = assemblePreviewMessage( rows, carrierBody, 0, {}, carriers );
    CHECK( carrier.state == "complete" );
    CHECK( carrier.text == "MSGEND1234" );
    const auto first = assemblePreviewMessage( rows, frameBodies.front(), 0, {}, carriers );
    CHECK( first.state == "complete" );
    CHECK( first.text == Message );
    const auto last = assemblePreviewMessage( rows, frameBodies.back(), 0, {}, carriers );
    CHECK( last.state == "limited" );
    CHECK( last.reason == "message_count_limit" );

    // The other way round: carriers past their limit leave the built-in frames alone.
    QStringList mixed;
    for ( int i = 0; i < 70; ++i ) {
        for ( const auto& line :
              { QStringLiteral( "@3 PUT file.dat HTTP/1.1" ),
                QStringLiteral( "Host: example.host" ), QStringLiteral( "Content-Length: 10" ),
                QString(), QStringLiteral( "@3 MSGEND1234" ) } )
            mixed << wrapped( line );
    }
    auto payload = headers( Message.size(), Host );
    const auto headerBytes = payload.join( "\r\n" ).toUtf8().size() + 2;
    payload << Message;
    const auto frameBody
        = static_cast<int>( mixed.size() ) + static_cast<int>( payload.size() ) - 1;
    chunk( mixed, payload, headerBytes + Message.size() );
    REQUIRE( mixed.size() <= 1024 );
    const auto frame = assemblePreviewMessage( mixed, frameBody, 0, {}, carriers );
    CHECK( frame.state == "complete" );
    CHECK( frame.text == Message );
    CHECK( assemblePreviewMessage( mixed, 69 * 5 + 4, 0, {}, carriers ).reason
           == "message_count_limit" );

    // Each carrier has its own limit: one carrier's 70 messages leave another carrier's alone.
    QStringList two;
    for ( int i = 0; i < 70; ++i ) {
        for ( const auto& line :
              { QStringLiteral( "@3 PUT file.dat HTTP/1.1" ),
                QStringLiteral( "Host: example.host" ), QStringLiteral( "Content-Length: 10" ),
                QString(), QStringLiteral( "@3 MSGEND1234" ) } )
            two << wrapped( line );
    }
    const auto otherBody = static_cast<int>( two.size() ) + 4;
    for ( const auto& line :
          { QStringLiteral( "%2 PUT file.dat HTTP/1.1" ), QStringLiteral( "Host: example.host" ),
            QStringLiteral( "Content-Length: 6" ), QString(), QStringLiteral( "%2 OTHER1" ) } )
        two << wrapped( line );
    const QVariantMap other{ { "name", "other" },
                             { "start", R"(%(?<writer>[0-9]+) (?<request>.*))" },
                             { "writeMarker", R"(%(?<writer>[0-9]+) ?)" },
                             { "protocol", "OTHER" } };
    const auto second = assemblePreviewMessage( two, otherBody, 0, {}, { streamCarrier(), other } );
    CHECK( second.state == "complete" );
    CHECK( second.protocol == "OTHER" );
    CHECK( second.text == "OTHER1" );
}

TEST_CASE( "Extended mode and PCRE2 verbs are refused in carrier patterns", "[previewassembly]" )
{
    // Extended mode makes blanks and `#` comments no text, and `(*...)` holds lookarounds and
    // match-ending verbs: the pattern check would count them as text.
    for ( const auto& [ key, pattern ] :
          { std::pair<QString, QString>{ "writeMarker", R"((?x)(?=@(?<writer>[0-9]+)) # marker)" },
            std::pair<QString, QString>{ "writeMarker", R"((?xx)@(?<writer>[0-9]+))" },
            std::pair<QString, QString>{ "writeMarker", R"((?ix)@(?<writer>[0-9]+))" },
            std::pair<QString, QString>{ "start", R"((?x:@(?<writer>[0-9]+)) (?<request>.*))" },
            std::pair<QString, QString>{ "trailer", R"((?^x)END)" },
            std::pair<QString, QString>{ "trailer", R"((?i-x)END)" },
            std::pair<QString, QString>{ "writeMarker", R"((*pla:@(?<writer>[0-9]+)))" },
            std::pair<QString, QString>{ "writeMarker", R"((*UCP)@(?<writer>[0-9]+))" },
            std::pair<QString, QString>{ "trailer", R"((*ACCEPT)END)" } } ) {
        INFO( key.toStdString() << ": " << pattern.toStdString() );
        CHECK_FALSE( validAssemblyCarrier( carrierWith( key, pattern ) ) );
    }
    // Other inline options do not change what the check reads; `x` as text is no option.
    for ( const auto& [ key, pattern ] :
          { std::pair<QString, QString>{ "writeMarker", R"((?i)@(?<writer>[0-9]+))" },
            std::pair<QString, QString>{ "writeMarker", R"((?i:@)(?<writer>[0-9]+))" },
            std::pair<QString, QString>{ "writeMarker", R"((?n)@(?<writer>[0-9]+))" },
            std::pair<QString, QString>{ "writeMarker", R"((?J)(?U)@(?<writer>[0-9]+))" },
            std::pair<QString, QString>{ "trailer", R"((?^i)END)" },
            std::pair<QString, QString>{ "writeMarker", R"(@[(?x)]?(?<writer>[0-9]+))" },
            std::pair<QString, QString>{ "trailer", R"(\Q(?x)\EEND)" },
            std::pair<QString, QString>{ "trailer", R"((?#x comment)END)" } } ) {
        INFO( key.toStdString() << ": " << pattern.toStdString() );
        CHECK( validAssemblyCarrier( carrierWith( key, pattern ) ) );
    }
}

TEST_CASE( "Messages kept before the count limit still assemble", "[previewassembly]" )
{
    SECTION( "stream carriers" )
    {
        // 70 messages of five rows each; the body row is the fifth.
        QStringList rows;
        for ( int i = 0; i < 70; ++i ) {
            const auto body = QString( "MSG%1END1234" ).arg( i, 3, 10, QLatin1Char( '0' ) );
            for ( const auto& line :
                  { QStringLiteral( "@3 PUT file.dat HTTP/1.1" ),
                    QStringLiteral( "Host: example.host" ),
                    QString( "Content-Length: %1" ).arg( body.size() ), QString(), "@3 " + body } )
                rows << wrapped( line );
        }
        const auto bodyRow = []( int message ) { return message * 5 + 4; };
        for ( const int message : { 0, 63 } ) {
            INFO( "message=" << message );
            const auto result
                = assemblePreviewMessage( rows, bodyRow( message ), 0, {}, { streamCarrier() } );
            CHECK( result.state == "complete" );
            CHECK( result.text
                   == QString( "MSG%1END1234" ).arg( message, 3, 10, QLatin1Char( '0' ) ) );
        }
        const auto later
            = assemblePreviewMessage( rows, bodyRow( 66 ), 0, {}, { streamCarrier() } );
        CHECK( later.state == "limited" );
        CHECK( later.reason == "message_count_limit" );
    }
    SECTION( "the built-in fragment framing" )
    {
        QStringList rows;
        QVector<int> bodies;
        for ( int i = 0; i < 66; ++i ) {
            auto payload = headers( Message.size(), Host );
            const auto headerBytes = payload.join( "\r\n" ).toUtf8().size() + 2;
            payload << Message;
            bodies << static_cast<int>( rows.size() ) + static_cast<int>( payload.size() ) - 1;
            chunk( rows, payload, headerBytes + Message.size(), 5000 + i );
        }
        for ( const int frame : { 0, 63 } ) {
            INFO( "frame=" << frame );
            const auto result = assemblePreviewMessage( rows, bodies[ frame ] );
            CHECK( result.state == "complete" );
            CHECK( result.text == Message );
        }
        const auto later = assemblePreviewMessage( rows, bodies[ 65 ] );
        CHECK( later.state == "limited" );
        CHECK( later.reason == "message_count_limit" );
    }
}

TEST_CASE( "A stream cut off in its header says so", "[previewassembly]" )
{
    // The snapshot ends before the header's empty line.
    const auto rows = streamRows().mid( 0, 3 );
    for ( int target : { 0, 1, 2 } ) {
        INFO( "target=" << target );
        const auto result = assemblePreviewMessage( rows, target, 100, {}, { streamCarrier() } );
        CHECK( result.state == "incomplete" );
        CHECK( result.reason == "header_incomplete" );
        CHECK( result.protocol == "SAMPLE" );
        CHECK( result.flow == "stream:3" );
        CHECK( result.physicalLines == QVector<quint64>{ 100, 101, 102 } );
    }
    // A header cut off by a new start says why, too.
    auto restarted = streamRows().mid( 0, 2 );
    restarted << wrapped( "@3 PUT other.dat HTTP/1.1" );
    const auto first = assemblePreviewMessage( restarted, 1, 0, {}, { streamCarrier() } );
    CHECK( first.state == "incomplete" );
    CHECK( first.reason == "new_message" );
    // Such a header is not where a text preview starts.
    QStringList raw;
    for ( const auto& row : rows )
        raw << row.mid( row.indexOf( "] - " ) + 4 );
    CHECK( previewMessageStartRow( raw, {}, { streamCarrier() } ) == -1 );
}

TEST_CASE( "A stream request may use any HTTP method token", "[previewassembly]" )
{
    auto rows = streamRows();
    rows[ 0 ] = wrapped( "@3 M-SEARCH * HTTP/1.1" );
    const auto result = assemblePreviewMessage( rows, 4, 0, {}, { streamCarrier() } );
    CHECK( result.state == "complete" );
    rows[ 0 ] = wrapped( "@3 PU(T file.dat HTTP/1.1" );
    CHECK( assemblePreviewMessage( rows, 4, 0, {}, { streamCarrier() } ).state == "unavailable" );
}

TEST_CASE( "An overrun stream does not keep text past its Content-Length", "[previewassembly]" )
{
    const auto rows = streamRows( StreamBody.size() - 4 );
    const auto result = assemblePreviewMessage( rows, 4, 0, {}, { streamCarrier() } );
    CHECK( result.reason == "message_overrun" );
    CHECK( result.receivedBytes > result.expectedBytes );
    CHECK( result.text.toUtf8().size() <= result.expectedBytes );
}

TEST_CASE( "Write markers must consume text", "[previewassembly]" )
{
    const auto lookahead = carrierWith( "writeMarker", R"((?=@(?<writer>[0-9]+)))" );
    CHECK_FALSE( validAssemblyCarrier( lookahead ) );
    CHECK_FALSE(
        validAssemblyCarrier( carrierWith( "writeMarker", R"((?=(?<writer>@[0-9]+)))" ) ) );
    CHECK_FALSE( validAssemblyCarrier( carrierWith( "writeMarker", R"(\b(?<writer>)|@)" ) ) );
    // \K drops what was matched so far: the marker would match no text.
    CHECK_FALSE( validAssemblyCarrier( carrierWith( "writeMarker", R"(@(?<writer>[0-9]+)\K)" ) ) );
    // Past validation, a marker that matches no text never completes a message with markers in it.
    const auto rows = streamRows();
    const auto result = assemblePreviewMessage( rows, 4, 0, {}, { lookahead } );
    CHECK( result.state != "complete" );
}

TEST_CASE( "The message start row comes from the assembled carrier body", "[previewassembly]" )
{
    QStringList rows{ "noise",
                      "@3 PUT file.dat HTTP/1.1",
                      "Host: example.host",
                      "Content-Length: 30",
                      "",
                      "@3 MSG001 first part",
                      "@9 x",
                      "@3 second@3 END1234@5" };
    CHECK( previewMessageStartRow( rows, {}, { streamCarrier() } ) == 5 );
    CHECK( previewMessageStartRow( rows, {}, {} ) == -1 );
    CHECK( previewMessageStartRow( rows, { "other.host" }, { streamCarrier() } ) == -1 );
}

TEST_CASE( "Any recognized assembly that is not complete blocks decoding", "[previewassembly]" )
{
    CHECK( assemblyBlocksDecoding( { { "protocol", "SAMPLE" }, { "state", "incomplete" } } ) );
    CHECK( assemblyBlocksDecoding( { { "protocol", "SAMPLE" }, { "state", "limited" } } ) );
    CHECK_FALSE( assemblyBlocksDecoding( { { "protocol", "SAMPLE" }, { "state", "complete" } } ) );
    CHECK_FALSE( assemblyBlocksDecoding( { { "state", "unavailable" } } ) );
    CHECK_FALSE( assemblyBlocksDecoding( {} ) );
    for ( const auto& protocol : assembledPreviewProtocols() )
        CHECK( assemblyBlocksDecoding( { { "protocol", protocol }, { "state", "incomplete" } } ) );
}
