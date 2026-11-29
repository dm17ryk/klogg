// Export as Pack, slice E16d (docs/plugin-repositories.md 4.7).
#include <catch2/catch.hpp>

#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSettings>
#include <QTemporaryDir>
#include <kzip.h>

#include "actionsconfigparser.h"
#include "actionsmanager.h"
#include "configpack.h"
#include "highlighterset.h"
#include "packcanonical.h"
#include "packexport.h"
#include "persistentinfo.h"
#include "pluginmanager.h"
#include "pluginmanifest.h"
#include "predefinedfilters.h"
#include "previewconfigparser.h"
#include "previewpackregistry.h"

using namespace cilogg::plugins;

namespace {
constexpr auto ExportPackId = "org.example.exported";
constexpr auto SourcePackId = "org.example.source";

// The user's previews: "Frame" reaches two blocks through a template; "Other" none.
constexpr auto UserPreviews = R"json({
  "version": 1,
  "blocks": [
    { "name": "frame_header_block", "format": "match", "type": "string",
      "regex": "^(?<kind>\\w+) (?<rest>.*)$",
      "fields": [ { "name": "kind", "source": "capture", "capture": "kind", "format": "string" },
                  { "name": "body", "source": "block", "block": "body_{kind}_block" } ],
      "source": "capture", "capture": "payload" },
    { "name": "body_ping_block", "format": "match", "type": "string", "regex": "^(?<raw>.*)$",
      "fields": [ { "name": "raw", "source": "capture", "capture": "raw", "format": "string" } ],
      "source": "capture", "capture": "rest" },
    { "name": "unused_block", "format": "match", "type": "string", "regex": "^(?<raw>.*)$",
      "fields": [ { "name": "raw", "source": "capture", "capture": "raw", "format": "string" } ],
      "source": "capture", "capture": "rest" }
  ],
  "previews": [
    { "name": "Frame", "regex": "^FRAME (?<payload>.*)$", "type": "string", "format": "fields",
      "bufferCapture": "payload",
      "fields": [ { "name": "frame", "source": "block", "block": "frame_header_block" } ] },
    { "name": "Other", "regex": "^OTHER (?<payload>.*)$", "type": "string", "format": "fields",
      "bufferCapture": "payload",
      "fields": [ { "name": "raw", "source": "capture", "capture": "payload", "format": "string" } ] }
  ]
})json";

// A pack's two actions and a response that runs both (pack-local ids), as Export writes them.
constexpr auto PackActionsJson = R"json({ "version": 4,
  "actions": [ { "id": 3, "name": "Reset", "sequence": { "type": "string", "value": "reset\n" } },
               { "id": 7, "name": "Status", "sequence": { "type": "string", "value": "status\n" } } ],
  "responses": [ { "id": 3, "name": "After boot", "match": { "type": "string", "value": "boot done" },
                   "response": { "steps": [ { "action_id": 7, "delay_ms": 0 },
                                            { "action_id": 3, "delay_ms": 0 } ] } } ] })json";

ActionDefinition action( int id, const QString& name )
{
    ActionDefinition result;
    result.id = id;
    result.name = name;
    result.sequence.value = name.toLower() + '\n';
    return result;
}

ResponseDefinition response( int id, const QString& name, const QVector<int>& runs )
{
    ResponseDefinition result;
    result.id = id;
    result.name = name;
    result.enabled = true;
    result.match.value = name.toLower();
    for ( const auto run : runs ) {
        result.response.steps.append( { run, 0 } );
    }
    return result;
}

PackExport::Sources userSources()
{
    PackExport::Sources sources;
    const auto parsed = PreviewConfigParser().parseJson( UserPreviews );
    REQUIRE( parsed.errors.isEmpty() );
    sources.previews = parsed.previews;
    sources.blocks = parsed.blocks;
    sources.filters = { { "f1", "Warnings", "warning", true }, { "f2", "Text", "literal", false } };
    auto set = HighlighterSet::createNewSet( "Errors" );
    set.highlighters().append( Highlighter( "error", true, false, Qt::red, Qt::white ) );
    sources.highlighterSets = { set, HighlighterSet::createNewSet( "Unused" ) };
    sources.actions = { action( 1, "Reset" ), action( 2, "Status" ), action( 3, "Other" ) };
    sources.responses = { response( 5, "After boot", { 2, 1 } ) };
    return sources;
}

QByteArray readFile( const QString& path )
{
    QFile file( path );
    REQUIRE( file.open( QIODevice::ReadOnly ) );
    return file.readAll();
}

void writeFile( const QString& path, const QByteArray& bytes )
{
    REQUIRE( QDir().mkpath( QFileInfo( path ).absolutePath() ) );
    QFile file( path );
    REQUIRE( file.open( QIODevice::WriteOnly ) );
    REQUIRE( file.write( bytes ) == bytes.size() );
}

QStringList filesUnder( const QString& folder )
{
    QStringList files;
    const QDir root( folder );
    for ( const auto& info : root.entryInfoList( QDir::Files | QDir::Dirs | QDir::NoDotAndDotDot
                                                 | QDir::Hidden ) ) {
        if ( info.isDir() ) {
            for ( const auto& inner : filesUnder( info.absoluteFilePath() ) ) {
                files.append( info.fileName() + '/' + inner );
            }
        }
        else {
            files.append( info.fileName() );
        }
    }
    files.sort();
    return files;
}

QVariantMap identity( const QString& output )
{
    return { { "id", ExportPackId },
             { "name", "Exported pack" },
             { "version", "1.2.0" },
             { "description", "Items shared from one PC." },
             { "output", output } };
}

QVariantMap with( QVariantMap options, const QString& key, const QVariant& value )
{
    options.insert( key, value );
    return options;
}

QVariantMap finished( PluginManager& manager, const Result& started )
{
    REQUIRE( started.ok() );
    const auto jobId = started.payload.value( "jobId" ).toString();
    QElapsedTimer timer;
    timer.start();
    while ( timer.elapsed() < 20000 ) {
        QCoreApplication::processEvents( QEventLoop::AllEvents, 50 );
        const auto job = manager.job( jobId ).payload;
        const auto state = job.value( "state" ).toString();
        if ( state == "completed" || state == "failed" || state == "cancelled" ) {
            return job;
        }
    }
    FAIL( "job did not finish" );
    return {};
}

// An installed pack at <root>/plugins/<id> with a filter, the actions above and one Lua file.
void writeSourcePack( const QString& root )
{
    const auto folder = QDir( root ).filePath( QStringLiteral( "plugins/%1" ).arg( SourcePackId ) );
    const QJsonObject manifest{
        { "id", SourcePackId },
        { "name", "Source pack" },
        { "version", "1.0.0" },
        { "protocol_version", 1 },
        { "kind", "config-pack" },
        { "pack_format", 1 },
        { "content", QJsonObject{ { "filters", "filters.conf" },
                                  { "actions", "actions.json" },
                                  { "lua", QJsonObject{ { "folder", "lua" },
                                                        { "load", QJsonArray{ "demo.lua" } } } } } }
    };
    writeFile( folder + "/plugin.json", QJsonDocument( manifest ).toJson() );
    {
        PredefinedFiltersCollection filters;
        filters.setFilters( { { "pf", "Pack filter", "shipped", true } } );
        QSettings settings( folder + "/filters.conf", QSettings::IniFormat );
        filters.saveToStorage( settings );
    }
    writeFile( folder + "/actions.json", PackActionsJson );
    writeFile( folder + "/lua/demo.lua", "-- synthetic pack Lua\n" );
}

QByteArray zipEntry( const QString& zipPath, const QString& entry )
{
    KZip zip( zipPath );
    REQUIRE( zip.open( QIODevice::ReadOnly ) );
    const auto* item = zip.directory()->entry( entry );
    REQUIRE( item != nullptr );
    REQUIRE( item->isFile() );
    return static_cast<const KArchiveFile*>( item )->data();
}
} // namespace

TEST_CASE( "Export as Pack writes the chosen items with the blocks and actions they need",
           "[plugins][E16][E16d]" )
{
    QTemporaryDir root;
    REQUIRE( root.isValid() );
    const auto output = root.filePath( "out/exported" );
    const auto sources = userSources();
    auto options = identity( output );
    options.insert( "previews", QVariantList{ "Frame" } );
    options.insert( "filters", QVariantList{ "Warnings" } ); // by name
    options.insert( "highlights", QVariantList{ sources.highlighterSets.first().id() } ); // by ID
    options.insert( "actions", QVariantList{ 3 } );                                       // by ID
    options.insert( "responses", QVariantList{ "After boot" } );

    const auto result = PackExport::exportPack( options, sources );
    REQUIRE( result.error == QString{} );
    CHECK( result.payload.value( "format" ) == "folder" );
    CHECK( result.payload.value( "path" ) == QDir::toNativeSeparators( output ) );
    const auto contents = result.payload.value( "contents" ).toMap();
    CHECK( contents.value( "previews" ).toStringList() == QStringList{ "Frame" } );
    // The preview brings the blocks it reaches (the template's too), not the others.
    auto blocks = contents.value( "blocks" ).toStringList();
    blocks.sort();
    CHECK( blocks == QStringList{ "body_ping_block", "frame_header_block" } );
    CHECK( contents.value( "filters" ).toStringList() == QStringList{ "f1" } );
    // The response brings the actions it runs, after the chosen one.
    CHECK( contents.value( "actions" ).toStringList()
           == QStringList{ "Other", "Status", "Reset" } );
    CHECK( result.payload.value( "included" ).toMap().value( "actions" ).toStringList()
           == QStringList{ "Status", "Reset" } );

    // Only the pack: its manifest and the content files, nothing of the preferences or session.
    CHECK( filesUnder( output )
           == QStringList{ "actions.json", "filters.conf", "highlights.conf", "plugin.json",
                           "previews.json" } );
    const auto manifest = QJsonDocument::fromJson( readFile( output + "/plugin.json" ) ).object();
    auto keys = manifest.keys();
    keys.sort();
    CHECK( keys
           == QStringList{ "content", "description", "id", "kind", "name", "pack_format",
                           "protocol_version", "version" } );
    CHECK( manifest.value( "kind" ) == "config-pack" );
    CHECK( manifest.value( "id" ) == ExportPackId );
    CHECK( manifest.value( "version" ) == "1.2.0" );
    CHECK( manifest.value( "content" ).toObject()
           == QJsonObject{ { "previews", "previews.json" },
                           { "filters", "filters.conf" },
                           { "highlights", "highlights.conf" },
                           { "actions", "actions.json" } } );
    // It installs as it is.
    const auto read = Manifest::read( output );
    CHECK( read.error == QString{} );
    CHECK( read.valid() );

    const auto previews = PreviewConfigParser().parseFile( output + "/previews.json" );
    REQUIRE( previews.errors.isEmpty() );
    REQUIRE( previews.previews.size() == 1 );
    CHECK( previews.previews.first().name == "Frame" );
    CHECK( previews.blocks.keys() == QStringList{ "body_ping_block", "frame_header_block" } );
    QString error;
    const auto filters = packcanonical::fromFilters( readFile( output + "/filters.conf" ), &error );
    CHECK( error.isEmpty() );
    CHECK( filters.value( "filters/order.txt" ) == "f1\n" );
    const auto sets = packcanonical::fromHighlights( readFile( output + "/highlights.conf" ), &error );
    CHECK( error.isEmpty() );
    CHECK( QString::fromUtf8( sets.value( "highlights/order.txt" ) ).trimmed()
           == sources.highlighterSets.first().id() );

    // Actions and responses numbered from 0 in the pack; the response runs the new numbers and is
    // switched off.
    const auto actions = ActionsConfigParser().parseFile( output + "/actions.json" );
    REQUIRE( actions.errors.isEmpty() );
    REQUIRE( actions.actions.size() == 3 );
    CHECK( actions.actions.at( 0 ).id == 0 );
    CHECK( actions.actions.at( 0 ).name == "Other" );
    CHECK( actions.actions.at( 1 ).id == 1 );
    CHECK( actions.actions.at( 1 ).name == "Status" );
    CHECK( actions.actions.at( 2 ).name == "Reset" );
    REQUIRE( actions.responses.size() == 1 );
    CHECK( actions.responses.first().id == 0 );
    CHECK( !actions.responses.first().enabled );
    const auto& steps = actions.responses.first().response.steps;
    REQUIRE( steps.size() == 2 );
    CHECK( steps.at( 0 ).actionId == 1 );
    CHECK( steps.at( 1 ).actionId == 2 );
    CHECK( steps.at( 0 ).packAction.isEmpty() );
    // No staging folder is left next to the output.
    CHECK( filesUnder( root.filePath( "out" ) ).filter( ".cilogg-export" ).isEmpty() );
}

TEST_CASE( "Export as Pack refuses what it cannot write as asked", "[plugins][E16][E16d]" )
{
    QTemporaryDir root;
    REQUIRE( root.isValid() );
    const auto sources = userSources();
    const auto output = root.filePath( "out" );
    const auto refused = [ &sources ]( const QVariantMap& options ) {
        return PackExport::exportPack( options, sources ).error;
    };
    const auto base = with( identity( output ), "previews", QVariantList{ "Frame" } );
    CHECK( refused( identity( output ) ).contains( "at least one item" ) );
    CHECK( refused( with( base, "colour", "red" ) ).contains( "Unknown pack_export option" ) );
    CHECK( refused( with( base, "version", "1.2" ) ).contains( "version" ) );
    CHECK( refused( with( base, "id", "Not An ID" ) ).contains( "id" ) );
    CHECK( refused( with( base, "output", "relative/out" ) ).contains( "absolute" ) );
    CHECK( refused( with( base, "previews", QVariantList{ "Missing" } ) ).contains( "No preview" ) );
    CHECK( refused( with( base, "previews", QVariantList{ "Frame", "Frame" } ) )
               .contains( "named 'Frame'" ) );
    CHECK( refused( with( base, "previews", "Frame" ) ).contains( "is a list" ) );
    CHECK( refused( with( base, "filters", QVariantList{ QVariantMap{ { "name", "x" } } } ) )
               .contains( "names its pack" ) );
    CHECK( refused( with( base, "lua", QVariantList{ "relative.lua" } ) ).contains( "absolute" ) );
    writeFile( root.filePath( "script.txt" ), "-- not Lua by name\n" );
    CHECK( refused( with( base, "lua", QVariantList{ root.filePath( "script.txt" ) } ) )
               .contains( "Not a .lua file" ) );
    CHECK( refused( with( base, "filters", QVariantList{ QVariantMap{ { "pack", "no.such.pack" },
                                                                      { "id", "x" } } } ) )
               .contains( "no.such.pack" ) );
    // A folder output is new or empty: nothing the user has there is replaced.
    writeFile( root.filePath( "out/keep.txt" ), "mine" );
    CHECK( refused( base ).contains( "new or empty" ) );
    CHECK( readFile( root.filePath( "out/keep.txt" ) ) == "mine" );
}

TEST_CASE( "Edited pack items are exported with their current content and the zip installs with "
           "responses off",
           "[plugins][E16][E16d]" )
{
    QTemporaryDir root;
    REQUIRE( root.isValid() );
    writeSourcePack( root.path() );
    PluginManager manager( root.path(), QDir( root.path() ).filePath( "none" ) );
    manager.discover();
    auto& registry = PreviewPackRegistry::instance();
    registry.attach( &manager );
    // The user edits the pack's filter.
    const auto filterPath = QStringLiteral( "filters/%1.json" ).arg( packcanonical::encodeName( "pf" ) );
    REQUIRE( manager
                 .manage( "pack_edit", SourcePackId,
                          { { "path", filterPath },
                            { "content", QString::fromUtf8( packcanonical::itemBytes(
                                             QJsonObject{ { "filter", "edited" },
                                                          { "id", "pf" },
                                                          { "name", "Pack filter" },
                                                          { "regex", true } } ) ) } } )
                 .ok() );

    const auto zip = root.filePath( "share/exported.zip" );
    auto options = identity( zip );
    options.insert( "filters", QVariantList{ QVariantMap{ { "pack", SourcePackId }, { "id", "pf" } } } );
    options.insert( "responses",
                    QVariantList{ QVariantMap{ { "pack", SourcePackId }, { "name", "After boot" } } } );
    options.insert( "lua",
                    QVariantList{ QVariantMap{ { "pack", SourcePackId }, { "file", "lua/demo.lua" } } } );
    auto sources = userSources();
    sources.pack = []( const QString& packId, QString* error ) {
        return PreviewPackRegistry::instance().snapshotOfPack( packId, error );
    };
    const auto result = PackExport::exportPack( options, sources );
    REQUIRE( result.error == QString{} );
    CHECK( result.payload.value( "format" ) == "zip" );
    CHECK( result.payload.value( "contents" ).toMap().value( "lua" ).toStringList()
           == QStringList{ "demo.lua" } );

    // The filter as edited, the pack's actions the response runs, and the Lua file.
    QString error;
    const auto filters = packcanonical::fromFilters( zipEntry( zip, "filters.conf" ), &error );
    REQUIRE( error.isEmpty() );
    CHECK( QJsonDocument::fromJson( filters.value( filterPath ) ).object().value( "filter" )
           == "edited" );
    CHECK( zipEntry( zip, "lua/demo.lua" ) == "-- synthetic pack Lua\n" );
    const auto manifest = QJsonDocument::fromJson( zipEntry( zip, "plugin.json" ) ).object();
    CHECK( manifest.value( "content" ).toObject().value( "lua" ).toObject()
           == QJsonObject{ { "folder", "lua" }, { "load", QJsonArray{ "demo.lua" } } } );
    const auto actions = ActionsConfigParser().parseJson( zipEntry( zip, "actions.json" ) );
    REQUIRE( actions.errors.isEmpty() );
    REQUIRE( actions.actions.size() == 2 );
    CHECK( actions.actions.at( 0 ).name == "Status" );
    CHECK( actions.actions.at( 1 ).name == "Reset" );
    registry.attach( nullptr );

    // Installed on another PC from the zip, it is a pack whose response starts off.
    QTemporaryDir other;
    REQUIRE( other.isValid() );
    PluginManager elsewhere( other.path(), QDir( other.path() ).filePath( "none" ) );
    elsewhere.discover();
    registry.attach( &elsewhere );
    const auto installed = finished( elsewhere, elsewhere.manage( "install", {}, { { "path", zip } } ) );
    REQUIRE( installed.value( "state" ) == "completed" );
    REQUIRE( elsewhere.manage( "enable", ExportPackId, {} ).ok() );
    const auto responses = ActionsManager::instance().packResponses();
    REQUIRE( responses.size() == 1 );
    CHECK( responses.first().packId == ExportPackId );
    CHECK( !responses.first().response.enabled );
    REQUIRE( elsewhere.manage( "disable", ExportPackId, {} ).ok() );
    registry.attach( nullptr );
    ActionsManager::instance().setPackItems( {} );
    PersistentInfo::getSettings( app_settings{} ).remove( "PackActions" );
}
