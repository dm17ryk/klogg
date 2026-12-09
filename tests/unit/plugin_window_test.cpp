// Copyright (C) 2026 CILogg contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Plugin toolbars and status-bar items (E17g, docs/plugin-sdk-advanced.md 13.1 and 13.2): the
// manifest rules, the window menus they become, toolbar/update and status/update, shortcuts on
// toolbar items and the host features.
#include "pluginfeatures.h"
#include "pluginmanager.h"
#include "pluginmenuspec.h"
#include "pluginwindowspec.h"
#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QThread>
#include <catch2/catch.hpp>
#include <functional>
#include <memory>

using namespace cilogg::plugins;

namespace {
bool waitUntil( const std::function<bool()>& predicate, int timeout = 5000 )
{
    QElapsedTimer timer;
    timer.start();
    while ( !predicate() && timer.elapsed() < timeout ) {
        QCoreApplication::processEvents( QEventLoop::AllEvents, 10 );
        QThread::msleep( 2 );
    }
    return predicate();
}

QJsonObject item( const QString& id, const QJsonObject& extra )
{
    QJsonObject result{ { "id", id } };
    for ( auto it = extra.begin(); it != extra.end(); ++it ) {
        result.insert( it.key(), it.value() );
    }
    return result;
}

// The fixture plugin (tests/helpers/plugin_fixture.cpp) with a toolbar and status items.
QJsonObject windowManifest( const QString& id )
{
    return QJsonObject{
        { "id", id },
        { "name", "Fixture " + id },
        { "version", "1.0.0" },
        { "protocol_version", 1 },
        { "executable", QFileInfo( QString::fromUtf8( PLUGIN_FIXTURE_PATH ) ).fileName() },
        { "arguments", QJsonArray{} },
        { "capabilities", QJsonArray{ "tool" } },
        { "configuration", QJsonArray{} },
        { "handles", QJsonArray{ "tooltip/resolve", "query/cancel", "ui/command" } },
        { "actions", QJsonArray{ QJsonObject{ { "id", "summary" }, { "capability", "tool" } } } },
        { "views", QJsonArray{ QJsonObject{ { "id", "main" }, { "title", "Main" } } } },
        { "menus",
          QJsonArray{ QJsonObject{
              { "id", "modes" },
              { "location", "toolbar" },
              { "items", QJsonArray{ QJsonObject{ { "id", "fast" },
                                                  { "title", "Fast" },
                                                  { "event", true } } } } } } },
        { "toolbars",
          QJsonArray{ QJsonObject{
              { "id", "device" },
              { "title", "Device Tools" },
              { "items",
                QJsonArray{
                    item( "open", { { "view", "main" }, { "icon", "builtin:port" }, { "text", "Open" } } ),
                    item( "run", { { "action", "summary" }, { "icon", "builtin:play" },
                                   { "tooltip", "Run the summary" } } ),
                    QJsonObject{ { "type", "separator" } },
                    item( "rename", { { "event", true }, { "text", "Rename me" },
                                      { "shortcut", "Ctrl+Alt+Shift+F9" } } ),
                    item( "live", { { "event", true }, { "text", "Live" }, { "checkable", true } } ),
                    item( "mode", { { "menu", "modes" }, { "text", "Mode" } } ) } } } } },
        { "status_items",
          QJsonArray{ item( "board", { { "text", "No board" }, { "icon", "builtin:chip" },
                                       { "align", "right" }, { "event", true },
                                       { "tooltip_provider", true } } ),
                      item( "count", { { "text", "0 lines" } } ) } } };
}

QString package( const QString& root, const QJsonObject& json )
{
    const auto directory = QDir( root ).filePath( json.value( "id" ).toString() );
    REQUIRE( QDir().mkpath( directory ) );
    QFile file( QDir( directory ).filePath( "plugin.json" ) );
    REQUIRE( file.open( QIODevice::WriteOnly ) );
    file.write( QJsonDocument( json ).toJson() );
    file.close();
    REQUIRE( QFile::copy( QString::fromUtf8( PLUGIN_FIXTURE_PATH ),
                          QDir( directory ).filePath( json[ "executable" ].toString() ) ) );
    return directory;
}

QList<QJsonObject> recorded( const QString& folder, const QString& method )
{
    QList<QJsonObject> result;
    QFile log( QDir( folder ).filePath( "host-messages.jsonl" ) );
    if ( !log.open( QIODevice::ReadOnly ) ) {
        return result;
    }
    for ( const auto& line : log.readAll().split( '\n' ) ) {
        const auto frame = QJsonDocument::fromJson( line ).object();
        if ( frame.value( "method" ) == method ) {
            result.append( frame.value( "params" ).toObject() );
        }
    }
    return result;
}

Manifest parseWith( const std::function<void( QJsonObject& )>& change )
{
    auto json = windowManifest( "org.test.window" );
    change( json );
    return Manifest::parse( QJsonDocument( json ).toJson(), "folder" );
}

void setToolbarItems( QJsonObject& json, const QJsonArray& items )
{
    auto toolbars = json[ "toolbars" ].toArray();
    auto toolbar = toolbars[ 0 ].toObject();
    toolbar[ "items" ] = items;
    toolbars[ 0 ] = toolbar;
    json[ "toolbars" ] = toolbars;
}
} // namespace

TEST_CASE( "E17g manifests validate toolbars", "[plugins][E17]" )
{
    REQUIRE( parseWith( []( QJsonObject& ) {} ).valid() );
    const std::vector<std::pair<const char*, QJsonArray>> refused{
        { "no target", QJsonArray{ item( "a", { { "text", "A" } } ) } },
        { "two targets", QJsonArray{ item( "a", { { "text", "A" }, { "event", true },
                                                  { "view", "main" } } ) } },
        { "undeclared action", QJsonArray{ item( "a", { { "text", "A" }, { "action", "nope" } } ) } },
        { "undeclared view", QJsonArray{ item( "a", { { "text", "A" }, { "view", "nope" } } ) } },
        { "undeclared menu", QJsonArray{ item( "a", { { "text", "A" }, { "menu", "nope" } } ) } },
        { "neither text nor icon", QJsonArray{ item( "a", { { "event", true } } ) } },
        { "duplicate id", QJsonArray{ item( "a", { { "text", "A" }, { "event", true } } ),
                                      item( "a", { { "text", "B" }, { "event", true } } ) } },
        { "slash in an id", QJsonArray{ item( "a/b", { { "text", "A" }, { "event", true } } ) } },
        { "long text", QJsonArray{ item( "a", { { "text", QString( 129, 'x' ) }, { "event", true } } ) } },
        { "bad icon", QJsonArray{ item( "a", { { "icon", "../x.png" }, { "event", true } } ) } },
        { "checked without checkable",
          QJsonArray{ item( "a", { { "text", "A" }, { "event", true }, { "checked", true } } ) } },
        { "group without checkable",
          QJsonArray{ item( "a", { { "text", "A" }, { "event", true }, { "group", "g" } } ) } },
        { "checkable drop-down",
          QJsonArray{ item( "a", { { "text", "A" }, { "menu", "modes" }, { "checkable", true } } ) } },
        { "shortcut on a drop-down",
          QJsonArray{ item( "a", { { "text", "A" }, { "menu", "modes" }, { "shortcut", "Ctrl+Alt+1" } } ) } },
        { "shortcut without modifier",
          QJsonArray{ item( "a", { { "text", "A" }, { "event", true }, { "shortcut", "K" } } ) } },
        { "arguments without action",
          QJsonArray{ item( "a", { { "text", "A" }, { "event", true }, { "arguments", QJsonObject{} } } ) } },
        { "unknown type", QJsonArray{ QJsonObject{ { "type", "section" } } } },
    };
    for ( const auto& refusal : refused ) {
        INFO( refusal.first );
        const auto& items = refusal.second;
        REQUIRE_FALSE( parseWith( [ & ]( QJsonObject& json ) { setToolbarItems( json, items ); } ).valid() );
    }
    // A drop-down names a `toolbar` menu only.
    REQUIRE_FALSE( parseWith( []( QJsonObject& json ) {
                       json[ "menus" ] = QJsonArray{ QJsonObject{
                           { "id", "modes" }, { "location", "plugins" }, { "items", QJsonArray{} } } };
                   } ).valid() );
    // Limits: 16 items per toolbar, 2 toolbars per plugin; toolbar ids are unique and have no `/`.
    REQUIRE( parseWith( []( QJsonObject& json ) {
                 QJsonArray items;
                 for ( int index = 0; index < MaxToolbarItems; ++index ) {
                     items.append( item( QString( "e%1" ).arg( index ), { { "text", "E" }, { "event", true } } ) );
                 }
                 setToolbarItems( json, items );
             } ).valid() );
    REQUIRE_FALSE( parseWith( []( QJsonObject& json ) {
                       QJsonArray items;
                       for ( int index = 0; index <= MaxToolbarItems; ++index ) {
                           items.append( item( QString( "e%1" ).arg( index ), { { "text", "E" }, { "event", true } } ) );
                       }
                       setToolbarItems( json, items );
                   } ).valid() );
    const auto toolbar = []( const QString& id ) {
        return QJsonObject{ { "id", id }, { "items", QJsonArray{} } };
    };
    REQUIRE( parseWith( [ & ]( QJsonObject& json ) {
                 json[ "toolbars" ] = QJsonArray{ toolbar( "a" ), toolbar( "b" ) };
             } ).valid() );
    REQUIRE_FALSE( parseWith( [ & ]( QJsonObject& json ) {
                       json[ "toolbars" ] = QJsonArray{ toolbar( "a" ), toolbar( "b" ), toolbar( "c" ) };
                   } ).valid() );
    REQUIRE_FALSE( parseWith( [ & ]( QJsonObject& json ) {
                       json[ "toolbars" ] = QJsonArray{ toolbar( "a" ), toolbar( "a" ) };
                   } ).valid() );
    REQUIRE_FALSE( parseWith( [ & ]( QJsonObject& json ) {
                       json[ "toolbars" ] = QJsonArray{ toolbar( "a/b" ) };
                   } ).valid() );
    REQUIRE_FALSE( parseWith( []( QJsonObject& json ) { json[ "toolbars" ] = QJsonObject{}; } ).valid() );
    REQUIRE_FALSE( parseWith( []( QJsonObject& json ) {
                       json[ "toolbars" ] = QJsonArray{ QJsonObject{
                           { "id", "a" }, { "title", QString( 129, 'x' ) }, { "items", QJsonArray{} } } };
                   } ).valid() );
}

TEST_CASE( "E17g manifests validate status items", "[plugins][E17]" )
{
    const auto withStatus = []( const QJsonArray& items ) {
        return parseWith( [ & ]( QJsonObject& json ) { json[ "status_items" ] = items; } );
    };
    // A status item without a target is a label; with a drop-down it names a `toolbar` menu.
    REQUIRE( withStatus( QJsonArray{ item( "a", { { "text", "A" } } ) } ).valid() );
    REQUIRE( withStatus( QJsonArray{ item( "a", { { "text", "A" }, { "menu", "modes" },
                                                  { "tone", "warn" }, { "align", "left" } } ) } )
                 .valid() );
    const std::vector<std::pair<const char*, QJsonArray>> refused{
        { "two targets", QJsonArray{ item( "a", { { "text", "A" }, { "event", true }, { "action", "summary" } } ) } },
        { "undeclared view", QJsonArray{ item( "a", { { "text", "A" }, { "view", "nope" } } ) } },
        { "undeclared menu", QJsonArray{ item( "a", { { "text", "A" }, { "menu", "nope" } } ) } },
        { "long text", QJsonArray{ item( "a", { { "text", QString( MaxStatusTextChars + 1, 'x' ) } } ) } },
        { "neither text nor icon", QJsonArray{ item( "a", { { "event", true } } ) } },
        { "bad align", QJsonArray{ item( "a", { { "text", "A" }, { "align", "middle" } } ) } },
        { "bad tone", QJsonArray{ item( "a", { { "text", "A" }, { "tone", "purple" } } ) } },
        { "bad tooltip_provider", QJsonArray{ item( "a", { { "text", "A" }, { "tooltip_provider", 1 } } ) } },
        { "a shortcut", QJsonArray{ item( "a", { { "text", "A" }, { "event", true }, { "shortcut", "Ctrl+Alt+1" } } ) } },
        { "duplicate id", QJsonArray{ item( "a", { { "text", "A" } } ), item( "a", { { "text", "B" } } ) } },
        { "slash in an id", QJsonArray{ item( "a/b", { { "text", "A" } } ) } },
        { "a separator", QJsonArray{ QJsonObject{ { "type", "separator" } } } },
    };
    for ( const auto& refusal : refused ) {
        INFO( refusal.first );
        REQUIRE_FALSE( withStatus( refusal.second ).valid() );
    }
    QJsonArray many;
    for ( int index = 0; index <= MaxStatusItems; ++index ) {
        many.append( item( QString( "s%1" ).arg( index ), { { "text", "S" } } ) );
    }
    REQUIRE_FALSE( withStatus( many ).valid() );
    many.removeLast();
    REQUIRE( withStatus( many ).valid() );
}

TEST_CASE( "E17g toolbars and status items become window menus", "[plugins][E17]" )
{
    const auto manifest = windowManifest( "org.test.window" );
    const auto menus = windowMenus( manifest );
    REQUIRE( menus.size() == 2 );
    REQUIRE( toolbarMenuId( "device" ) == "toolbar/device" );
    REQUIRE( toolbarIdOf( "toolbar/device" ) == "device" );
    REQUIRE( toolbarIdOf( "status/items" ).isEmpty() );
    REQUIRE( toolbarIdOf( "device" ).isEmpty() );
    REQUIRE( statusMenuId() == "status/items" );

    const auto toolbar = findMenu( manifest, "toolbar/device" );
    REQUIRE( toolbar.value( "location" ) == "toolbar" );
    REQUIRE( toolbar.value( "title" ) == "Device Tools" );
    REQUIRE( toolbar.value( "toolbar_id" ) == "device" );
    // A title for every item: its text, else its tooltip, else its id.
    REQUIRE( findMenuEntry( toolbar, "open" ).value( "title" ) == "Open" );
    REQUIRE( findMenuEntry( toolbar, "run" ).value( "title" ) == "Run the summary" );
    REQUIRE( menuEntryKind( findMenuEntry( toolbar, "open" ) ) == "view" );
    REQUIRE( menuEntryKind( findMenuEntry( toolbar, "run" ) ) == "action" );
    REQUIRE( menuEntryKind( findMenuEntry( toolbar, "rename" ) ) == "event" );
    // A drop-down is a submenu (a click opens it) that keeps the menu it names.
    const auto mode = findMenuEntry( toolbar, "mode" );
    REQUIRE( menuEntryKind( mode ) == "submenu" );
    REQUIRE( mode.value( "menu" ) == "modes" );

    const auto status = findMenu( manifest, "status/items" );
    REQUIRE( status.value( "location" ) == "status" );
    REQUIRE( menuEntryKind( findMenuEntry( status, "board" ) ) == "event" );
    REQUIRE( findMenuEntry( status, "board" ).value( "align" ) == "right" );
    // A status item that does nothing when clicked is a label.
    REQUIRE( menuEntryKind( findMenuEntry( status, "count" ) ) == "label" );
    // A status item has no `enabled`: a declared one is dropped, so a click still dispatches.
    auto disabled = manifest;
    auto items = disabled.value( "status_items" ).toArray();
    for ( auto&& value : items ) {
        auto item = value.toObject();
        item.insert( "enabled", false );
        value = item;
    }
    disabled.insert( "status_items", items );
    REQUIRE_FALSE( findMenuEntry( findMenu( disabled, "status/items" ), "board" ).contains( "enabled" ) );
    // Declared menus are found as before; no status menu without status items.
    REQUIRE( findMenu( manifest, "modes" ).value( "location" ) == "toolbar" );
    auto plain = manifest;
    plain.remove( "status_items" );
    plain.remove( "toolbars" );
    REQUIRE( windowMenus( plain ).isEmpty() );
    REQUIRE( findMenu( plain, "status/items" ).isEmpty() );
    // Both locations are rendered now.
    REQUIRE( renderedMenuLocations().contains( "toolbar" ) );
    REQUIRE( renderedMenuLocations().contains( "status" ) );
    REQUIRE( menuLocations().contains( "status" ) );
}

TEST_CASE( "E17g a declared menu at status is never shown, triggered or bound", "[plugins][E17]" )
{
    // The manifest still loads (an older host ignored the location as unknown), but `status`
    // now belongs to the status items: the plugin's own menu there gets no place, no trigger
    // and no shortcut.
    auto manifest = windowManifest( "org.test.window" );
    auto menus = manifest[ "menus" ].toArray();
    menus.append( QJsonObject{
        { "id", "mine" },
        { "location", "status" },
        { "items", QJsonArray{ QJsonObject{ { "id", "go" },
                                            { "title", "Go" },
                                            { "event", true },
                                            { "shortcut", "Ctrl+Alt+Shift+F8" } } } } } );
    manifest[ "menus" ] = menus;
    REQUIRE( validateMenus( manifest.value( "menus" ), { "summary" }, { "main" } ).isEmpty() );
    REQUIRE( isHostOwnedMenu( menus.last().toObject() ) );
    REQUIRE_FALSE( isHostOwnedMenu( findMenu( manifest, "modes" ) ) );
    REQUIRE( findMenu( manifest, "mine" ).isEmpty() );
    QStringList ids;
    for ( const auto& value : allMenus( manifest ) ) {
        ids.append( value.toObject().value( "id" ).toString() );
    }
    REQUIRE( ids.contains( "modes" ) );
    REQUIRE( ids.contains( "toolbar/device" ) );
    REQUIRE( ids.contains( "status/items" ) );
    REQUIRE_FALSE( ids.contains( "mine" ) );
    for ( const auto& shortcut : manifestShortcuts( "org.test.window", "Window", manifest ) ) {
        REQUIRE( shortcut.menuId != "mine" );
    }
}

TEST_CASE( "E17g toolbar items take shortcuts; menu/update cannot reach window menus",
           "[plugins][E17]" )
{
    const auto manifest = windowManifest( "org.test.window" );
    const auto shortcuts = manifestShortcuts( "org.test.window", "Window", manifest );
    REQUIRE( shortcuts.size() == 1 );
    REQUIRE( shortcuts.front().key == "plugin/org.test.window/toolbar/device/rename" );
    REQUIRE( shortcuts.front().menuId == "toolbar/device" );
    REQUIRE( shortcuts.front().itemId == "rename" );
    REQUIRE( shortcuts.front().location == "toolbar" );
    REQUIRE( shortcuts.front().title == "Rename me" );
    // Toolbar shortcuts count toward the limit of 32.
    auto crowded = manifest;
    auto menus = crowded[ "menus" ].toArray();
    QJsonArray entries;
    for ( int index = 0; index < MaxPluginShortcuts; ++index ) {
        entries.append( QJsonObject{ { "id", QString( "e%1" ).arg( index ) },
                                     { "title", "E" },
                                     { "event", true },
                                     { "shortcut", QString( "Ctrl+Alt+F%1" ).arg( index % 12 + 1 ) } } );
    }
    menus.append( QJsonObject{ { "id", "many" }, { "location", "plugins" }, { "items", entries } } );
    crowded[ "menus" ] = menus;
    REQUIRE_FALSE( Manifest::parse( QJsonDocument( crowded ).toJson(), "folder" ).valid() );

    QString error;
    REQUIRE( sanitizeMenuUpdate( manifest,
                                 { { "menu_id", "toolbar/device" },
                                   { "items", QJsonArray{ QJsonObject{
                                                  { "id", "rename" },
                                                  { "set", QJsonObject{ { "title", "X" } } } } } } },
                                 &error )
                 .isEmpty() );
    REQUIRE_FALSE( error.isEmpty() );
}

TEST_CASE( "E17g toolbar/update and status/update are checked", "[plugins][E17]" )
{
    const auto manifest = windowManifest( "org.test.window" );
    QString error;
    const auto changes = sanitizeToolbarUpdate(
        manifest,
        { { "toolbar_id", "device" },
          { "items",
            QJsonArray{
                QJsonObject{ { "id", "rename" },
                             { "set", QJsonObject{ { "text", "New" },
                                                   { "checked", true },
                                                   { "colour", "red" } } } },
                QJsonObject{ { "id", "live" }, { "set", QJsonObject{ { "checked", true } } } },
                QJsonObject{ { "id", "open" },
                             { "set", QJsonObject{ { "icon", "../bad" }, { "enabled", false } } } },
                QJsonObject{ { "id", "missing" }, { "set", QJsonObject{ { "text", "X" } } } } } } },
        &error );
    REQUIRE( changes.size() == 3 );
    // A new text is also the title; checked only on checkable items; bad icons are dropped.
    REQUIRE( changes.at( 0 ).toObject().value( "set" ).toObject()
             == QJsonObject{ { "text", "New" }, { "title", "New" } } );
    REQUIRE( changes.at( 1 ).toObject().value( "set" ).toObject() == QJsonObject{ { "checked", true } } );
    REQUIRE( changes.at( 2 ).toObject().value( "set" ).toObject() == QJsonObject{ { "enabled", false } } );
    error.clear();
    REQUIRE( sanitizeToolbarUpdate( manifest, { { "toolbar_id", "nope" }, { "items", QJsonArray{} } },
                                    &error )
                 .isEmpty() );
    REQUIRE_FALSE( error.isEmpty() );
    // An empty text keeps the item readable: refused, as an empty menu title is.
    error.clear();
    REQUIRE( sanitizeToolbarUpdate( manifest,
                                    { { "toolbar_id", "device" },
                                      { "items", QJsonArray{ QJsonObject{
                                                     { "id", "rename" },
                                                     { "set", QJsonObject{ { "text", "" } } } } } } },
                                    &error )
                 .isEmpty() );

    error.clear();
    const auto status = sanitizeStatusUpdate(
        manifest,
        { { "id", "board" },
          { "set", QJsonObject{ { "text", QString( 80, 'b' ) },
                                { "tone", "error" },
                                { "tooltip", "Board 12CE" },
                                { "visible", false },
                                { "enabled", false } } } },
        &error );
    REQUIRE( status.size() == 1 );
    REQUIRE( status.at( 0 ).toObject().value( "id" ) == "board" );
    const auto set = status.at( 0 ).toObject().value( "set" ).toObject();
    REQUIRE( set.value( "text" ).toString().size() == MaxStatusTextChars );
    REQUIRE( set.value( "title" ) == set.value( "text" ) );
    REQUIRE( set.value( "tone" ) == "error" );
    REQUIRE( set.value( "tooltip" ) == "Board 12CE" );
    REQUIRE( set.value( "visible" ) == false );
    REQUIRE_FALSE( set.contains( "enabled" ) );
    // An empty text is allowed on a status item (it may show only its icon).
    error.clear();
    REQUIRE( sanitizeStatusUpdate( manifest, { { "id", "board" }, { "set", QJsonObject{ { "text", "" } } } },
                                   &error )
                 .at( 0 )
                 .toObject()
                 .value( "set" )
                 .toObject()
             == QJsonObject{ { "text", "" }, { "title", "board" } } );
    for ( const auto& bad : { QJsonObject{ { "id", "nope" }, { "set", QJsonObject{ { "text", "X" } } } },
                              QJsonObject{ { "id", "board" }, { "set", QJsonObject{ { "tone", "purple" } } } },
                              QJsonObject{ { "id", "board" } } } ) {
        error.clear();
        REQUIRE( sanitizeStatusUpdate( manifest, bad, &error ).isEmpty() );
        REQUIRE_FALSE( error.isEmpty() );
    }
}

TEST_CASE( "E17g the host announces toolbars and status items", "[plugins][E17]" )
{
    const auto versions = hostFeatureVersions();
    REQUIRE( versions.value( "toolbars" ).toInt() == 1 );
    REQUIRE( versions.value( "status_items" ).toInt() == 1 );
}

TEST_CASE( "E17g toolbar and status clicks reach the plugin and its updates come back",
           "[plugins][E17]" )
{
    const auto json = windowManifest( "org.test.window" );
    const auto id = json.value( "id" ).toString();
    QTemporaryDir temp;
    const auto shipped = QDir( temp.path() ).filePath( "shipped" );
    const auto folder = package( shipped, json );
    auto manager = std::make_unique<PluginManager>( QDir( temp.path() ).filePath( "data" ), shipped );
    REQUIRE( manager->manage( "enable", id, {} ).ok() );
    QSignalSpy updates( manager.get(), &PluginManager::menuUpdated );

    const QJsonObject context{ { "location", "toolbar" } };
    REQUIRE( manager
                 ->sendCommand( id, { { "origin", "toolbar" },
                                      { "menu_id", "toolbar/device" },
                                      { "toolbar_id", "device" },
                                      { "item_id", "rename" },
                                      { "location", "toolbar" },
                                      { "window_id", "w1" },
                                      { "context", context } } )
                 .ok() );
    REQUIRE( waitUntil( [ & ] { return updates.size() == 1; } ) );
    REQUIRE( updates.at( 0 ).at( 0 ) == id );
    REQUIRE( updates.at( 0 ).at( 1 ) == "toolbar/device" );
    const auto toolbarChanges = updates.at( 0 ).at( 2 ).value<QJsonArray>();
    REQUIRE( toolbarChanges.size() == 1 );
    REQUIRE( toolbarChanges.at( 0 ).toObject().value( "set" ).toObject()
             == QJsonObject{ { "text", "Renamed" }, { "title", "Renamed" }, { "enabled", true } } );
    const auto commands = recorded( folder, "ui/command" );
    REQUIRE( commands.size() == 1 );
    REQUIRE( commands.front().value( "toolbar_id" ) == "device" );

    REQUIRE( manager
                 ->sendCommand( id, { { "origin", "status" },
                                      { "menu_id", "status/items" },
                                      { "item_id", "board" },
                                      { "location", "status" },
                                      { "window_id", "w1" },
                                      { "context", QJsonObject{ { "location", "status" } } } } )
                 .ok() );
    REQUIRE( waitUntil( [ & ] { return updates.size() == 2; } ) );
    REQUIRE( updates.at( 1 ).at( 1 ) == "status/items" );
    const auto statusChanges = updates.at( 1 ).at( 2 ).value<QJsonArray>();
    REQUIRE( statusChanges.size() == 1 );
    REQUIRE( statusChanges.at( 0 ).toObject().value( "id" ) == "board" );
    REQUIRE( statusChanges.at( 0 ).toObject().value( "set" ).toObject()
             == QJsonObject{ { "text", "Clicked" }, { "title", "Clicked" }, { "tone", "ok" } } );
}
