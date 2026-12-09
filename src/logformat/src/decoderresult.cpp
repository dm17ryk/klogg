// Copyright (C) 2026 CILogg contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "decoderresult.h"

#include "log.h"

#include <QMetaType>
#include <QVariantList>
#include <array>
#include <cmath>
#include <limits>
#include <utility>

namespace cilogg::logformat {
namespace {

template <typename Enum, std::size_t N>
using NameTable = std::array<std::pair<Enum, const char*>, N>;

constexpr NameTable<DecodeCompleteness, 3> CompletenessNames{ {
    { DecodeCompleteness::Complete, "complete" },
    { DecodeCompleteness::Truncated, "truncated" },
    { DecodeCompleteness::Failed, "failed" },
} };
constexpr NameTable<DecodeIntegrity, 3> IntegrityNames{ {
    { DecodeIntegrity::Unchecked, "unchecked" },
    { DecodeIntegrity::Valid, "valid" },
    { DecodeIntegrity::Invalid, "invalid" },
} };
constexpr NameTable<DecodeAssembly, 3> AssemblyNames{ {
    { DecodeAssembly::Single, "single" },
    { DecodeAssembly::Reassembled, "reassembled" },
    { DecodeAssembly::Partial, "partial" },
} };
constexpr NameTable<DecodeFidelity, 2> FidelityNames{ {
    { DecodeFidelity::Exact, "exact" },
    { DecodeFidelity::Lossy, "lossy" },
} };
constexpr NameTable<DecodedFieldStatus, 5> StatusNames{ {
    { DecodedFieldStatus::Decoded, "decoded" },
    { DecodedFieldStatus::Skipped, "skipped" },
    { DecodedFieldStatus::DecodeError, "decode_error" },
    { DecodedFieldStatus::MatchError, "match_error" },
    { DecodedFieldStatus::Error, "error" },
} };

template <typename Enum, std::size_t N>
QString nameOf( const NameTable<Enum, N>& table, Enum value )
{
    for ( const auto& [ candidate, name ] : table ) {
        if ( candidate == value ) {
            return QString::fromLatin1( name );
        }
    }
    return {};
}

template <typename Enum, std::size_t N>
std::optional<Enum> valueOf( const NameTable<Enum, N>& table, const QVariant& wire )
{
    if ( wire.typeId() != QMetaType::QString ) {
        return {};
    }
    const auto text = wire.toString();
    for ( const auto& [ value, name ] : table ) {
        if ( text == QLatin1String( name ) ) {
            return value;
        }
    }
    return {};
}

DataError failure( const char* reason, const QString& fieldId = {} )
{
    const auto code = QString::fromLatin1( reason );
    LOG_DEBUG << "MD03 decoded message rejected reason=" << code;
    return { code, code, fieldId, {} };
}

// An exact integer: any integer type in range, or a double with no fraction below 2^53 (JSON
// numbers arrive as doubles; from 2^53 on, neighbouring integers share one double).
std::optional<qint64> exactInteger( const QVariant& wire )
{
    constexpr double ExactDoubleLimit = 9007199254740992.0; // 2^53
    switch ( wire.typeId() ) {
    case QMetaType::Short:
    case QMetaType::UShort:
    case QMetaType::Int:
    case QMetaType::UInt:
    case QMetaType::Long:
    case QMetaType::LongLong:
        return wire.toLongLong();
    case QMetaType::ULong:
    case QMetaType::ULongLong: {
        const auto value = wire.toULongLong();
        if ( value > static_cast<quint64>( std::numeric_limits<qint64>::max() ) ) {
            return {};
        }
        return static_cast<qint64>( value );
    }
    case QMetaType::Double: {
        const auto value = wire.toDouble();
        if ( !std::isfinite( value ) || std::trunc( value ) != value
             || std::fabs( value ) >= ExactDoubleLimit ) {
            return {};
        }
        return static_cast<qint64>( value );
    }
    default:
        return {};
    }
}

// An absent key reads as empty text; a present key must hold text.
std::optional<QString> textOf( const QVariantMap& wire, const char* key )
{
    const auto it = wire.constFind( QLatin1String( key ) );
    if ( it == wire.constEnd() ) {
        return QString();
    }
    if ( it->typeId() != QMetaType::QString ) {
        return {};
    }
    return it->toString();
}

QVariantMap encodeField( const DecodedField& field )
{
    QVariantMap wire{ { "name", field.name },
                      { "display", field.display },
                      { "raw", field.raw },
                      { "detail", field.detail },
                      { "status", nameOf( StatusNames, field.status ) } };
    if ( field.offset ) {
        wire.insert( "offset", *field.offset );
    }
    if ( field.width ) {
        wire.insert( "width", *field.width );
    }
    if ( field.value ) {
        wire.insert( "value", encodeFieldValue( *field.value ) );
    }
    QVariantList children;
    children.reserve( static_cast<qsizetype>( field.children.size() ) );
    for ( const auto& child : field.children ) {
        children.push_back( encodeField( child ) );
    }
    wire.insert( "children", children );
    return wire;
}

class FieldReader {
public:
    const DataError& error() const
    {
        return error_;
    }

    bool readList( const QVariant& wire, int depth, std::vector<DecodedField>* out )
    {
        if ( !wire.isValid() ) {
            return true;
        }
        if ( wire.typeId() != QMetaType::QVariantList ) {
            return fail( "decoded_message.fields_not_list" );
        }
        const auto list = wire.toList();
        // An empty child list adds no level.
        if ( !list.isEmpty() && depth > MaxDecodedFieldDepth ) {
            return fail( "decoded_message.too_deep" );
        }
        // Counted before anything is allocated for the list.
        if ( list.size() > MaxDecodedFields - fields_ ) {
            return fail( "decoded_message.too_many_fields" );
        }
        fields_ += static_cast<int>( list.size() );
        out->reserve( static_cast<std::size_t>( list.size() ) );
        for ( const auto& item : list ) {
            if ( item.typeId() != QMetaType::QVariantMap ) {
                return fail( "decoded_message.field_not_object" );
            }
            DecodedField field;
            if ( !readField( item.toMap(), depth, &field ) ) {
                return false;
            }
            out->push_back( std::move( field ) );
        }
        return true;
    }

private:
    bool fail( const char* reason, const QString& fieldId = {} )
    {
        error_ = failure( reason, fieldId );
        return false;
    }

    bool readInteger( const QVariantMap& wire, const char* key, std::optional<qint64>* out,
                      const QString& fieldId )
    {
        const auto it = wire.constFind( QLatin1String( key ) );
        if ( it == wire.constEnd() ) {
            return true;
        }
        // Offsets and widths are never negative; a field without one has none.
        *out = exactInteger( *it );
        if ( !out->has_value() || **out < 0 ) {
            return fail( "decoded_message.field_integer", fieldId );
        }
        return true;
    }

    bool readField( const QVariantMap& wire, int depth, DecodedField* field )
    {
        const auto name = textOf( wire, "name" );
        const auto display = textOf( wire, "display" );
        const auto raw = textOf( wire, "raw" );
        const auto detail = textOf( wire, "detail" );
        if ( !name || !display || !raw || !detail ) {
            return fail( "decoded_message.field_text" );
        }
        field->name = *name;
        field->display = *display;
        field->raw = *raw;
        field->detail = *detail;

        const auto status = valueOf( StatusNames, wire.value( "status" ) );
        if ( !status ) {
            return fail( "decoded_message.field_status", field->name );
        }
        field->status = *status;

        if ( !readInteger( wire, "offset", &field->offset, field->name )
             || !readInteger( wire, "width", &field->width, field->name ) ) {
            return false;
        }

        const auto value = wire.constFind( QLatin1String( "value" ) );
        if ( value != wire.constEnd() ) {
            if ( value->typeId() != QMetaType::QVariantMap ) {
                return fail( "decoded_message.field_value", field->name );
            }
            auto decoded = decodeFieldValue( value->toMap() );
            if ( !decoded.value ) {
                error_ = decoded.error;
                error_.fieldId = field->name;
                return false;
            }
            field->value = std::move( decoded.value );
        }
        return readList( wire.value( "children" ), depth + 1, &field->children );
    }

    int fields_ = 0;
    DataError error_;
};

} // namespace

QVariantMap encodeDecodedMessage( const DecodedMessage& message )
{
    QVariantList fields;
    fields.reserve( static_cast<qsizetype>( message.fields.size() ) );
    for ( const auto& field : message.fields ) {
        fields.push_back( encodeField( field ) );
    }
    return { { "version", DecodedMessageVersion },
             { "decoder", message.decoder },
             { "backend", message.backend },
             { "offsetSpace", message.offsetSpace },
             { "completeness", nameOf( CompletenessNames, message.completeness ) },
             { "integrity", nameOf( IntegrityNames, message.integrity ) },
             { "assembly", nameOf( AssemblyNames, message.assembly ) },
             { "fidelity", nameOf( FidelityNames, message.fidelity ) },
             { "reason", message.reason },
             { "error", message.error },
             { "fields", fields } };
}

DataResult<DecodedMessage> decodeDecodedMessage( const QVariantMap& wire )
{
    if ( exactInteger( wire.value( "version" ) ) != DecodedMessageVersion ) {
        return { {}, failure( "decoded_message.version" ) };
    }
    DecodedMessage message;
    const auto decoder = textOf( wire, "decoder" );
    const auto backend = textOf( wire, "backend" );
    const auto offsetSpace = textOf( wire, "offsetSpace" );
    const auto reason = textOf( wire, "reason" );
    const auto error = textOf( wire, "error" );
    if ( !decoder || !backend || !offsetSpace || !reason || !error ) {
        return { {}, failure( "decoded_message.text" ) };
    }
    message.decoder = *decoder;
    message.backend = *backend;
    message.offsetSpace = *offsetSpace;
    message.reason = *reason;
    message.error = *error;

    const auto completeness = valueOf( CompletenessNames, wire.value( "completeness" ) );
    const auto integrity = valueOf( IntegrityNames, wire.value( "integrity" ) );
    const auto assembly = valueOf( AssemblyNames, wire.value( "assembly" ) );
    const auto fidelity = valueOf( FidelityNames, wire.value( "fidelity" ) );
    if ( !completeness || !integrity || !assembly || !fidelity ) {
        return { {}, failure( "decoded_message.state" ) };
    }
    message.completeness = *completeness;
    message.integrity = *integrity;
    message.assembly = *assembly;
    message.fidelity = *fidelity;

    FieldReader reader;
    if ( !reader.readList( wire.value( "fields" ), 1, &message.fields ) ) {
        return { {}, reader.error() };
    }
    return { std::move( message ), {} };
}

} // namespace cilogg::logformat
