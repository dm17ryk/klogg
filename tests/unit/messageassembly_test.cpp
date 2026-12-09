// Copyright (C) 2026 CILogg contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// MD02a (issue #61): envelope extraction, payload codecs and bounded message assembly.
// Every fixture here is synthetic: invented frames behind an invented "TEST" magic, framed by a
// test-only length-prefix framer. No captured payload, key or pack source is used.
#include "logrecordextractor.h"
#include "messagereassembly.h"

#include <catch2/catch.hpp>

#include <limits>

using namespace cilogg::logformat;

namespace {

const QString Prefix = QStringLiteral( "08/12/2026 10:00:00.000 [RX] - " );
const QString TxPrefix = QStringLiteral( "08/12/2026 10:00:00.000 [TX] - " );
constexpr quint64 PayloadStart = 31;

// DEC01's reference frame byte lengths, in the order of the decoder plan's table.
const int ReferenceLengths[] = { 99, 79, 152, 99, 73, 158, 99, 158, 151, 99, 158 };

// "TEST" + 3 hex digits of the body length + body: a frame of `length` bytes in all.
QByteArray syntheticFrame( int length, int seed = 0 )
{
    QByteArray frame = QByteArrayLiteral( "TEST" )
                       + QByteArray::number( length - 7, 16 ).toUpper().rightJustified( 3, '0' );
    for ( int i = 0; i < length - 7; ++i )
        frame.append( static_cast<char>( ( i * 37 + length + seed ) & 0xFF ) );
    return frame;
}

class LengthPrefixFramer : public MessageFramer {
  public:
    FrameVerdict frame( const QByteArray& pending ) const override
    {
        if ( !QByteArrayLiteral( "TEST" ).startsWith( pending.left( 4 ) ) )
            return FrameVerdict::notFrame();
        if ( pending.size() < 7 )
            return FrameVerdict::needMore( 7 - pending.size() );
        bool ok = false;
        const int body = pending.mid( 4, 3 ).toInt( &ok, 16 );
        if ( !ok )
            return FrameVerdict::notFrame();
        const qint64 total = 7 + body;
        return pending.size() >= total ? FrameVerdict::complete( total )
                                       : FrameVerdict::needMore( total - pending.size() );
    }
};

class FixedVerdictFramer : public MessageFramer {
  public:
    explicit FixedVerdictFramer( FrameVerdict verdict )
        : verdict_( verdict )
    {
    }
    FrameVerdict frame( const QByteArray& ) const override
    {
        return verdict_;
    }

  private:
    FrameVerdict verdict_;
};

ExtractionProfile envelopeProfile( PayloadCodec codec, quint64 revision = 0 )
{
    ExtractionProfile profile;
    profile.envelope = EnvelopeKind::TimestampDirection;
    profile.codec = codec;
    profile.revision = revision;
    return profile;
}

ExtractionProfile hexProfile( quint64 revision = 1 )
{
    return envelopeProfile( PayloadCodec::Hex, revision );
}

AnalysisLine record( quint64 line, const QString& text )
{
    return { line, text, std::nullopt };
}

AnalysisLine hexRecord( quint64 line, const QByteArray& bytes, bool tx = false )
{
    return record( line,
                   ( tx ? TxPrefix : Prefix ) + QString::fromLatin1( bytes.toHex().toUpper() ) );
}

QString hexText( const QByteArray& bytes )
{
    return Prefix + QString::fromLatin1( bytes.toHex() );
}

// A record of source `source`, generation `generation`, with its provenance. Its encoding is not
// UTF-8, so its file bytes stay unknown.
AnalysisLine sourcedRecord( quint64 line, const QString& text, const QUuid& source,
                            quint64 generation, bool provisional = false )
{
    AnalysisLine result = record( line, text );
    AnalysisLineProvenance provenance;
    provenance.snapshot.sourceId = source;
    provenance.snapshot.generation = generation;
    provenance.provisional = provisional;
    provenance.encoding = "UTF-16";
    result.provenance = provenance;
    return result;
}

MessageReassembler reassembler( ReassemblyLimits limits = {} )
{
    return MessageReassembler( std::make_shared<LengthPrefixFramer>(), limits );
}

FeedResult feedHex( MessageReassembler& assembler, const AnalysisLine& line,
                    const QString& endpoint = {}, quint64 revision = 1 )
{
    return assembler.feed( extractFragment( line, hexProfile( revision ) ), endpoint );
}

struct BadPayload {
    const char* payload;
    const char* reason;
    qint64 at;
};

void checkMalformed( const BadPayload& item, const ExtractionProfile& profile )
{
    CAPTURE( item.payload );
    const auto fragment
        = extractFragment( record( 0, Prefix + QString::fromLatin1( item.payload ) ), profile );
    CHECK( fragment.status == FragmentStatus::Malformed );
    CHECK( fragment.reason == QString::fromLatin1( item.reason ) );
    REQUIRE( fragment.errorAt );
    CHECK( *fragment.errorAt == item.at );
    CHECK( fragment.bytes.isEmpty() );
    CHECK( fragment.origins.empty() );
}

} // namespace

TEST_CASE( "MD02 envelopes keep the payload exactly as written", "[logformat][MD02]" )
{
    const auto literal = envelopeProfile( PayloadCodec::Literal );

    SECTION( "payload whitespace and backslashes are kept, no line ending is added" )
    {
        const auto fragment = extractFragment(
            record( 7, QStringLiteral( "01/02/2026 13:14:15.678 [TX] -  a\\b " ) ), literal );
        REQUIRE( fragment.status == FragmentStatus::Payload );
        CHECK( fragment.direction == FragmentDirection::Tx );
        CHECK( fragment.bytes == QByteArrayLiteral( " a\\b " ) );
        REQUIRE( fragment.timestamp );
        CHECK( fragment.timestamp->day == 1 );
        CHECK( fragment.timestamp->month == 2 );
        CHECK( fragment.timestamp->year == 2026 );
        CHECK( fragment.timestamp->hour == 13 );
        CHECK( fragment.timestamp->minute == 14 );
        CHECK( fragment.timestamp->second == 15 );
        CHECK( fragment.timestamp->millisecond == 678 );
        CHECK( fragment.payloadText.start == PayloadStart );
        CHECK( fragment.payloadText.length == 5u );
        REQUIRE( fragment.origins.size() == 5u );
        for ( size_t i = 0; i < 5; ++i ) {
            CHECK( fragment.origins[ i ].line == 7u );
            CHECK( fragment.origins[ i ].text.start == PayloadStart + i );
            CHECK( fragment.origins[ i ].text.length == 1u );
            CHECK_FALSE( fragment.origins[ i ].fileBytes );
        }
    }

    SECTION( "an empty payload is zero bytes" )
    {
        const auto fragment = extractFragment( record( 0, Prefix ), literal );
        CHECK( fragment.status == FragmentStatus::Payload );
        CHECK( fragment.bytes.isEmpty() );
    }

    SECTION( "records outside the envelope are not payload" )
    {
        for ( const auto& text :
              { QStringLiteral( "plain text" ), QStringLiteral( "08/12/2026 10:00:00.000 [RX] -" ),
                QStringLiteral( "08/12/2026 10:00:00.000 [XX] - 00" ),
                QStringLiteral( "8/12/2026 10:00:00.000 [RX] - 00" ),
                QStringLiteral( "08-12-2026 10:00:00.000 [RX] - 00" ) } ) {
            CAPTURE( text );
            CHECK( extractFragment( record( 0, text ), literal ).status
                   == FragmentStatus::NoEnvelope );
        }
    }

    SECTION( "an impossible date or time is malformed, never shifted" )
    {
        for ( const auto& text : { QStringLiteral( "31/02/2026 10:00:00.000 [RX] - x" ),
                                   QStringLiteral( "08/12/2026 24:00:00.000 [RX] - x" ),
                                   QStringLiteral( "08/12/2026 10:60:00.000 [RX] - x" ),
                                   QStringLiteral( "08/12/2026 10:00:60.000 [RX] - x" ) } ) {
            CAPTURE( text );
            const auto fragment = extractFragment( record( 0, text ), literal );
            CHECK( fragment.status == FragmentStatus::Malformed );
            CHECK( fragment.reason == QStringLiteral( "invalid_timestamp" ) );
            CHECK( fragment.bytes.isEmpty() );
        }
    }

    SECTION( "the whole record is the payload without an envelope" )
    {
        const auto fragment = extractFragment( record( 3, QStringLiteral( "AB" ) ), {} );
        CHECK( fragment.status == FragmentStatus::Payload );
        CHECK( fragment.direction == FragmentDirection::Unknown );
        CHECK_FALSE( fragment.timestamp );
        CHECK( fragment.bytes == QByteArrayLiteral( "AB" ) );
        CHECK( fragment.origins[ 0 ].text.start == 0u );
    }

    SECTION( "a record over the limit gives no bytes" )
    {
        const auto fragment = extractFragment(
            record( 0, QString( ExtractionProfile::MaxRecordChars + 1, QLatin1Char( 'x' ) ) ), {} );
        CHECK( fragment.status == FragmentStatus::TooLong );
        CHECK( fragment.bytes.isEmpty() );
    }

    SECTION( "the exclusion rule is explicit and named" )
    {
        auto profile = hexProfile();
        profile.exclude = QRegularExpression( QStringLiteral( "^#[0-9]+ " ) );
        profile.excludeName = QStringLiteral( "diagnostic" );
        const auto text = Prefix + QStringLiteral( "#12 0 INFO: x" );
        const auto excluded = extractFragment( record( 0, text ), profile );
        CHECK( excluded.status == FragmentStatus::Excluded );
        CHECK( excluded.reason == QStringLiteral( "diagnostic" ) );
        CHECK( excluded.bytes.isEmpty() );
        CHECK( excluded.payloadText.start == PayloadStart );
        // Without a rule the same record is malformed hex, not silently skipped.
        const auto unruled = extractFragment( record( 0, text ), hexProfile() );
        CHECK( unruled.status == FragmentStatus::Malformed );
        CHECK( unruled.reason == QStringLiteral( "invalid_hex_digit" ) );
    }

    SECTION( "provenance is carried" )
    {
        const auto source = QUuid::createUuid();
        const auto fragment = extractFragment(
            sourcedRecord( 4, Prefix + QStringLiteral( "x" ), source, 3, true ), literal );
        CHECK( fragment.sourceId == source );
        CHECK( fragment.generation == 3u );
        CHECK( fragment.provisional );
    }
}

TEST_CASE( "DEC05 codecs map every byte to its UTF-16 units and file bytes",
           "[logformat][MD02][DEC05]" )
{
    SECTION( "literal UTF-8 with two-, three- and four-byte characters" )
    {
        // U+00E9, U+20AC and U+1F600 (a surrogate pair).
        const QString payload = QString::fromUtf8( "\xC3\xA9\xE2\x82\xAC\xF0\x9F\x98\x80" );
        const auto fragment = extractFragment( record( 0, Prefix + payload ),
                                               envelopeProfile( PayloadCodec::Literal ) );
        REQUIRE( fragment.status == FragmentStatus::Payload );
        CHECK( fragment.bytes == QByteArray( "\xC3\xA9\xE2\x82\xAC\xF0\x9F\x98\x80" ) );
        REQUIRE( fragment.origins.size() == 9u );
        const std::pair<quint64, quint64> spans[] = { { 31, 1 }, { 31, 1 }, { 32, 1 },
                                                      { 32, 1 }, { 32, 1 }, { 33, 2 },
                                                      { 33, 2 }, { 33, 2 }, { 33, 2 } };
        for ( size_t i = 0; i < 9; ++i ) {
            CAPTURE( i );
            CHECK( fragment.origins[ i ].text.start == spans[ i ].first );
            CHECK( fragment.origins[ i ].text.length == spans[ i ].second );
            CHECK( fragment.origins[ i ].shared );
        }
    }

    SECTION( "a lone surrogate cannot be encoded" )
    {
        QString payload = QStringLiteral( "ab" );
        payload.insert( 1, QChar( 0xD800 ) );
        const auto fragment = extractFragment( record( 0, Prefix + payload ),
                                               envelopeProfile( PayloadCodec::Literal ) );
        CHECK( fragment.status == FragmentStatus::Malformed );
        CHECK( fragment.reason == QStringLiteral( "unencodable_text" ) );
        REQUIRE( fragment.errorAt );
        CHECK( *fragment.errorAt == 32 );
        CHECK( fragment.bytes.isEmpty() );
        CHECK( fragment.origins.empty() );
    }

    SECTION( "file bytes of a UTF-8 CRLF record, whose CR is the terminator's" )
    {
        const QString payload = QString::fromUtf8( "a\xC3\xA9\xF0\x9F\x98\x80" );
        auto line = record( 9, Prefix + payload + QLatin1Char( '\r' ) );
        AnalysisLineProvenance provenance;
        provenance.encoding = "UTF-8";
        provenance.terminatorBytes = "\r\n";
        // 31 ASCII prefix bytes, 1 + 2 + 4 payload bytes, CR LF.
        provenance.bytes = { 1000, 1040 };
        line.provenance = provenance;
        const auto fragment = extractFragment( line, envelopeProfile( PayloadCodec::Literal ) );
        REQUIRE( fragment.status == FragmentStatus::Payload );
        CHECK( fragment.bytes == QByteArray( "a\xC3\xA9\xF0\x9F\x98\x80" ) );
        CHECK( fragment.payloadText.length == 4u ); // the CR is not payload
        REQUIRE( fragment.origins.size() == 7u );
        const std::pair<quint64, quint64> files[]
            = { { 1031, 1032 }, { 1032, 1034 }, { 1032, 1034 }, { 1034, 1038 },
                { 1034, 1038 }, { 1034, 1038 }, { 1034, 1038 } };
        for ( size_t i = 0; i < 7; ++i ) {
            CAPTURE( i );
            REQUIRE( fragment.origins[ i ].fileBytes );
            CHECK( fragment.origins[ i ].fileBytes->begin == files[ i ].first );
            CHECK( fragment.origins[ i ].fileBytes->endExclusive == files[ i ].second );
        }
    }

    SECTION( "a CR is the terminator's only when the encoded terminator is CR LF" )
    {
        const QByteArray payload = QByteArrayLiteral( "\x01\xAB" );
        const auto withTerminator = [ & ]( const QByteArray& terminator, const char* encoding ) {
            auto line = record( 3, hexText( payload ) + QLatin1Char( '\r' ) );
            AnalysisLineProvenance provenance;
            provenance.encoding = encoding;
            provenance.terminatorBytes = terminator;
            line.provenance = provenance;
            return extractFragment( line, hexProfile() );
        };
        for ( const auto& [ terminator, encoding ] :
              { std::pair{ QByteArray( "\r\n", 2 ), "UTF-8" },
                std::pair{ QByteArray( "\r\0\n\0", 4 ), "UTF-16LE" },
                std::pair{ QByteArray( "\0\r\0\n", 4 ), "UTF-16BE" },
                std::pair{ QByteArray( "\r\0\0\0\n\0\0\0", 8 ), "UTF-32LE" } } ) {
            CAPTURE( encoding );
            const auto fragment = withTerminator( terminator, encoding );
            REQUIRE( fragment.status == FragmentStatus::Payload );
            CHECK( fragment.bytes == payload );
            CHECK( fragment.payloadText.length == 4u );
        }
        // An LF terminator leaves the CR in the payload, where it is not hex.
        const auto lfOnly = withTerminator( QByteArray( "\n\0", 2 ), "UTF-16LE" );
        CHECK( lfOnly.status == FragmentStatus::Malformed );
        CHECK( lfOnly.reason == QStringLiteral( "invalid_hex_digit" ) );
    }

    SECTION( "file bytes stay unknown when the provenance does not prove them" )
    {
        const auto literal = envelopeProfile( PayloadCodec::Literal );
        auto utf8 = record( 0, Prefix + QStringLiteral( "ab" ) );
        AnalysisLineProvenance provenance;
        provenance.encoding = "UTF-8";
        provenance.terminatorBytes = "\n";
        provenance.bytes = { 0, 34 };
        utf8.provenance = provenance;
        CHECK( extractFragment( utf8, literal ).origins[ 0 ].fileBytes );

        auto otherEncoding = utf8;
        otherEncoding.provenance->encoding = "ISO-8859-1";
        CHECK_FALSE( extractFragment( otherEncoding, literal ).origins[ 0 ].fileBytes );

        auto withBom = utf8; // a BOM's 3 bytes are in the record but not in its text
        withBom.provenance->bytes = { 0, 37 };
        CHECK_FALSE( extractFragment( withBom, literal ).origins[ 0 ].fileBytes );

        auto replaced = record( 0, Prefix + QString( QChar( 0xFFFD ) ) );
        replaced.provenance = provenance;
        replaced.provenance->bytes = { 0, 35 };
        CHECK_FALSE( extractFragment( replaced, literal ).origins[ 0 ].fileBytes );
    }

    SECTION( "hex: pairs only, and a separator only where declared" )
    {
        const auto hex = envelopeProfile( PayloadCodec::Hex );
        auto spaced = hex;
        spaced.hexSeparator = QLatin1Char( ' ' );

        const auto plain = extractFragment( record( 0, Prefix + QStringLiteral( "0aFF00" ) ), hex );
        REQUIRE( plain.status == FragmentStatus::Payload );
        CHECK( plain.bytes == QByteArray( "\x0A\xFF\x00", 3 ) );
        CHECK( plain.origins[ 2 ].text.start == 35u );
        CHECK( plain.origins[ 2 ].text.length == 2u );
        CHECK_FALSE( plain.origins[ 2 ].shared );

        const auto separated
            = extractFragment( record( 0, Prefix + QStringLiteral( "0a ff 00" ) ), spaced );
        REQUIRE( separated.status == FragmentStatus::Payload );
        CHECK( separated.bytes == QByteArray( "\x0A\xFF\x00", 3 ) );
        CHECK( separated.origins[ 1 ].text.start == 34u );
        CHECK( separated.origins[ 2 ].text.start == 37u );

        // Presentation spaces are not bytes, and odd digits are never padded or repaired.
        for ( const auto& item : { BadPayload{ "0a f", "invalid_hex_digit", 33 },
                                   BadPayload{ "0aF", "odd_hex_digits", 33 },
                                   BadPayload{ "0g", "invalid_hex_digit", 32 } } )
            checkMalformed( item, hex );
        for ( const auto& item : { BadPayload{ "0a ff 0", "odd_hex_digits", 37 },
                                   BadPayload{ "0aff", "invalid_hex_separator", 33 },
                                   BadPayload{ "0a  ff", "invalid_hex_separator", 34 },
                                   BadPayload{ "0a ", "invalid_hex_separator", 33 },
                                   BadPayload{ " 0a", "invalid_hex_separator", 31 } } )
            checkMalformed( item, spaced );
    }

    SECTION( "base64: strict, canonical, each byte mapped to its group" )
    {
        const auto base64 = envelopeProfile( PayloadCodec::Base64 );
        const auto groups
            = extractFragment( record( 0, Prefix + QStringLiteral( "TWFuTWE=" ) ), base64 );
        REQUIRE( groups.status == FragmentStatus::Payload );
        CHECK( groups.bytes == QByteArrayLiteral( "ManMa" ) );
        CHECK( groups.origins[ 0 ].text.start == 31u );
        CHECK( groups.origins[ 2 ].text.start == 31u );
        CHECK( groups.origins[ 3 ].text.start == 35u );
        CHECK( groups.origins[ 4 ].text.length == 4u );
        CHECK( groups.origins[ 4 ].shared );

        const auto single = extractFragment( record( 0, Prefix + QStringLiteral( "TQ==" ) ), base64 );
        REQUIRE( single.status == FragmentStatus::Payload );
        CHECK( single.bytes == QByteArrayLiteral( "M" ) );
        CHECK_FALSE( single.origins[ 0 ].shared );

        for ( const auto& item : { BadPayload{ "TWFuTWE=TQ==", "invalid_base64", 38 },
                                   BadPayload{ "TWF", "invalid_base64", 31 },
                                   BadPayload{ "TW=u", "invalid_base64", 33 },
                                   BadPayload{ "T===", "invalid_base64", 32 },
                                   BadPayload{ "TW Fu", "invalid_base64", 35 },
                                   BadPayload{ "TWF*", "invalid_base64", 34 },
                                   BadPayload{ "TR==", "noncanonical_base64", 32 },
                                   BadPayload{ "TWF=", "noncanonical_base64", 33 } } )
            checkMalformed( item, base64 );
    }

    SECTION( "escapes: the declared set only" )
    {
        const auto escapes = envelopeProfile( PayloadCodec::Escapes );
        const auto fragment = extractFragment(
            record( 0, Prefix + QStringLiteral( "a\\\\b\\x00\\r\\n\\t\\0" ) ), escapes );
        REQUIRE( fragment.status == FragmentStatus::Payload );
        CHECK( fragment.bytes == QByteArray( "a\\b\x00\r\n\t\x00", 8 ) );
        CHECK( fragment.origins[ 1 ].text.start == 32u );
        CHECK( fragment.origins[ 1 ].text.length == 2u );
        CHECK( fragment.origins[ 3 ].text.start == 35u );
        CHECK( fragment.origins[ 3 ].text.length == 4u );

        for ( const auto& item : { BadPayload{ "\\q", "unknown_escape", 31 },
                                   BadPayload{ "abc\\", "truncated_escape", 34 },
                                   BadPayload{ "\\x4", "truncated_escape", 31 },
                                   BadPayload{ "\\x", "truncated_escape", 31 },
                                   BadPayload{ "\\xZ1", "invalid_hex_digit", 33 },
                                   BadPayload{ "\\x1Z", "invalid_hex_digit", 34 } } )
            checkMalformed( item, escapes );
    }
}

TEST_CASE( "DEC01 reference frame lengths assemble from every split with exact provenance",
           "[logformat][MD02][DEC01]" )
{
    SECTION( "every two-record split of each reference frame" )
    {
        for ( const int length : ReferenceLengths ) {
            const auto frame = syntheticFrame( length );
            REQUIRE( frame.size() == length );
            for ( int split = 1; split < length; ++split ) {
                CAPTURE( length, split );
                auto assembler = reassembler();
                const auto first = feedHex( assembler, hexRecord( 10, frame.left( split ) ) );
                REQUIRE( first.accepted );
                REQUIRE( first.messages.empty() );
                const auto second = feedHex( assembler, hexRecord( 11, frame.mid( split ) ) );
                REQUIRE( second.accepted );
                REQUIRE( second.messages.size() == 1u );
                const auto& message = second.messages.front();
                REQUIRE( message.status == MessageStatus::Complete );
                REQUIRE( message.content.bytes() == frame );
                const auto& origins = message.content.origins();
                REQUIRE( origins.size() == static_cast<size_t>( length ) );
                for ( int i = 0; i < length; ++i ) {
                    const bool head = i < split;
                    const auto at = static_cast<size_t>( i );
                    REQUIRE( origins[ at ].line == ( head ? 10u : 11u ) );
                    REQUIRE( origins[ at ].text.start
                             == PayloadStart + 2u * static_cast<quint64>( head ? i : i - split ) );
                    REQUIRE( origins[ at ].text.length == 2u );
                }
                CHECK( message.content.lines() == std::vector<quint64>{ 10, 11 } );
                CHECK( assembler.flowCount() == 0 );
                CHECK( assembler.pendingBytes() == 0 );
            }
        }
    }

    SECTION( "one record per byte" )
    {
        const auto frame = syntheticFrame( 99 );
        auto assembler = reassembler();
        std::vector<AssembledMessage> messages;
        for ( int i = 0; i < frame.size(); ++i ) {
            auto result
                = feedHex( assembler, hexRecord( static_cast<quint64>( i ), frame.mid( i, 1 ) ) );
            REQUIRE( result.accepted );
            for ( auto& message : result.messages )
                messages.push_back( std::move( message ) );
        }
        REQUIRE( messages.size() == 1u );
        CHECK( messages[ 0 ].content.bytes() == frame );
        CHECK( messages[ 0 ].content.lines().size() == 99u );
        CHECK( messages[ 0 ].content.origins()[ 98 ].line == 98u );
        CHECK( messages[ 0 ].content.origins()[ 98 ].text.start == PayloadStart );
    }

    SECTION( "all eleven frames in one record" )
    {
        QByteArray all;
        for ( const int length : ReferenceLengths )
            all += syntheticFrame( length );
        auto assembler = reassembler();
        const auto result = feedHex( assembler, hexRecord( 5, all ) );
        REQUIRE( result.messages.size() == 11u );
        quint64 offset = 0;
        for ( size_t i = 0; i < 11; ++i ) {
            const auto& message = result.messages[ i ];
            CHECK( message.status == MessageStatus::Complete );
            CHECK( message.content.bytes() == syntheticFrame( ReferenceLengths[ i ] ) );
            CHECK( message.content.origins().front().text.start == PayloadStart + 2 * offset );
            offset += static_cast<quint64>( ReferenceLengths[ i ] );
        }
        CHECK( assembler.flowCount() == 0 );
    }
}

TEST_CASE( "DEC02 split messages stay in their source, endpoint and direction",
           "[logformat][MD02][DEC02]" )
{
    const auto a = syntheticFrame( 73, 1 );
    const auto b = syntheticFrame( 79, 2 );

    SECTION( "interleaved directions" )
    {
        auto assembler = reassembler();
        CHECK( feedHex( assembler, hexRecord( 0, a.left( 30 ) ) ).messages.empty() );
        CHECK( feedHex( assembler, hexRecord( 1, b.left( 40 ), true ) ).messages.empty() );
        const auto rx = feedHex( assembler, hexRecord( 2, a.mid( 30 ) ) );
        const auto tx = feedHex( assembler, hexRecord( 3, b.mid( 40 ), true ) );
        REQUIRE( rx.messages.size() == 1u );
        REQUIRE( tx.messages.size() == 1u );
        CHECK( rx.messages[ 0 ].content.bytes() == a );
        CHECK( rx.messages[ 0 ].flow.direction == FragmentDirection::Rx );
        CHECK( rx.messages[ 0 ].content.lines() == std::vector<quint64>{ 0, 2 } );
        CHECK( tx.messages[ 0 ].content.bytes() == b );
        CHECK( tx.messages[ 0 ].flow.direction == FragmentDirection::Tx );
        CHECK( tx.messages[ 0 ].content.lines() == std::vector<quint64>{ 1, 3 } );
    }

    SECTION( "interleaved endpoints, and an unidentified device kept apart" )
    {
        auto assembler = reassembler();
        feedHex( assembler, hexRecord( 0, a.left( 10 ) ), QStringLiteral( "dev1" ) );
        feedHex( assembler, hexRecord( 1, b.left( 10 ) ), QStringLiteral( "dev2" ) );
        feedHex( assembler, hexRecord( 2, a.left( 10 ) ) );
        CHECK( assembler.flowCount() == 3 );
        const auto one = feedHex( assembler, hexRecord( 3, a.mid( 10 ) ), QStringLiteral( "dev1" ) );
        const auto two = feedHex( assembler, hexRecord( 4, b.mid( 10 ) ), QStringLiteral( "dev2" ) );
        REQUIRE( one.messages.size() == 1u );
        REQUIRE( two.messages.size() == 1u );
        CHECK( one.messages[ 0 ].flow.endpoint == QStringLiteral( "dev1" ) );
        CHECK( one.messages[ 0 ].content.bytes() == a );
        CHECK( two.messages[ 0 ].flow.endpoint == QStringLiteral( "dev2" ) );
        CHECK( two.messages[ 0 ].content.bytes() == b );
        const auto rest = assembler.finish();
        REQUIRE( rest.size() == 1u );
        CHECK( rest[ 0 ].flow.endpoint.isEmpty() );
        CHECK( rest[ 0 ].status == MessageStatus::Incomplete );
        CHECK( rest[ 0 ].reason == QStringLiteral( "end_of_input" ) );
        CHECK( rest[ 0 ].missingBytes == 63 );
        CHECK( rest[ 0 ].content.bytes() == a.left( 10 ) );
    }

    SECTION( "interleaved sources" )
    {
        const auto first = QUuid::createUuid();
        const auto second = QUuid::createUuid();
        auto assembler = reassembler();
        CHECK( assembler
                   .feed( extractFragment( sourcedRecord( 0, hexText( a.left( 20 ) ), first, 1 ),
                                           hexProfile() ) )
                   .messages.empty() );
        CHECK( assembler
                   .feed( extractFragment( sourcedRecord( 0, hexText( b.left( 20 ) ), second, 1 ),
                                           hexProfile() ) )
                   .messages.empty() );
        const auto done = assembler.feed(
            extractFragment( sourcedRecord( 1, hexText( a.mid( 20 ) ), first, 1 ), hexProfile() ) );
        REQUIRE( done.messages.size() == 1u );
        CHECK( done.messages[ 0 ].flow.sourceId == first );
        CHECK( done.messages[ 0 ].content.bytes() == a );
        CHECK( assembler.flowCount() == 1 );
    }

    SECTION( "profile revisions never mix" )
    {
        auto assembler = reassembler();
        feedHex( assembler, hexRecord( 0, a.left( 20 ) ), {}, 1 );
        // Revision 2 sees only the tail, which is not a frame; revision 1 still waits.
        const auto other = feedHex( assembler, hexRecord( 1, a.mid( 20 ) ), {}, 2 );
        REQUIRE( other.messages.size() == 1u );
        CHECK( other.messages[ 0 ].status == MessageStatus::Unframed );
        CHECK( other.messages[ 0 ].flow.profileRevision == 2u );
        CHECK( assembler.flowCount() == 1 );
        CHECK( assembler.pendingBytes() == 20 );
    }

    SECTION( "several frames and a partial one in one fragment" )
    {
        auto assembler = reassembler();
        const auto result = feedHex( assembler, hexRecord( 0, a + b + a.left( 9 ) ) );
        REQUIRE( result.messages.size() == 2u );
        CHECK( result.messages[ 0 ].content.bytes() == a );
        CHECK( result.messages[ 1 ].content.bytes() == b );
        CHECK( assembler.pendingBytes() == 9 );
        const auto rest = feedHex( assembler, hexRecord( 1, a.mid( 9 ) ) );
        REQUIRE( rest.messages.size() == 1u );
        CHECK( rest.messages[ 0 ].content.bytes() == a );
        CHECK( rest.messages[ 0 ].content.lines() == std::vector<quint64>{ 0, 1 } );
    }
}

TEST_CASE( "MD02 assembly is bounded and never invents bytes or completeness",
           "[logformat][MD02]" )
{
    const auto frame = syntheticFrame( 99 );
    const FlowKey rxFlow{ {}, 0, {}, FragmentDirection::Rx, 1 };

    SECTION( "a gap ends the flow incomplete, with what is missing" )
    {
        auto assembler = reassembler();
        feedHex( assembler, hexRecord( 0, frame.left( 40 ) ) );
        CHECK( assembler.interrupt( FlowKey{}, QStringLiteral( "missing_records" ) ).empty() );
        const auto ended = assembler.interrupt( rxFlow, QStringLiteral( "missing_records" ) );
        REQUIRE( ended.size() == 1u );
        CHECK( ended[ 0 ].status == MessageStatus::Incomplete );
        CHECK( ended[ 0 ].reason == QStringLiteral( "missing_records" ) );
        CHECK( ended[ 0 ].missingBytes == 59 );
        CHECK( ended[ 0 ].content.bytes() == frame.left( 40 ) );
        // The next frame starts afresh.
        CHECK( feedHex( assembler, hexRecord( 1, frame ) ).messages.size() == 1u );
    }

    SECTION( "an unreadable record interrupts its flow" )
    {
        auto assembler = reassembler();
        feedHex( assembler, hexRecord( 0, frame.left( 40 ) ) );
        const auto bad = feedHex( assembler, record( 1, Prefix + QStringLiteral( "0" ) ) );
        CHECK_FALSE( bad.accepted );
        CHECK( bad.reason == QStringLiteral( "unreadable_record" ) );
        REQUIRE( bad.messages.size() == 1u );
        CHECK( bad.messages[ 0 ].status == MessageStatus::Incomplete );
        CHECK( bad.messages[ 0 ].reason == QStringLiteral( "unreadable_record" ) );
        // The rest of the frame alone is not a frame.
        const auto tail = feedHex( assembler, hexRecord( 2, frame.mid( 40 ) ) );
        REQUIRE( tail.messages.size() == 1u );
        CHECK( tail.messages[ 0 ].status == MessageStatus::Unframed );
        CHECK( tail.messages[ 0 ].reason == QStringLiteral( "not_a_frame" ) );
    }

    SECTION( "an excluded diagnostic and an unrelated row do not break the stream" )
    {
        auto profile = hexProfile();
        profile.exclude = QRegularExpression( QStringLiteral( "^#[0-9]+ " ) );
        profile.excludeName = QStringLiteral( "diagnostic" );
        auto assembler = reassembler();
        CHECK( assembler.feed( extractFragment( hexRecord( 0, frame.left( 50 ) ), profile ) )
                   .accepted );
        const auto excluded = assembler.feed(
            extractFragment( record( 1, Prefix + QStringLiteral( "#3 0 INFO: CN" ) ), profile ) );
        CHECK( excluded.accepted );
        CHECK( excluded.reason == QStringLiteral( "excluded" ) );
        const auto unrelated = assembler.feed(
            extractFragment( record( 2, QStringLiteral( "boot banner" ) ), profile ) );
        CHECK_FALSE( unrelated.accepted );
        CHECK( unrelated.reason == QStringLiteral( "not_in_stream" ) );
        const auto done
            = assembler.feed( extractFragment( hexRecord( 3, frame.mid( 50 ) ), profile ) );
        REQUIRE( done.messages.size() == 1u );
        CHECK( done.messages[ 0 ].status == MessageStatus::Complete );
        CHECK( done.messages[ 0 ].content.lines() == std::vector<quint64>{ 0, 3 } );
    }

    SECTION( "a provisional record waits until it is complete" )
    {
        const auto source = QUuid::createUuid();
        auto assembler = reassembler();
        const auto early = assembler.feed(
            extractFragment( sourcedRecord( 0, hexText( frame ), source, 1, true ), hexProfile() ) );
        CHECK_FALSE( early.accepted );
        CHECK( early.reason == QStringLiteral( "provisional_record" ) );
        CHECK( assembler.flowCount() == 0 );
        CHECK( assembler
                   .feed( extractFragment( sourcedRecord( 0, hexText( frame ), source, 1 ),
                                           hexProfile() ) )
                   .messages.size()
               == 1u );
    }

    SECTION( "a provisional tail that is malformed for now does not end the flow" )
    {
        const auto source = QUuid::createUuid();
        auto assembler = reassembler();
        assembler.feed( extractFragment( sourcedRecord( 0, hexText( frame.left( 40 ) ), source, 1 ),
                                         hexProfile() ) );
        // The writer has written one hex digit of the next record so far.
        const auto partial = extractFragment(
            sourcedRecord( 1, hexText( frame.mid( 40 ) ).left( static_cast<int>( PayloadStart ) + 1 ), source, 1, true ),
            hexProfile() );
        REQUIRE( partial.status == FragmentStatus::Malformed );
        const auto early = assembler.feed( partial );
        CHECK_FALSE( early.accepted );
        CHECK( early.reason == QStringLiteral( "provisional_record" ) );
        CHECK( early.messages.empty() );
        CHECK( assembler.pendingBytes() == 40 );
        const auto done = assembler.feed( extractFragment(
            sourcedRecord( 1, hexText( frame.mid( 40 ) ), source, 1 ), hexProfile() ) );
        REQUIRE( done.messages.size() == 1u );
        CHECK( done.messages[ 0 ].status == MessageStatus::Complete );
        CHECK( done.messages[ 0 ].content.bytes() == frame );
    }

    SECTION( "an oversized record interrupts the flow of its direction" )
    {
        auto assembler = reassembler();
        feedHex( assembler, hexRecord( 0, frame.left( 40 ) ) );
        feedHex( assembler, hexRecord( 1, frame.left( 40 ), true ) );
        const auto huge = extractFragment(
            record( 2, Prefix + QString( ExtractionProfile::MaxRecordChars, QLatin1Char( '0' ) ) ),
            hexProfile() );
        REQUIRE( huge.status == FragmentStatus::TooLong );
        CHECK( huge.direction == FragmentDirection::Rx );
        const auto bad = assembler.feed( huge );
        CHECK_FALSE( bad.accepted );
        REQUIRE( bad.messages.size() == 1u );
        CHECK( bad.messages[ 0 ].flow.direction == FragmentDirection::Rx );
        CHECK( bad.messages[ 0 ].status == MessageStatus::Incomplete );
        CHECK( bad.messages[ 0 ].reason == QStringLiteral( "unreadable_record" ) );
        // The TX flow is untouched and completes.
        const auto tx = feedHex( assembler, hexRecord( 3, frame.mid( 40 ), true ) );
        REQUIRE( tx.messages.size() == 1u );
        CHECK( tx.messages[ 0 ].status == MessageStatus::Complete );
    }

    SECTION( "a rewrite ends the older generation's flows" )
    {
        const auto source = QUuid::createUuid();
        auto assembler = reassembler();
        assembler.feed( extractFragment( sourcedRecord( 0, hexText( frame.left( 30 ) ), source, 1 ),
                                         hexProfile() ) );
        const auto rewritten = assembler.feed( extractFragment(
            sourcedRecord( 0, hexText( frame.left( 20 ) ), source, 2 ), hexProfile() ) );
        CHECK( rewritten.accepted );
        REQUIRE( rewritten.messages.size() == 1u );
        CHECK( rewritten.messages[ 0 ].flow.generation == 1u );
        CHECK( rewritten.messages[ 0 ].status == MessageStatus::Incomplete );
        CHECK( rewritten.messages[ 0 ].reason == QStringLiteral( "source_rewritten" ) );
        const auto stale = assembler.feed( extractFragment(
            sourcedRecord( 1, hexText( frame.mid( 30 ) ), source, 1 ), hexProfile() ) );
        CHECK_FALSE( stale.accepted );
        CHECK( stale.reason == QStringLiteral( "stale_generation" ) );
        CHECK( assembler.pendingBytes() == 20 );
        // Completing the newer generation's frame leaves no flow, and older records stay stale.
        const auto done = assembler.feed( extractFragment(
            sourcedRecord( 1, hexText( frame.mid( 20 ) ), source, 2 ), hexProfile() ) );
        REQUIRE( done.messages.size() == 1u );
        CHECK( done.messages[ 0 ].status == MessageStatus::Complete );
        CHECK( assembler.flowCount() == 0 );
        const auto late = assembler.feed( extractFragment(
            sourcedRecord( 2, hexText( frame ), source, 1 ), hexProfile() ) );
        CHECK_FALSE( late.accepted );
        CHECK( late.reason == QStringLiteral( "stale_generation" ) );
        CHECK( late.messages.empty() );
    }

    SECTION( "bytes that do not start a frame are reported, not dropped" )
    {
        auto assembler = reassembler();
        const auto result
            = feedHex( assembler, hexRecord( 0, QByteArrayLiteral( "XYZ" ) + frame ) );
        REQUIRE( result.messages.size() == 1u );
        CHECK( result.messages[ 0 ].status == MessageStatus::Unframed );
        CHECK( result.messages[ 0 ].content.size() == 3 + frame.size() );
        CHECK( assembler.flowCount() == 0 );
    }

    SECTION( "an impossible framer answer is a framer error" )
    {
        for ( const auto verdict : { FrameVerdict::complete( 0 ), FrameVerdict::complete( 1000 ),
                                     FrameVerdict::needMore( -1 ) } ) {
            MessageReassembler assembler( std::make_shared<FixedVerdictFramer>( verdict ),
                                          ReassemblyLimits{} );
            const auto result
                = assembler.feed( extractFragment( hexRecord( 0, QByteArrayLiteral( "abc" ) ),
                                                   hexProfile() ) );
            REQUIRE( result.messages.size() == 1u );
            CHECK( result.messages[ 0 ].status == MessageStatus::Unframed );
            CHECK( result.messages[ 0 ].reason == QStringLiteral( "framer_error" ) );
            CHECK( assembler.pendingBytes() == 0 );
        }
    }

    SECTION( "a frame over the message limit is cut off, never completed" )
    {
        ReassemblyLimits limits;
        limits.maxMessageBytes = 64;
        auto assembler = reassembler( limits );
        const auto waiting = feedHex( assembler, hexRecord( 0, frame.left( 7 ) ) );
        REQUIRE( waiting.messages.size() == 1u );
        CHECK( waiting.messages[ 0 ].status == MessageStatus::Limited );
        CHECK( waiting.messages[ 0 ].reason == QStringLiteral( "message_limit" ) );
        const auto whole = feedHex( assembler, hexRecord( 1, frame ) );
        REQUIRE( whole.messages.size() == 1u );
        CHECK( whole.messages[ 0 ].status == MessageStatus::Limited );
        CHECK( whole.messages[ 0 ].content.size() == 99 );
    }

    SECTION( "flow, pending and per-feed limits" )
    {
        ReassemblyLimits oneFlow;
        oneFlow.maxFlows = 1;
        auto single = reassembler( oneFlow );
        feedHex( single, hexRecord( 0, frame.left( 10 ) ), QStringLiteral( "dev1" ) );
        const auto refused
            = feedHex( single, hexRecord( 1, frame.left( 10 ) ), QStringLiteral( "dev2" ) );
        CHECK_FALSE( refused.accepted );
        CHECK( refused.reason == QStringLiteral( "flow_limit" ) );
        CHECK( single.pendingBytes() == 10 );

        ReassemblyLimits total;
        total.maxMessageBytes = 100;
        total.maxPendingBytesPerFlow = 100;
        total.maxPendingBytesTotal = 150;
        auto bounded = reassembler( total );
        feedHex( bounded, hexRecord( 0, frame.left( 80 ) ), QStringLiteral( "dev1" ) );
        const auto over
            = feedHex( bounded, hexRecord( 1, frame.left( 80 ) ), QStringLiteral( "dev2" ) );
        REQUIRE( over.messages.size() == 1u );
        CHECK( over.messages[ 0 ].status == MessageStatus::Limited );
        CHECK( over.messages[ 0 ].reason == QStringLiteral( "total_pending_limit" ) );
        CHECK( over.messages[ 0 ].flow.endpoint == QStringLiteral( "dev2" ) );
        CHECK( bounded.pendingBytes() == 80 );

        ReassemblyLimits twoPerFeed;
        twoPerFeed.maxMessagesPerFeed = 2;
        auto paced = reassembler( twoPerFeed );
        const auto first = feedHex( paced, hexRecord( 0, frame + frame + frame ) );
        CHECK( first.messages.size() == 2u );
        CHECK( first.reason == QStringLiteral( "message_count_limit" ) );
        const auto rest = paced.finish();
        REQUIRE( rest.size() == 1u );
        CHECK( rest[ 0 ].status == MessageStatus::Complete );
    }

    SECTION( "ending a flow keeps to the per-feed budget, and its frames keep their order" )
    {
        ReassemblyLimits twoPerFeed;
        twoPerFeed.maxMessagesPerFeed = 2;
        auto paced = reassembler( twoPerFeed );
        QByteArray hundred;
        for ( int i = 0; i < 100; ++i )
            hundred += syntheticFrame( 9, i );
        const auto first = feedHex( paced, hexRecord( 0, hundred ) );
        CHECK( first.messages.size() == 2u );
        CHECK( first.deferred );
        // An unreadable record ends the flow but lets out no more than the budget.
        const auto bad = feedHex( paced, record( 1, Prefix + QStringLiteral( "0" ) ) );
        CHECK_FALSE( bad.accepted );
        CHECK( bad.reason == QStringLiteral( "unreadable_record" ) );
        CHECK( bad.messages.size() == 2u );
        CHECK( bad.deferred );
        // The same flow starts again; its new frame waits behind the ended flow's frames.
        const auto again = feedHex( paced, hexRecord( 2, frame ) );
        CHECK( again.accepted );
        CHECK( again.messages.size() == 2u );
        CHECK( again.deferred );
        CHECK( again.reason == QStringLiteral( "message_count_limit" ) );
        // finish() drains without the budget: 94 + 1 messages.
        CHECK( paced.finish().size() == 95u );
        CHECK( paced.flowCount() == 0 );
        CHECK( paced.pendingBytes() == 0 );

        // The same steps again, draining with unrelated records, to see every message in order.
        auto stepped = reassembler( twoPerFeed );
        std::vector<AssembledMessage> all;
        const auto collect = [ & ]( FeedResult result ) {
            all.insert( all.end(), result.messages.begin(), result.messages.end() );
            return result.deferred;
        };
        collect( feedHex( stepped, hexRecord( 0, hundred ) ) );
        collect( feedHex( stepped, record( 1, Prefix + QStringLiteral( "0" ) ) ) );
        collect( feedHex( stepped, hexRecord( 2, frame ) ) );
        int feeds = 0;
        while ( collect( feedHex( stepped, record( 3, QStringLiteral( "unrelated" ) ) ) ) )
            ++feeds;
        // The ended flow's last 94 frames take 47 feeds; the 47th clears the backlog, so it is the
        // first not deferred. The restarted flow's frame waits for its next fragment or finish().
        CHECK( feeds == 46 );
        CHECK( all.size() == 100u );
        for ( auto& message : stepped.finish() )
            all.push_back( std::move( message ) );
        REQUIRE( all.size() == 101u );
        QByteArray joined;
        for ( size_t i = 0; i < 100; ++i ) {
            CHECK( all[ i ].status == MessageStatus::Complete );
            CHECK( all[ i ].content.lines() == std::vector<quint64>{ 0 } );
            joined += all[ i ].content.bytes();
        }
        CHECK( joined == hundred );
        CHECK( all[ 100 ].status == MessageStatus::Complete );
        CHECK( all[ 100 ].content.bytes() == frame );
        CHECK( all[ 100 ].content.lines() == std::vector<quint64>{ 2 } );
    }

    SECTION( "a source rewrite ends older flows within the budget" )
    {
        ReassemblyLimits threePerFeed;
        threePerFeed.maxMessagesPerFeed = 3;
        auto paced = reassembler( threePerFeed );
        const auto source = QUuid::createUuid();
        const auto backlog = frame + frame + frame + frame + frame;
        const auto feedSourced = [ & ]( quint64 line, const QByteArray& bytes, quint64 generation,
                                        const QString& endpoint ) {
            return paced.feed(
                extractFragment( sourcedRecord( line, hexText( bytes ), source, generation ),
                                 hexProfile() ),
                endpoint );
        };
        CHECK( feedSourced( 0, backlog, 1, QStringLiteral( "dev1" ) ).messages.size() == 3u );
        CHECK( feedSourced( 1, backlog, 1, QStringLiteral( "dev2" ) ).messages.size() == 3u );
        const auto rewritten = feedSourced( 0, frame, 2, QStringLiteral( "dev1" ) );
        CHECK( rewritten.accepted );
        CHECK( rewritten.messages.size() == 3u );
        CHECK( rewritten.deferred );
        for ( const auto& message : rewritten.messages )
            CHECK( message.flow.generation == 1u );
        auto rest = paced.finish();
        // The last older frame, then the new generation's frame.
        REQUIRE( rest.size() == 2u );
        CHECK( rest[ 0 ].flow.generation == 1u );
        CHECK( rest[ 1 ].flow.generation == 2u );
        CHECK( paced.pendingBytes() == 0 );
    }

    SECTION( "incomplete messages of ended flows count against the budget" )
    {
        ReassemblyLimits twoPerFeed;
        twoPerFeed.maxMessagesPerFeed = 2;
        auto paced = reassembler( twoPerFeed );
        const auto source = QUuid::createUuid();
        const auto feedSourced = [ & ]( quint64 line, const QByteArray& bytes, quint64 generation,
                                        const QString& endpoint ) {
            return paced.feed(
                extractFragment( sourcedRecord( line, hexText( bytes ), source, generation ),
                                 hexProfile() ),
                endpoint );
        };
        for ( const auto* endpoint : { "dev1", "dev2", "dev3" } )
            CHECK( feedSourced( 0, frame.left( 40 ), 1, QString::fromLatin1( endpoint ) )
                       .messages.empty() );
        // The rewrite ends three partial flows; only two messages fit in this feed.
        const auto rewritten = feedSourced( 1, frame, 2, QStringLiteral( "dev1" ) );
        CHECK( rewritten.accepted );
        REQUIRE( rewritten.messages.size() == 2u );
        CHECK( rewritten.deferred );
        for ( const auto& message : rewritten.messages ) {
            CHECK( message.status == MessageStatus::Incomplete );
            CHECK( message.reason == QStringLiteral( "source_rewritten" ) );
            CHECK( message.missingBytes == 59 );
        }
        // The next feed lets out the third incomplete message first, then the new frame.
        const auto next = feedSourced( 2, frame, 2, QStringLiteral( "dev2" ) );
        REQUIRE( next.messages.size() == 2u );
        CHECK( next.messages[ 0 ].status == MessageStatus::Incomplete );
        CHECK( next.messages[ 0 ].flow.generation == 1u );
        CHECK( next.messages[ 1 ].status == MessageStatus::Complete );
        CHECK( next.messages[ 1 ].flow.endpoint == QStringLiteral( "dev2" ) );
        CHECK_FALSE( next.deferred );
        const auto rest = paced.finish();
        REQUIRE( rest.size() == 1u );
        CHECK( rest[ 0 ].status == MessageStatus::Complete );
        CHECK( rest[ 0 ].flow.endpoint == QStringLiteral( "dev1" ) );
        CHECK( paced.pendingBytes() == 0 );
    }

    SECTION( "a pending-limit cut counts against the budget" )
    {
        ReassemblyLimits tight;
        tight.maxMessagesPerFeed = 2;
        tight.maxMessageBytes = 100;
        tight.maxPendingBytesPerFlow = 100;
        tight.maxPendingBytesTotal = 100;
        auto paced = reassembler( tight );
        const auto five = frame + frame + frame + frame + frame;
        const auto cut = feedHex( paced, hexRecord( 0, five ) );
        CHECK( cut.accepted );
        // One frame, then the cut of the rest: two messages, never three.
        REQUIRE( cut.messages.size() == 2u );
        CHECK( cut.messages[ 0 ].status == MessageStatus::Complete );
        CHECK( cut.messages[ 1 ].status == MessageStatus::Limited );
        CHECK( cut.messages[ 1 ].reason == QStringLiteral( "pending_limit" ) );
        CHECK( cut.messages[ 1 ].content.size() == 4 * 99 );
        CHECK( paced.pendingBytes() == 0 );
    }

    SECTION( "a fragment that could need a cut waits when the budget is spent" )
    {
        ReassemblyLimits tight;
        tight.maxMessagesPerFeed = 2;
        tight.maxMessageBytes = 100;
        tight.maxPendingBytesPerFlow = 100;
        tight.maxPendingBytesTotal = 300;
        auto paced = reassembler( tight );
        // Four partial flows end in one rewrite: two messages now, two deferred.
        const auto source = QUuid::createUuid();
        const auto feedSourced = [ & ]( quint64 line, const QByteArray& bytes, quint64 generation,
                                        const QString& endpoint ) {
            return paced.feed(
                extractFragment( sourcedRecord( line, hexText( bytes ), source, generation ),
                                 hexProfile() ),
                endpoint );
        };
        for ( const auto* endpoint : { "dev1", "dev2", "dev3", "dev4" } )
            feedSourced( 0, frame.left( 40 ), 1, QString::fromLatin1( endpoint ) );
        const auto rewritten = feedSourced( 1, frame.left( 10 ), 2, QStringLiteral( "dev1" ) );
        CHECK( rewritten.messages.size() == 2u );
        CHECK( rewritten.deferred );
        // The budget is spent on the other two ended flows, and 101 bytes could need a cut:
        // refused.
        const auto big = frame + QByteArrayLiteral( "TE" );
        const auto refused = feedSourced( 2, big, 2, QStringLiteral( "dev2" ) );
        REQUIRE( refused.messages.size() == 2u );
        CHECK( refused.messages[ 0 ].status == MessageStatus::Incomplete );
        CHECK( refused.messages[ 1 ].status == MessageStatus::Incomplete );
        CHECK_FALSE( refused.accepted );
        CHECK( refused.reason == QStringLiteral( "message_count_limit" ) );
        CHECK( refused.deferred );
        // Fed again, it is taken: one frame, and its partial rest waits.
        const auto again = feedSourced( 2, big, 2, QStringLiteral( "dev2" ) );
        CHECK( again.accepted );
        REQUIRE( again.messages.size() == 1u );
        CHECK( again.messages[ 0 ].status == MessageStatus::Complete );
        CHECK( paced.pendingBytes() == 10 + 2 );
    }

    SECTION( "a stale fragment lets out no deferred message" )
    {
        ReassemblyLimits tight;
        tight.maxMessagesPerFeed = 1;
        auto paced = reassembler( tight );
        const auto source = QUuid::createUuid();
        const auto feedSourced = [ & ]( quint64 line, const QByteArray& bytes, quint64 generation,
                                        const QString& endpoint ) {
            return paced.feed(
                extractFragment( sourcedRecord( line, hexText( bytes ), source, generation ),
                                 hexProfile() ),
                endpoint );
        };
        for ( const auto* endpoint : { "dev1", "dev2", "dev3" } )
            feedSourced( 0, frame.left( 40 ), 1, QString::fromLatin1( endpoint ) );
        const auto rewritten = feedSourced( 1, frame.left( 10 ), 2, QStringLiteral( "dev1" ) );
        REQUIRE( rewritten.messages.size() == 1u );
        CHECK( rewritten.deferred );
        const auto stale = feedSourced( 2, frame, 1, QStringLiteral( "dev2" ) );
        CHECK_FALSE( stale.accepted );
        CHECK( stale.reason == QStringLiteral( "stale_generation" ) );
        CHECK( stale.messages.empty() );
        CHECK( stale.deferred );
        CHECK( paced.flowCount() == 3 );
        // The deferred messages come out unchanged on the next real feed.
        const auto next = feedSourced( 3, frame.mid( 10 ), 2, QStringLiteral( "dev1" ) );
        REQUIRE( next.messages.size() == 1u );
        CHECK( next.messages[ 0 ].reason == QStringLiteral( "source_rewritten" ) );
    }

    SECTION( "a payload whose origins do not match its bytes is refused and changes nothing" )
    {
        auto assembler = reassembler();
        feedHex( assembler, hexRecord( 0, frame.left( 30 ) ) );
        auto fragment = extractFragment( hexRecord( 1, frame.mid( 30 ) ), hexProfile() );
        REQUIRE( fragment.status == FragmentStatus::Payload );
        fragment.origins.pop_back();
        const auto refused = assembler.feed( fragment );
        CHECK_FALSE( refused.accepted );
        CHECK( refused.reason == QStringLiteral( "unmapped_bytes" ) );
        CHECK( refused.messages.empty() );
        CHECK( assembler.pendingBytes() == 30 );
        // The whole fragment still completes the frame.
        const auto done = feedHex( assembler, hexRecord( 1, frame.mid( 30 ) ) );
        REQUIRE( done.messages.size() == 1u );
        CHECK( done.messages[ 0 ].status == MessageStatus::Complete );
        CHECK( done.messages[ 0 ].content.origins().size() == static_cast<size_t>( frame.size() ) );
    }

    SECTION( "a framer asking for an enormous rest cannot overflow the message limit" )
    {
        MessageReassembler assembler(
            std::make_shared<FixedVerdictFramer>(
                FrameVerdict::needMore( std::numeric_limits<qint64>::max() ) ),
            ReassemblyLimits{} );
        const auto result = assembler.feed(
            extractFragment( hexRecord( 0, QByteArrayLiteral( "abc" ) ), hexProfile() ) );
        REQUIRE( result.messages.size() == 1u );
        CHECK( result.messages[ 0 ].status == MessageStatus::Limited );
        CHECK( result.messages[ 0 ].reason == QStringLiteral( "message_limit" ) );
        CHECK( assembler.pendingBytes() == 0 );
    }

    SECTION( "limits are validated" )
    {
        CHECK( invalidReassemblyLimit( {} ).isEmpty() );
        ReassemblyLimits limits;
        limits.maxFlows = 0;
        CHECK( invalidReassemblyLimit( limits ) == QStringLiteral( "maxFlows" ) );
        limits = {};
        limits.maxPendingBytesPerFlow = limits.maxMessageBytes - 1;
        CHECK( invalidReassemblyLimit( limits ) == QStringLiteral( "maxPendingBytesPerFlow" ) );
        limits = {};
        limits.maxPendingBytesTotal = limits.maxPendingBytesPerFlow - 1;
        CHECK( invalidReassemblyLimit( limits ) == QStringLiteral( "maxPendingBytesTotal" ) );
        limits = {};
        limits.maxMessagesPerFeed = 0;
        CHECK( invalidReassemblyLimit( limits ) == QStringLiteral( "maxMessagesPerFeed" ) );
    }

    SECTION( "an empty payload changes nothing" )
    {
        auto assembler = reassembler();
        const auto result = feedHex( assembler, record( 0, Prefix ) );
        CHECK( result.accepted );
        CHECK( assembler.flowCount() == 0 );
    }
}

TEST_CASE( "MD02 mapped bytes keep bytes and origins together", "[logformat][MD02]" )
{
    MappedBytes bytes;
    CHECK_FALSE( bytes.append( QByteArrayLiteral( "ab" ), { ByteOrigin{} } ) );
    CHECK( bytes.isEmpty() );
    ByteOrigin one;
    one.line = 4;
    ByteOrigin two;
    two.line = 2;
    REQUIRE( bytes.append( QByteArrayLiteral( "abc" ), { one, two, one } ) );
    CHECK( bytes.lines() == std::vector<quint64>{ 4, 2 } );
    const auto front = bytes.takeFront( 2 );
    CHECK( front.bytes() == QByteArrayLiteral( "ab" ) );
    CHECK( front.origins().size() == 2u );
    CHECK( bytes.bytes() == QByteArrayLiteral( "c" ) );
    CHECK( bytes.takeFront( 10 ).size() == 1 );
    CHECK( bytes.isEmpty() );

    REQUIRE( bytes.append( QByteArrayLiteral( "abc" ), { one, two, one } ) );
    const auto middle = bytes.mid( 1, 5 );
    CHECK( middle.bytes() == QByteArrayLiteral( "bc" ) );
    CHECK( middle.lines() == std::vector<quint64>{ 2, 4 } );
    CHECK( bytes.mid( 7, 1 ).isEmpty() );
    bytes.removeFront( 2 );
    CHECK( bytes.bytes() == QByteArrayLiteral( "c" ) );
    REQUIRE( bytes.origins().size() == 1u );
    CHECK( bytes.origins()[ 0 ].line == 4u );
}

TEST_CASE( "MD02 many frames in one record keep their bytes and origins",
           "[logformat][MD02]" )
{
    // 2000 back-to-back frames: each is framed from a consumed offset, not by moving the rest.
    QByteArray all;
    for ( int i = 0; i < 2000; ++i )
        all += syntheticFrame( 9 + i % 50, i );
    auto assembler = reassembler();
    std::vector<AssembledMessage> messages;
    auto result = feedHex( assembler, hexRecord( 0, all ) );
    messages = std::move( result.messages );
    CHECK( result.reason == QStringLiteral( "message_count_limit" ) );
    for ( auto& message : assembler.finish() )
        messages.push_back( std::move( message ) );
    REQUIRE( messages.size() == 2000u );
    QByteArray joined;
    quint64 unit = PayloadStart;
    for ( const auto& message : messages ) {
        CHECK( message.status == MessageStatus::Complete );
        REQUIRE( message.content.origins().size() == static_cast<size_t>( message.content.size() ) );
        for ( const auto& origin : message.content.origins() ) {
            CHECK( origin.text.start == unit );
            unit += 2;
        }
        joined += message.content.bytes();
    }
    CHECK( joined == all );
    CHECK( assembler.pendingBytes() == 0 );
}
