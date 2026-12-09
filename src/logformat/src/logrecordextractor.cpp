// Copyright (C) 2026 CILogg contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "logrecordextractor.h"

#include <QDate>

namespace cilogg::logformat {
namespace {

constexpr ushort ReplacementCharacter = 0xFFFD;

bool isHexDigit( QChar c )
{
    const auto unit = c.unicode();
    return ( unit >= '0' && unit <= '9' ) || ( unit >= 'a' && unit <= 'f' )
           || ( unit >= 'A' && unit <= 'F' );
}

int hexValue( QChar c )
{
    const int unit = c.unicode();
    if ( unit >= '0' && unit <= '9' )
        return unit - '0';
    if ( unit >= 'a' && unit <= 'f' )
        return unit - 'a' + 10;
    return unit - 'A' + 10;
}

int base64Value( QChar c )
{
    const int unit = c.unicode();
    if ( unit >= 'A' && unit <= 'Z' )
        return unit - 'A';
    if ( unit >= 'a' && unit <= 'z' )
        return unit - 'a' + 26;
    if ( unit >= '0' && unit <= '9' )
        return unit - '0' + 52;
    if ( unit == '+' )
        return 62;
    if ( unit == '/' )
        return 63;
    return -1;
}

bool isDigits( const QString& text, int from, int count )
{
    for ( int i = from; i < from + count; ++i ) {
        const auto unit = text.at( i ).unicode();
        if ( unit < '0' || unit > '9' )
            return false;
    }
    return true;
}

int digits( const QString& text, int from, int count )
{
    int value = 0;
    for ( int i = from; i < from + count; ++i )
        value = value * 10 + ( text.at( i ).unicode() - '0' );
    return value;
}

// Maps UTF-16 unit offsets of the record content to original file bytes, when the line's
// provenance proves the mapping: a UTF-8 record whose byte length, less its terminator, is the
// UTF-8 length of its content. Anything else (another encoding, a BOM, a replacement character
// standing for undecodable bytes, a lone surrogate) leaves the file bytes unknown.
class FileByteMap {
  public:
    FileByteMap( const AnalysisLine& line, int contentEnd )
    {
        const auto& provenance = line.provenance;
        if ( !provenance
             || QString::fromLatin1( provenance->encoding )
                        .compare( QStringLiteral( "UTF-8" ), Qt::CaseInsensitive )
                    != 0
             || provenance->bytes.endExclusive < provenance->bytes.begin )
            return;
        const auto recordBytes = provenance->bytes.endExclusive - provenance->bytes.begin;
        const auto terminator = static_cast<quint64>( provenance->terminatorBytes.size() );
        if ( recordBytes < terminator )
            return;
        std::vector<quint64> offsets;
        offsets.reserve( static_cast<size_t>( contentEnd ) + 1 );
        quint64 offset = 0;
        for ( int i = 0; i < contentEnd; ++i ) {
            offsets.push_back( offset );
            const auto c = line.text.at( i );
            if ( c.unicode() == ReplacementCharacter )
                return;
            if ( c.isHighSurrogate() && i + 1 < contentEnd
                 && line.text.at( i + 1 ).isLowSurrogate() ) {
                // A pair is 4 bytes; its low unit starts nowhere a span can begin or end.
                offsets.push_back( offset );
                offset += 4;
                ++i;
                continue;
            }
            if ( c.isSurrogate() )
                return;
            offset += c.unicode() < 0x80 ? 1u : c.unicode() < 0x800 ? 2u : 3u;
        }
        offsets.push_back( offset );
        if ( offset != recordBytes - terminator )
            return;
        offsets_ = std::move( offsets );
        base_ = provenance->bytes.begin;
        known_ = true;
    }

    std::optional<RawByteRange> range( SourceSpan span ) const
    {
        if ( !known_ )
            return std::nullopt;
        return RawByteRange{ base_ + offsets_[ static_cast<size_t>( span.start ) ],
                             base_ + offsets_[ static_cast<size_t>( span.start + span.length ) ] };
    }

  private:
    std::vector<quint64> offsets_;
    quint64 base_ = 0;
    bool known_ = false;
};

class PayloadDecoder {
  public:
    PayloadDecoder( const AnalysisLine& line, int begin, int end, ExtractedFragment& fragment )
        : text_( line.text )
        , begin_( begin )
        , end_( end )
        , fragment_( fragment )
        , files_( line, end )
    {
    }

    bool literal( bool escapes )
    {
        for ( int i = begin_; i < end_; ) {
            if ( escapes && text_.at( i ) == QLatin1Char( '\\' ) ) {
                if ( !escape( i ) )
                    return false;
                continue;
            }
            const auto c = text_.at( i );
            if ( c.unicode() < 0x80 ) {
                push( static_cast<char>( c.unicode() ), i, 1, false );
                ++i;
                continue;
            }
            const bool pair
                = c.isHighSurrogate() && i + 1 < end_ && text_.at( i + 1 ).isLowSurrogate();
            if ( c.isSurrogate() && !pair )
                return fail( "unencodable_text", i );
            const int units = pair ? 2 : 1;
            const auto encoded = text_.mid( i, units ).toUtf8();
            for ( const auto byte : encoded )
                push( byte, i, units, true );
            i += units;
        }
        return true;
    }

    bool hex( QChar separator )
    {
        for ( int i = begin_; i < end_; ) {
            if ( i > begin_ && !separator.isNull() ) {
                if ( text_.at( i ) != separator )
                    return fail( isHexDigit( text_.at( i ) ) ? "invalid_hex_separator"
                                                             : "invalid_hex_digit",
                                 i );
                if ( ++i == end_ )
                    return fail( "invalid_hex_separator", i - 1 );
            }
            if ( !isHexDigit( text_.at( i ) ) ) {
                const bool misplaced = !separator.isNull() && text_.at( i ) == separator;
                return fail( misplaced ? "invalid_hex_separator" : "invalid_hex_digit", i );
            }
            if ( i + 1 == end_ || ( !separator.isNull() && text_.at( i + 1 ) == separator ) )
                return fail( "odd_hex_digits", i );
            if ( !isHexDigit( text_.at( i + 1 ) ) )
                return fail( "invalid_hex_digit", i + 1 );
            push( static_cast<char>( hexValue( text_.at( i ) ) * 16
                                     + hexValue( text_.at( i + 1 ) ) ),
                  i, 2, false );
            i += 2;
        }
        return true;
    }

    bool base64()
    {
        const int length = end_ - begin_;
        if ( length % 4 != 0 )
            return fail( "invalid_base64", end_ - length % 4 );
        for ( int group = begin_; group < end_; group += 4 ) {
            const bool last = group + 4 == end_;
            int values[ 4 ] = {};
            int padding = 0;
            for ( int k = 0; k < 4; ++k ) {
                const auto c = text_.at( group + k );
                if ( c == QLatin1Char( '=' ) ) {
                    // Padding only ends the last group, after at least two symbols.
                    if ( !last || k < 2
                         || ( k == 2 && text_.at( group + 3 ) != QLatin1Char( '=' ) ) )
                        return fail( "invalid_base64", group + k );
                    ++padding;
                    continue;
                }
                if ( padding > 0 )
                    return fail( "invalid_base64", group + k );
                values[ k ] = base64Value( c );
                if ( values[ k ] < 0 )
                    return fail( "invalid_base64", group + k );
            }
            // Canonical encoding: the bits after the last byte are zero.
            if ( padding == 2 && ( values[ 1 ] & 0x0F ) != 0 )
                return fail( "noncanonical_base64", group + 1 );
            if ( padding == 1 && ( values[ 2 ] & 0x03 ) != 0 )
                return fail( "noncanonical_base64", group + 2 );
            const unsigned bits = ( static_cast<unsigned>( values[ 0 ] ) << 18 )
                                  | ( static_cast<unsigned>( values[ 1 ] ) << 12 )
                                  | ( static_cast<unsigned>( values[ 2 ] ) << 6 )
                                  | static_cast<unsigned>( values[ 3 ] );
            const int count = 3 - padding;
            for ( int k = 0; k < count; ++k )
                push( static_cast<char>( ( bits >> ( 16 - 8 * k ) ) & 0xFFu ), group, 4,
                      count > 1 );
        }
        return true;
    }

  private:
    // Decodes the escape at `i` and moves `i` past it.
    bool escape( int& i )
    {
        if ( i + 1 == end_ )
            return fail( "truncated_escape", i );
        char byte = 0;
        int units = 2;
        switch ( text_.at( i + 1 ).unicode() ) {
        case '\\':
            byte = '\\';
            break;
        case 'r':
            byte = '\r';
            break;
        case 'n':
            byte = '\n';
            break;
        case 't':
            byte = '\t';
            break;
        case '0':
            byte = '\0';
            break;
        case 'x':
            for ( int k = 2; k < 4; ++k ) {
                if ( i + k >= end_ )
                    return fail( "truncated_escape", i );
                if ( !isHexDigit( text_.at( i + k ) ) )
                    return fail( "invalid_hex_digit", i + k );
            }
            byte = static_cast<char>( hexValue( text_.at( i + 2 ) ) * 16
                                      + hexValue( text_.at( i + 3 ) ) );
            units = 4;
            break;
        default:
            return fail( "unknown_escape", i );
        }
        push( byte, i, units, false );
        i += units;
        return true;
    }

    void push( char byte, int start, int units, bool shared )
    {
        const SourceSpan span{ static_cast<quint64>( start ), static_cast<quint64>( units ) };
        fragment_.bytes.append( byte );
        fragment_.origins.push_back( { fragment_.line, span, files_.range( span ), shared } );
    }

    bool fail( const char* reason, int at )
    {
        fragment_.status = FragmentStatus::Malformed;
        fragment_.reason = QString::fromLatin1( reason );
        fragment_.errorAt = at;
        fragment_.bytes.clear();
        fragment_.origins.clear();
        return false;
    }

    const QString& text_;
    const int begin_;
    const int end_;
    ExtractedFragment& fragment_;
    const FileByteMap files_;
};

// `dd/MM/yyyy HH:mm:ss.zzz [RX] - `
constexpr int EnvelopePrefixChars = 31;

// Parses the TimestampDirection envelope; returns the payload's first unit, or -1 when the
// record is not in that envelope.
int parseEnvelope( const QString& text, int contentEnd, ExtractedFragment& fragment )
{
    if ( contentEnd < EnvelopePrefixChars || text.at( 2 ) != QLatin1Char( '/' )
         || text.at( 5 ) != QLatin1Char( '/' ) || text.at( 10 ) != QLatin1Char( ' ' )
         || text.at( 13 ) != QLatin1Char( ':' ) || text.at( 16 ) != QLatin1Char( ':' )
         || text.at( 19 ) != QLatin1Char( '.' ) || !isDigits( text, 0, 2 )
         || !isDigits( text, 3, 2 ) || !isDigits( text, 6, 4 ) || !isDigits( text, 11, 2 )
         || !isDigits( text, 14, 2 ) || !isDigits( text, 17, 2 ) || !isDigits( text, 20, 3 ) )
        return -1;
    const auto marker = text.mid( 23, 8 );
    if ( marker == QLatin1String( " [RX] - " ) )
        fragment.direction = FragmentDirection::Rx;
    else if ( marker == QLatin1String( " [TX] - " ) )
        fragment.direction = FragmentDirection::Tx;
    else
        return -1;
    LogTimestamp stamp;
    stamp.day = digits( text, 0, 2 );
    stamp.month = digits( text, 3, 2 );
    stamp.year = digits( text, 6, 4 );
    stamp.hour = digits( text, 11, 2 );
    stamp.minute = digits( text, 14, 2 );
    stamp.second = digits( text, 17, 2 );
    stamp.millisecond = digits( text, 20, 3 );
    if ( QDate( stamp.year, stamp.month, stamp.day ).isValid() && stamp.hour <= 23
         && stamp.minute <= 59 && stamp.second <= 59 )
        fragment.timestamp = stamp;
    return EnvelopePrefixChars;
}

} // namespace

QString fragmentStatusName( FragmentStatus status )
{
    switch ( status ) {
    case FragmentStatus::Payload:
        return QStringLiteral( "payload" );
    case FragmentStatus::Excluded:
        return QStringLiteral( "excluded" );
    case FragmentStatus::NoEnvelope:
        return QStringLiteral( "no_envelope" );
    case FragmentStatus::Malformed:
        return QStringLiteral( "malformed" );
    case FragmentStatus::TooLong:
        return QStringLiteral( "too_long" );
    }
    return {};
}

QString fragmentDirectionName( FragmentDirection direction )
{
    switch ( direction ) {
    case FragmentDirection::Rx:
        return QStringLiteral( "rx" );
    case FragmentDirection::Tx:
        return QStringLiteral( "tx" );
    case FragmentDirection::Unknown:
        break;
    }
    return QStringLiteral( "unknown" );
}

ExtractedFragment extractFragment( const AnalysisLine& line, const ExtractionProfile& profile )
{
    ExtractedFragment fragment;
    fragment.line = line.line;
    fragment.profileRevision = profile.revision;
    if ( line.provenance ) {
        fragment.sourceId = line.provenance->snapshot.sourceId;
        fragment.generation = line.provenance->snapshot.generation;
        fragment.revision = line.provenance->snapshot.revision;
        fragment.provisional = line.provenance->provisional;
    }
    const auto& text = line.text;
    if ( text.size() > ExtractionProfile::MaxRecordChars ) {
        fragment.status = FragmentStatus::TooLong;
        // Keep the envelope's direction so the reassembler interrupts the flow this record breaks.
        if ( profile.envelope == EnvelopeKind::TimestampDirection )
            parseEnvelope( text, EnvelopePrefixChars, fragment );
        return fragment;
    }
    // The analysis reader splits records at LF, so a CRLF record's text ends with its CR; the
    // provenance says when that CR is the terminator's, not the payload's. The terminator is the
    // encoded LF, or CR LF, in the source encoding's code unit width (logdata.cpp), so it holds a
    // CR byte exactly when it is CR LF, in UTF-8, UTF-16 and UTF-32 alike.
    int contentEnd = static_cast<int>( text.size() );
    if ( line.provenance && line.provenance->terminatorBytes.contains( '\r' )
         && text.endsWith( QLatin1Char( '\r' ) ) )
        --contentEnd;

    int payloadBegin = 0;
    if ( profile.envelope == EnvelopeKind::TimestampDirection ) {
        payloadBegin = parseEnvelope( text, contentEnd, fragment );
        if ( payloadBegin < 0 )
            return fragment;
    }
    fragment.payloadText = { static_cast<quint64>( payloadBegin ),
                             static_cast<quint64>( contentEnd - payloadBegin ) };
    if ( profile.envelope == EnvelopeKind::TimestampDirection && !fragment.timestamp ) {
        fragment.status = FragmentStatus::Malformed;
        fragment.reason = QStringLiteral( "invalid_timestamp" );
        fragment.errorAt = 0;
        return fragment;
    }

    if ( !profile.exclude.pattern().isEmpty() && profile.exclude.isValid()
         && profile.exclude.match( text.mid( payloadBegin, contentEnd - payloadBegin ) )
                .hasMatch() ) {
        fragment.status = FragmentStatus::Excluded;
        fragment.reason = profile.excludeName;
        return fragment;
    }

    fragment.status = FragmentStatus::Payload;
    PayloadDecoder decoder( line, payloadBegin, contentEnd, fragment );
    switch ( profile.codec ) {
    case PayloadCodec::Literal:
        decoder.literal( false );
        break;
    case PayloadCodec::Escapes:
        decoder.literal( true );
        break;
    case PayloadCodec::Hex:
        decoder.hex( profile.hexSeparator );
        break;
    case PayloadCodec::Base64:
        decoder.base64();
        break;
    }
    return fragment;
}

} // namespace cilogg::logformat
