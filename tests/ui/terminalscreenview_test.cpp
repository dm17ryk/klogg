// Copyright (C) 2026 CILogg contributors
// SPDX-License-Identifier: GPL-3.0-or-later
// UT02a: the same-window read-only terminal and its shared Commander route.
#include <catch2/catch.hpp>

#include <QAbstractScrollArea>
#include <QAction>
#include <QFile>
#include <QScrollBar>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>

#include "test_utils.h"

#include "../serial_owner_fixture.h"
#include "../streamsession_testaccess.h"
#include "crawlerwidget.h"
#include "mainwindow.h"
#include "session.h"
#include "sessioninfo.h"
#include "tabbedcrawlerwidget.h"

#if defined( KLOGG_SHARED_SERIAL_WRITER ) && defined( KLOGG_ENABLE_TERMINAL )
#include "terminalscreenview.h"
#endif

namespace {
struct TerminalWindowFixture {
    QTemporaryDir directory;
    std::shared_ptr<Session> appSession = std::make_shared<Session>();
    WindowSession windowSession{ appSession, "TerminalUT02a", 0 };
    std::vector<SessionInfo::OpenFile> savedFiles
        = SessionInfo::getSynced().openFiles( "TerminalUT02a" );
    MainWindow window{ windowSession };
    TabbedCrawlerWidget* tabs = nullptr;
    QString path;
    QString tabId;

    TerminalWindowFixture()
    {
        REQUIRE( directory.isValid() );
        window.show();
        tabs = window.findChild<TabbedCrawlerWidget*>();
        REQUIRE( tabs != nullptr );
        path = directory.filePath( QStringLiteral( "capture.log" ) );
        QFile file( path );
        REQUIRE( file.open( QIODevice::WriteOnly ) );
        REQUIRE( file.write( "log history line\n" ) > 0 );
        file.close();
        CommanderRequest open;
        open.action = CommanderAction::OpenFile;
        open.filePath = path;
        REQUIRE( window.executeCommanderRequest( open ).ok() );
        REQUIRE( waitUiState(
            [ & ] { return tabs->count() == 1 && window.isStartupReadyForDisplay(); } ) );
        tabId = tabs->tabIdAt( 0 );
    }
    ~TerminalWindowFixture()
    {
        SessionInfo::getSynced().setOpenFiles( "TerminalUT02a", savedFiles );
        SessionInfo::getSynced().save();
    }
    CommanderResult run( CommanderAction action, CommanderTerminalFields fields = {},
                         std::optional<bool> enabled = {} )
    {
        CommanderRequest request;
        request.action = action;
        request.tabId = tabId;
        request.terminal = std::move( fields );
        request.enabled = enabled;
        // No origin: an automation request, like the CLI, MCP and Python.
        return window.executeCommanderRequest( request );
    }
    CrawlerWidget* crawler() const
    {
        return qobject_cast<CrawlerWidget*>( tabs->widget( 0 ) );
    }
};

QString reasonOf( const CommanderResult& result )
{
    return result.payload.value( QStringLiteral( "reason" ) ).toString();
}
} // namespace

TEST_CASE( "A file tab has no terminal and says why", "[ui][terminal][UT02a]" )
{
    TerminalWindowFixture fixture;
    const auto state = fixture.run( CommanderAction::GetTerminalState );
    REQUIRE_FALSE( state.ok() );
#if defined( KLOGG_ENABLE_TERMINAL )
    CHECK( reasonOf( state ) == QStringLiteral( "not_a_session" ) );
#else
    // Without the feature every terminal command reports it, in the same envelope.
    CHECK( reasonOf( state ) == QStringLiteral( "feature_disabled" ) );
    CHECK( fixture.window.findChild<QAction*>( "terminalPresentationSelector" ) == nullptr );
#endif
    CommanderRequest unknownTab;
    unknownTab.action = CommanderAction::GetTerminalScreen;
    unknownTab.tabId = QStringLiteral( "no-such-tab" );
    const auto missing = fixture.window.executeCommanderRequest( unknownTab );
    REQUIRE_FALSE( missing.ok() );
    CHECK_FALSE( reasonOf( missing ).isEmpty() );
}

#if defined( KLOGG_SHARED_SERIAL_WRITER ) && defined( KLOGG_ENABLE_TERMINAL )
namespace {
struct LiveTerminalFixture : TerminalWindowFixture {
    std::shared_ptr<cilogg_test::PortState> port = std::make_shared<cilogg_test::PortState>();
    std::unique_ptr<StreamSourceRegistry> registry = StreamSourceRegistryTestAccess::isolated();
    std::shared_ptr<StreamSession> session;

    LiveTerminalFixture()
    {
        SerialCaptureSettings settings;
        settings.portName = QStringLiteral( "TEST_TERMINAL" );
        settings.filePath = path;
        session = std::make_shared<StreamSession>( settings );
        StreamSessionTestAccess::setOwnerFixture( *session, *registry,
                                                  cilogg_test::fakePortWorkers( port ) );
        session->start();
        REQUIRE( QTest::qWaitFor( [ & ] { return session->isConnectionOpen(); }, 5000 ) );
        tabs->setStreamSessionForPath( path, session );
        // The app learns about a session when it connects; this injected one is picked up when
        // its tab is selected, as a user would: open another tab, then come back.
        const auto other = directory.filePath( QStringLiteral( "other.log" ) );
        QFile otherFile( other );
        REQUIRE( otherFile.open( QIODevice::WriteOnly ) );
        REQUIRE( otherFile.write( "another file\n" ) > 0 );
        otherFile.close();
        CommanderRequest openOther;
        openOther.action = CommanderAction::OpenFile;
        openOther.filePath = other;
        REQUIRE( window.executeCommanderRequest( openOther ).ok() );
        REQUIRE( waitUiState( [ & ] { return tabs->count() == 2; } ) );
        CommanderRequest focus;
        focus.action = CommanderAction::FocusTab;
        focus.tabId = tabId;
        REQUIRE( window.executeCommanderRequest( focus ).ok() );
    }
    ~LiveTerminalFixture()
    {
        session->closeConnection();
        // Best effort: a failing test still tears the session down.
        static_cast<void>( QTest::qWaitFor(
            [ & ] { return StreamSessionTestAccess::stopped( *session ); }, 5000 ) );
        tabs->clearStreamSessionForPath( path );
    }
    CommanderTerminalFields epoch() const
    {
        CommanderTerminalFields fields;
        fields.endpointId = session->terminalEpoch().endpointId;
        fields.connectionGeneration = session->terminalEpoch().generation;
        return fields;
    }
    TerminalScreenView* view() const
    {
        return qobject_cast<TerminalScreenView*>( crawler()->terminalView() );
    }
};
} // namespace

TEST_CASE( "The GUI shows a read-only terminal in the session's own tab", "[ui][terminal][UT02a]" )
{
    LiveTerminalFixture fixture;
    auto* selector = fixture.window.findChild<QAction*>( "terminalPresentationSelector" );
    auto* permission = fixture.window.findChild<QAction*>( "terminalAutomationPermission" );
    REQUIRE( selector != nullptr );
    REQUIRE( permission != nullptr );
    CHECK_FALSE( selector->icon().isNull() );
    CHECK_FALSE( selector->toolTip().isEmpty() );
    REQUIRE( waitUiState( [ & ] { return selector->isEnabled(); } ) );
    CHECK_FALSE( permission->isChecked() );

    selector->trigger();
    REQUIRE( waitUiState( [ & ] { return fixture.view() != nullptr; } ) );
    CHECK( fixture.view()->objectName() == QStringLiteral( "terminalScreenView" ) );
    CHECK( fixture.view()->accessibleName() == QStringLiteral( "Terminal screen" ) );
    auto* status = fixture.view()->findChild<QWidget*>( "terminalInspectionStatus" );
    REQUIRE( status != nullptr );
    CHECK( status->accessibleName() == QStringLiteral( "Terminal inspection status" ) );
    CHECK_FALSE( fixture.crawler()->findChild<QWidget*>( "logMainView" )->isVisible() );

    cilogg_test::receiveOnWorker( *fixture.session, "boot ok\r\nlogin: \x1b[6n" );
    REQUIRE( waitUiState( [ & ] {
        return fixture.view()->rowText( 1 ).startsWith( QStringLiteral( "login: " ) );
    } ) );
    CHECK( fixture.view()->rowText( 0 ).startsWith( QStringLiteral( "boot ok" ) ) );
    CHECK( fixture.view()->statusText().contains( QStringLiteral( "Read-only" ) ) );
    // The cursor query was not answered.
    CHECK( fixture.port->calls.load() == 0 );

    // The GUI screen and the shared route agree.
    const auto page = fixture.run( CommanderAction::GetTerminalScreen, [ & ] {
        CommanderTerminalFields fields;
        fields.cellCount = 80;
        return fields;
    }() );
    REQUIRE( page.ok() );
    QString text;
    for ( const auto& cell : page.payload.value( "cells" ).toList() )
        text += cell.toMap().value( "text" ).toString();
    CHECK( text == fixture.view()->rowText( 0 ) );

    // Back to the log: same tab, history intact.
    selector->trigger();
    REQUIRE( waitUiState( [ & ] { return fixture.view() == nullptr; } ) );
    CHECK( fixture.crawler()->findChild<QWidget*>( "logMainView" )->isVisible() );
}

TEST_CASE( "The terminal takes the log view's slot and gives it back after a close",
           "[ui][terminal][UT02a]" )
{
    LiveTerminalFixture fixture;
    auto* selector = fixture.window.findChild<QAction*>( "terminalPresentationSelector" );
    REQUIRE( selector != nullptr );
    REQUIRE( waitUiState( [ & ] { return selector->isEnabled(); } ) );
    auto* crawler = fixture.crawler();
    auto* logView = crawler->findChild<QWidget*>( "logMainView" );
    REQUIRE( logView != nullptr );
    const int children = crawler->count();
    const int logSlot = crawler->indexOf( logView );
    REQUIRE( logSlot >= 0 );

    selector->trigger();
    REQUIRE( waitUiState( [ & ] { return fixture.view() != nullptr; } ) );
    // No extra splitter child: saved splitter sizes keep their meaning.
    CHECK( crawler->count() == children );
    CHECK( crawler->indexOf( fixture.view() ) == logSlot );
    CHECK( crawler->sizes().size() == children );

    // The connection closes: the screen stays as history, and the user can still go back.
    fixture.session->closeConnection();
    REQUIRE( waitUiState( [ & ] { return !fixture.session->isConnectionOpen(); } ) );
    REQUIRE( selector->isEnabled() );
    selector->trigger();
    REQUIRE( waitUiState( [ & ] { return fixture.view() == nullptr; } ) );
    CHECK_FALSE( selector->isChecked() );
    CHECK( crawler->count() == children );
    CHECK( crawler->indexOf( logView ) == logSlot );
    CHECK( logView->isVisible() );
    // Automation gets no such shortcut: without an identity (and the permission) it is refused.
    CommanderTerminalFields log;
    log.mode = QStringLiteral( "log" );
    const auto blind = fixture.run( CommanderAction::SetTerminalMode, log );
    CHECK_FALSE( blind.ok() );
    CHECK( reasonOf( blind ) == QStringLiteral( "invalid_request" ) );
}

TEST_CASE( "Automation changes the display only with the runtime permission",
           "[ui][terminal][UT02a]" )
{
    LiveTerminalFixture fixture;
    auto inspect = fixture.epoch();
    inspect.mode = QStringLiteral( "inspect" );

    // Denied by default, with the state in the same envelope as every terminal failure.
    const auto denied = fixture.run( CommanderAction::SetTerminalMode, inspect );
    REQUIRE_FALSE( denied.ok() );
    CHECK( reasonOf( denied ) == QStringLiteral( "permission_denied" ) );
    CHECK( denied.payload.value( "state" ).toMap().value( "mode" ) == QStringLiteral( "log" ) );

    // Typing modes are not read-only aliases.
    auto typing = fixture.epoch();
    typing.mode = QStringLiteral( "character" );
    CHECK( reasonOf( fixture.run( CommanderAction::SetTerminalMode, typing ) )
           == QStringLiteral( "unsupported_mode" ) );

    // A stale identity is refused even for the permission.
    auto stale = fixture.epoch();
    *stale.connectionGeneration += 1;
    CHECK( reasonOf( fixture.run( CommanderAction::SetTerminalAutomationPermission, stale, true ) )
           == QStringLiteral( "stale_generation" ) );
    CHECK( reasonOf( fixture.run( CommanderAction::SetTerminalAutomationPermission, {}, true ) )
           == QStringLiteral( "invalid_request" ) );

    REQUIRE( fixture.run( CommanderAction::SetTerminalAutomationPermission, fixture.epoch(), true )
                 .ok() );
    const auto shown = fixture.run( CommanderAction::SetTerminalMode, inspect );
    REQUIRE( shown.ok() );
    CHECK( shown.payload.value( "mode" ) == QStringLiteral( "inspect" ) );
    CHECK( shown.payload.value( "automationPermitted" ).toBool() );
    // The GUI follows the automation change in the same tab.
    REQUIRE( waitUiState( [ & ] { return fixture.view() != nullptr; } ) );

    auto size = fixture.epoch();
    size.columns = 40;
    size.rows = 10;
    REQUIRE( fixture.run( CommanderAction::ResizeTerminal, size ).ok() );
    REQUIRE( waitUiState( [ & ] {
        const auto state = fixture.run( CommanderAction::GetTerminalState );
        return state.payload.value( "attachment" ).toMap().value( "lifecycle" )
               == QStringLiteral( "attached" );
    } ) );
    const auto state = fixture.run( CommanderAction::GetTerminalState ).payload;
    CHECK( state.value( "attachment" ).toMap().value( "columns" ).toInt() == 40 );
    CHECK( state.value( "inputEnabled" ).toBool() == false );

    // Paging is revision-bound: continuing after the screen changed is stale.
    cilogg_test::receiveOnWorker( *fixture.session, "first" );
    REQUIRE( waitUiState( [ & ] { return fixture.view()->rowText( 0 ).startsWith( "first" ); } ) );
    CommanderTerminalFields firstPage;
    firstPage.cellCount = 40;
    const auto page = fixture.run( CommanderAction::GetTerminalScreen, firstPage );
    REQUIRE( page.ok() );
    CHECK( page.payload.value( "nextCell" ).toInt() == 40 );
    CommanderTerminalFields next;
    next.firstCell = 40;
    next.cellCount = 40;
    next.attachmentId = page.payload.value( "attachmentId" ).toString();
    next.connectionGeneration
        = page.payload.value( "connectionGeneration" ).toString().toULongLong();
    next.revision = page.payload.value( "revision" ).toString().toULongLong();
    REQUIRE( fixture.run( CommanderAction::GetTerminalScreen, next ).ok() );
    cilogg_test::receiveOnWorker( *fixture.session, "!" );
    REQUIRE( waitUiState( [ & ] { return fixture.view()->rowText( 0 ).startsWith( "first!" ); } ) );
    CHECK( reasonOf( fixture.run( CommanderAction::GetTerminalScreen, next ) )
           == QStringLiteral( "stale_revision" ) );
    auto otherAttachment = next;
    otherAttachment.attachmentId = QStringLiteral( "someone-else" );
    CHECK( reasonOf( fixture.run( CommanderAction::GetTerminalScreen, otherAttachment ) )
           == QStringLiteral( "stale_generation" ) );
    // A continuation must name a real revision; revision 0 would skip the staleness check.
    auto zero = next;
    zero.revision = 0;
    CHECK( reasonOf( fixture.run( CommanderAction::GetTerminalScreen, zero ) )
           == QStringLiteral( "invalid_request" ) );
    CommanderTerminalFields tooMany;
    tooMany.cellCount = 16385;
    CHECK_FALSE( fixture.run( CommanderAction::GetTerminalScreen, tooMany ).ok() );

    // Automation cannot switch back to the log without the identity either.
    CommanderTerminalFields blindLog;
    blindLog.mode = QStringLiteral( "log" );
    CHECK( reasonOf( fixture.run( CommanderAction::SetTerminalMode, blindLog ) )
           == QStringLiteral( "invalid_request" ) );
    // Back to the log (with identity and permission) revokes the permission with the attachment.
    auto log = fixture.epoch();
    log.mode = QStringLiteral( "log" );
    REQUIRE( fixture.run( CommanderAction::SetTerminalMode, log ).ok() );
    REQUIRE( waitUiState( [ & ] { return fixture.view() == nullptr; } ) );
    CHECK_FALSE( fixture.run( CommanderAction::GetTerminalState )
                     .payload.value( "automationPermitted" )
                     .toBool() );
    CHECK( reasonOf( fixture.run( CommanderAction::SetTerminalMode, inspect ) )
           == QStringLiteral( "permission_denied" ) );
    // No terminal operation ever wrote to the device.
    CHECK( fixture.port->calls.load() == 0 );
}

TEST_CASE( "Removing a closed session from its tab gives the log back", "[ui][terminal][UT02a]" )
{
    LiveTerminalFixture fixture;
    auto* selector = fixture.window.findChild<QAction*>( "terminalPresentationSelector" );
    REQUIRE( selector != nullptr );
    REQUIRE( waitUiState( [ & ] { return selector->isEnabled(); } ) );
    selector->trigger();
    REQUIRE( waitUiState( [ & ] { return fixture.view() != nullptr; } ) );
    fixture.session->closeConnection();
    REQUIRE( waitUiState( [ & ] { return !fixture.session->isConnectionOpen(); } ) );
    // Close COM connection on the closed session removes it from the tab (the production
    // route, as stop_comm and a connection that ends without pausing do).
    Q_EMIT fixture.tabs->closeStreamConnectionRequested( 0 );
    REQUIRE( waitUiState( [ & ] { return fixture.view() == nullptr; } ) );
    auto* logView = fixture.crawler()->findChild<QWidget*>( "logMainView" );
    REQUIRE( logView != nullptr );
    CHECK( logView->isVisible() );
    CHECK_FALSE( selector->isEnabled() );
    CHECK_FALSE( selector->isChecked() );
}

TEST_CASE( "A screen larger than its pane can be scrolled to every cell", "[ui][terminal][UT02a]" )
{
    LiveTerminalFixture fixture;
    REQUIRE( fixture.run( CommanderAction::SetTerminalAutomationPermission, fixture.epoch(), true )
                 .ok() );
    auto inspect = fixture.epoch();
    inspect.mode = QStringLiteral( "inspect" );
    REQUIRE( fixture.run( CommanderAction::SetTerminalMode, inspect ).ok() );
    REQUIRE( waitUiState( [ & ] { return fixture.view() != nullptr; } ) );
    // The largest screen is wider and taller than any pane.
    auto size = fixture.epoch();
    size.columns = 1000;
    size.rows = 500;
    REQUIRE( fixture.run( CommanderAction::ResizeTerminal, size ).ok() );
    auto* scroll = fixture.view()->findChild<QAbstractScrollArea*>( "terminalScreenScroll" );
    REQUIRE( scroll != nullptr );
    REQUIRE( waitUiState( [ & ] {
        return scroll->horizontalScrollBar()->maximum() > 0
               && scroll->verticalScrollBar()->maximum() > 0;
    } ) );
    // The last cell is inside the scrolled content.
    auto* canvas = fixture.view()->findChild<QWidget*>( "terminalScreenCanvas" );
    REQUIRE( canvas != nullptr );
    CHECK( canvas->width() >= scroll->viewport()->width() + scroll->horizontalScrollBar()->maximum() );
    CHECK( canvas->height() >= scroll->viewport()->height() + scroll->verticalScrollBar()->maximum() );
    CHECK( canvas->minimumWidth() >= 1000 );
    CHECK( canvas->minimumHeight() >= 500 );
}

TEST_CASE( "The permission control follows automation changes in log mode",
           "[ui][terminal][UT02a]" )
{
    LiveTerminalFixture fixture;
    auto* permission = fixture.window.findChild<QAction*>( "terminalAutomationPermission" );
    REQUIRE( permission != nullptr );
    REQUIRE( waitUiState( [ & ] { return permission->isEnabled(); } ) );
    REQUIRE_FALSE( permission->isChecked() );
    REQUIRE( fixture.run( CommanderAction::SetTerminalAutomationPermission, fixture.epoch(), true )
                 .ok() );
    CHECK( permission->isChecked() );
    REQUIRE( fixture.run( CommanderAction::SetTerminalAutomationPermission, fixture.epoch(), false )
                 .ok() );
    CHECK_FALSE( permission->isChecked() );
    // Leaving the terminal through automation revokes the grant; the control shows that too.
    REQUIRE( fixture.run( CommanderAction::SetTerminalAutomationPermission, fixture.epoch(), true )
                 .ok() );
    auto inspect = fixture.epoch();
    inspect.mode = QStringLiteral( "inspect" );
    REQUIRE( fixture.run( CommanderAction::SetTerminalMode, inspect ).ok() );
    auto log = fixture.epoch();
    log.mode = QStringLiteral( "log" );
    REQUIRE( fixture.run( CommanderAction::SetTerminalMode, log ).ok() );
    CHECK_FALSE( permission->isChecked() );
}
#endif
