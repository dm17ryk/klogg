// Copyright (C) 2026 CILogg contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "formatoperations.h"
#include "formatprofilecodec.h"
#include "formatprofilestore.h"

#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTemporaryDir>
#include <catch2/catch.hpp>

using namespace cilogg::logformat;

namespace {
const QString Id = QStringLiteral( "2b6f4f3e-9c1d-4e7a-8b5c-0d1e2f3a4b5c" );

QVariantMap profile( const QString& description = {} )
{
    LogFormatDefinition definition;
    definition.id = Id;
    definition.name = QStringLiteral( "JSON lines" );
    definition.description = description;
    definition.parser = ParserKind::Json;
    definition.parserOptions = { { QStringLiteral( "requiredKeys" ), QStringList{ QStringLiteral( "ts" ) } } };
    definition.fields = { { QStringLiteral( "ts" ), QStringLiteral( "Time" ), QStringLiteral( "ts" ), {}, FieldType::String } };
    definition.roles.timestampField = QStringLiteral( "ts" );
    definition.samples = { { QStringLiteral( R"({"ts":"1"})" ), true }, { QStringLiteral( "plain" ), false } };
    return encodeFormatProfile( definition ).toVariantMap();
}

FormatCommandResult run( LogFormatRegistry& registry, const char* operation, const QVariantMap& arguments,
                         const PersistFormats& persist = {} )
{
    return executeFormatOperation( registry, QString::fromLatin1( operation ), arguments, persist );
}
QString reason( const FormatCommandResult& result )
{
    REQUIRE_FALSE( result.ok );
    return result.payload.value( QStringLiteral( "reason" ) ).toString() + QLatin1Char( '@' )
           + result.payload.value( QStringLiteral( "fieldId" ) ).toString();
}
} // namespace

TEST_CASE( "Format operations put, get and list profiles with revision conflicts", "[data][F02]" )
{
    LogFormatRegistry registry;
    int saves = 0;
    const PersistFormats persist = [ & ] { ++saves; return cilogg::DataStatus{ true, {} }; };

    const auto created = run( registry, "put_format", { { "format", profile() } }, persist );
    REQUIRE( created.ok );
    CHECK( created.payload.value( "revision" ) == QStringLiteral( "1" ) );
    CHECK( created.payload.value( "published" ).toBool() );
    CHECK( created.payload.value( "persisted" ).toBool() );
    CHECK( saves == 1 );

    // Unchanged content: no new revision and no save.
    const auto same = run( registry, "put_format", { { "format", profile() }, { "expectedRevision", "1" } }, persist );
    REQUIRE( same.ok );
    CHECK( same.payload.value( "revision" ) == QStringLiteral( "1" ) );
    CHECK_FALSE( same.payload.value( "published" ).toBool() );
    CHECK( saves == 1 );

    const auto edited = run( registry, "put_format", { { "format", profile( "v2" ) }, { "expectedRevision", "1" } }, persist );
    REQUIRE( edited.ok );
    CHECK( edited.payload.value( "revision" ) == QStringLiteral( "2" ) );
    CHECK( saves == 2 );
    CHECK( reason( run( registry, "put_format", { { "format", profile( "v3" ) }, { "expectedRevision", "1" } } ) )
           == QStringLiteral( "revision_conflict@expectedRevision" ) );
    CHECK( reason( run( registry, "put_format", { { "format", profile( "v3" ) } } ) )
           == QStringLiteral( "revision_conflict@expectedRevision" ) );

    const auto latest = run( registry, "get_format", { { "id", Id } } );
    REQUIRE( latest.ok );
    const auto format = latest.payload.value( "format" ).toMap();
    CHECK( format.value( "revision" ) == QStringLiteral( "2" ) );
    CHECK( format.value( "description" ) == QStringLiteral( "v2" ) );
    const auto first = run( registry, "get_format", { { "id", Id }, { "revision", "1" } } );
    REQUIRE( first.ok );
    CHECK( first.payload.value( "format" ).toMap().value( "description" ).toString().isEmpty() );
    CHECK( reason( run( registry, "get_format", { { "id", Id }, { "revision", "9" } } ) )
           == QStringLiteral( "unknown_revision@revision" ) );
    CHECK( reason( run( registry, "get_format", { { "id", Id }, { "revision", 2 } } ) )
           == QStringLiteral( "invalid_request@revision" ) );
    CHECK( reason( run( registry, "get_format", { { "id", QStringLiteral( "nope" ) } } ) )
           == QStringLiteral( "unknown_format@id" ) );

    const auto listed = run( registry, "list_formats", {} );
    REQUIRE( listed.ok );
    const auto formats = listed.payload.value( "formats" ).toList();
    REQUIRE( formats.size() == 1 );
    const auto summary = formats.front().toMap();
    CHECK( summary.value( "id" ) == Id );
    CHECK( summary.value( "revision" ) == QStringLiteral( "2" ) );
    CHECK( summary.value( "parser" ) == QStringLiteral( "json" ) );
    CHECK( summary.value( "source" ) == QStringLiteral( "user" ) );

    // A failed save is reported; the publication stands.
    const PersistFormats broken = [] {
        return cilogg::DataStatus{ false, DataError{ QStringLiteral( "store_write_failed" ), QStringLiteral( "disk full" ), {}, std::nullopt } };
    };
    const auto unsaved = run( registry, "put_format", { { "format", profile( "v3" ) }, { "expectedRevision", "2" } }, broken );
    REQUIRE( unsaved.ok );
    CHECK_FALSE( unsaved.payload.value( "persisted" ).toBool() );
    CHECK( unsaved.payload.value( "persistError" ) == QStringLiteral( "disk full" ) );
    CHECK( registry.latest( Id )->revision == 3 );
}

TEST_CASE( "Format operations validate profiles and their sample assertions", "[data][F02]" )
{
    LogFormatRegistry registry;
    const auto good = run( registry, "validate_format", { { "format", profile() } } );
    REQUIRE( good.ok );
    CHECK( good.payload.value( "valid" ).toBool() );
    const auto samples = good.payload.value( "samples" ).toList();
    REQUIRE( samples.size() == 2 );
    CHECK( samples[ 0 ].toMap().value( "result" ) == QStringLiteral( "matched" ) );
    CHECK( samples[ 1 ].toMap().value( "result" ) == QStringLiteral( "failed" ) );
    CHECK( samples[ 1 ].toMap().value( "reason" ) == QStringLiteral( "not_json_object" ) );
    CHECK( samples[ 1 ].toMap().value( "held" ).toBool() );
    CHECK( registry.list().empty() ); // validation never publishes

    // A sample the profile contradicts: valid is false, and put refuses the profile.
    auto contradicted = profile();
    auto list = contradicted.value( "samples" ).toList();
    list.push_back( QVariantMap{ { "text", R"({"other":1})" }, { "matches", true } } );
    contradicted.insert( "samples", list );
    const auto checked = run( registry, "validate_format", { { "format", contradicted } } );
    REQUIRE( checked.ok );
    CHECK_FALSE( checked.payload.value( "valid" ).toBool() );
    CHECK( checked.payload.value( "error" ).toMap().value( "code" ) == QStringLiteral( "sample_assertion_failed" ) );
    CHECK( checked.payload.value( "error" ).toMap().value( "fieldId" ) == QStringLiteral( "format.samples[2]" ) );
    CHECK( reason( run( registry, "put_format", { { "format", contradicted } } ) )
           == QStringLiteral( "sample_assertion_failed@format.samples[2]" ) );

    // An invalid profile is a valid answer of validate_format, with the error path under format.
    auto broken = profile();
    broken.insert( "colour", 1 );
    const auto invalid = run( registry, "validate_format", { { "format", broken } } );
    REQUIRE( invalid.ok );
    CHECK_FALSE( invalid.payload.value( "valid" ).toBool() );
    CHECK( invalid.payload.value( "error" ).toMap().value( "fieldId" ) == QStringLiteral( "format.colour" ) );
    CHECK( reason( run( registry, "put_format", { { "format", broken } } ) ) == QStringLiteral( "unknown_member@format.colour" ) );

    // Regex samples are not judged in-process.
    auto regex = profile();
    regex.insert( "parser", QVariantMap{ { "kind", "regex" }, { "options", QVariantMap{ { "pattern", "^x" } } } } );
    const auto notJudged = run( registry, "validate_format", { { "format", regex } } );
    REQUIRE( notJudged.ok );
    CHECK( notJudged.payload.value( "valid" ).toBool() );
    CHECK( notJudged.payload.value( "samples" ).toList()[ 0 ].toMap().value( "result" ) == QStringLiteral( "not_evaluated" ) );

    // Request shape errors.
    CHECK( reason( run( registry, "validate_format", { { "format", "text" } } ) ) == QStringLiteral( "invalid_request@format" ) );
    CHECK( reason( run( registry, "list_formats", { { "all", true } } ) ) == QStringLiteral( "invalid_request@all" ) );
    CHECK( reason( run( registry, "put_format", { { "format", profile() }, { "expectedRevision", "01" } } ) )
           == QStringLiteral( "invalid_request@expectedRevision" ) );
    CHECK( reason( run( registry, "drop_format", {} ) ) == QStringLiteral( "invalid_request@" ) );
    CHECK( isFormatOperation( QStringLiteral( "put_format" ) ) );
    CHECK_FALSE( isFormatOperation( QStringLiteral( "detect_format" ) ) );
}

TEST_CASE( "F02_manual_profile_survives_reopen_and_revisions: stored profiles keep their revisions",
           "[data][F02]" )
{
    QTemporaryDir directory;
    REQUIRE( directory.isValid() );
    const auto path = directory.filePath( QStringLiteral( "nested/format_profiles.json" ) );
    {
        LogFormatRegistry registry;
        REQUIRE( run( registry, "put_format", { { "format", profile() } } ).ok );
        REQUIRE( run( registry, "put_format", { { "format", profile( "v2" ) }, { "expectedRevision", "1" } } ).ok );
        auto builtin = profile();
        builtin.insert( "id", QStringLiteral( "3c7a5b4d-0e2f-4a8b-9c6d-1e2f3a4b5c6d" ) );
        builtin.insert( "provenance", QVariantMap{ { "source", "builtin" }, { "origin", "" } } );
        REQUIRE( run( registry, "put_format", { { "format", builtin } } ).ok );
        REQUIRE( saveFormatProfiles( path, registry ).ok );
    }
    const auto loaded = loadFormatProfiles( path );
    CHECK( loaded.warnings.isEmpty() );
    REQUIRE( loaded.profiles.size() == 1 ); // builtin profiles are not stored
    LogFormatRegistry reopened;
    CHECK( restoreFormatProfiles( reopened, loaded ).isEmpty() );
    REQUIRE( reopened.latest( Id ) );
    CHECK( reopened.latest( Id )->revision == 2 );
    CHECK( reopened.latest( Id )->description == QStringLiteral( "v2" ) );
    // The next edit continues from the stored revision.
    const auto next = run( reopened, "put_format", { { "format", profile( "v3" ) }, { "expectedRevision", "2" } } );
    REQUIRE( next.ok );
    CHECK( next.payload.value( "revision" ) == QStringLiteral( "3" ) );
    CHECK( restoreFormatProfiles( reopened, loaded ).front().contains( QStringLiteral( "profile_exists" ) ) );

    // A broken entry is skipped with a warning; the others still load.
    QFile file( path );
    REQUIRE( file.open( QIODevice::ReadOnly ) );
    auto root = QJsonDocument::fromJson( file.readAll() ).object();
    file.close();
    auto profiles = root.value( "profiles" ).toArray();
    profiles.append( QJsonObject{ { "schemaVersion", 1 } } );
    root.insert( "profiles", profiles );
    REQUIRE( file.open( QIODevice::WriteOnly | QIODevice::Truncate ) );
    file.write( QJsonDocument( root ).toJson() );
    file.close();
    const auto partial = loadFormatProfiles( path );
    CHECK( partial.profiles.size() == 1 );
    REQUIRE( partial.warnings.size() == 1 );
    CHECK( partial.warnings.front().startsWith( QStringLiteral( "profiles[1]: missing_member" ) ) );

    // Missing, unreadable or foreign files load nothing and are never treated as stores.
    CHECK( loadFormatProfiles( directory.filePath( QStringLiteral( "absent.json" ) ) ).profiles.empty() );
    QFile foreign( directory.filePath( QStringLiteral( "foreign.json" ) ) );
    REQUIRE( foreign.open( QIODevice::WriteOnly ) );
    foreign.write( R"({"schemaVersion":2,"profiles":[]})" );
    foreign.close();
    const auto refused = loadFormatProfiles( foreign.fileName() );
    CHECK( refused.profiles.empty() );
    CHECK( refused.warnings.front().contains( QStringLiteral( "unsupported format store version" ) ) );
}
