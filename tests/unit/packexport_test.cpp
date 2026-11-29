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
#include <QProcess>
#include <QRegularExpression>
#include <QSettings>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <kzip.h>

#include "actionsconfigparser.h"
#include "actionsmanager.h"
#include "configpack.h"
#include "highlighterset.h"
#include "packcanonical.h"
#include "packexport.h"
#include "packstore.h"
#include "persistentinfo.h"
#include "pluginmanager.h"
#include "pluginmanifest.h"
#include "predefinedfilters.h"
#include "previewconfigparser.h"
#include "previewpackregistry.h"
#include "semanticversion.h"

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

TEST_CASE( "Export Changes writes a patch that git apply takes, or the pack with a raised version",
           "[plugins][E16][E16d]" )
{
    QTemporaryDir root;
    REQUIRE( root.isValid() );
    writeSourcePack( root.path() );
    PluginManager manager( root.path(), QDir( root.path() ).filePath( "none" ) );
    manager.discover();
    // Nothing changed yet: nothing to export.
    CHECK( manager
               .manage( "pack_export_changes", SourcePackId,
                        { { "output", root.filePath( "none.patch" ) } } )
               .error.contains( "no local changes" ) );
    // The user edits the pack's filter and its Lua file.
    const auto filterPath
        = QStringLiteral( "filters/%1.json" ).arg( packcanonical::encodeName( "pf" ) );
    const auto luaPath = packcanonical::filePath( "lua/demo.lua" );
    REQUIRE( manager
                 .manage( "pack_edit", SourcePackId,
                          { { "path", filterPath },
                            { "content", QString::fromUtf8( packcanonical::itemBytes(
                                             QJsonObject{ { "filter", "edited" },
                                                          { "id", "pf" },
                                                          { "name", "Pack filter" },
                                                          { "regex", true } } ) ) } } )
                 .ok() );
    REQUIRE( manager
                 .manage( "pack_edit", SourcePackId,
                          { { "path", luaPath }, { "content", "-- synthetic pack Lua, edited\n" } } )
                 .ok() );

    // View Changes: each changed item as a diff of its fields or lines, and the whole patch.
    const auto changes = manager.manage( "pack_changes", SourcePackId, {} );
    REQUIRE( changes.ok() );
    const auto files = changes.payload.value( "files" ).toList();
    REQUIRE( files.size() == 2 );
    QStringList paths;
    for ( const auto& file : files ) {
        const auto map = file.toMap();
        paths.append( map.value( "path" ).toString() );
        CHECK( map.value( "state" ) == "edited" );
        const auto diff = map.value( "diff" ).toString();
        if ( map.value( "path" ) == filterPath ) {
            INFO( diff.toStdString() );
            CHECK( QRegularExpression( "\\n-\\s*\"filter\": \"shipped\"" ).match( diff ).hasMatch() );
            CHECK( QRegularExpression( "\\n\\+\\s*\"filter\": \"edited\"" ).match( diff ).hasMatch() );
        }
        else {
            CHECK( diff.contains( "+-- synthetic pack Lua, edited" ) );
        }
    }
    paths.sort();
    CHECK( paths == QStringList{ luaPath, filterPath } );
    CHECK( changes.payload.value( "patchFiles" ) == 2 );
    CHECK( changes.payload.value( "version" ) == "1.0.0" );

    // Export Changes as a patch of the pack folder, paths relative to it.
    const auto patchPath = root.filePath( "out/changes.patch" );
    const auto exported
        = manager.manage( "pack_export_changes", SourcePackId, { { "output", patchPath } } );
    REQUIRE( exported.error == QString{} );
    CHECK( exported.payload.value( "format" ) == "patch" );
    CHECK( exported.payload.value( "patchFiles" ) == 2 );
    const auto patch = readFile( patchPath );
    CHECK( patch.contains( "diff --git a/filters.conf b/filters.conf" ) );
    CHECK( patch.contains( "diff --git a/lua/demo.lua b/lua/demo.lua" ) );
    CHECK( !patch.contains( "plugin.json" ) );
    CHECK( !patch.contains( "actions.json" ) ); // not edited: not in the patch

    // The maintainer applies it with git apply in a copy of the published folder: the files
    // become the user's.
    const auto git = QStandardPaths::findExecutable( "git" );
    if ( git.isEmpty() ) {
        WARN( "git not found: the patch is not applied" );
    }
    else {
        const auto installed
            = QDir( root.path() ).filePath( QStringLiteral( "plugins/%1" ).arg( SourcePackId ) );
        const auto published = root.filePath( "published" );
        for ( const auto& name : filesUnder( installed ) ) {
            writeFile( published + '/' + name, readFile( installed + '/' + name ) );
        }
        QProcess apply;
        apply.setWorkingDirectory( published );
        // The bytes as patched, whatever this PC's line-end conversion.
        apply.start( git, { "-c", "core.autocrlf=false", "apply", "--whitespace=nowarn", patchPath } );
        REQUIRE( apply.waitForFinished( 30000 ) );
        INFO( apply.readAllStandardError().toStdString() );
        REQUIRE( apply.exitCode() == 0 );
        CHECK( readFile( published + "/lua/demo.lua" ) == "-- synthetic pack Lua, edited\n" );
        QString error;
        const auto applied
            = packcanonical::fromFilters( readFile( published + "/filters.conf" ), &error );
        REQUIRE( error.isEmpty() );
        CHECK( QJsonDocument::fromJson( applied.value( filterPath ) ).object().value( "filter" )
               == "edited" );
        CHECK( readFile( published + "/actions.json" ) == readFile( installed + "/actions.json" ) );
    }

    // Or the pack itself, with the edits and a raised version (1.0.1 unless another is given).
    const auto zip = root.filePath( "out/raised.zip" );
    const auto raised = manager.manage( "pack_export_changes", SourcePackId,
                                        { { "output", zip }, { "as", "pack" } } );
    REQUIRE( raised.error == QString{} );
    CHECK( raised.payload.value( "version" ) == "1.0.1" );
    CHECK( raised.payload.value( "format" ) == "zip" );
    CHECK( QJsonDocument::fromJson( zipEntry( zip, "plugin.json" ) ).object().value( "version" )
           == "1.0.1" );
    CHECK( zipEntry( zip, "lua/demo.lua" ) == "-- synthetic pack Lua, edited\n" );
    const auto folder = root.filePath( "out/raised-folder" );
    REQUIRE( manager
                 .manage( "pack_export_changes", SourcePackId,
                          { { "output", folder }, { "as", "pack" }, { "version", "2.0.0" } } )
                 .ok() );
    CHECK( Manifest::read( folder ).json.value( "version" ) == "2.0.0" );

    // Refused: an unknown form, a version for a patch or not higher, the wrong output, options it
    // does not take.
    const auto refused = [ &manager ]( const QVariantMap& options ) {
        return manager.manage( "pack_export_changes", SourcePackId, options ).error;
    };
    CHECK( refused( { { "output", patchPath }, { "as", "mail" } } ).contains( "patch or pack" ) );
    CHECK( refused( { { "output", patchPath }, { "version", "1.0.1" } } ).contains( "as: pack" ) );
    CHECK( refused( { { "output", zip }, { "as", "pack" }, { "version", "1.0.0" } } )
               .contains( "higher than the installed 1.0.0" ) );
    CHECK( refused( { { "output", root.filePath( "out/changes.txt" ) } } ).contains( ".patch" ) );
    CHECK( refused( { { "output", "relative.patch" } } ).contains( "absolute" ) );
    CHECK( refused( { { "output", folder }, { "as", "pack" } } ).contains( "new or empty" ) );
    CHECK( refused( { { "output", patchPath }, { "colour", "red" } } ).contains( "Unknown" ) );
    CHECK( manager.manage( "pack_changes", SourcePackId, { { "path", luaPath } } )
               .error.contains( "Unknown" ) );
}

TEST_CASE( "The raised version of Export Changes keeps a patch number of any size",
           "[plugins][E16][E16d]" )
{
    // Codex review of #230: SemanticVersion takes numbers of any size, so the raise must too.
    CHECK( raisedPatchVersion( "1.4.2" ) == "1.4.3" );
    CHECK( raisedPatchVersion( "1.4.9" ) == "1.4.10" );
    CHECK( raisedPatchVersion( "0.0.99" ) == "0.0.100" );
    CHECK( raisedPatchVersion( "2.0.0-beta.1+build.5" ) == "2.0.1" );
    CHECK( raisedPatchVersion( "1.0.99999999999999999999" ) == "1.0.100000000000000000000" );
    CHECK( raisedPatchVersion( "1.0.9223372036854775807" ) == "1.0.9223372036854775808" );
    CHECK( raisedPatchVersion( "not a version" ).isEmpty() );
    const auto big = QStringLiteral( "3.1.99999999999999999999" );
    CHECK( compareSemanticVersions( raisedPatchVersion( big ), big ) > 0 );
    // Second Codex review of #230: at the length limit the next patch release would be too long,
    // so the next minor (then major) release is given; the result is always accepted.
    const auto longest = QStringLiteral( "1.0." ) + QString( MaxVersionLength - 4, QLatin1Char( '9' ) );
    REQUIRE( isSemanticVersion( longest ) );
    CHECK( raisedPatchVersion( longest ) == "1.1.0" );
    const auto longMinor = QStringLiteral( "1." ) + QString( MaxVersionLength - 4, QLatin1Char( '9' ) )
                           + QStringLiteral( ".9" );
    REQUIRE( isSemanticVersion( longMinor ) );
    CHECK( raisedPatchVersion( longMinor ) == "2.0.0" );
    for ( const auto& version : { longest, longMinor, QStringLiteral( "0.0.0" ) } ) {
        const auto raised = raisedPatchVersion( version );
        CHECK( isSemanticVersion( raised ) );
        CHECK( compareSemanticVersions( raised, version ) > 0 );
    }
}

TEST_CASE( "A unified diff of one file marks added and deleted files for git apply",
           "[plugins][E16][E16d]" )
{
    CHECK( PackStore::unifiedDiff( "same.txt", QByteArray( "a\n" ), QByteArray( "a\n" ) ).isEmpty() );
    const auto changed
        = PackStore::unifiedDiff( "lua/x.lua", QByteArray( "a\nb\n" ), QByteArray( "a\nc\n" ) );
    CHECK( changed.startsWith( "diff --git a/lua/x.lua b/lua/x.lua\n" ) );
    CHECK( changed.contains( "\n-b\n+c\n" ) );
    const auto added = PackStore::unifiedDiff( "new.lua", std::nullopt, QByteArray( "x\n" ) );
    CHECK( added.contains( "new file mode 100644" ) );
    CHECK( added.contains( "--- /dev/null" ) );
    const auto deleted = PackStore::unifiedDiff( "old.lua", QByteArray( "x\n" ), std::nullopt );
    CHECK( deleted.contains( "deleted file mode 100644" ) );
    CHECK( deleted.contains( "+++ /dev/null" ) );
}
