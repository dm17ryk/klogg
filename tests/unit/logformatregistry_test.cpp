// Copyright (C) 2026 CILogg contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "formatprofilecodec.h"
#include "logformatregistry.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <catch2/catch.hpp>
#include <functional>

using namespace cilogg::logformat;

namespace {
const QString JsonId = QStringLiteral( "6f1c2b4e-8a3d-4c5e-9f70-1a2b3c4d5e6f" );
const QString OtherId = QStringLiteral( "0a9b8c7d-6e5f-4a3b-8c2d-1e0f9a8b7c6d" );

LogFormatDefinition jsonProfile( const QString& id = JsonId, const QString& name = QStringLiteral( "JSON lines" ) )
{
    LogFormatDefinition definition;
    definition.id = id;
    definition.name = name;
    definition.parser = ParserKind::Json;
    definition.parserOptions = { { QStringLiteral( "requiredKeys" ), QStringList{ QStringLiteral( "ts" ) } } };
    definition.fields = { { QStringLiteral( "ts" ), QStringLiteral( "Time" ), QStringLiteral( "ts" ), {}, FieldType::String },
                          { QStringLiteral( "level" ), QStringLiteral( "Level" ), QStringLiteral( "level" ), {}, FieldType::String },
                          { QStringLiteral( "msg" ), QStringLiteral( "Message" ), QStringLiteral( "msg" ), {}, FieldType::String } };
    definition.roles = { QStringLiteral( "ts" ), QStringLiteral( "level" ), QStringLiteral( "msg" ) };
    definition.samples = { { QStringLiteral( R"({"ts":"1","msg":"x"})" ), true }, { QStringLiteral( "plain" ), false } };
    definition.filenameHints = { QStringLiteral( "*.jsonl" ) };
    definition.provenance = { ProfileSource::User, QStringLiteral( "test" ) };
    return definition;
}
} // namespace

TEST_CASE( "F02_manual_profile_survives_reopen_and_revisions: edits publish immutable revisions",
           "[data][F02]" )
{
    LogFormatRegistry registry;
    const auto created = registry.put( jsonProfile(), std::nullopt );
    REQUIRE( created.value );
    CHECK( created.value->revision == 1 );
    const auto frozen = registry.find( JsonId, 1 ); // a running job's frozen definition
    REQUIRE( frozen );
    CHECK( frozen->revision == 1 );

    // An unchanged definition is not republished.
    CHECK( registry.put( jsonProfile(), 1 ).value->revision == 1 );

    auto edited = jsonProfile();
    edited.description = QStringLiteral( "edited" );
    const auto second = registry.put( edited, 1 );
    REQUIRE( second.value );
    CHECK( second.value->revision == 2 );
    CHECK( registry.latest( JsonId )->description == QStringLiteral( "edited" ) );
    // The earlier revision is still there and was not changed by the edit.
    CHECK( frozen->description.isEmpty() );
    CHECK( registry.find( JsonId, 1 )->description.isEmpty() );

    // The same content decoded from JSON (a QVariantList requiredKeys instead of the QStringList
    // the definition was built with) is unchanged, so it is not republished.
    const auto decoded = decodeFormatProfile( encodeFormatProfileJson( *registry.latest( JsonId ) ) );
    REQUIRE( decoded.value );
    CHECK( decoded.value->parserOptions.value( QStringLiteral( "requiredKeys" ) ).userType()
           == QMetaType::QVariantList );
    CHECK( registry.put( *decoded.value, 2 ).value->revision == 2 );

    // Compare-and-swap: a stale or missing expected revision is a conflict.
    edited.description = QStringLiteral( "again" );
    CHECK( registry.put( edited, 1 ).error.code == QStringLiteral( "revision_conflict" ) );
    CHECK( registry.put( edited, std::nullopt ).error.code == QStringLiteral( "revision_conflict" ) );
    CHECK( registry.put( jsonProfile( OtherId ), 4 ).error.code == QStringLiteral( "revision_conflict" ) );
    CHECK( registry.latest( JsonId )->revision == 2 );
}

TEST_CASE( "Format registry lists by name and bounds retained revisions", "[data][F02]" )
{
    LogFormatRegistry registry;
    REQUIRE( registry.put( jsonProfile( JsonId, QStringLiteral( "b" ) ), std::nullopt ).value );
    REQUIRE( registry.put( jsonProfile( OtherId, QStringLiteral( "a" ) ), std::nullopt ).value );
    const auto listed = registry.list();
    REQUIRE( listed.size() == 2 );
    CHECK( listed[ 0 ]->id == OtherId );
    CHECK( listed[ 1 ]->id == JsonId );

    auto definition = jsonProfile( JsonId, QStringLiteral( "b" ) );
    for ( quint64 revision = 1; revision <= LogFormatRegistry::MaxRetainedRevisions; ++revision ) {
        definition.description = QString::number( revision );
        REQUIRE( registry.put( definition, revision ).value );
    }
    const auto last = static_cast<quint64>( LogFormatRegistry::MaxRetainedRevisions ) + 1;
    CHECK( registry.latest( JsonId )->revision == last );
    CHECK( registry.find( JsonId, 1 ) == nullptr ); // dropped from the registry
    CHECK( registry.find( JsonId, 2 ) != nullptr );
}

TEST_CASE( "Format definitions are validated with the offending path", "[data][F02]" )
{
    const auto code = []( const LogFormatDefinition& definition ) {
        const auto status = validateFormatDefinition( definition );
        return status.ok ? QString{} : status.error.code + QLatin1Char( '@' ) + status.error.fieldId;
    };
    CHECK( code( jsonProfile() ).isEmpty() );
    auto bad = jsonProfile();
    bad.id = JsonId.toUpper();
    CHECK( code( bad ) == QStringLiteral( "invalid_profile_id@id" ) );
    bad = jsonProfile();
    bad.id = QLatin1Char( '{' ) + JsonId + QLatin1Char( '}' );
    CHECK( code( bad ) == QStringLiteral( "invalid_profile_id@id" ) );
    bad = jsonProfile();
    bad.fields[ 2 ].fieldId = QStringLiteral( "ts" );
    CHECK( code( bad ) == QStringLiteral( "duplicate_field_id@fields[2].fieldId" ) );
    bad = jsonProfile();
    bad.fields[ 1 ].type = FieldType::Missing;
    CHECK( code( bad ) == QStringLiteral( "unsupported_field_type@fields[1].type" ) );
    bad = jsonProfile();
    bad.roles.severityField = QStringLiteral( "sev" );
    CHECK( code( bad ) == QStringLiteral( "unknown_role_field@roles.severity" ) );
    bad = jsonProfile();
    bad.parserOptions.insert( QStringLiteral( "strict" ), true );
    CHECK( code( bad ) == QStringLiteral( "invalid_parser_options@parser.options.strict" ) );
    bad = jsonProfile();
    bad.parser = ParserKind::Regex;
    bad.parserOptions.clear();
    CHECK( code( bad ) == QStringLiteral( "invalid_parser_options@parser.options.pattern" ) );
    bad.parserOptions.insert( QStringLiteral( "pattern" ), QStringLiteral( "^(?<ts>\\S+)" ) );
    CHECK( code( bad ).isEmpty() ); // stored, not compiled
    bad = jsonProfile();
    bad.filenameHints = { QStringLiteral( "logs/*.jsonl" ) };
    CHECK( code( bad ) == QStringLiteral( "invalid_filename_hint@filenameHints[0]" ) );
    bad = jsonProfile();
    bad.name = QStringLiteral( "line\nbreak" );
    CHECK( code( bad ) == QStringLiteral( "invalid_name@name" ) );
    // Hidden or reordering characters cannot spoof a visible name.
    for ( const auto unit : { 0x85, 0x2028, 0x202e, 0x2066 } ) {
        bad.name = QStringLiteral( "safe" ) + QChar( static_cast<ushort>( unit ) ) + QStringLiteral( "name" );
        CHECK( code( bad ) == QStringLiteral( "invalid_name@name" ) );
    }
    bad = jsonProfile();
    bad.samples[ 0 ].text = QStringLiteral( "tab\tis fine" );
    CHECK( code( bad ).isEmpty() );
    bad.samples[ 0 ].text = QString( QChar( static_cast<ushort>( 0xdc00 ) ) );
    CHECK( code( bad ) == QStringLiteral( "invalid_sample@samples[0].text" ) );
    // Kinds whose parsers do not exist yet take no options.
    bad = jsonProfile();
    bad.parser = ParserKind::Logfmt;
    bad.parserOptions = { { QStringLiteral( "delimiter" ), QStringLiteral( " " ) } };
    CHECK( code( bad ) == QStringLiteral( "invalid_parser_options@parser.options.delimiter" ) );
    bad.parserOptions.clear();
    CHECK( code( bad ).isEmpty() );
    // Every member within its own bound, but more than one encoded profile may hold.
    bad = jsonProfile();
    bad.samples.assign( 20, { QString( 60000, QLatin1Char( 'x' ) ), true } );
    CHECK( code( bad ) == QStringLiteral( "profile_too_large@" ) );
    LogFormatRegistry registry;
    CHECK( registry.put( bad, std::nullopt ).error.code == QStringLiteral( "profile_too_large" ) );

    // Just under the bound before publishing: the revision member that publishing adds must still
    // fit, so the bound reserves room for the longest revision.
    // 17 samples hold up to 17 * 64 Ki units; ASCII text encodes one byte per unit, so the profile
    // is sized to exactly 4 bytes under the bound before publishing.
    auto edge = jsonProfile();
    edge.samples.assign( 17, { QString{}, true } );
    auto budget = static_cast<int>( ProfileLimits::MaxProfileBytes - encodeFormatProfileJson( edge ).size() - 4 );
    for ( auto& sample : edge.samples ) {
        const auto units = std::min( budget, ProfileLimits::MaxSampleUnits );
        sample.text = QString( units, QLatin1Char( 'x' ) );
        budget -= units;
    }
    REQUIRE( budget == 0 );
    CHECK( encodeFormatProfileJson( edge ).size() == ProfileLimits::MaxProfileBytes - 4 );
    CHECK( code( edge ) == QStringLiteral( "profile_too_large@" ) );
    // Anything accepted still decodes after publishing. (The first sample is a full 64 Ki units.)
    edge.samples.erase( edge.samples.begin() );
    REQUIRE( code( edge ).isEmpty() );
    REQUIRE( registry.put( edge, std::nullopt ).value );
    CHECK( decodeFormatProfile( encodeFormatProfileJson( *registry.latest( edge.id ) ) ).value );
}

TEST_CASE( "Format profile JSON round-trips and rejects unknown shapes", "[data][F02]" )
{
    auto definition = jsonProfile();
    definition.revision = 7;
    const auto json = encodeFormatProfileJson( definition );
    const auto decoded = decodeFormatProfile( json );
    REQUIRE( decoded.value );
    CHECK( decoded.value->revision == 7 );
    CHECK( encodeFormatProfileJson( *decoded.value ) == json );
    CHECK( decoded.value->fields.size() == 3 );
    CHECK( decoded.value->samples[ 1 ].matches == false );
    CHECK( decoded.value->provenance.source == ProfileSource::User );

    const auto reject = [ & ]( const std::function<void( QJsonObject& )>& change ) {
        auto wire = encodeFormatProfile( definition );
        change( wire );
        const auto result = decodeFormatProfile( QJsonDocument( wire ).toJson() );
        CHECK_FALSE( result.value );
        return result.error.code + QLatin1Char( '@' ) + result.error.fieldId;
    };
    CHECK( reject( []( QJsonObject& wire ) { wire.insert( QStringLiteral( "colour" ), 1 ); } )
           == QStringLiteral( "unknown_member@colour" ) );
    // An empty member name is a member too, and it does not hide the others.
    CHECK( reject( []( QJsonObject& wire ) { wire.insert( QString{}, 1 ); } )
           == QStringLiteral( "unknown_member@" ) );
    CHECK( reject( []( QJsonObject& wire ) {
               wire.insert( QStringLiteral( "roles" ),
                            QJsonObject{ { QString{}, QStringLiteral( "x" ) }, { QStringLiteral( "body" ), QString{} } } );
           } )
           == QStringLiteral( "unknown_member@roles." ) );
    CHECK( reject( []( QJsonObject& wire ) {
               auto fields = wire.value( QStringLiteral( "fields" ) ).toArray();
               auto first = fields.at( 0 ).toObject();
               first.insert( QStringLiteral( "colour" ), 1 );
               fields.replace( 0, first );
               wire.insert( QStringLiteral( "fields" ), fields );
           } )
           == QStringLiteral( "unknown_member@fields[0].colour" ) );
    CHECK( reject( []( QJsonObject& wire ) { wire.insert( QStringLiteral( "revision" ), 7 ); } )
           == QStringLiteral( "invalid_member@revision" ) );
    CHECK( reject( []( QJsonObject& wire ) { wire.insert( QStringLiteral( "revision" ), QStringLiteral( "07" ) ); } )
           == QStringLiteral( "invalid_member@revision" ) );
    CHECK( reject( []( QJsonObject& wire ) {
               wire.insert( QStringLiteral( "parser" ), QJsonObject{ { QStringLiteral( "kind" ), QStringLiteral( "csv" ) } } );
           } )
           == QStringLiteral( "unsupported_parser_kind@parser.kind" ) );
    CHECK( reject( []( QJsonObject& wire ) { wire.remove( QStringLiteral( "schemaVersion" ) ); } )
           == QStringLiteral( "missing_member@schemaVersion" ) );
    CHECK( reject( []( QJsonObject& wire ) { wire.insert( QStringLiteral( "schemaVersion" ), 1.5 ); } )
           == QStringLiteral( "invalid_member@schemaVersion" ) );
    CHECK( reject( []( QJsonObject& wire ) { wire.insert( QStringLiteral( "schemaVersion" ), 0 ); } )
           == QStringLiteral( "invalid_member@schemaVersion" ) );
    CHECK( reject( []( QJsonObject& wire ) { wire.insert( QStringLiteral( "revision" ), QStringLiteral( "0" ) ); } )
           == QStringLiteral( "invalid_member@revision" ) );
    CHECK( reject( []( QJsonObject& wire ) { wire.remove( QStringLiteral( "name" ) ); } )
           == QStringLiteral( "missing_member@name" ) );
    CHECK( reject( []( QJsonObject& wire ) {
               auto fields = wire.value( QStringLiteral( "fields" ) ).toArray();
               auto first = fields.at( 0 ).toObject();
               first.remove( QStringLiteral( "type" ) );
               fields.replace( 0, first );
               wire.insert( QStringLiteral( "fields" ), fields );
           } )
           == QStringLiteral( "missing_member@fields[0].type" ) );

    // A future version is refused with the supported range, not read partially.
    auto future = encodeFormatProfile( definition );
    future.insert( QStringLiteral( "schemaVersion" ), 2 );
    future.insert( QStringLiteral( "newIdea" ), true );
    const auto refused = decodeFormatProfile( QJsonDocument( future ).toJson() );
    REQUIRE_FALSE( refused.value );
    CHECK( refused.error.code == QStringLiteral( "unsupported_schema_version" ) );
    CHECK( refused.error.message.contains( QStringLiteral( "1 to 1" ) ) );

    CHECK( decodeFormatProfile( QByteArray( "[]" ) ).error.code == QStringLiteral( "invalid_format_profile" ) );
    CHECK( decodeFormatProfile( QByteArray( "{" ) ).error.code == QStringLiteral( "invalid_json" ) );
    CHECK( decodeFormatProfile( QByteArray( ProfileLimits::MaxProfileBytes + 1, ' ' ) ).error.code
           == QStringLiteral( "profile_too_large" ) );
}

TEST_CASE( "Filename hints are case-insensitive globs", "[data][F02]" )
{
    CHECK( matchesFilenameHint( u"app.JSONL", u"*.jsonl" ) );
    CHECK( matchesFilenameHint( u"app-2026.log", u"app-????.log" ) );
    CHECK( matchesFilenameHint( u"a.b.c", u"*.*.*" ) );
    CHECK( matchesFilenameHint( u"x", u"*" ) );
    CHECK( matchesFilenameHint( u"*x.log", u"*.log" ) ); // a literal '*' in the name
    CHECK( matchesFilenameHint( u"a*b", u"a*b" ) );
    CHECK_FALSE( matchesFilenameHint( u"app.json", u"*.jsonl" ) );
    CHECK_FALSE( matchesFilenameHint( u"app-12.log", u"app-????.log" ) );
    CHECK_FALSE( matchesFilenameHint( u"", u"?" ) );
}
