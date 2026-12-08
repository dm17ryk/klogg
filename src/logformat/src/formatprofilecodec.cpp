// Copyright (C) 2026 CILogg contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "formatprofilecodec.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonValue>
#include <cmath>
#include <initializer_list>
#include <limits>

namespace cilogg::logformat {
namespace {
template <typename T>
DataResult<T> failure( const char* code, const QString& path, const QString& message = {} )
{
    return { std::nullopt, DataError{ QString::fromLatin1( code ), message, path, std::nullopt } };
}
QString member( const QString& path, const char* name )
{
    return path.isEmpty() ? QString::fromLatin1( name )
                          : path + QLatin1Char( '.' ) + QLatin1String( name );
}
QString indexed( const QString& path, int index )
{
    return QStringLiteral( "%1[%2]" ).arg( path ).arg( index );
}
// The first member of `object` not in `allowed`. An empty member name is a member too, so the
// result is optional rather than an empty string.
std::optional<QString> unknownMember( const QJsonObject& object,
                                      std::initializer_list<const char*> allowed )
{
    for ( auto it = object.begin(); it != object.end(); ++it ) {
        bool known = false;
        for ( const auto* name : allowed )
            known = known || it.key() == QLatin1String( name );
        if ( !known )
            return it.key();
    }
    return std::nullopt;
}
std::optional<FieldType> fieldTypeFromName( const QString& name )
{
    for ( int raw = static_cast<int>( FieldType::Missing ); raw <= static_cast<int>( FieldType::Invalid );
          ++raw ) {
        const auto type = static_cast<FieldType>( raw );
        if ( fieldTypeName( type ) == name )
            return type;
    }
    return std::nullopt;
}
// A canonical unsigned decimal string: digits only, no leading zero unless it is "0".
std::optional<quint64> decimalRevision( const QString& text )
{
    if ( text.isEmpty() || text.size() > 20 || ( text.size() > 1 && text.at( 0 ) == QLatin1Char( '0' ) ) )
        return std::nullopt;
    quint64 value = 0;
    for ( const auto unit : text ) {
        if ( unit < QLatin1Char( '0' ) || unit > QLatin1Char( '9' ) )
            return std::nullopt;
        const auto digit = static_cast<quint64>( unit.unicode() - '0' );
        if ( value > ( std::numeric_limits<quint64>::max() - digit ) / 10 )
            return std::nullopt;
        value = value * 10 + digit;
    }
    return value;
}

// Reads an optional string member; absent gives `fallback`.
std::optional<QString> stringMember( const QJsonObject& object, const char* name,
                                     const QString& fallback = {} )
{
    const auto value = object.value( QLatin1String( name ) );
    if ( value.isUndefined() )
        return fallback;
    if ( !value.isString() )
        return std::nullopt;
    return value.toString();
}

DataResult<std::vector<FieldDeclaration>> decodeFields( const QJsonValue& value )
{
    using Result = DataResult<std::vector<FieldDeclaration>>;
    if ( value.isUndefined() )
        return Result{ std::vector<FieldDeclaration>{}, {} };
    if ( !value.isArray() )
        return failure<std::vector<FieldDeclaration>>( "invalid_member", QStringLiteral( "fields" ) );
    const auto array = value.toArray();
    if ( array.size() > ProfileLimits::MaxFields )
        return failure<std::vector<FieldDeclaration>>( "field_limit", QStringLiteral( "fields" ) );
    std::vector<FieldDeclaration> fields;
    fields.reserve( static_cast<std::size_t>( array.size() ) );
    for ( int i = 0; i < array.size(); ++i ) {
        const auto path = indexed( QStringLiteral( "fields" ), i );
        if ( !array.at( i ).isObject() )
            return failure<std::vector<FieldDeclaration>>( "invalid_member", path );
        const auto object = array.at( i ).toObject();
        const auto unknown = unknownMember( object, { "fieldId", "name", "path", "unit", "type" } );
        if ( unknown )
            return failure<std::vector<FieldDeclaration>>( "unknown_member",
                                                           path + QLatin1Char( '.' ) + *unknown );
        FieldDeclaration field;
        const auto fieldId = stringMember( object, "fieldId" );
        const auto name = stringMember( object, "name" );
        const auto fieldPath = stringMember( object, "path" );
        const auto unit = stringMember( object, "unit" );
        const auto type = stringMember( object, "type" );
        for ( const auto* required : { "fieldId", "name", "type" } )
            if ( !object.contains( QLatin1String( required ) ) )
                return failure<std::vector<FieldDeclaration>>( "missing_member", member( path, required ) );
        if ( !fieldId )
            return failure<std::vector<FieldDeclaration>>( "invalid_member", member( path, "fieldId" ) );
        if ( !name )
            return failure<std::vector<FieldDeclaration>>( "invalid_member", member( path, "name" ) );
        if ( !fieldPath )
            return failure<std::vector<FieldDeclaration>>( "invalid_member", member( path, "path" ) );
        if ( !unit )
            return failure<std::vector<FieldDeclaration>>( "invalid_member", member( path, "unit" ) );
        const auto fieldType = type ? fieldTypeFromName( *type ) : std::nullopt;
        if ( !fieldType )
            return failure<std::vector<FieldDeclaration>>( "unsupported_field_type",
                                                           member( path, "type" ) );
        field.fieldId = *fieldId;
        field.name = *name;
        field.path = *fieldPath;
        field.unit = *unit;
        field.type = *fieldType;
        fields.push_back( std::move( field ) );
    }
    return Result{ std::move( fields ), {} };
}

DataResult<std::vector<SampleAssertion>> decodeSamples( const QJsonValue& value )
{
    using Result = DataResult<std::vector<SampleAssertion>>;
    if ( value.isUndefined() )
        return Result{ std::vector<SampleAssertion>{}, {} };
    if ( !value.isArray() )
        return failure<std::vector<SampleAssertion>>( "invalid_member", QStringLiteral( "samples" ) );
    const auto array = value.toArray();
    if ( array.size() > ProfileLimits::MaxSamples )
        return failure<std::vector<SampleAssertion>>( "sample_limit", QStringLiteral( "samples" ) );
    std::vector<SampleAssertion> samples;
    for ( int i = 0; i < array.size(); ++i ) {
        const auto path = indexed( QStringLiteral( "samples" ), i );
        if ( !array.at( i ).isObject() )
            return failure<std::vector<SampleAssertion>>( "invalid_member", path );
        const auto object = array.at( i ).toObject();
        const auto unknown = unknownMember( object, { "text", "matches" } );
        if ( unknown )
            return failure<std::vector<SampleAssertion>>( "unknown_member",
                                                          path + QLatin1Char( '.' ) + *unknown );
        const auto text = object.value( QStringLiteral( "text" ) );
        const auto matches = object.value( QStringLiteral( "matches" ) );
        if ( text.isUndefined() )
            return failure<std::vector<SampleAssertion>>( "missing_member", member( path, "text" ) );
        if ( !text.isString() )
            return failure<std::vector<SampleAssertion>>( "invalid_member", member( path, "text" ) );
        if ( !matches.isUndefined() && !matches.isBool() )
            return failure<std::vector<SampleAssertion>>( "invalid_member", member( path, "matches" ) );
        samples.push_back( { text.toString(), matches.isUndefined() || matches.toBool() } );
    }
    return Result{ std::move( samples ), {} };
}

cilogg::DataStatus decodeHints( const QJsonValue& value, QStringList& hints )
{
    if ( value.isUndefined() )
        return { true, {} };
    if ( !value.isArray() )
        return { false, DataError{ QStringLiteral( "invalid_member" ), {}, QStringLiteral( "filenameHints" ), std::nullopt } };
    const auto array = value.toArray();
    if ( array.size() > ProfileLimits::MaxFilenameHints )
        return { false, DataError{ QStringLiteral( "hint_limit" ), {}, QStringLiteral( "filenameHints" ), std::nullopt } };
    for ( int i = 0; i < array.size(); ++i ) {
        if ( !array.at( i ).isString() )
            return { false, DataError{ QStringLiteral( "invalid_member" ), {},
                                       indexed( QStringLiteral( "filenameHints" ), i ), std::nullopt } };
        hints.push_back( array.at( i ).toString() );
    }
    return { true, {} };
}
} // namespace

DataResult<LogFormatDefinition> decodeFormatProfile( const QByteArray& json )
{
    if ( json.size() > ProfileLimits::MaxProfileBytes )
        return failure<LogFormatDefinition>( "profile_too_large", {},
                                             QStringLiteral( "a profile is at most 1 MiB" ) );
    QJsonParseError error;
    const auto document = QJsonDocument::fromJson( json, &error );
    if ( error.error != QJsonParseError::NoError )
        return failure<LogFormatDefinition>( "invalid_json", {}, error.errorString() );
    if ( !document.isObject() )
        return failure<LogFormatDefinition>( "invalid_format_profile", {},
                                             QStringLiteral( "a profile is a JSON object" ) );
    return decodeFormatProfile( document.object() );
}

DataResult<LogFormatDefinition> decodeFormatProfile( const QJsonObject& wire )
{
    // The version decides how everything else is read, so it is checked first.
    const auto version = wire.value( QStringLiteral( "schemaVersion" ) );
    if ( version.isUndefined() )
        return failure<LogFormatDefinition>( "missing_member", QStringLiteral( "schemaVersion" ) );
    const auto number = version.toDouble( -1 );
    if ( !version.isDouble() || number < 1 || std::floor( number ) != number )
        return failure<LogFormatDefinition>( "invalid_member", QStringLiteral( "schemaVersion" ) );
    if ( number > FormatProfileSchemaVersion )
        return failure<LogFormatDefinition>(
            "unsupported_schema_version", QStringLiteral( "schemaVersion" ),
            QStringLiteral( "this build reads format profile schema versions 1 to %1" )
                .arg( FormatProfileSchemaVersion ) );
    const auto unknown
        = unknownMember( wire, { "schemaVersion", "id", "revision", "name", "description", "parser",
                                 "fields", "roles", "multiline", "samples", "filenameHints",
                                 "provenance" } );
    if ( unknown )
        return failure<LogFormatDefinition>( "unknown_member", *unknown );

    for ( const auto* required : { "id", "name", "parser" } )
        if ( !wire.contains( QLatin1String( required ) ) )
            return failure<LogFormatDefinition>( "missing_member", QString::fromLatin1( required ) );
    LogFormatDefinition definition;
    const auto id = stringMember( wire, "id" );
    if ( !id )
        return failure<LogFormatDefinition>( "invalid_profile_id", QStringLiteral( "id" ) );
    definition.id = *id;
    const auto revision = wire.value( QStringLiteral( "revision" ) );
    if ( !revision.isUndefined() ) {
        // Revision 0 means "unpublished" and is never written, so it is not read either.
        const auto parsed = revision.isString() ? decimalRevision( revision.toString() ) : std::nullopt;
        if ( !parsed || *parsed == 0 )
            return failure<LogFormatDefinition>( "invalid_member", QStringLiteral( "revision" ),
                                                 QStringLiteral( "a positive decimal string" ) );
        definition.revision = *parsed;
    }
    const auto name = stringMember( wire, "name" );
    if ( !name )
        return failure<LogFormatDefinition>( "invalid_name", QStringLiteral( "name" ) );
    definition.name = *name;
    const auto description = stringMember( wire, "description" );
    if ( !description )
        return failure<LogFormatDefinition>( "invalid_name", QStringLiteral( "description" ) );
    definition.description = *description;

    const auto parser = wire.value( QStringLiteral( "parser" ) );
    if ( !parser.isObject() )
        return failure<LogFormatDefinition>( "invalid_member", QStringLiteral( "parser" ) );
    const auto parserObject = parser.toObject();
    const auto parserUnknown = unknownMember( parserObject, { "kind", "options" } );
    if ( parserUnknown )
        return failure<LogFormatDefinition>( "unknown_member",
                                             QStringLiteral( "parser." ) + *parserUnknown );
    const auto kind = parserObject.value( QStringLiteral( "kind" ) );
    const auto parserKind = kind.isString() ? parserKindFromName( kind.toString() ) : std::nullopt;
    if ( !parserKind )
        return failure<LogFormatDefinition>( "unsupported_parser_kind", QStringLiteral( "parser.kind" ) );
    definition.parser = *parserKind;
    const auto options = parserObject.value( QStringLiteral( "options" ) );
    if ( !options.isUndefined() && !options.isObject() )
        return failure<LogFormatDefinition>( "invalid_parser_options", QStringLiteral( "parser.options" ) );
    definition.parserOptions = options.toObject().toVariantMap();

    auto fields = decodeFields( wire.value( QStringLiteral( "fields" ) ) );
    if ( !fields.value )
        return { std::nullopt, fields.error };
    definition.fields = std::move( *fields.value );

    const auto roles = wire.value( QStringLiteral( "roles" ) );
    if ( !roles.isUndefined() ) {
        if ( !roles.isObject() )
            return failure<LogFormatDefinition>( "invalid_member", QStringLiteral( "roles" ) );
        const auto object = roles.toObject();
        const auto rolesUnknown = unknownMember( object, { "timestamp", "severity", "body" } );
        if ( rolesUnknown )
            return failure<LogFormatDefinition>( "unknown_member", QStringLiteral( "roles." ) + *rolesUnknown );
        const auto timestamp = stringMember( object, "timestamp" );
        const auto severity = stringMember( object, "severity" );
        const auto body = stringMember( object, "body" );
        if ( !timestamp )
            return failure<LogFormatDefinition>( "invalid_member", QStringLiteral( "roles.timestamp" ) );
        if ( !severity )
            return failure<LogFormatDefinition>( "invalid_member", QStringLiteral( "roles.severity" ) );
        if ( !body )
            return failure<LogFormatDefinition>( "invalid_member", QStringLiteral( "roles.body" ) );
        definition.roles = { *timestamp, *severity, *body };
    }

    const auto multiline = wire.value( QStringLiteral( "multiline" ) );
    if ( !multiline.isUndefined() ) {
        if ( !multiline.isObject() )
            return failure<LogFormatDefinition>( "invalid_member", QStringLiteral( "multiline" ) );
        const auto object = multiline.toObject();
        const auto multilineUnknown = unknownMember( object, { "mode" } );
        if ( multilineUnknown )
            return failure<LogFormatDefinition>( "unknown_member",
                                                 QStringLiteral( "multiline." ) + *multilineUnknown );
        const auto mode = object.value( QStringLiteral( "mode" ) );
        const auto parsed = mode.isString() ? multilineModeFromName( mode.toString() ) : std::nullopt;
        if ( !parsed )
            return failure<LogFormatDefinition>( "unsupported_multiline_mode",
                                                 QStringLiteral( "multiline.mode" ) );
        definition.multiline = *parsed;
    }

    auto samples = decodeSamples( wire.value( QStringLiteral( "samples" ) ) );
    if ( !samples.value )
        return { std::nullopt, samples.error };
    definition.samples = std::move( *samples.value );

    const auto hints = decodeHints( wire.value( QStringLiteral( "filenameHints" ) ), definition.filenameHints );
    if ( !hints.ok )
        return { std::nullopt, hints.error };

    const auto provenance = wire.value( QStringLiteral( "provenance" ) );
    if ( !provenance.isUndefined() ) {
        if ( !provenance.isObject() )
            return failure<LogFormatDefinition>( "invalid_member", QStringLiteral( "provenance" ) );
        const auto object = provenance.toObject();
        const auto provenanceUnknown = unknownMember( object, { "source", "origin" } );
        if ( provenanceUnknown )
            return failure<LogFormatDefinition>( "unknown_member",
                                                 QStringLiteral( "provenance." ) + *provenanceUnknown );
        const auto source = object.value( QStringLiteral( "source" ) );
        const auto parsed = source.isString() ? profileSourceFromName( source.toString() ) : std::nullopt;
        if ( !parsed )
            return failure<LogFormatDefinition>( "invalid_member", QStringLiteral( "provenance.source" ) );
        const auto origin = stringMember( object, "origin" );
        if ( !origin )
            return failure<LogFormatDefinition>( "invalid_origin", QStringLiteral( "provenance.origin" ) );
        definition.provenance = { *parsed, *origin };
    }

    const auto checked = validateFormatDefinition( definition );
    if ( !checked.ok )
        return { std::nullopt, checked.error };
    return { std::move( definition ), {} };
}

QJsonObject encodeFormatProfile( const LogFormatDefinition& definition )
{
    QJsonObject wire;
    wire.insert( QStringLiteral( "schemaVersion" ), FormatProfileSchemaVersion );
    wire.insert( QStringLiteral( "id" ), definition.id );
    if ( definition.revision > 0 )
        wire.insert( QStringLiteral( "revision" ), QString::number( definition.revision ) );
    wire.insert( QStringLiteral( "name" ), definition.name );
    wire.insert( QStringLiteral( "description" ), definition.description );
    wire.insert( QStringLiteral( "parser" ),
                 QJsonObject{ { QStringLiteral( "kind" ), parserKindName( definition.parser ) },
                              { QStringLiteral( "options" ),
                                QJsonObject::fromVariantMap( definition.parserOptions ) } } );
    QJsonArray fields;
    for ( const auto& field : definition.fields )
        fields.append( QJsonObject{ { QStringLiteral( "fieldId" ), field.fieldId },
                                    { QStringLiteral( "name" ), field.name },
                                    { QStringLiteral( "path" ), field.path },
                                    { QStringLiteral( "unit" ), field.unit },
                                    { QStringLiteral( "type" ), fieldTypeName( field.type ) } } );
    wire.insert( QStringLiteral( "fields" ), fields );
    wire.insert( QStringLiteral( "roles" ),
                 QJsonObject{ { QStringLiteral( "timestamp" ), definition.roles.timestampField },
                              { QStringLiteral( "severity" ), definition.roles.severityField },
                              { QStringLiteral( "body" ), definition.roles.bodyField } } );
    wire.insert( QStringLiteral( "multiline" ),
                 QJsonObject{ { QStringLiteral( "mode" ), multilineModeName( definition.multiline ) } } );
    QJsonArray samples;
    for ( const auto& sample : definition.samples )
        samples.append( QJsonObject{ { QStringLiteral( "text" ), sample.text },
                                     { QStringLiteral( "matches" ), sample.matches } } );
    wire.insert( QStringLiteral( "samples" ), samples );
    wire.insert( QStringLiteral( "filenameHints" ), QJsonArray::fromStringList( definition.filenameHints ) );
    wire.insert( QStringLiteral( "provenance" ),
                 QJsonObject{ { QStringLiteral( "source" ), profileSourceName( definition.provenance.source ) },
                              { QStringLiteral( "origin" ), definition.provenance.origin } } );
    return wire;
}

QByteArray encodeFormatProfileJson( const LogFormatDefinition& definition )
{
    return QJsonDocument( encodeFormatProfile( definition ) ).toJson( QJsonDocument::Compact );
}

} // namespace cilogg::logformat
