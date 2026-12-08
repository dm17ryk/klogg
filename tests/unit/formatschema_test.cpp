// Copyright (C) 2026 CILogg contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// F02b: the formal JSON Schema of format profiles (schemas/cilogg-formats-v1.schema.json) is
// checked against the real codec: every encoded profile and a saved store are valid under it, its
// names are exactly the codec's names, and malformed profiles are rejected by both.

#include "formatprofilecodec.h"
#include "formatprofilestore.h"
#include "jsonschemasubset.h"

#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTemporaryDir>

#include <catch2/catch.hpp>

#include <functional>

using namespace cilogg::logformat;
using cilogg_test::Validator;

namespace {
QJsonObject loadSchema()
{
    QFile file( QString::fromUtf8( FORMAT_SCHEMA_PATH ) );
    REQUIRE( file.open( QIODevice::ReadOnly ) );
    QJsonParseError error{};
    const auto document = QJsonDocument::fromJson( file.readAll(), &error );
    REQUIRE( error.error == QJsonParseError::NoError );
    REQUIRE( document.isObject() );
    return document.object();
}

LogFormatDefinition profile( ParserKind kind = ParserKind::Json )
{
    LogFormatDefinition definition;
    definition.id = QStringLiteral( "4d5e6f70-8192-4a3b-8c4d-5e6f70819203" );
    definition.name = QStringLiteral( "Profile" );
    definition.parser = kind;
    if ( kind == ParserKind::Json )
        definition.parserOptions = { { QStringLiteral( "requiredKeys" ), QStringList{ QStringLiteral( "ts" ) } } };
    if ( kind == ParserKind::Regex )
        definition.parserOptions = { { QStringLiteral( "pattern" ), QStringLiteral( "^(?<ts>\\S+)" ) } };
    definition.fields = { { QStringLiteral( "ts" ), QStringLiteral( "Time" ), QStringLiteral( "ts" ), QStringLiteral( "s" ), FieldType::Timestamp } };
    definition.roles.timestampField = QStringLiteral( "ts" );
    definition.samples = { { QStringLiteral( R"({"ts":"1"})" ), true } };
    definition.filenameHints = { QStringLiteral( "*.jsonl" ) };
    definition.provenance = { ProfileSource::Imported, QStringLiteral( "file" ) };
    return definition;
}

QStringList enumOf( const Validator& validator, const QString& definition, const QString& property )
{
    QStringList names;
    for ( const auto& value : validator.def( definition )
                                  .value( QStringLiteral( "properties" ) )
                                  .toObject()
                                  .value( property )
                                  .toObject()
                                  .value( QStringLiteral( "enum" ) )
                                  .toArray() )
        names << value.toString();
    return names;
}
} // namespace

TEST_CASE( "F02 format schema uses only keywords the test validator implements", "[data][F02][formatschema]" )
{
    const Validator validator( loadSchema() );
    CHECK( validator.unimplementedKeywords().isEmpty() );
}

TEST_CASE( "F02 format schema accepts every encoded profile and a saved store", "[data][F02][formatschema]" )
{
    const Validator validator( loadSchema() );
    for ( const auto kind : { ParserKind::PlainText, ParserKind::Json, ParserKind::Regex, ParserKind::Logfmt,
                              ParserKind::Delimited, ParserKind::Syslog, ParserKind::Xml } ) {
        auto definition = profile( kind );
        if ( kind != ParserKind::Json )
            definition.samples.clear();
        INFO( parserKindName( kind ).toStdString() );
        REQUIRE( validateFormatDefinition( definition ).ok );
        CHECK( validator.validate( encodeFormatProfile( definition ), QStringLiteral( "formatProfile" ) ).isEmpty() );
        definition.revision = 18446744073709551615ULL;
        CHECK( validator.validate( encodeFormatProfile( definition ), QStringLiteral( "formatProfile" ) ).isEmpty() );
    }
    // Every declarable field type.
    auto typed = profile();
    typed.fields.clear();
    int index = 0;
    for ( int raw = static_cast<int>( FieldType::Missing ); raw <= static_cast<int>( FieldType::Invalid ); ++raw ) {
        const auto type = static_cast<FieldType>( raw );
        if ( type == FieldType::Missing || type == FieldType::Null || type == FieldType::Invalid )
            continue;
        typed.fields.push_back( { QStringLiteral( "f%1" ).arg( index++ ), QStringLiteral( "F" ), {}, {}, type } );
    }
    typed.roles = {};
    REQUIRE( validateFormatDefinition( typed ).ok );
    CHECK( validator.validate( encodeFormatProfile( typed ), QStringLiteral( "formatProfile" ) ).isEmpty() );

    QTemporaryDir directory;
    REQUIRE( directory.isValid() );
    LogFormatRegistry registry;
    REQUIRE( registry.put( profile(), std::nullopt ).value );
    const auto path = directory.filePath( QStringLiteral( "format_profiles.json" ) );
    REQUIRE( saveFormatProfiles( path, registry ).ok );
    QFile file( path );
    REQUIRE( file.open( QIODevice::ReadOnly ) );
    CHECK( validator.validate( QJsonDocument::fromJson( file.readAll() ).object(), QStringLiteral( "formatStore" ) ).isEmpty() );
}

TEST_CASE( "F02 format schema names are exactly the codec's names", "[data][F02][formatschema]" )
{
    const Validator validator( loadSchema() );
    QStringList kinds;
    for ( const auto kind : { ParserKind::PlainText, ParserKind::Json, ParserKind::Regex, ParserKind::Logfmt,
                              ParserKind::Delimited, ParserKind::Syslog, ParserKind::Xml } )
        kinds << parserKindName( kind );
    CHECK( enumOf( validator, QStringLiteral( "parser" ), QStringLiteral( "kind" ) ) == kinds );
    QStringList types;
    for ( int raw = static_cast<int>( FieldType::Missing ); raw <= static_cast<int>( FieldType::Invalid ); ++raw ) {
        const auto type = static_cast<FieldType>( raw );
        if ( type != FieldType::Missing && type != FieldType::Null && type != FieldType::Invalid )
            types << fieldTypeName( type );
    }
    CHECK( enumOf( validator, QStringLiteral( "field" ), QStringLiteral( "type" ) ) == types );
    QStringList sources;
    for ( const auto source : { ProfileSource::Builtin, ProfileSource::Plugin, ProfileSource::Imported, ProfileSource::User } )
        sources << profileSourceName( source );
    CHECK( enumOf( validator, QStringLiteral( "provenance" ), QStringLiteral( "source" ) ) == sources );
    // The members the schema allows are the members the codec writes.
    const auto encoded = encodeFormatProfile( profile() );
    const auto properties = validator.def( QStringLiteral( "formatProfile" ) ).value( QStringLiteral( "properties" ) ).toObject();
    auto written = encoded.keys();
    written << QStringLiteral( "revision" ); // written once published
    written.removeDuplicates();
    auto allowed = properties.keys();
    written.sort();
    allowed.sort();
    CHECK( written == allowed );
}

TEST_CASE( "F02 format schema and codec reject the same malformed profiles", "[data][F02][formatschema]" )
{
    const Validator validator( loadSchema() );
    const auto both = [ & ]( const std::function<void( QJsonObject& )>& change ) {
        auto wire = encodeFormatProfile( profile() );
        change( wire );
        const bool schemaRejects = !validator.validate( wire, QStringLiteral( "formatProfile" ) ).isEmpty();
        const bool codecRejects = !decodeFormatProfile( QJsonDocument( wire ).toJson() ).value;
        CHECK( schemaRejects );
        CHECK( codecRejects );
    };
    both( []( QJsonObject& wire ) { wire.insert( QStringLiteral( "colour" ), 1 ); } );
    both( []( QJsonObject& wire ) { wire.insert( QStringLiteral( "id" ), QStringLiteral( "NOT-A-UUID" ) ); } );
    both( []( QJsonObject& wire ) { wire.insert( QStringLiteral( "revision" ), QStringLiteral( "0" ) ); } );
    both( []( QJsonObject& wire ) { wire.insert( QStringLiteral( "revision" ), 3 ); } );
    both( []( QJsonObject& wire ) { wire.remove( QStringLiteral( "name" ) ); } );
    both( []( QJsonObject& wire ) { wire.insert( QStringLiteral( "schemaVersion" ), 2 ); } );
    both( []( QJsonObject& wire ) {
        wire.insert( QStringLiteral( "parser" ), QJsonObject{ { QStringLiteral( "kind" ), QStringLiteral( "json" ) },
                                                              { QStringLiteral( "options" ), QJsonObject{ { QStringLiteral( "strict" ), true } } } } );
    } );
    both( []( QJsonObject& wire ) {
        wire.insert( QStringLiteral( "parser" ), QJsonObject{ { QStringLiteral( "kind" ), QStringLiteral( "regex" ) } } );
    } );
    both( []( QJsonObject& wire ) {
        wire.insert( QStringLiteral( "parser" ), QJsonObject{ { QStringLiteral( "kind" ), QStringLiteral( "logfmt" ) },
                                                              { QStringLiteral( "options" ), QJsonObject{ { QStringLiteral( "sep" ), QStringLiteral( " " ) } } } } );
    } );
    both( []( QJsonObject& wire ) {
        auto fields = wire.value( QStringLiteral( "fields" ) ).toArray();
        auto first = fields.at( 0 ).toObject();
        first.insert( QStringLiteral( "type" ), QStringLiteral( "invalid" ) );
        fields.replace( 0, first );
        wire.insert( QStringLiteral( "fields" ), fields );
    } );
    both( []( QJsonObject& wire ) {
        wire.insert( QStringLiteral( "filenameHints" ), QJsonArray{ QStringLiteral( "logs/*.jsonl" ) } );
    } );
    both( []( QJsonObject& wire ) {
        wire.insert( QStringLiteral( "multiline" ), QJsonObject{ { QStringLiteral( "mode" ), QStringLiteral( "continuation" ) } } );
    } );
    // A documented gap: the pattern admits any 20 digits, the codec only revisions up to 2^64-1.
    auto huge = encodeFormatProfile( profile() );
    huge.insert( QStringLiteral( "revision" ), QStringLiteral( "99999999999999999999" ) );
    CHECK( validator.validate( huge, QStringLiteral( "formatProfile" ) ).isEmpty() );
    CHECK_FALSE( decodeFormatProfile( QJsonDocument( huge ).toJson() ).value );
    CHECK( validator.def( QStringLiteral( "formatProfile" ) ).isEmpty() == false );
    CHECK( loadSchema().value( QStringLiteral( "description" ) ).toString().contains( QStringLiteral( "18446744073709551615" ) ) );

    // A stored profile must carry its revision.
    QJsonObject store{ { QStringLiteral( "schemaVersion" ), 1 },
                       { QStringLiteral( "profiles" ), QJsonArray{ encodeFormatProfile( profile() ) } } };
    CHECK_FALSE( validator.validate( store, QStringLiteral( "formatStore" ) ).isEmpty() );
}
