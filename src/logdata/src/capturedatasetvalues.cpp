// Copyright (C) 2026 CILogg contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "capturedatasetvalues.h"

namespace {
using namespace CaptureDatasetLimits;
// Upper bound of the compact UTF-8 JSON bytes of one UTF-16 unit, as Qt writes it: control
// characters (and DEL, conservatively) as six-byte escapes, quote and backslash as two bytes,
// a surrogate pair as four bytes.
int jsonUnitBytes( QChar ch )
{
    const auto unit = ch.unicode();
    if ( unit < 0x20 || unit == 0x7f )
        return 6;
    if ( unit == u'"' || unit == u'\\' )
        return 2;
    if ( unit < 0x80 )
        return 1;
    if ( unit < 0x800 || ch.isSurrogate() )
        return 2;
    return 3;
}
qint64 jsonTextBytes( const QString& text )
{
    qint64 bytes = 2;
    for ( const auto ch : text )
        bytes += jsonUnitBytes( ch );
    return bytes;
}
// Upper bound of a capture value's encoded JSON: its texts plus the fixed envelope members.
qint64 valueJsonBytes( const FieldValue& value )
{
    qint64 bytes = 128;
    if ( value.rawLexeme() )
        bytes += jsonTextBytes( *value.rawLexeme() );
    const auto& payload = value.payload();
    if ( const auto* text = std::get_if<QString>( &payload ) )
        bytes += jsonTextBytes( *text );
    else if ( const auto* decimal = std::get_if<DecimalValue>( &payload ) )
        bytes += jsonTextBytes( decimal->coefficient );
    else if ( const auto* invalid = std::get_if<InvalidValue>( &payload ) )
        bytes += jsonTextBytes( invalid->reason );
    return bytes;
}
// Raw text an Invalid value can always publish: unpaired surrogates become U+FFFD and the text
// is cut, never inside a surrogate pair, to the lexeme limit and to a JSON byte budget.
QString publishableLexeme( const QString& text, qint64 maxBytes )
{
    QString raw;
    const int limit = FieldValueLimits::MaxTextUnits;
    qint64 bytes = 2;
    for ( int i = 0; i < text.size() && raw.size() < limit; ++i ) {
        const auto ch = text.at( i );
        if ( ch.isHighSurrogate() && i + 1 < text.size() && text.at( i + 1 ).isLowSurrogate() ) {
            if ( raw.size() + 2 > limit || bytes + 4 > maxBytes )
                break;
            raw.append( ch );
            raw.append( text.at( ++i ) );
            bytes += 4;
            continue;
        }
        const auto unit = ch.isSurrogate() ? QChar( QChar::ReplacementCharacter ) : ch;
        if ( bytes + jsonUnitBytes( unit ) > maxBytes )
            break;
        raw.append( unit );
        bytes += jsonUnitBytes( unit );
    }
    return raw;
}
// The lexeme budget of an Invalid value, which must fit MaxValueJsonBytes with its reason.
constexpr qint64 MaxLexemeJsonBytes = MaxValueJsonBytes - 1024;
DataResult<FieldValue> invalidCapture( const QString& reason, const QString& text )
{
    return makeFieldValue( InvalidValue{ reason }, publishableLexeme( text, MaxLexemeJsonBytes ) );
}
} // namespace

qint64 captureValueJsonBytes( const FieldValue& value )
{
    return valueJsonBytes( value );
}

DataResult<FieldValue> convertCaptureText( const QString& text, const CaptureColumnSpec& column )
{
    FieldSchema schema;
    schema.fieldId = column.fieldId;
    schema.type = column.type;
    auto parsed = parseTypedValue( text, schema );
    if ( !parsed.value )
        return invalidCapture( parsed.error.code, text );
    // A string's lexeme is its value; dropping the copy halves its page payload.
    if ( column.type == FieldType::String && parsed.value->tag() == FieldType::String )
        parsed = makeFieldValue( parsed.value->payload() );
    // So that one row always fits a page's JSON budget (see MaxValueJsonBytes).
    if ( parsed.value && valueJsonBytes( *parsed.value ) > MaxValueJsonBytes )
        return invalidCapture( QStringLiteral( "value_limit" ), text );
    return parsed;
}
