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

    // Unchanged content: no new revision, but the store is still written, so "persisted" says what
    // is on disk even after an earlier save failed.
    const auto same = run( registry, "put_format", { { "format", profile() }, { "expectedRevision", "1" } }, persist );
    REQUIRE( same.ok );
    CHECK( same.payload.value( "revision" ) == QStringLiteral( "1" ) );
    CHECK_FALSE( same.payload.value( "published" ).toBool() );
    CHECK( same.payload.value( "persisted" ).toBool() );
    CHECK( saves == 2 );

    const auto edited = run( registry, "put_format", { { "format", profile( "v2" ) }, { "expectedRevision", "1" } }, persist );
    REQUIRE( edited.ok );
    CHECK( edited.payload.value( "revision" ) == QStringLiteral( "2" ) );
    CHECK( saves == 3 );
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
    // Repeating the put once the store can be written again stores it.
    const auto retried = run( registry, "put_format", { { "format", profile( "v3" ) }, { "expectedRevision", "3" } }, persist );
    REQUIRE( retried.ok );
    CHECK_FALSE( retried.payload.value( "published" ).toBool() );
    CHECK( retried.payload.value( "persisted" ).toBool() );
    // Without storage nothing is stored.
    CHECK_FALSE( run( registry, "put_format", { { "format", profile( "v3" ) }, { "expectedRevision", "3" } } )
                     .payload.value( "persisted" ).toBool() );

    // Builtin and plugin profiles never come through put_format.
    for ( const auto* source : { "builtin", "plugin" } ) {
        auto foreign = profile();
        foreign.insert( "id", QStringLiteral( "5e6f7081-9203-4b4c-8d5e-6f7081920314" ) );
        foreign.insert( "provenance", QVariantMap{ { "source", source }, { "origin", "" } } );
        CHECK( reason( run( registry, "put_format", { { "format", foreign } } ) )
               == QStringLiteral( "invalid_member@format.provenance.source" ) );
    }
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
        auto builtin = *decodeFormatProfile( QJsonObject::fromVariantMap( profile() ) ).value;
        builtin.id = QStringLiteral( "3c7a5b4d-0e2f-4a8b-9c6d-1e2f3a4b5c6d" );
        builtin.provenance.source = ProfileSource::Builtin;
        REQUIRE( registry.put( builtin, std::nullopt ).value ); // as the application would add one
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
    CHECK_FALSE( refused.complete );
    CHECK( refused.warnings.front().contains( QStringLiteral( "unsupported format store version" ) ) );
}

TEST_CASE( "The format store never loses what it did not write", "[data][F02]" )
{
    QTemporaryDir directory;
    REQUIRE( directory.isValid() );
    const auto path = directory.filePath( QStringLiteral( "format_profiles.json" ) );
    const auto put = []( LogFormatRegistry& registry, FormatProfileStore& store, const QVariantMap& format,
                         const QVariantMap& extra = {} ) {
        auto arguments = extra;
        arguments.insert( "format", format );
        return executeFormatOperation( registry, QStringLiteral( "put_format" ), arguments,
                                       [ & ] { return store.save( registry ); } );
    };

    SECTION( "a store written by a newer build is kept as a backup before it is replaced" )
    {
        QFile newer( path );
        REQUIRE( newer.open( QIODevice::WriteOnly ) );
        const QByteArray future = R"({"schemaVersion":2,"profiles":[{"future":true}]})";
        newer.write( future );
        newer.close();
        LogFormatRegistry registry;
        FormatProfileStore store( path );
        CHECK_FALSE( store.load( registry ).isEmpty() );
        const auto result = put( registry, store, profile() );
        REQUIRE( result.ok );
        CHECK( result.payload.value( "persisted" ).toBool() );
        REQUIRE_FALSE( store.lastBackup().isEmpty() );
        QFile backup( store.lastBackup() );
        REQUIRE( backup.open( QIODevice::ReadOnly ) );
        CHECK( backup.readAll() == future );
        CHECK( loadFormatProfiles( path ).profiles.size() == 1 );
        // Once replaced by a complete store, later saves make no more backups.
        REQUIRE( put( registry, store, profile( "v2" ), { { "expectedRevision", "1" } } ).ok );
        CHECK( store.lastBackup().isEmpty() );
    }

    SECTION( "two instances merge each other's new profiles and refuse to overwrite a changed one" )
    {
        LogFormatRegistry first;
        LogFormatRegistry second;
        FormatProfileStore firstStore( path );
        FormatProfileStore secondStore( path );
        CHECK( firstStore.load( first ).isEmpty() );
        CHECK( secondStore.load( second ).isEmpty() ); // both loaded before either wrote

        REQUIRE( put( first, firstStore, profile() ).payload.value( "persisted" ).toBool() );
        auto other = profile();
        other.insert( "id", QStringLiteral( "6f708192-0314-4c5d-8e6f-708192031425" ) );
        other.insert( "name", QStringLiteral( "Other" ) );
        REQUIRE( put( second, secondStore, other ).payload.value( "persisted" ).toBool() );
        // The second save took the first instance's profile instead of dropping it.
        CHECK( second.latest( Id ) );
        CHECK( loadFormatProfiles( path ).profiles.size() == 2 );

        // Both edit the same profile from revision 1: the later save is refused, nothing is lost.
        REQUIRE( put( first, firstStore, profile( "first" ), { { "expectedRevision", "1" } } )
                     .payload.value( "persisted" ).toBool() );
        const auto clash = put( second, secondStore, profile( "second" ), { { "expectedRevision", "1" } } );
        REQUIRE( clash.ok ); // published in this instance's registry...
        CHECK_FALSE( clash.payload.value( "persisted" ).toBool() ); // ...but not over the other one's
        CHECK( clash.payload.value( "persistError" ).toString().contains( QStringLiteral( "changed by another CILogg" ) ) );
        LogFormatRegistry reopened;
        restoreFormatProfiles( reopened, loadFormatProfiles( path ) );
        CHECK( reopened.latest( Id )->description == QStringLiteral( "first" ) );
    }

    SECTION( "a profile another instance stored and this one cannot take in stops the save" )
    {
        LogFormatRegistry first;
        LogFormatRegistry full;
        FormatProfileStore firstStore( path );
        FormatProfileStore fullStore( path );
        firstStore.load( first );
        fullStore.load( full );
        auto filler = *decodeFormatProfile( QJsonObject::fromVariantMap( profile() ) ).value;
        for ( int i = 0; i < LogFormatRegistry::MaxProfiles; ++i ) {
            filler.id = QStringLiteral( "00000000-0000-4000-8000-%1" ).arg( i, 12, 10, QLatin1Char( '0' ) );
            REQUIRE( full.put( filler, std::nullopt ).value );
        }
        REQUIRE( put( first, firstStore, profile() ).payload.value( "persisted" ).toBool() );
        const auto refused = fullStore.save( full );
        CHECK_FALSE( refused.ok );
        CHECK( refused.error.code == QStringLiteral( "store_conflict" ) );
        // The other instance's profile is still the one on disk.
        const auto stored = loadFormatProfiles( path );
        REQUIRE( stored.profiles.size() == 1 );
        CHECK( stored.profiles.front().id == Id );
    }

    SECTION( "unknown store members are kept as a backup; a missing directory is created" )
    {
        QFile extra( path );
        REQUIRE( extra.open( QIODevice::WriteOnly ) );
        const QByteArray original = R"({"schemaVersion":1,"profiles":[],"extra":{"data":"keep"}})";
        extra.write( original );
        extra.close();
        LogFormatRegistry registry;
        FormatProfileStore store( path );
        const auto warnings = store.load( registry );
        REQUIRE( warnings.size() == 1 );
        CHECK( warnings.front().contains( QStringLiteral( "unknown member extra" ) ) );
        REQUIRE( put( registry, store, profile() ).payload.value( "persisted" ).toBool() );
        QFile backup( store.lastBackup() );
        REQUIRE( backup.open( QIODevice::ReadOnly ) );
        CHECK( backup.readAll() == original );

        const auto nested = directory.filePath( QStringLiteral( "not/yet/there/format_profiles.json" ) );
        LogFormatRegistry fresh;
        FormatProfileStore created( nested );
        CHECK( created.load( fresh ).isEmpty() );
        REQUIRE( put( fresh, created, profile() ).payload.value( "persisted" ).toBool() );
        CHECK( loadFormatProfiles( nested ).profiles.size() == 1 );
    }
}
