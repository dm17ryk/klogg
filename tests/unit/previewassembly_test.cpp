// SPDX-License-Identifier: GPL-3.0-or-later
#include "previewassembly.h"
#include <QCryptographicHash>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <catch2/catch.hpp>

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
        const auto result = assemblePreviewMessage(
            rows, static_cast<int>( target - 100 ), 100, { "example.host" }, carriers );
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
        return assemblePreviewMessage( rows, static_cast<int>( rows.size() ) - 1, 0, hosts,
                                       list );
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

TEST_CASE( "Without valid stream carriers the stream rows are not assembled",
           "[previewassembly]" )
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
