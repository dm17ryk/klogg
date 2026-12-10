// Copyright (C) 2026 CILogg contributors
// SPDX-License-Identifier: GPL-3.0-or-later
// E17g: plugin toolbars and status-bar items (docs/plugin-sdk-advanced.md 13.1 and 13.2): the
// widgets, clicks and ui/command, toolbar/update and status/update, drop-downs, check marks,
// status tooltips, hidden locations, shortcuts and the automation requests.
#include "mainwindow.h"
#include "pluginmanager.h"
#include "pluginmenus.h"
#include "pluginwindowitems.h"
#include "session.h"
#include <QAction>
#include <QApplication>
#include <QDir>
#include <QFileInfo>
#include <QJsonDocument>
#include <QMenu>
#include <QShortcut>
#include <QStatusBar>
#include <QTemporaryDir>
#include <QTest>
#include <QToolBar>
#include <QToolButton>
#include <catch2/catch.hpp>
#include <memory>

using cilogg::plugins::PluginManager;

namespace {
const QString PluginId = QStringLiteral( "org.test.e17g" );

bool waitFor( const std::function<bool()>& predicate, int timeout = 5000 )
{
    return QTest::qWaitFor( predicate, timeout );
}

QJsonObject item( const QString& id, const QJsonObject& extra )
{
    QJsonObject result{ { "id", id } };
    for ( auto it = extra.begin(); it != extra.end(); ++it ) {
        result.insert( it.key(), it.value() );
    }
    return result;
}

QJsonObject e17gManifest( const QString& executable )
{
    return QJsonObject{
        { "id", PluginId },
        { "name", "E17g fixture" },
        { "version", "1.0.0" },
        { "protocol_version", 1 },
        { "executable", executable },
        { "capabilities", QJsonArray{ "tool" } },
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
                    item( "rename", { { "event", true }, { "text", "Rename me" },
                                      { "shortcut", "Ctrl+Alt+Shift+F9" } } ),
                    QJsonObject{ { "type", "separator" } },
                    item( "live", { { "event", true }, { "text", "Live" }, { "checkable", true } } ),
                    item( "mode", { { "menu", "modes" }, { "text", "Mode" } } ) } } } } },
        { "status_items",
          QJsonArray{ item( "board", { { "text", "No board" }, { "align", "right" },
                                       { "event", true }, { "tooltip", "Board" },
                                       { "tooltip_provider", true },
                                       // Ignored for status items: clicks still dispatch.
                                       { "enabled", false } } ),
                      item( "count", { { "text", "0 lines" } } ),
                      // No text and an icon that cannot be shown: the button shows its title.
                      item( "blank", { { "icon", "image:none" }, { "tooltip", "<b>not bold</b>" } } ) } } };
}

QList<QJsonObject> commands( const QString& folder )
{
    QList<QJsonObject> result;
    QFile log( QDir( folder ).filePath( "host-messages.jsonl" ) );
    if ( !log.open( QIODevice::ReadOnly ) ) {
        return result;
    }
    for ( const auto& line : log.readAll().split( '\n' ) ) {
        const auto frame = QJsonDocument::fromJson( line ).object();
        if ( frame.value( "method" ) == "ui/command" ) {
            result.append( frame.value( "params" ).toObject() );
        }
    }
    return result;
}

// A MainWindow with the fixture plugin; the executor runs plugin operations as the application.
struct WindowFixture {
    QTemporaryDir temp;
    QString folder;
    std::unique_ptr<PluginManager> manager;
    std::unique_ptr<MainWindow> window;

    WindowFixture()
    {
        PluginMenuRegistry::instance().forgetPlugin( PluginId );
        const auto shipped = QDir( temp.path() ).filePath( "shipped" );
        folder = QDir( shipped ).filePath( PluginId );
        REQUIRE( QDir().mkpath( folder ) );
        const auto executable = QFileInfo( QString::fromUtf8( PLUGIN_FIXTURE_PATH ) ).fileName();
        QFile file( QDir( folder ).filePath( "plugin.json" ) );
        REQUIRE( file.open( QIODevice::WriteOnly ) );
        file.write( QJsonDocument( e17gManifest( executable ) ).toJson() );
        file.close();
        REQUIRE( QFile::copy( QString::fromUtf8( PLUGIN_FIXTURE_PATH ),
                              QDir( folder ).filePath( executable ) ) );
        manager
            = std::make_unique<PluginManager>( QDir( temp.path() ).filePath( "data" ), shipped );
        REQUIRE( manager->manage( "enable", PluginId, {} ).ok() );
        auto session = std::make_shared<Session>();
        window = std::make_unique<MainWindow>( WindowSession{ session, "PluginSdkE17g", 0 } );
        window->setPluginManager( *manager, [ this ]( const CommanderRequest& request ) {
            const auto result = manager->manage( request.pluginOperation, request.pluginId,
                                                 request.pluginArguments );
            return result.ok()
                       ? commanderSuccess( {}, result.payload )
                       : commanderFailure( CommanderResultCode::ExecutionFailed, result.error );
        } );
        window->show();
        REQUIRE( waitFor( [ & ] { return toolbar() != nullptr; } ) );
    }
    ~WindowFixture()
    {
        Q_EMIT window->windowClosed();
        QCoreApplication::processEvents();
    }
    QToolBar* toolbar() const
    {
        return window->findChild<QToolBar*>(
            PluginWindowItems::toolbarObjectName( PluginId, "device" ) );
    }
    QAction* action( const QString& itemId ) const
    {
        return window->findChild<QAction*>(
            PluginWindowItems::toolbarItemObjectName( PluginId, "device", itemId ) );
    }
    QToolButton* button( const QString& itemId ) const
    {
        return window->findChild<QToolButton*>(
            PluginWindowItems::toolbarItemObjectName( PluginId, "device", itemId ) );
    }
    QToolButton* status( const QString& itemId ) const
    {
        return window->findChild<QToolButton*>( PluginWindowItems::statusObjectName( PluginId, itemId ) );
    }
    PluginWindowItems* items() const
    {
        return window->findChild<PluginWindowItems*>();
    }
    CommanderResult run( CommanderRequest request )
    {
        return window->executeCommanderRequest( request );
    }
};
} // namespace

TEST_CASE( "E17g a plugin toolbar shows its items and a click reaches the plugin",
           "[ui][workbench][E17]" )
{
    WindowFixture fixture;
    auto* bar = fixture.toolbar();
    REQUIRE( bar->windowTitle() == "Device Tools" );
    REQUIRE( bar->isMovable() );
    REQUIRE( fixture.window->toolBarArea( bar ) == Qt::TopToolBarArea );
    REQUIRE( fixture.action( "rename" )->text() == "Rename me" );
    // A drop-down opens its `toolbar` menu, filled when it opens.
    auto* mode = fixture.button( "mode" );
    REQUIRE( mode );
    REQUIRE( mode->popupMode() == QToolButton::InstantPopup );
    auto* modes = fixture.action( "mode" )->menu();
    REQUIRE( modes );
    Q_EMIT modes->aboutToShow();
    REQUIRE( modes->findChild<QAction*>( PluginMenus::entryObjectName( PluginId, "modes", "fast" ) ) );

    // A click sends ui/command with origin "toolbar" and the toolbar; the plugin answers with
    // toolbar/update, which renames the item in place.
    fixture.action( "rename" )->trigger();
    REQUIRE( waitFor( [ & ] { return fixture.action( "rename" )->text() == "Renamed"; } ) );
    const auto sent = commands( fixture.folder );
    REQUIRE( sent.size() == 1 );
    REQUIRE( sent.front().value( "origin" ) == "toolbar" );
    REQUIRE( sent.front().value( "toolbar_id" ) == "device" );
    REQUIRE( sent.front().value( "menu_id" ) == "toolbar/device" );
    REQUIRE( sent.front().value( "item_id" ) == "rename" );
    REQUIRE( sent.front().value( "location" ) == "toolbar" );

    // A check mark follows the click once the command went out.
    auto* live = fixture.action( "live" );
    REQUIRE( live->isCheckable() );
    REQUIRE_FALSE( live->isChecked() );
    live->trigger();
    REQUIRE( waitFor( [ & ] { return live->isChecked(); } ) );
    REQUIRE( waitFor( [ & ] { return commands( fixture.folder ).size() == 2; } ) );
    REQUIRE( commands( fixture.folder ).back().value( "checked" ).toBool() );

    // The toolbar item's shortcut is registered like a menu entry's.
    REQUIRE( fixture.window->findChild<QShortcut*>(
        "pluginShortcut_plugin_" + PluginId + "_toolbar_device_rename" ) );
}

TEST_CASE( "E17g status items show in the status bar and status/update changes them",
           "[ui][workbench][E17]" )
{
    WindowFixture fixture;
    auto* board = fixture.status( "board" );
    auto* count = fixture.status( "count" );
    REQUIRE( board );
    REQUIRE( count );
    REQUIRE( board->text() == "No board" );
    REQUIRE( count->text() == "0 lines" );
    REQUIRE( board->toolTip() == "Board" );
    // Never a blank button, and a tooltip is plain text, not rich text.
    auto* blank = fixture.status( "blank" );
    REQUIRE( blank );
    REQUIRE( blank->text() == "<b>not bold</b>" );
    REQUIRE( blank->toolTip() == Qt::convertFromPlainText( "<b>not bold</b>", Qt::WhiteSpaceNormal ) );
    // A click sends ui/command with origin "status"; the plugin answers with status/update.
    QTest::mouseClick( board, Qt::LeftButton );
    REQUIRE( waitFor( [ & ] { return board->text() == "Clicked"; } ) );
    REQUIRE( board->property( "ciloggTone" ) == "ok" );
    const auto sent = commands( fixture.folder );
    REQUIRE( sent.size() == 1 );
    REQUIRE( sent.front().value( "origin" ) == "status" );
    REQUIRE( sent.front().value( "menu_id" ) == "status/items" );
    REQUIRE( sent.front().value( "item_id" ) == "board" );
    // A status item without a target does nothing when clicked.
    QTest::mouseClick( count, Qt::LeftButton );
    QTest::qWait( 100 );
    REQUIRE( commands( fixture.folder ).size() == 1 );

    // The advanced tooltip comes from the plugin's tooltip/resolve.
    QString source;
    QJsonObject tooltip;
    fixture.items()->resolveStatusTooltip( PluginId, "board",
                                           [ & ]( const QString& from, const QJsonObject& answer, qint64 ) {
                                               source = from;
                                               tooltip = answer;
                                           } );
    REQUIRE( waitFor( [ & ] { return !source.isEmpty(); } ) );
    REQUIRE( source == "plugin" );
    REQUIRE( tooltip.value( "title" ) == "Title <b>bold</b>" );
}

TEST_CASE( "E17g get_plugin_menus and trigger_plugin_menu reach toolbars and status items",
           "[ui][workbench][E17]" )
{
    WindowFixture fixture;
    CommanderRequest list;
    list.action = CommanderAction::GetPluginMenus;
    list.pluginArguments = { { "location", "toolbar" } };
    auto result = fixture.run( list );
    REQUIRE( result.ok() );
    QVariantMap rename;
    QVariantMap fast;
    for ( const auto& value : result.payload.value( "entries" ).toList() ) {
        const auto entry = value.toMap();
        if ( entry.value( "itemId" ) == "rename" ) {
            rename = entry;
        }
        if ( entry.value( "itemId" ) == "fast" ) {
            fast = entry;
        }
    }
    REQUIRE( rename.value( "menuId" ) == "toolbar/device" );
    REQUIRE( rename.value( "toolbarId" ) == "device" );
    REQUIRE( rename.value( "text" ) == "Rename me" );
    REQUIRE( rename.value( "shown" ).toBool() );
    REQUIRE( fast.value( "menuId" ) == "modes" ); // the drop-down menu's entries are listed too

    list.pluginArguments = { { "location", "status" } };
    result = fixture.run( list );
    REQUIRE( result.ok() );
    REQUIRE( result.payload.value( "entries" ).toList().size() == 3 );

    CommanderRequest trigger;
    trigger.action = CommanderAction::TriggerPluginMenu;
    trigger.pluginId = PluginId;
    trigger.pluginArguments = { { "menuId", "toolbar/device" }, { "itemId", "rename" } };
    REQUIRE( fixture.run( trigger ).ok() );
    REQUIRE( waitFor( [ & ] { return commands( fixture.folder ).size() == 1; } ) );
    REQUIRE( commands( fixture.folder ).front().value( "origin" ) == "toolbar" );
    trigger.pluginArguments = { { "menuId", "status/items" }, { "itemId", "count" } };
    const auto label = fixture.run( trigger );
    REQUIRE_FALSE( label.ok() );
    REQUIRE( label.message.contains( "does nothing" ) );
    // `board` declares enabled: false, which status items ignore.
    trigger.pluginArguments = { { "menuId", "status/items" }, { "itemId", "board" } };
    REQUIRE( fixture.run( trigger ).ok() );
    REQUIRE( waitFor( [ & ] { return commands( fixture.folder ).size() == 2; } ) );
    REQUIRE( commands( fixture.folder ).back().value( "origin" ) == "status" );
    trigger.pluginArguments = { { "menuId", "toolbar/device" }, { "itemId", "mode" } };
    REQUIRE_FALSE( fixture.run( trigger ).ok() );
}

TEST_CASE( "E17g hidden locations remove toolbars and status items; the toolbar place is kept",
           "[ui][workbench][E17]" )
{
    WindowFixture fixture;
    fixture.window->addToolBar( Qt::BottomToolBarArea, fixture.toolbar() );
    fixture.items()->saveToolbars();
    REQUIRE( fixture.manager->keptViewState( PluginId, "toolbar/device" ).value( "area" ).toInt()
             == Qt::BottomToolBarArea );

    REQUIRE( fixture.manager
                 ->manage( "menus", PluginId,
                           { { "hidden_locations", QVariantList{ "toolbar", "status" } } } )
                 .ok() );
    REQUIRE( waitFor( [ & ] { return fixture.toolbar() == nullptr && fixture.status( "board" ) == nullptr; } ) );

    REQUIRE( fixture.manager->manage( "menus", PluginId, { { "hidden_locations", QVariantList{} } } )
                 .ok() );
    REQUIRE( waitFor( [ & ] { return fixture.toolbar() != nullptr && fixture.status( "board" ) != nullptr; } ) );
    REQUIRE( fixture.window->toolBarArea( fixture.toolbar() ) == Qt::BottomToolBarArea );

    // A toolbar removed without an earlier save keeps the place it had when it went away.
    fixture.window->addToolBar( Qt::LeftToolBarArea, fixture.toolbar() );
    REQUIRE( fixture.manager->manage( "menus", PluginId, { { "hidden_locations", QVariantList{ "toolbar" } } } )
                 .ok() );
    REQUIRE( waitFor( [ & ] { return fixture.toolbar() == nullptr; } ) );
    REQUIRE( fixture.manager->manage( "menus", PluginId, { { "hidden_locations", QVariantList{} } } )
                 .ok() );
    REQUIRE( waitFor( [ & ] { return fixture.toolbar() != nullptr; } ) );
    REQUIRE( fixture.window->toolBarArea( fixture.toolbar() ) == Qt::LeftToolBarArea );
}

TEST_CASE( "E17g a reinstall that changes only a toolbar shortcut rebinds it", "[ui][workbench][E17]" )
{
    PluginMenuRegistry::instance().forgetPlugin( PluginId );
    QTemporaryDir temp;
    const auto source = QDir( temp.path() ).filePath( "source/" + PluginId );
    REQUIRE( QDir().mkpath( source ) );
    const auto executable = QFileInfo( QString::fromUtf8( PLUGIN_FIXTURE_PATH ) ).fileName();
    REQUIRE( QFile::copy( QString::fromUtf8( PLUGIN_FIXTURE_PATH ),
                          QDir( source ).filePath( executable ) ) );
    const auto writeManifest = [ & ]( const QString& shortcut ) {
        auto manifest = e17gManifest( executable );
        auto toolbars = manifest.value( "toolbars" ).toArray();
        auto toolbar = toolbars.first().toObject();
        auto items = toolbar.value( "items" ).toArray();
        auto rename = items.first().toObject();
        rename.insert( "shortcut", shortcut );
        items.replace( 0, rename );
        toolbar.insert( "items", items );
        toolbars.replace( 0, toolbar );
        manifest.insert( "toolbars", toolbars );
        QFile file( QDir( source ).filePath( "plugin.json" ) );
        return file.open( QIODevice::WriteOnly ) && file.write( QJsonDocument( manifest ).toJson() ) > 0;
    };
    const auto shipped = QDir( temp.path() ).filePath( "shipped" );
    REQUIRE( QDir().mkpath( shipped ) );
    PluginManager manager( QDir( temp.path() ).filePath( "data" ), shipped );
    const auto install = [ & ] {
        const auto started = manager.manage( "install", PluginId, { { "path", source } } );
        REQUIRE( started.ok() );
        const auto job = started.payload.value( "jobId" ).toString();
        REQUIRE( waitFor( [ & ] { return manager.job( job ).payload.value( "state" ) == "completed"; },
                          10000 ) );
    };
    REQUIRE( writeManifest( "Ctrl+Alt+Shift+F9" ) );
    install();
    REQUIRE( manager.manage( "enable", PluginId, {} ).ok() );

    auto session = std::make_shared<Session>();
    MainWindow window( WindowSession{ session, "PluginSdkE17gReinstall", 0 } );
    window.setPluginManager( manager, []( const CommanderRequest& ) { return CommanderResult{}; } );
    window.show();
    const auto shortcut = [ & ] {
        return window.findChild<QShortcut*>( "pluginShortcut_plugin_" + PluginId
                                             + "_toolbar_device_rename" );
    };
    REQUIRE( waitFor( [ & ] {
        return shortcut() && shortcut()->key() == QKeySequence( "Ctrl+Alt+Shift+F9" );
    } ) );

    // The same version again with only the toolbar shortcut changed: the window binds the new
    // key and drops the old one.
    REQUIRE( writeManifest( "Ctrl+Alt+Shift+F10" ) );
    install();
    REQUIRE( waitFor( [ & ] {
        return shortcut() && shortcut()->key() == QKeySequence( "Ctrl+Alt+Shift+F10" );
    } ) );
    Q_EMIT window.windowClosed();
    QCoreApplication::processEvents();
}
