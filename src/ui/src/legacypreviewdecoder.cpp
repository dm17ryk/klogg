// Copyright (C) 2026 CILogg contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// MD03c1 (issue #61): the legacy JSON preview decoding, moved out of previewmessagetab.cpp without
// changing what it decodes. It fills a DecodedMessage instead of a QTreeWidgetItem tree, so the
// preview worker and later the decode job run it without any widget. The golden test
// tests/unit/legacypreviewdecode_test.cpp holds it to the output of the code before the move.
#include "previewtree.h"

#include "log.h"
#include "previewdecodeutils.h"

#include <QCoreApplication>
#include <QObject>
#include <QRegularExpression>
#include <QStringList>
#include <limits>

using cilogg::logformat::DecodedField;
using cilogg::logformat::DecodedFieldStatus;
using cilogg::logformat::DecodedMessage;

namespace {
QString captureValue( const PreviewCaptureRef& capture, const QRegularExpressionMatch& match )
{
    if ( !capture.isSet ) {
        return {};
    }
    if ( capture.isIndex ) {
        return match.captured( capture.index );
    }
    return match.captured( capture.name );
}

int clampToInt( qsizetype value )
{
    if ( value > std::numeric_limits<int>::max() ) {
        return std::numeric_limits<int>::max();
    }
    if ( value < std::numeric_limits<int>::min() ) {
        return std::numeric_limits<int>::min();
    }
    return static_cast<int>( value );
}

int captureStart( const PreviewCaptureRef& capture, const QRegularExpressionMatch& match )
{
    if ( !capture.isSet ) {
        return -1;
    }
    const auto value = capture.isIndex ? match.capturedStart( capture.index )
                                       : match.capturedStart( capture.name );
    return clampToInt( value );
}

int captureLength( const PreviewCaptureRef& capture, const QRegularExpressionMatch& match )
{
    if ( !capture.isSet ) {
        return -1;
    }
    const auto value = capture.isIndex ? match.capturedLength( capture.index )
                                       : match.capturedLength( capture.name );
    return clampToInt( value );
}

struct DecodeErrorInfo {
    QString previewName;
    QString fieldPath;
    QString source;
    int offset = -1;
    int width = -1;
    QString rawSlice;
    QString reason;
};

QString describeCaptureRef( const PreviewCaptureRef& capture, const QString& prefix )
{
    if ( !capture.isSet ) {
        return prefix;
    }
    if ( capture.isIndex ) {
        return QString( "%1 #%2" ).arg( prefix ).arg( capture.index );
    }
    if ( capture.name.isEmpty() ) {
        return prefix;
    }
    return QString( "%1 %2" ).arg( prefix, capture.name );
}

QString truncateText( const QString& text, int limit )
{
    if ( text.size() <= limit ) {
        return text;
    }
    return text.left( limit ) + "...";
}

QString sliceToLogText( const QByteArray& slice )
{
    if ( slice.isEmpty() ) {
        return {};
    }
    bool printable = true;
    for ( const auto ch : slice ) {
        const unsigned char byte = static_cast<unsigned char>( ch );
        if ( byte < 0x20 || byte > 0x7e ) {
            printable = false;
            break;
        }
    }
    const QString text = printable ? QString::fromLatin1( slice )
                                   : QString::fromLatin1( slice.toHex() );
    return truncateText( text, 64 );
}

QString decodeTooltip( const DecodeErrorInfo& info )
{
    QStringList lines;
    if ( !info.previewName.isEmpty() ) {
        lines << QObject::tr( "Preview: %1" ).arg( info.previewName );
    }
    if ( !info.fieldPath.isEmpty() ) {
        lines << QObject::tr( "Field: %1" ).arg( info.fieldPath );
    }
    if ( !info.source.isEmpty() ) {
        lines << QObject::tr( "Source: %1" ).arg( info.source );
    }
    if ( info.offset >= 0 ) {
        lines << QObject::tr( "Offset: %1" ).arg( info.offset );
    }
    if ( info.width >= 0 ) {
        lines << QObject::tr( "Width: %1" ).arg( info.width );
    }
    if ( !info.rawSlice.isEmpty() ) {
        lines << QObject::tr( "Raw: %1" ).arg( info.rawSlice );
    }
    if ( !info.reason.isEmpty() ) {
        lines << QObject::tr( "Reason: %1" ).arg( info.reason );
    }
    return lines.join( "\n" );
}

void logDecodeError( const DecodeErrorInfo& info )
{
    LOG_WARNING << "[Previewer] Decode error for '" << info.previewName.toStdString() << "'"
                << " field '" << info.fieldPath.toStdString() << "': " << info.reason.toStdString()
                << " (source=" << info.source.toStdString() << ", offset=" << info.offset
                << ", width=" << info.width << ")";
}

void setItemStatus( DecodedField* item, const QString& text, const QString& tooltip )
{
    if ( !item ) {
        return;
    }
    item->display = text;
    if ( !tooltip.isEmpty() ) {
        item->detail = tooltip;
    }
}

void setItemOffsetWidth( DecodedField* item, int offset, int width )
{
    if ( !item ) {
        return;
    }
    if ( offset >= 0 ) {
        item->offset = offset;
    }
    if ( width >= 0 ) {
        item->width = width;
    }
}

void setItemDecodeError( DecodedField* item, const DecodeErrorInfo& info )
{
    if ( item ) {
        item->status = DecodedFieldStatus::DecodeError;
    }
    const auto shortText = QObject::tr( "Decode error: %1" ).arg( info.reason );
    setItemStatus( item, shortText, decodeTooltip( info ) );
    logDecodeError( info );
}

void setItemMatchError( DecodedField* item, const DecodeErrorInfo& info )
{
    if ( item ) {
        item->status = DecodedFieldStatus::MatchError;
    }
    const auto shortText = QObject::tr( "Match failed: %1" ).arg( info.reason );
    setItemStatus( item, shortText, decodeTooltip( info ) );
    logDecodeError( info );
}

bool isBinaryString( const QString& value )
{
    if ( value.isEmpty() ) {
        return false;
    }
    for ( const auto& ch : value ) {
        if ( ch != '0' && ch != '1' ) {
            return false;
        }
    }
    return true;
}

bool parseNumericString( const QString& value, quint64* out )
{
    if ( !out ) {
        return false;
    }
    const auto trimmed = value.trimmed();
    if ( trimmed.startsWith( "0b" ) ) {
        bool ok = false;
        *out = trimmed.mid( 2 ).toULongLong( &ok, 2 );
        return ok;
    }
    if ( isBinaryString( trimmed ) ) {
        bool ok = false;
        *out = trimmed.toULongLong( &ok, 2 );
        return ok;
    }
    bool ok = false;
    *out = trimmed.toULongLong( &ok, 0 );
    return ok;
}

quint64 parseInteger( const QByteArray& data, const QString& endianness, bool* ok )
{
    if ( ok ) {
        *ok = false;
    }
    if ( data.isEmpty() ) {
        return 0;
    }

    const bool little = endianness.compare( "little", Qt::CaseInsensitive ) == 0;
    const int size = static_cast<int>( std::min<qsizetype>( data.size(), 8 ) );
    quint64 value = 0;
    if ( little ) {
        for ( int i = 0; i < size; ++i ) {
            value |= ( static_cast<quint64>( static_cast<unsigned char>( data.at( i ) ) )
                       << ( 8 * i ) );
        }
    }
    else {
        for ( int i = 0; i < size; ++i ) {
            value = ( value << 8 )
                    | static_cast<quint64>( static_cast<unsigned char>( data.at( i ) ) );
        }
    }
    if ( ok ) {
        *ok = true;
    }
    return value;
}

bool parseNumericValue( const QString& rawText,
                        const QByteArray& rawBytes,
                        const PreviewFieldSpec& field,
                        quint64* numeric,
                        QString* error );

QString formatEnum( quint64 value, const QMap<QString, QString>& enumMap )
{
    for ( auto it = enumMap.begin(); it != enumMap.end(); ++it ) {
        quint64 key = 0;
        if ( parseNumericString( it.key(), &key ) && key == value ) {
            return it.value();
        }
    }
    return QString::number( value );
}

QString formatEnumWithRaw( const QString& rawText,
                           quint64 value,
                           const QMap<QString, QString>& enumMap )
{
    const auto trimmed = rawText.trimmed();
    if ( !trimmed.isEmpty() ) {
        const auto it = enumMap.constFind( trimmed );
        if ( it != enumMap.constEnd() ) {
            return it.value();
        }
    }
    return formatEnum( value, enumMap );
}

struct EnumLookupResult {
    bool ok = false;
    QString text;
    QString error;
    bool hasNumeric = false;
    quint64 numeric = 0;
};

EnumLookupResult resolveEnumValue( const QString& rawText,
                                   const QByteArray& rawBytes,
                                   const PreviewFieldSpec& field )
{
    EnumLookupResult result;

    const auto trimmed = rawText.trimmed();
    result.hasNumeric = parseNumericString( trimmed, &result.numeric );
    if ( !result.hasNumeric ) {
        result.hasNumeric = parseNumericValue( rawText, rawBytes, field, &result.numeric, nullptr );
    }

    const auto directIt = field.enumMap.constFind( trimmed );
    if ( directIt != field.enumMap.constEnd() ) {
        result.ok = true;
        result.text = directIt.value();
        return result;
    }

    if ( result.hasNumeric ) {
        for ( auto it = field.enumMap.begin(); it != field.enumMap.end(); ++it ) {
            quint64 key = 0;
            if ( parseNumericString( it.key(), &key ) && key == result.numeric ) {
                result.ok = true;
                result.text = it.value();
                return result;
            }
        }
    }

    QString displayRaw = trimmed;
    if ( displayRaw.isEmpty() ) {
        displayRaw = sliceToLogText( rawBytes );
    }
    if ( displayRaw.isEmpty() ) {
        displayRaw = QObject::tr( "<empty>" );
    }
    result.ok = true;
    result.text = result.hasNumeric
        ? QObject::tr( "unknown/reserved (%1, numeric %2)" ).arg( displayRaw ).arg( result.numeric )
        : QObject::tr( "unknown/reserved (%1)" ).arg( displayRaw );
    return result;
}

QString formatFlags( quint64 value, const QMap<QString, QString>& flagMap )
{
    QStringList names;
    for ( auto it = flagMap.begin(); it != flagMap.end(); ++it ) {
        quint64 key = 0;
        if ( parseNumericString( it.key(), &key ) && ( value & key ) ) {
            names.push_back( it.value() );
        }
    }
    if ( names.isEmpty() ) {
        return QString( "0x%1" ).arg( value, 0, 16 );
    }
    return names.join( ", " );
}

QString formatNumber( quint64 value, PreviewFormat format, const PreviewFieldSpec& field )
{
    switch ( format ) {
    case PreviewFormat::Dig:
    case PreviewFormat::Dec:
        return QString::number( value );
    case PreviewFormat::Hex:
        return QString( "0x%1" ).arg( value, 0, 16 );
    case PreviewFormat::Bin:
        return QString::number( value, 2 );
    case PreviewFormat::Enum:
        return formatEnum( value, field.enumMap );
    case PreviewFormat::Flags:
        return formatFlags( value, field.flagMap );
    default:
        return QString::number( value );
    }
}

QString formatNumberWithRaw( const QString& rawText,
                             quint64 value,
                             PreviewFormat format,
                             const PreviewFieldSpec& field )
{
    if ( format == PreviewFormat::Enum ) {
        return formatEnumWithRaw( rawText, value, field.enumMap );
    }
    return formatNumber( value, format, field );
}

struct ExprResult {
    bool ok = false;
    int value = 0;
    QString error;
    QString missingVariable;
};

ExprResult resolveExprValue( const PreviewValueExpr& expr, const QMap<QString, qint64>& values )
{
    ExprResult result;
    if ( !expr.isSet ) {
        result.ok = true;
        result.value = 0;
        return result;
    }
    auto eval = evaluatePreviewExpression( expr, values );
    if ( !eval.ok ) {
        result.error = eval.error;
        result.missingVariable = eval.missingVariable;
        return result;
    }
    if ( eval.value < std::numeric_limits<int>::min()
         || eval.value > std::numeric_limits<int>::max() ) {
        result.error = QObject::tr( "Expression value is out of range." );
        return result;
    }
    result.ok = true;
    result.value = static_cast<int>( eval.value );
    return result;
}

struct DecodeBytesResult {
    bool ok = false;
    QByteArray bytes;
    int digitCount = 0;
    QString error;
};

DecodeBytesResult decodeBytesFromText( const QString& text, PreviewBufferType type )
{
    DecodeBytesResult result;
    if ( type == PreviewBufferType::HexString ) {
        const auto decoded = decodeHexStringToBytes( text );
        result.ok = decoded.ok;
        result.bytes = decoded.bytes;
        result.digitCount = decoded.digitCount;
        result.error = decoded.error;
        return result;
    }
    if ( type == PreviewBufferType::Base64 ) {
        result.bytes = QByteArray::fromBase64( text.toUtf8() );
        result.ok = !result.bytes.isEmpty() || text.isEmpty();
        if ( !result.ok ) {
            result.error = QObject::tr( "Failed to decode base64 data." );
        }
        return result;
    }
    result.ok = true;
    result.bytes = text.toUtf8();
    return result;
}

DecodeBytesResult decodeBytesFromSlice( const QByteArray& slice, PreviewBufferType type )
{
    if ( type == PreviewBufferType::HexString || type == PreviewBufferType::Base64 ) {
        return decodeBytesFromText( QString::fromUtf8( slice ), type );
    }
    DecodeBytesResult result;
    result.ok = true;
    result.bytes = slice;
    return result;
}

QString decodeStringValue( const QString& rawText,
                           const QByteArray& rawBytes,
                           PreviewBufferType type,
                           QString* error )
{
    if ( type == PreviewBufferType::HexString || type == PreviewBufferType::Base64 ) {
        const auto decoded = decodeBytesFromText( rawText, type );
        if ( !decoded.ok ) {
            if ( error ) {
                *error = decoded.error;
            }
            return {};
        }
        return QString::fromUtf8( decoded.bytes );
    }
    return rawText.isEmpty() ? QString::fromUtf8( rawBytes ) : rawText;
}

bool parseNumericValue( const QString& rawText,
                        const QByteArray& rawBytes,
                        const PreviewFieldSpec& field,
                        quint64* numeric,
                        QString* error )
{
    if ( !numeric ) {
        return false;
    }

    if ( field.type == PreviewBufferType::HexString ) {
        const auto parsed = parseHexToU64AllowOddDigits( rawText );
        if ( !parsed.ok ) {
            if ( error ) {
                *error = parsed.error;
            }
            return false;
        }
        if ( field.endianness.compare( "little", Qt::CaseInsensitive ) == 0
             && parsed.digitCount % 2 == 0 ) {
            const auto decoded = decodeBytesFromText( rawText, field.type );
            if ( decoded.ok ) {
                bool ok = false;
                *numeric = parseInteger( decoded.bytes, field.endianness, &ok );
                if ( ok ) {
                    return true;
                }
            }
        }
        *numeric = parsed.value;
        return true;
    }

    if ( field.type == PreviewBufferType::Base64 ) {
        const auto decoded = decodeBytesFromText( rawText, field.type );
        if ( !decoded.ok ) {
            if ( error ) {
                *error = decoded.error;
            }
            return false;
        }
        bool ok = false;
        *numeric = parseInteger( decoded.bytes, field.endianness, &ok );
        if ( !ok && error ) {
            *error = QObject::tr( "Failed to parse base64 bytes." );
        }
        return ok;
    }

    if ( field.type == PreviewBufferType::String || field.type == PreviewBufferType::Bin ) {
        if ( !parseNumericString( rawText, numeric ) ) {
            if ( error ) {
                *error = QObject::tr( "Failed to parse numeric value." );
            }
            return false;
        }
        return true;
    }

    bool ok = false;
    *numeric = parseInteger( rawBytes, field.endianness, &ok );
    if ( !ok && error ) {
        *error = QObject::tr( "Failed to parse bytes." );
    }
    return ok;
}

struct ParseContext {
    QByteArray buffer;
    int cursor = 0;
    QMap<QString, qint64>* values = nullptr;
    QMap<QString, QString>* rawValues = nullptr;
    const QRegularExpressionMatch* match = nullptr;
    const QMap<QString, PreviewFieldSpec>* blocks = nullptr;
    QStringList* blockStack = nullptr;
    QString previewName;
    QString bufferSource;
    int baseOffset = 0;
    int matchStart = 0;
    bool allowUnqualified = false;
    PreviewTreeBudget* budget = nullptr;
};

bool parseFieldIntoItem( DecodedField* item,
                         const PreviewFieldSpec& field,
                         ParseContext& context,
                         const QString& prefix,
                         const QString& displayName );
void addFieldItems( DecodedField* parent,
                    const PreviewFieldSpec& field,
                    ParseContext& context,
                    const QString& prefix );

void insertRawValue( ParseContext& context,
                     const QString& fullName,
                     const QString& shortName,
                     const QString& rawValue )
{
    if ( !context.rawValues ) {
        return;
    }
    context.rawValues->insert( fullName, rawValue );
    if ( context.allowUnqualified && shortName != fullName ) {
        context.rawValues->insert( shortName, rawValue );
    }
}

void insertValue( ParseContext& context,
                  const QString& fullName,
                  const QString& shortName,
                  qint64 value,
                  const QString& rawValue )
{
    if ( context.values ) {
        context.values->insert( fullName, value );
        if ( context.allowUnqualified && shortName != fullName ) {
            context.values->insert( shortName, value );
        }
    }
    insertRawValue( context, fullName, shortName, rawValue );
}

void addBlockErrorItem( DecodedField* item, const QString& message )
{
    if ( !item ) {
        return;
    }
    auto* errorItem = &item->children.emplace_back();
    errorItem->status = DecodedFieldStatus::Error;
    errorItem->name = QObject::tr( "Error" );
    errorItem->display = message;
}

void setItemRaw( DecodedField* item, const QString& rawText, const QByteArray& rawBytes )
{
    if ( !item ) {
        return;
    }
    if ( !rawText.isEmpty() ) {
        item->raw = rawText;
        return;
    }
    if ( !rawBytes.isEmpty() ) {
        item->raw = sliceToLogText( rawBytes );
    }
}

struct BlockResolution {
    const PreviewFieldSpec* block = nullptr;
    QString resolvedName;
    QString error;
};

// Maps a block-name prefix to the generic block used when a more specific
// block is not present. Add an entry here to enable fallback for a new
// protocol/role without touching the lookup logic below.
//
BlockResolution resolveBlockReference( const PreviewFieldSpec& field, ParseContext& context )
{
    BlockResolution result;
    if ( !context.blocks ) {
        result.error = QObject::tr( "No blocks are available." );
        return result;
    }

    const QString templateName = field.blockTemplate.trimmed();
    if ( templateName.isEmpty() ) {
        result.error = QObject::tr( "Missing block reference." );
        return result;
    }

    const QMap<QString, QString> emptyValues;
    const auto& values = context.rawValues ? *context.rawValues : emptyValues;
    QStringList missing;
    result.resolvedName = resolveTemplateString( templateName, values, &missing );

    const auto it = context.blocks->find( result.resolvedName );
    if ( it == context.blocks->end() ) {
        if ( missing.isEmpty() ) {
            for ( const auto& fallbackName : previewFallbackBlockNames( result.resolvedName ) ) {
                const auto fallbackIt = context.blocks->find( fallbackName );
                if ( fallbackIt != context.blocks->end() ) {
                    result.resolvedName = fallbackName;
                    result.block = &fallbackIt.value();
                    return result;
                }
            }
        }
        if ( missing.isEmpty() ) {
            result.error = QObject::tr( "Missing block: %1" ).arg( result.resolvedName );
        }
        else {
            result.error = QObject::tr( "Missing block: %1 (missing values: %2)" )
                               .arg( result.resolvedName, missing.join( ", " ) );
        }
        return result;
    }

    if ( !missing.isEmpty() ) {
        result.error = QObject::tr( "Missing template values: %1" ).arg( missing.join( ", " ) );
        return result;
    }

    if ( context.blockStack && context.blockStack->contains( result.resolvedName ) ) {
        const auto chain = context.blockStack->join( " -> " );
        result.error = QObject::tr( "Block cycle detected: %1 -> %2" )
                           .arg( chain, result.resolvedName );
        return result;
    }

    result.block = &it.value();
    return result;
}

bool applyBlockReference( DecodedField* item,
                          const PreviewFieldSpec& field,
                          ParseContext& context,
                          const QString& prefix,
                          const QString& displayName )
{
    auto resolution = resolveBlockReference( field, context );
    if ( !resolution.error.isEmpty() ) {
        addBlockErrorItem( item, resolution.error );
        return true;
    }

    if ( context.blockStack ) {
        context.blockStack->push_back( resolution.resolvedName );
    }
    const bool kept
        = parseFieldIntoItem( item, *resolution.block, context, prefix, displayName );
    if ( context.blockStack ) {
        context.blockStack->removeLast();
    }
    return kept;
}

bool applyMatchStage( DecodedField* item,
                      const PreviewFieldSpec& field,
                      ParseContext& context,
                      const QString& fullName,
                      const QString& rawText,
                      const QByteArray& rawBytes,
                      const QString& source,
                      int inputOffset,
                      int inputWidth )
{
    setItemRaw( item, rawText, rawBytes );
    QString decodeError;
    const auto decodedText = decodeStringValue( rawText, rawBytes, field.type, &decodeError );
    if ( !decodeError.isEmpty() ) {
        DecodeErrorInfo errorInfo{ context.previewName,
                                   fullName,
                                   source,
                                   inputOffset,
                                   inputWidth,
                                   truncateText( rawText, 64 ),
                                   QObject::tr( "Match decode failed: %1" ).arg( decodeError ) };
        setItemMatchError( item, errorInfo );
        return true;
    }

    if ( field.regex.trimmed().isEmpty() || !field.compiledRegex.isValid() ) {
        DecodeErrorInfo errorInfo{ context.previewName,
                                   fullName,
                                   source,
                                   inputOffset,
                                   inputWidth,
                                   truncateText( decodedText, 64 ),
                                   QObject::tr( "Match regex is not valid." ) };
        setItemMatchError( item, errorInfo );
        return true;
    }

    const auto match = field.compiledRegex.match( decodedText );
    if ( !match.hasMatch() ) {
        DecodeErrorInfo errorInfo{
            context.previewName,
            fullName,
            source,
            inputOffset,
            inputWidth,
            truncateText( decodedText, 64 ),
            QObject::tr( "Regex did not match: %1" ).arg( field.regex ) };
        setItemMatchError( item, errorInfo );
        return true;
    }

    const int matchOffset = clampToInt( match.capturedStart( 0 ) );
    const int matchWidth = clampToInt( match.capturedLength( 0 ) );
    const int adjustedOffset
        = ( inputOffset >= 0 && matchOffset >= 0 ) ? ( inputOffset + matchOffset ) : -1;
    setItemOffsetWidth( item, adjustedOffset, matchWidth );
    if ( matchWidth >= 0 ) {
        item->display = QObject::tr( "%1 chars" ).arg( matchWidth );
    }
    else {
        item->display = QObject::tr( "match" );
    }

    const QString bufferText
        = field.bufferCapture.isSet ? captureValue( field.bufferCapture, match )
                                    : match.captured( 0 );
    const auto bufferSource = field.bufferCapture.isSet
                                  ? describeCaptureRef( field.bufferCapture, "bufferCapture" )
                                  : QObject::tr( "match" );

    int bufferBaseOffset = 0;
    if ( field.bufferCapture.isSet ) {
        const auto captureStartOffset = captureStart( field.bufferCapture, match );
        if ( captureStartOffset >= 0 && matchOffset >= 0 ) {
            bufferBaseOffset = captureStartOffset - matchOffset;
            if ( bufferBaseOffset < 0 ) {
                bufferBaseOffset = 0;
            }
        }
    }

    ParseContext childContext{
        bufferText.toUtf8(),
        0,
        context.values,
        context.rawValues,
        &match,
        context.blocks,
        context.blockStack,
        context.previewName,
        bufferSource,
        bufferBaseOffset,
        matchOffset >= 0 ? matchOffset : 0,
        true };
    childContext.budget = context.budget;

    for ( const auto& child : field.fields ) {
        addFieldItems( item, child, childContext, fullName );
    }
    return true;
}

void addBitfieldItems( DecodedField* parent,
                       const PreviewFieldSpec& field,
                       quint64 value,
                       int totalBits,
                       ParseContext& context,
                       const QString& prefix )
{
    int remaining = totalBits;
    for ( const auto& bitField : field.bitfieldMap ) {
        const auto widthExpr = resolveExprValue( bitField.width, *context.values );
        int width = widthExpr.ok ? widthExpr.value : 1;
        if ( width <= 0 ) {
            width = 1;
        }
        remaining -= width;
        const quint64 mask = width >= 64 ? ~0ULL : ( ( 1ULL << width ) - 1ULL );
        const quint64 bitValue = ( remaining >= 0 ) ? ( ( value >> remaining ) & mask ) : 0;

        if ( context.budget && !context.budget->take() )
            return;
        auto* item = &parent->children.emplace_back();
        const auto fullName = prefix.isEmpty() ? bitField.name : prefix + "." + bitField.name;
        item->name = bitField.name;
        item->display = formatNumber( bitValue, bitField.format, bitField );
        insertValue( context,
                     fullName,
                     bitField.name,
                     static_cast<qint64>( bitValue ),
                     QString::number( bitValue ) );
    }
}

int resolveBitfieldWidth( const PreviewFieldSpec& field, ParseContext& context )
{
    const auto totalExpr = resolveExprValue( field.width, *context.values );
    int totalBits = totalExpr.ok ? totalExpr.value : 0;
    if ( totalBits > 0 ) {
        return totalBits;
    }

    totalBits = 0;
    for ( const auto& sub : field.bitfieldMap ) {
        const auto widthExpr = resolveExprValue( sub.width, *context.values );
        totalBits += widthExpr.ok ? widthExpr.value : 1;
    }
    return totalBits;
}

bool parseFieldIntoItem( DecodedField* item,
                         const PreviewFieldSpec& field,
                         ParseContext& context,
                         const QString& prefix,
                         const QString& displayName )
{
    if ( !item ) {
        return true;
    }
    item->name = displayName;

    const auto fullName = prefix.isEmpty() ? displayName : prefix + "." + displayName;

    if ( field.format == PreviewFormat::Block || field.source == PreviewFieldSource::Block ) {
        return applyBlockReference( item, field, context, prefix, displayName );
    }

    if ( field.source == PreviewFieldSource::Capture ) {
        const auto captured = context.match ? captureValue( field.capture, *context.match )
                                            : QString();
        const auto source = describeCaptureRef( field.capture, "capture" );
        int captureOffset = -1;
        int absoluteStart = -1;
        if ( context.match ) {
            absoluteStart = captureStart( field.capture, *context.match );
            if ( absoluteStart >= 0 ) {
                captureOffset = absoluteStart - context.matchStart;
            }
        }
        const int captureWidth
            = context.match ? captureLength( field.capture, *context.match ) : -1;
        setItemOffsetWidth( item, captureOffset, captureWidth );
        if ( !field.capture.isSet ) {
            DecodeErrorInfo errorInfo{ context.previewName,
                                       fullName,
                                       source,
                                       -1,
                                       -1,
                                       truncateText( captured, 64 ),
                                       QObject::tr( "Capture is not set." ) };
            setItemDecodeError( item, errorInfo );
            return true;
        }
        if ( context.match && absoluteStart < 0 ) {
            return false;
        }
        const auto rawText = captured;
        const auto rawBytes = captured.toUtf8();
        setItemRaw( item, rawText, rawBytes );

        if ( field.format == PreviewFormat::Match ) {
            applyMatchStage( item, field, context, fullName, rawText, rawBytes, source,
                             captureOffset, captureWidth );
            return true;
        }

        if ( field.format == PreviewFormat::Fields ) {
            const auto decoded = decodeBytesFromText( rawText, field.type );
            if ( !decoded.ok ) {
                DecodeErrorInfo errorInfo{ context.previewName,
                                           fullName,
                                           source,
                                           captureOffset,
                                           captureWidth,
                                           truncateText( rawText, 64 ),
                                           decoded.error };
                setItemDecodeError( item, errorInfo );
                return true;
            }
            const int decodedSize = clampToInt( decoded.bytes.size() );
            item->display = QObject::tr( "%1 bytes" ).arg( decodedSize );
            setItemOffsetWidth( item, captureOffset, decodedSize );
            ParseContext childContext{
                decoded.bytes,
                0,
                context.values,
                context.rawValues,
                context.match,
                context.blocks,
                context.blockStack,
                context.previewName,
                source,
                captureOffset >= 0 ? captureOffset : context.baseOffset,
                context.matchStart,
                context.allowUnqualified };
            childContext.budget = context.budget;
            for ( const auto& child : field.fields ) {
                addFieldItems( item, child, childContext, fullName );
            }
            return true;
        }

        if ( field.format == PreviewFormat::String ) {
            QString error;
            const auto value = decodeStringValue( rawText, rawBytes, field.type, &error );
            if ( !error.isEmpty() ) {
                DecodeErrorInfo errorInfo{ context.previewName,
                                           fullName,
                                           source,
                                           captureOffset,
                                           captureWidth,
                                           truncateText( rawText, 64 ),
                                           error };
                setItemDecodeError( item, errorInfo );
                return true;
            }
            item->display = value;
            insertRawValue( context, fullName, displayName, rawText );
            if ( !field.fields.isEmpty() ) {
                const auto decoded = decodeBytesFromSlice( rawBytes, field.type );
                if ( !decoded.ok ) {
                    DecodeErrorInfo errorInfo{ context.previewName,
                                               fullName,
                                               source,
                                               captureOffset,
                                               captureWidth,
                                               truncateText( rawText, 64 ),
                                               decoded.error };
                    setItemDecodeError( item, errorInfo );
                    return true;
                }
                ParseContext childContext{
                    decoded.bytes,
                    0,
                    context.values,
                    context.rawValues,
                    context.match,
                    context.blocks,
                    context.blockStack,
                    context.previewName,
                    source,
                    captureOffset >= 0 ? captureOffset : context.baseOffset,
                    context.matchStart,
                    context.allowUnqualified };
                childContext.budget = context.budget;
                for ( const auto& child : field.fields ) {
                    addFieldItems( item, child, childContext, fullName );
                }
            }
        }
        else {
            if ( field.format == PreviewFormat::Enum ) {
                const auto enumResult = resolveEnumValue( rawText, rawBytes, field );
                if ( !enumResult.ok ) {
                    DecodeErrorInfo errorInfo{ context.previewName,
                                               fullName,
                                               source,
                                               captureOffset,
                                               captureWidth,
                                               truncateText( rawText, 64 ),
                                               enumResult.error };
                    setItemDecodeError( item, errorInfo );
                    return true;
                }
                item->display = enumResult.text;
                if ( enumResult.hasNumeric ) {
                    insertValue( context,
                                 fullName,
                                 displayName,
                                 static_cast<qint64>( enumResult.numeric ),
                                 rawText );
                }
                else {
                    insertRawValue( context, fullName, displayName, rawText );
                }
                return true;
            }

            quint64 numeric = 0;
            QString error;
            if ( !parseNumericValue( rawText, rawBytes, field, &numeric, &error ) ) {
                DecodeErrorInfo errorInfo{ context.previewName,
                                           fullName,
                                           source,
                                           captureOffset,
                                           captureWidth,
                                           truncateText( rawText, 64 ),
                                           error };
                setItemDecodeError( item, errorInfo );
                return true;
            }
            item->display = formatNumberWithRaw( rawText, numeric, field.format, field );
            insertValue( context,
                         fullName,
                         displayName,
                         static_cast<qint64>( numeric ),
                         rawText );
            if ( field.format == PreviewFormat::Bitfield ) {
                addBitfieldItems( item,
                                  field,
                                  numeric,
                                  resolveBitfieldWidth( field, context ),
                                  context,
                                  fullName );
            }
        }
        return true;
    }

    auto reportExpressionIssue = [ &context, &fullName, &item ]( const ExprResult& expr,
                                                                const QString& source,
                                                                int offset,
                                                                int width ) {
        DecodeErrorInfo errorInfo{ context.previewName,
                                   fullName,
                                   source,
                                   offset,
                                   width,
                                   QString(),
                                   expr.error.isEmpty() ? QObject::tr( "Expression error." )
                                                        : expr.error };
        if ( !expr.missingVariable.isEmpty() ) {
            const auto shortText
                = QObject::tr( "Skipped: missing %1" ).arg( expr.missingVariable );
            item->status = DecodedFieldStatus::Skipped;
            setItemStatus( item, shortText, decodeTooltip( errorInfo ) );
            logDecodeError( errorInfo );
            return false;
        }
        setItemDecodeError( item, errorInfo );
        return false;
    };

    const auto source = context.bufferSource.isEmpty() ? QObject::tr( "buffer" )
                                                       : context.bufferSource;

    int offset = 0;
    if ( field.offset.isSet ) {
        const auto offsetExpr = resolveExprValue( field.offset, *context.values );
        if ( !offsetExpr.ok ) {
            reportExpressionIssue( offsetExpr, source, context.baseOffset + context.cursor, -1 );
            return true;
        }
        offset = offsetExpr.value;
        if ( offset < 0 ) {
            DecodeErrorInfo errorInfo{ context.previewName,
                                       fullName,
                                       source,
                                       offset,
                                       -1,
                                       QString(),
                                       QObject::tr( "Offset is negative." ) };
            setItemDecodeError( item, errorInfo );
            return true;
        }
        context.cursor += offset;
    }

    const int remaining = clampToInt( context.buffer.size() ) - context.cursor;
    if ( remaining < 0 ) {
        DecodeErrorInfo errorInfo{ context.previewName,
                                   fullName,
                                   source,
                                   context.baseOffset + context.cursor,
                                   -1,
                                   QString(),
                                   QObject::tr( "Offset exceeds buffer size." ) };
        setItemDecodeError( item, errorInfo );
        return true;
    }

    int width = remaining;
    if ( field.width.isSet ) {
        const auto widthExpr = resolveExprValue( field.width, *context.values );
        if ( !widthExpr.ok ) {
            reportExpressionIssue( widthExpr, source, context.baseOffset + context.cursor, -1 );
            return true;
        }
        width = widthExpr.value;
        if ( width < 0 ) {
            DecodeErrorInfo errorInfo{ context.previewName,
                                       fullName,
                                       source,
                                       context.cursor,
                                       width,
                                       QString(),
                                       QObject::tr( "Width is negative." ) };
            setItemDecodeError( item, errorInfo );
            return true;
        }
        if ( width > remaining ) {
            DecodeErrorInfo errorInfo{ context.previewName,
                                       fullName,
                                       source,
                                       context.baseOffset + context.cursor,
                                       width,
                                       QString(),
                                       QObject::tr( "Width exceeds remaining buffer (%1 bytes)." )
                                           .arg( remaining ) };
            setItemDecodeError( item, errorInfo );
            return true;
        }
    }

    const int sliceOffset = context.cursor;
    const auto slice = context.buffer.mid( sliceOffset, width );
    context.cursor += width;
    const auto rawText = QString::fromUtf8( slice );
    const int inputOffset = context.baseOffset + sliceOffset;
    setItemRaw( item, rawText, slice );

    if ( field.format == PreviewFormat::Match ) {
        applyMatchStage( item, field, context, fullName, rawText, slice, source, inputOffset,
                         width );
        return true;
    }

    setItemOffsetWidth( item, inputOffset, width );

    if ( field.format == PreviewFormat::Fields ) {
        const auto decoded = decodeBytesFromSlice( slice, field.type );
        if ( !decoded.ok ) {
            DecodeErrorInfo errorInfo{ context.previewName,
                                       fullName,
                                       source,
                                       context.baseOffset + sliceOffset,
                                       width,
                                       sliceToLogText( slice ),
                                       decoded.error };
            setItemDecodeError( item, errorInfo );
            return true;
        }
        item->display = QObject::tr( "%1 bytes" ).arg( decoded.bytes.size() );
        ParseContext childContext{
            decoded.bytes,
            0,
            context.values,
            context.rawValues,
            context.match,
            context.blocks,
            context.blockStack,
            context.previewName,
            source,
            context.baseOffset + sliceOffset,
            context.matchStart,
            context.allowUnqualified };
        childContext.budget = context.budget;
        for ( const auto& child : field.fields ) {
            addFieldItems( item, child, childContext, fullName );
        }
        return true;
    }

    if ( field.format == PreviewFormat::String ) {
        QString error;
        const auto value = decodeStringValue( rawText, slice, field.type, &error );
        if ( !error.isEmpty() ) {
            DecodeErrorInfo errorInfo{ context.previewName,
                                       fullName,
                                       source,
                                       context.baseOffset + sliceOffset,
                                       width,
                                       sliceToLogText( slice ),
                                       error };
            setItemDecodeError( item, errorInfo );
            return true;
        }
        item->display = value;
        insertRawValue( context, fullName, displayName, rawText );
        if ( !field.fields.isEmpty() ) {
            const auto decoded = decodeBytesFromSlice( slice, field.type );
            if ( !decoded.ok ) {
                DecodeErrorInfo errorInfo{ context.previewName,
                                           fullName,
                                           source,
                                           context.baseOffset + sliceOffset,
                                           width,
                                           truncateText( rawText, 64 ),
                                           decoded.error };
                setItemDecodeError( item, errorInfo );
                return true;
            }
            ParseContext childContext{
                decoded.bytes,
                0,
                context.values,
                context.rawValues,
                context.match,
                context.blocks,
                context.blockStack,
                context.previewName,
                source,
                context.baseOffset + sliceOffset,
                context.matchStart,
                context.allowUnqualified };
            childContext.budget = context.budget;
            for ( const auto& child : field.fields ) {
                addFieldItems( item, child, childContext, fullName );
            }
        }
    }
    else {
        if ( field.format == PreviewFormat::Enum ) {
            const auto enumResult = resolveEnumValue( rawText, slice, field );
            if ( !enumResult.ok ) {
                DecodeErrorInfo errorInfo{ context.previewName,
                                           fullName,
                                           source,
                                           context.baseOffset + sliceOffset,
                                           width,
                                           sliceToLogText( slice ),
                                           enumResult.error };
                setItemDecodeError( item, errorInfo );
                return true;
            }
            item->display = enumResult.text;
            if ( enumResult.hasNumeric ) {
                insertValue( context,
                             fullName,
                             displayName,
                             static_cast<qint64>( enumResult.numeric ),
                             rawText );
            }
            else {
                insertRawValue( context, fullName, displayName, rawText );
            }
            return true;
        }

        quint64 numeric = 0;
        QString error;
        if ( !parseNumericValue( rawText, slice, field, &numeric, &error ) ) {
            DecodeErrorInfo errorInfo{ context.previewName,
                                       fullName,
                                       source,
                                       context.baseOffset + sliceOffset,
                                       width,
                                       sliceToLogText( slice ),
                                       error };
            setItemDecodeError( item, errorInfo );
            return true;
        }
        item->display = formatNumberWithRaw( rawText, numeric, field.format, field );
        insertValue( context,
                     fullName,
                     displayName,
                     static_cast<qint64>( numeric ),
                     rawText );
        if ( field.format == PreviewFormat::Bitfield ) {
            addBitfieldItems( item,
                              field,
                              numeric,
                              resolveBitfieldWidth( field, context ),
                              context,
                              fullName );
        }
    }
    return true;
}

void addFieldItems( DecodedField* parent,
                    const PreviewFieldSpec& field,
                    ParseContext& context,
                    const QString& prefix )
{
    if ( context.budget && !context.budget->take() )
        return;
    auto* item = &parent->children.emplace_back();
    if ( !parseFieldIntoItem( item, field, context, prefix, field.name ) ) {
        parent->children.pop_back();
    }
}
} // namespace

PreviewPreparedBuffer preparePreviewInput( const QString& text, const QString& encoding )
{
    PreviewPreparedBuffer result;
    PreviewBufferType type = PreviewBufferType::String;
    if ( encoding == "hex" )
        type = PreviewBufferType::HexString;
    else if ( encoding == "base64" ) {
        type = PreviewBufferType::Base64;
        const auto ascii = text.toLatin1();
        if ( QString::fromLatin1( ascii ) != text
             || QByteArray::fromBase64( ascii ).toBase64() != ascii ) {
            result.reason = "invalid_base64";
            result.error = QObject::tr( "Failed to decode base64 data." );
            return result;
        }
    }
    else if ( encoding != "utf8" ) {
        result.reason = "invalid_encoding";
        return result;
    }
    const auto decoded = decodeBytesFromText( text, type );
    result.ok = decoded.ok;
    result.bytes = decoded.bytes;
    result.error = decoded.error;
    if ( !result.ok )
        result.reason = encoding == "hex" ? "invalid_hex" : "decode_error";
    return result;
}

PreviewPreparedBuffer preparePreviewBuffer( const QString& rawLine,
                                            const PreviewDefinition& definition,
                                            const QString& encodingOverride )
{
    PreviewPreparedBuffer result;
    result.match = definition.compiled.match( rawLine );
    if ( !result.match.hasMatch() ) {
        result.error = QCoreApplication::translate( "PreviewMessageTab", "No match for selected preview." );
        result.reason = "no_match";
        return result;
    }
    const auto bufferText = definition.bufferCapture.isSet
                                ? captureValue( definition.bufferCapture, result.match )
                                : rawLine;
    result.source = definition.bufferCapture.isSet
                        ? describeCaptureRef( definition.bufferCapture, "bufferCapture" )
                        : QCoreApplication::translate( "PreviewMessageTab", "raw line" );
    result.matchStart = qMax( 0, clampToInt( result.match.capturedStart( 0 ) ) );
    if ( definition.bufferCapture.isSet ) {
        const auto start = captureStart( definition.bufferCapture, result.match );
        if ( start >= 0 )
            result.bufferBaseOffset = qMax( 0, start - result.matchStart );
    }
    if ( encodingOverride.isEmpty() ) {
        const auto decoded = decodeBytesFromText( bufferText, definition.type );
        result.ok = decoded.ok;
        result.bytes = decoded.bytes;
        result.error = decoded.error;
        result.reason = "decode_error";
    }
    else {
        const auto explicitInput = preparePreviewInput( bufferText, encodingOverride );
        result.ok = explicitInput.ok;
        result.bytes = explicitInput.bytes;
        result.error = explicitInput.error;
        result.reason = explicitInput.reason;
    }
    if ( !result.ok ) {
        LOG_DEBUG << "Preview carrier rejected reason=" << result.reason
                  << " source_characters=" << bufferText.size();
        result.error = QCoreApplication::translate( "PreviewMessageTab", "Decode error: %1" ).arg( result.error );
        return result;
    }
    if ( definition.offset.isSet ) {
        const auto offset = resolveExprValue( definition.offset, {} );
        if ( !offset.ok ) {
            result.error = QCoreApplication::translate( "PreviewMessageTab", "Decode error: %1" )
                               .arg( offset.error.isEmpty()
                                         ? QCoreApplication::translate( "PreviewMessageTab", "Invalid preview offset." )
                                         : offset.error );
        }
        else if ( offset.value < 0 )
            result.error = QCoreApplication::translate( "PreviewMessageTab", "Decode error: preview offset is negative." );
        else if ( offset.value > result.bytes.size() )
            result.error
                = QCoreApplication::translate( "PreviewMessageTab", "Decode error: preview offset exceeds buffer size." );
        else
            result.initialOffset = offset.value;
        if ( !result.error.isEmpty() ) {
            result.ok = false;
            result.reason = "decode_error";
            LOG_DEBUG << "Preview carrier rejected reason=initial_offset buffer_bytes="
                      << result.bytes.size();
            return result;
        }
    }
    result.reason.clear();
    LOG_DEBUG << "Preview carrier prepared buffer_bytes=" << result.bytes.size()
              << " initial_offset=" << result.initialOffset;
    return result;
}

DecodedMessage decodeLegacyPreview( const QString& rawLine, const PreviewDefinition& preview,
                                    const QMap<QString, PreviewFieldSpec>& blocks,
                                    PreviewTreeBudget* budget )
{
    DecodedMessage message;
    message.decoder = preview.name;
    message.backend = QStringLiteral( "json_preview" );
    message.offsetSpace = QStringLiteral( "legacy_preview_buffer" );
    const auto prepared = preparePreviewBuffer( rawLine, preview );
    if ( !prepared.ok ) {
        message.completeness = cilogg::logformat::DecodeCompleteness::Failed;
        message.reason = prepared.reason;
        message.error = prepared.error;
        return message;
    }
    QMap<QString, qint64> values;
    QMap<QString, QString> rawValues;
    QStringList blockStack;
    ParseContext context{ prepared.bytes,
                          prepared.initialOffset,
                          &values,
                          &rawValues,
                          &prepared.match,
                          &blocks,
                          &blockStack,
                          preview.name,
                          prepared.source,
                          prepared.bufferBaseOffset,
                          prepared.matchStart,
                          false };
    context.budget = budget;

    DecodedField root;
    for ( const auto& field : preview.fields ) {
        addFieldItems( &root, field, context, QString() );
    }
    message.fields = std::move( root.children );
    if ( budget && budget->limited ) {
        message.completeness = cilogg::logformat::DecodeCompleteness::Truncated;
        message.reason = QStringLiteral( "result_limit" );
    }
    return message;
}

QStringList legacyPreviewColumns( const DecodedField& field )
{
    return { field.name, field.display, field.raw,
             field.offset ? QString::number( *field.offset ) : QString(),
             field.width ? QString::number( *field.width ) : QString() };
}
