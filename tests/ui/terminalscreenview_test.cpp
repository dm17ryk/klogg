// Copyright (C) 2026 CILogg contributors
// SPDX-License-Identifier: GPL-3.0-or-later
// UT02a: the same-window read-only terminal and its shared Commander route.
#include <catch2/catch.hpp>

#include <QAbstractScrollArea>
#include <QAction>
#include <QApplication>
#include <QClipboard>
#include <QFile>
#include <QInputMethodEvent>
#include <QLineEdit>
#include <QMenu>
#include <QMenuBar>
#include <QPointer>
#include <QScrollBar>
#include <QToolButton>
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

// --- UT03a: typing into the same viewport ---
namespace {
QT_WARNING_PUSH
QT_WARNING_DISABLE_DEPRECATED
// Keys and shortcuts resolve against the active window, as on a desktop.
void activateForKeys( QWidget* window )
{
    window->activateWindow();
    QApplication::setActiveWindow( window );
}
QT_WARNING_POP

struct InputTerminalFixture : LiveTerminalFixture {
    QAction* inspect = nullptr;
    QAction* arm = nullptr;
    QAction* permission = nullptr;

    InputTerminalFixture()
    {
        // Real-clock writes must not outlive the 1 s production deadline on a stalled runner.
        StreamSessionTestAccess::writeBudget( *session, std::chrono::seconds( 60 ) );
        activateForKeys( &window );
        inspect = window.findChild<QAction*>( "terminalPresentationSelector" );
        arm = window.findChild<QAction*>( "terminalInputArmed" );
        permission = window.findChild<QAction*>( "terminalInputPermission" );
        REQUIRE( inspect != nullptr );
        REQUIRE( arm != nullptr );
        REQUIRE( permission != nullptr );
        REQUIRE( waitUiState( [ & ] { return inspect->isEnabled(); } ) );
        // Arming needs an attached screen.
        CHECK_FALSE( arm->isEnabled() );
        inspect->trigger();
        REQUIRE( waitUiState( [ & ] { return view() != nullptr && arm->isEnabled(); } ) );
    }
    QVariantMap state()
    {
        return run( CommanderAction::GetTerminalState ).payload;
    }
    QString inputState()
    {
        return state().value( QStringLiteral( "inputState" ) ).toString();
    }
    QByteArray sent()
    {
        std::lock_guard<std::mutex> lock( port->mutex );
        return port->sent;
    }
    // Where a focus change went: the widget, its visibility and its parents (two tabs both have
    // a logMainView).
    static std::string describe( const QWidget* widget )
    {
        if ( widget == nullptr )
            return "<none>";
        std::string text = widget->objectName().toStdString()
                           + ( widget->isVisible() ? "(visible)" : "(hidden)" );
        for ( auto* parent = widget->parentWidget(); parent != nullptr;
              parent = parent->parentWidget() )
            if ( !parent->objectName().isEmpty() )
                text += "<" + parent->objectName().toStdString();
        return text;
    }
    void armInput()
    {
        REQUIRE( arm->isEnabled() );
        std::vector<std::string> changes;
        const auto watch = QObject::connect(
            qApp, &QApplication::focusChanged, [ & ]( QWidget* from, QWidget* to ) {
                changes.push_back( describe( from ) + " -> " + describe( to ) );
            } );
        arm->trigger();
        const bool armed = waitUiState( [ & ] {
            return inputState() == QStringLiteral( "armed" ) && arm->isChecked()
                   && QApplication::focusWidget() == view();
        } );
        QObject::disconnect( watch );
        std::string history;
        for ( const auto& change : changes )
            history += "\n  " + change;
        INFO( "focus changes while arming:" << history << "\n  focus now: "
                                            << describe( QApplication::focusWidget() ) );
        const auto now = state();
        const auto* focus = QApplication::focusWidget();
        INFO( "inputState=" << now.value( "inputState" ).toString().toStdString()
                            << " lastInputRefusal="
                            << now.value( "lastInputRefusal" ).toString().toStdString()
                            << " checked=" << arm->isChecked() << " focus="
                            << ( focus != nullptr ? focus->objectName().toStdString()
                                                  : std::string( "<none>" ) )
                            << " activeWindow=" << ( QApplication::activeWindow() == &window )
                            << " viewPolicy=" << static_cast<int>( view()->focusPolicy() ) );
        REQUIRE( armed );
    }
    // Keys go where a desktop sends them: the focused widget, through shortcut resolution.
    QWidget* focused()
    {
        auto* widget = QApplication::focusWidget();
        REQUIRE( widget != nullptr );
        return widget;
    }
    void type( const QString& text )
    {
        QTest::keyClicks( focused(), text );
    }
    void press( Qt::Key key, Qt::KeyboardModifiers modifiers = Qt::NoModifier )
    {
        QTest::keyClick( focused(), key, modifiers );
    }
    bool sentBecomes( const QByteArray& expected )
    {
        return waitUiState( [ & ] { return sent() == expected; } );
    }
};
} // namespace

TEST_CASE( "Generic UI automation cannot arm or type", "[ui][terminal][UT03a]" )
{
    InputTerminalFixture fixture;
    const auto run = [ & ]( CommanderAction action, const QString& object,
                            const QString& keys = {}, const QVariantMap& payload = {} ) {
        CommanderRequest request;
        request.action = action;
        request.objectName = object;
        request.searchText = keys;
        request.definitionPayload = payload;
        return fixture.window.executeCommanderRequest( request );
    };
    // The user's grants and the arm switch belong to the person at the desk.
    CHECK_FALSE( run( CommanderAction::InvokeAction, QStringLiteral( "terminalInputArmed" ) ).ok() );
    CHECK_FALSE(
        run( CommanderAction::InvokeAction, QStringLiteral( "terminalInputPermission" ) ).ok() );
    CHECK_FALSE(
        run( CommanderAction::ActivateUi, QStringLiteral( "terminalInputPermission" ) ).ok() );
    CHECK_FALSE( run( CommanderAction::ActivateUi, QStringLiteral( "terminalInputArmedButton" ),
                      {}, { { QStringLiteral( "event" ), QStringLiteral( "click" ) } } )
                     .ok() );
    CHECK_FALSE( run( CommanderAction::SetUi, QStringLiteral( "terminalInputArmed" ), {},
                      { { QStringLiteral( "checked" ), true } } )
                     .ok() );
    // Nor through the rows of the View menu that shows them.
    QMenu* viewMenu = nullptr;
    for ( auto* menu : fixture.window.menuBar()->findChildren<QMenu*>() )
        if ( menu->actions().contains( fixture.arm ) )
            viewMenu = menu;
    REQUIRE( viewMenu != nullptr );
    viewMenu->popup( fixture.window.mapToGlobal( QPoint( 0, 0 ) ) );
    REQUIRE( waitUiState( [ & ] { return viewMenu->isVisible(); } ) );
    for ( auto* action : { fixture.arm, fixture.permission } ) {
        const auto row = viewMenu->actionGeometry( action ).center();
        CHECK_FALSE( run( CommanderAction::ActivateUi, viewMenu->objectName(), {},
                          { { QStringLiteral( "event" ), QStringLiteral( "click" ) },
                            { QStringLiteral( "x" ), row.x() },
                            { QStringLiteral( "y" ), row.y() } } )
                         .ok() );
    }
    viewMenu->hide();
    // The offscreen platform leaves the closed popup as the active window.
    activateForKeys( &fixture.window );
    QTest::qWait( 100 );
    CHECK( fixture.inputState() == QStringLiteral( "disarmed" ) );
    CHECK_FALSE( fixture.state().value( QStringLiteral( "inputPermitted" ) ).toBool() );

    // Once the user arms the screen, synthetic keys still do not reach the device.
    fixture.armInput();
    CHECK_FALSE(
        run( CommanderAction::ActivateUi, QStringLiteral( "terminalScreenView" ), "Ctrl+C" ).ok() );
    CHECK_FALSE(
        run( CommanderAction::ActivateUi, QStringLiteral( "terminalScreenView" ), "Return" ).ok() );
    QTest::qWait( 100 );
    CHECK( fixture.port->calls.load() == 0 );
    CHECK( fixture.inputState() == QStringLiteral( "armed" ) );
}

TEST_CASE( "Main viewport types to selected endpoint", "[ui][terminal][UT03a]" )
{
    InputTerminalFixture fixture;
    CHECK( fixture.arm->text() == QStringLiteral( "Type into device" ) );
    CHECK_FALSE( fixture.arm->icon().isNull() );
    CHECK( fixture.arm->icon().cacheKey() != fixture.inspect->icon().cacheKey() );
    CHECK( fixture.arm->shortcut().isEmpty() );
    CHECK( fixture.arm->isCheckable() );
    CHECK( fixture.permission->text() == QStringLiteral( "Allow automation to type" ) );
    CHECK( fixture.permission->isCheckable() );
    // On the terminal status line and in View.
    auto* button = fixture.view()->findChild<QToolButton*>( "terminalInputArmedButton" );
    REQUIRE( button != nullptr );
    CHECK( button->defaultAction() == fixture.arm );
    CHECK( button->accessibleName() == QStringLiteral( "Type into device" ) );
    bool inViewMenu = false;
    for ( auto* menu : fixture.window.menuBar()->findChildren<QMenu*>() )
        inViewMenu = inViewMenu
                     || ( menu->actions().contains( fixture.arm )
                          && menu->actions().contains( fixture.permission ) );
    CHECK( inViewMenu );
    // Unarmed, the viewport takes no keys.
    CHECK( fixture.view()->focusPolicy() == Qt::NoFocus );
    CHECK_FALSE( fixture.view()->property( "inputArmed" ).toBool() );

    fixture.armInput();
    CHECK( fixture.view()->property( "inputArmed" ).toBool() );
    REQUIRE( waitUiState( [ & ] {
        return fixture.view()->statusText().contains(
            QStringLiteral( "Input armed: typing goes to TEST_TERMINAL" ) );
    } ) );
    fixture.type( QStringLiteral( "ls -l" ) );
    fixture.press( Qt::Key_Return );
    REQUIRE( fixture.sentBecomes( "ls -l\r" ) );
    // Typed input is private: the capture file has no TX line for it.
    QFile capture( fixture.path );
    REQUIRE( capture.open( QIODevice::ReadOnly ) );
    CHECK_FALSE( capture.readAll().contains( "ls -l" ) );

    // Another tab gets the keys now; nothing reaches the device.
    CommanderRequest other;
    other.action = CommanderAction::FocusTab;
    other.tabId = fixture.tabs->tabIdAt( 1 );
    REQUIRE( fixture.window.executeCommanderRequest( other ).ok() );
    REQUIRE( waitUiState( [ & ] { return QApplication::focusWidget() != fixture.view(); } ) );
    if ( auto* elsewhere = QApplication::focusWidget() )
        QTest::keyClicks( elsewhere, QStringLiteral( "zz" ) );
    QTest::qWait( 100 );
    CHECK( fixture.sent() == "ls -l\r" );

    // Disarming gives the keys back to the application.
    CommanderRequest back;
    back.action = CommanderAction::FocusTab;
    back.tabId = fixture.tabId;
    REQUIRE( fixture.window.executeCommanderRequest( back ).ok() );
    fixture.arm->trigger();
    // The view follows on its next refresh.
    REQUIRE( waitUiState( [ & ] {
        return fixture.inputState() == QStringLiteral( "disarmed" ) && !fixture.arm->isChecked()
               && !fixture.view()->property( "inputArmed" ).toBool();
    } ) );
    CHECK( fixture.view()->focusPolicy() == Qt::NoFocus );
    QTest::keyClicks( fixture.view(), QStringLiteral( "late" ) );
    QTest::qWait( 100 );
    CHECK( fixture.sent() == "ls -l\r" );
}

TEST_CASE( "Inspect mode never transmits", "[ui][terminal][UT03a]" )
{
    InputTerminalFixture fixture;
    auto* view = fixture.view();
    QTest::keyClicks( view, QStringLiteral( "abc" ) );
    QTest::keyClick( view, Qt::Key_Return );
    QTest::keyClick( view, Qt::Key_C, Qt::ControlModifier );
    QTest::keyClick( view, Qt::Key_Tab );
    QTest::keyClick( view, Qt::Key_V, Qt::ControlModifier | Qt::ShiftModifier );
    QInputMethodEvent commit;
    commit.setCommitString( QStringLiteral( "ime" ) );
    QApplication::sendEvent( view, &commit );
    // The automation permission alone does not arm either.
    fixture.permission->trigger();
    REQUIRE( waitUiState( [ & ] {
        return fixture.state().value( QStringLiteral( "inputPermitted" ) ).toBool();
    } ) );
    CHECK( fixture.permission->isChecked() );
    CHECK( fixture.inputState() == QStringLiteral( "disarmed" ) );
    QTest::keyClicks( view, QStringLiteral( "still nothing" ) );
    QTest::qWait( 100 );
    CHECK( fixture.port->calls.load() == 0 );
    CHECK( view->focusPolicy() == Qt::NoFocus );
    CHECK_FALSE( view->testAttribute( Qt::WA_InputMethodEnabled ) );
}

TEST_CASE( "Search never transmits", "[ui][terminal][UT03a]" )
{
    InputTerminalFixture fixture;
    fixture.armInput();
    // The editable search box keeps the focus itself and forwards keys to its line edit.
    auto* searchBox = fixture.crawler()->findChild<QWidget*>( "searchLineEdit" );
    auto* search = fixture.crawler()->findChild<QLineEdit*>( "searchLineEditInner" );
    REQUIRE( searchBox != nullptr );
    REQUIRE( search != nullptr );
    const auto searchHasKeys = [ & ] {
        auto* focus = QApplication::focusWidget();
        return focus == searchBox || focus == search;
    };
    search->setFocus( Qt::MouseFocusReason );
    REQUIRE( waitUiState( searchHasKeys ) );
    fixture.type( QStringLiteral( "boot" ) );
    CHECK( search->text() == QStringLiteral( "boot" ) );
    // Screen updates while armed do not take the keys back from the search field.
    cilogg_test::receiveOnWorker( *fixture.session, "log while searching\r\n" );
    REQUIRE( waitUiState( [ & ] {
        return fixture.view()->rowText( 0 ).startsWith( QStringLiteral( "log while" ) );
    } ) );
    CHECK( searchHasKeys() );
    fixture.type( QStringLiteral( "!" ) );
    fixture.press( Qt::Key_Return );
    QTest::qWait( 100 );
    CHECK( fixture.port->calls.load() == 0 );
    CHECK( fixture.inputState() == QStringLiteral( "armed" ) );
    // Back in the viewport, typing goes to the device again. The search completer may have
    // shown its popup while typing (the history decides), and the offscreen platform leaves
    // that hidden popup as the active window; a user's click on the terminal re-activates the
    // main window, so the test does the same.
    activateForKeys( &fixture.window );
    fixture.view()->setFocus( Qt::MouseFocusReason );
    const bool viewHasKeys
        = waitUiState( [ & ] { return QApplication::focusWidget() == fixture.view(); } );
    INFO( "focus=" << InputTerminalFixture::describe( QApplication::focusWidget() )
                   << " popup=" << InputTerminalFixture::describe( QApplication::activePopupWidget() )
                   << " modal=" << InputTerminalFixture::describe( QApplication::activeModalWidget() )
                   << " activeWindow="
                   << InputTerminalFixture::describe( QApplication::activeWindow() )
                   << " view=" << InputTerminalFixture::describe( fixture.view() )
                   << " policy=" << fixture.view()->focusPolicy()
                   << " enabled=" << fixture.view()->isEnabled() );
    REQUIRE( viewHasKeys );
    fixture.type( QStringLiteral( "x" ) );
    REQUIRE( fixture.sentBecomes( "x" ) );
}

TEST_CASE( "Switching presentation preserves generation", "[ui][terminal][UT03a]" )
{
    InputTerminalFixture fixture;
    const auto generation = fixture.session->terminalEpoch().generation;
    fixture.permission->trigger();
    REQUIRE( waitUiState( [ & ] { return fixture.permission->isChecked(); } ) );
    fixture.armInput();
    fixture.type( QStringLiteral( "a" ) );
    REQUIRE( fixture.sentBecomes( "a" ) );

    // Log mode: same connection, but input and its permission end.
    fixture.inspect->trigger();
    REQUIRE( waitUiState( [ & ] { return fixture.view() == nullptr; } ) );
    CHECK( fixture.session->isConnectionOpen() );
    CHECK( fixture.session->terminalEpoch().generation == generation );
    // The writer returns to automatic mode once nothing typed is in flight.
    CHECK( waitUiState( [ & ] { return fixture.inputState() == QStringLiteral( "disarmed" ); } ) );
    CHECK_FALSE( fixture.state().value( QStringLiteral( "inputPermitted" ) ).toBool() );
    CHECK_FALSE( fixture.arm->isChecked() );
    CHECK_FALSE( fixture.arm->isEnabled() );
    CHECK_FALSE( fixture.permission->isChecked() );

    // Back to the terminal: still the same generation, and arming needs a new decision.
    fixture.inspect->trigger();
    REQUIRE( waitUiState( [ & ] { return fixture.view() != nullptr && fixture.arm->isEnabled(); } ) );
    CHECK( fixture.session->terminalEpoch().generation == generation );
    CHECK_FALSE( fixture.arm->isChecked() );
    CHECK( fixture.state().value( QStringLiteral( "connectionGeneration" ) ).toString()
           == QString::number( generation ) );
    fixture.armInput();
    fixture.type( QStringLiteral( "b" ) );
    REQUIRE( fixture.sentBecomes( "ab" ) );
}

TEST_CASE( "IME commit sends once", "[ui][terminal][UT03a]" )
{
    InputTerminalFixture fixture;
    fixture.armInput();
    auto* view = fixture.view();
    CHECK( view->testAttribute( Qt::WA_InputMethodEnabled ) );
    CHECK( view->inputMethodQuery( Qt::ImEnabled ).toBool() );
    // Composition is not sent; only the committed text is.
    QInputMethodEvent composing( QStringLiteral( "e" ), {} );
    QApplication::sendEvent( view, &composing );
    QTest::qWait( 50 );
    CHECK( fixture.port->calls.load() == 0 );
    QInputMethodEvent commit;
    commit.setCommitString( QString::fromUtf8( "\xc3\xa9" ) );
    QApplication::sendEvent( view, &commit );
    REQUIRE( fixture.sentBecomes( "\xc3\xa9" ) );
    QTest::qWait( 100 );
    CHECK( fixture.sent() == "\xc3\xa9" );
    CHECK( fixture.port->calls.load() == 1 );
}

TEST_CASE( "CtrlC reaches terminal", "[ui][terminal][UT03a]" )
{
    InputTerminalFixture fixture;
    fixture.armInput();
    // Ctrl+C is the device's interrupt, not the application's Copy. Qt reports the physical
    // Control key as Meta on macOS, where Command (Qt's Control there) keeps Copy.
#ifdef Q_OS_MACOS
    const auto physicalControl = Qt::MetaModifier;
    fixture.press( Qt::Key_C, Qt::ControlModifier );
    QTest::qWait( 100 );
    CHECK( fixture.port->calls.load() == 0 );
#else
    const auto physicalControl = Qt::ControlModifier;
#endif
    fixture.press( Qt::Key_C, physicalControl );
    REQUIRE( fixture.sentBecomes( "\x03" ) );
    // Alt+key is ESC then the key; Tab stays in the viewport.
    fixture.press( Qt::Key_X, Qt::AltModifier );
    fixture.press( Qt::Key_Tab );
    REQUIRE( fixture.sentBecomes( QByteArray( "\x03\x1bx\t" ) ) );
    CHECK( QApplication::focusWidget() == fixture.view() );
    fixture.press( Qt::Key_Left );
    fixture.press( Qt::Key_Escape );
    REQUIRE( fixture.sentBecomes( QByteArray( "\x03\x1bx\t\x1b[D\x1b" ) ) );
}

TEST_CASE( "Multiline paste requires approval", "[ui][terminal][UT03a]" )
{
    InputTerminalFixture fixture;
    fixture.armInput();
    int asked = 0;
    bool approve = false;
    fixture.view()->setPasteConfirmer( [ & ]( int lines ) {
        asked = lines;
        return approve;
    } );
    QApplication::clipboard()->setText( QStringLiteral( "one\ntwo" ) );
    fixture.press( Qt::Key_V, Qt::ControlModifier | Qt::ShiftModifier );
    REQUIRE( waitUiState( [ & ] { return asked == 2; } ) );
    QTest::qWait( 100 );
    CHECK( fixture.port->calls.load() == 0 );

    // Approved: one write, line ends as CR.
    asked = 0;
    approve = true;
    fixture.press( Qt::Key_Insert, Qt::ShiftModifier );
    REQUIRE( fixture.sentBecomes( "one\rtwo" ) );
    CHECK( asked == 2 );
    CHECK( fixture.port->calls.load() == 1 );

    // One line needs no question.
    asked = 0;
    QApplication::clipboard()->setText( QStringLiteral( "single\n" ) );
    fixture.press( Qt::Key_V, Qt::ControlModifier | Qt::ShiftModifier );
    REQUIRE( fixture.sentBecomes( "one\rtwosingle\r" ) );
    CHECK( asked == 0 );

    // Automation switches the tab back to its log while the question is open: the view is
    // deleted under the question, and the approved paste is dropped without touching it.
    REQUIRE( fixture.run( CommanderAction::SetTerminalAutomationPermission, fixture.epoch(), true )
                 .ok() );
    QPointer<TerminalScreenView> watched( fixture.view() );
    bool deletedDuringQuestion = false;
    watched->setPasteConfirmer( [ & ]( int ) {
        auto log = fixture.epoch();
        log.mode = QStringLiteral( "log" );
        REQUIRE( fixture.run( CommanderAction::SetTerminalMode, log ).ok() );
        QCoreApplication::sendPostedEvents( nullptr, QEvent::DeferredDelete );
        deletedDuringQuestion = watched.isNull();
        return true;
    } );
    QApplication::clipboard()->setText( QStringLiteral( "three\nfour" ) );
    fixture.press( Qt::Key_V, Qt::ControlModifier | Qt::ShiftModifier );
    REQUIRE( waitUiState( [ & ] { return watched.isNull(); } ) );
    CHECK( deletedDuringQuestion );
    QTest::qWait( 100 );
    CHECK( fixture.sent() == "one\rtwosingle\r" );
}

TEST_CASE( "Automation types only with the user's permission", "[ui][terminal][UT03a]" )
{
    InputTerminalFixture fixture;
    const auto input = [ & ]( CommanderAction action, CommanderTerminalFields fields,
                              std::optional<bool> enabled = {} ) {
        auto request = fixture.epoch();
        request.key = fields.key;
        request.shift = fields.shift;
        request.control = fields.control;
        request.alt = fields.alt;
        request.text = fields.text;
        request.confirmMultiline = fields.confirmMultiline;
        return fixture.run( action, request, enabled );
    };
    CommanderTerminalFields text;
    text.text = QStringLiteral( "ab" );
    CommanderTerminalFields enter;
    enter.key = QStringLiteral( "enter" );

    // The user typing does not let automation type: keys, pastes and the switch need the grant.
    fixture.armInput();
    CHECK( reasonOf( input( CommanderAction::SendTerminalKey, text ) )
           == QStringLiteral( "permission_denied" ) );
    CHECK( reasonOf( input( CommanderAction::PasteTerminalText, text ) )
           == QStringLiteral( "permission_denied" ) );
    CHECK( reasonOf( input( CommanderAction::SetTerminalInput, {}, false ) )
           == QStringLiteral( "permission_denied" ) );
    // Automation can never grant itself the permission, not even with the right identity.
    CHECK( reasonOf( input( CommanderAction::SetTerminalInputPermission, {}, true ) )
           == QStringLiteral( "permission_denied" ) );
    CHECK_FALSE( fixture.state().value( QStringLiteral( "inputPermitted" ) ).toBool() );
    QTest::qWait( 100 );
    CHECK( fixture.port->calls.load() == 0 );

    // The user grants it in the GUI.
    fixture.permission->trigger();
    REQUIRE( waitUiState(
        [ & ] { return fixture.state().value( QStringLiteral( "inputPermitted" ) ).toBool(); } ) );
    CHECK( fixture.permission->isChecked() );

    const auto typed = input( CommanderAction::SendTerminalKey, text );
    REQUIRE( typed.ok() );
    CHECK( typed.payload.value( QStringLiteral( "inputState" ) ) == QStringLiteral( "armed" ) );
    REQUIRE( input( CommanderAction::SendTerminalKey, enter ).ok() );
    CommanderTerminalFields left;
    left.key = QStringLiteral( "left" );
    REQUIRE( input( CommanderAction::SendTerminalKey, left ).ok() );
    REQUIRE( fixture.sentBecomes( "ab\r\x1b[D" ) );

    // A key and a text at once, or neither, is not one input; modifiers belong to a key.
    auto both = text;
    both.key = QStringLiteral( "tab" );
    CHECK( reasonOf( input( CommanderAction::SendTerminalKey, both ) )
           == QStringLiteral( "invalid_request" ) );
    CHECK( reasonOf( input( CommanderAction::SendTerminalKey, {} ) )
           == QStringLiteral( "invalid_request" ) );
    auto modifiedText = text;
    modifiedText.control = true;
    CHECK( reasonOf( input( CommanderAction::SendTerminalKey, modifiedText ) )
           == QStringLiteral( "invalid_request" ) );

    // Several lines need the explicit confirmation; then they are one write with CR line ends.
    CommanderTerminalFields lines;
    lines.text = QStringLiteral( "l1\nl2" );
    CHECK( reasonOf( input( CommanderAction::PasteTerminalText, lines ) )
           == QStringLiteral( "multiline_confirmation_required" ) );
    const int before = fixture.port->calls.load();
    lines.confirmMultiline = true;
    REQUIRE( input( CommanderAction::PasteTerminalText, lines ).ok() );
    REQUIRE( fixture.sentBecomes( "ab\r\x1b[Dl1\rl2" ) );
    CHECK( fixture.port->calls.load() == before + 1 );
    CommanderTerminalFields huge;
    huge.text = QString( terminal::TerminalEmulator::MaxReplyBytes, QLatin1Char( 'x' ) );
    CHECK( reasonOf( input( CommanderAction::PasteTerminalText, huge ) )
           == QStringLiteral( "paste_limit" ) );

    // An old identity is stale, never redirected to the current connection; none is invalid.
    auto stale = fixture.epoch();
    stale.connectionGeneration = *stale.connectionGeneration + 1;
    stale.text = QStringLiteral( "zz" );
    CHECK( reasonOf( fixture.run( CommanderAction::SendTerminalKey, stale ) )
           == QStringLiteral( "stale_generation" ) );
    CHECK( reasonOf( fixture.run( CommanderAction::SendTerminalKey, text ) )
           == QStringLiteral( "invalid_request" ) );

    // Automation disarms and arms with the grant; the result says which state was reached.
    REQUIRE( input( CommanderAction::SetTerminalInput, {}, false ).ok() );
    REQUIRE( waitUiState( [ & ] {
        return fixture.inputState() == QStringLiteral( "disarmed" ) && !fixture.arm->isChecked();
    } ) );
    CHECK( reasonOf( input( CommanderAction::SendTerminalKey, text ) )
           == QStringLiteral( "not_armed" ) );
    const auto on = input( CommanderAction::SetTerminalInput, {}, true );
    REQUIRE( on.ok() );
    const auto reached = on.payload.value( QStringLiteral( "inputState" ) ).toString();
    CHECK( ( reached == QStringLiteral( "arming" ) || reached == QStringLiteral( "armed" ) ) );
    REQUIRE( waitUiState( [ & ] {
        return fixture.inputState() == QStringLiteral( "armed" ) && fixture.arm->isChecked();
    } ) );
    CHECK( reasonOf( input( CommanderAction::SetTerminalInput, {} ) )
           == QStringLiteral( "invalid_request" ) );

    // The user withdraws the grant: automation is refused again and input is disarmed.
    fixture.permission->trigger();
    REQUIRE( waitUiState( [ & ] {
        return !fixture.state().value( QStringLiteral( "inputPermitted" ) ).toBool()
               && fixture.inputState() == QStringLiteral( "disarmed" );
    } ) );
    CHECK( reasonOf( input( CommanderAction::SendTerminalKey, text ) )
           == QStringLiteral( "permission_denied" ) );
    CHECK( fixture.sent() == "ab\r\x1b[Dl1\rl2" );
    // Typed input is private: the capture file has no TX line for any of it.
    QFile capture( fixture.path );
    REQUIRE( capture.open( QIODevice::ReadOnly ) );
    CHECK_FALSE( capture.readAll().contains( "l1" ) );
}

TEST_CASE( "A newline-free prompt is edited while logs arrive", "[ui][terminal][UT03a]" )
{
    InputTerminalFixture fixture;
    fixture.armInput();
    cilogg_test::receiveOnWorker( *fixture.session, "boot log 1\r\n> " );
    REQUIRE( waitUiState( [ & ] { return fixture.view()->rowText( 1 ).startsWith( "> " ); } ) );
    // Each key goes out at once: no line buffer waits for Enter.
    fixture.type( QStringLiteral( "ab" ) );
    REQUIRE( fixture.sentBecomes( "ab" ) );
    cilogg_test::receiveOnWorker( *fixture.session, "ab" );
    // The device logs mid-edit and redraws its prompt.
    cilogg_test::receiveOnWorker( *fixture.session, "\r\nlog line 2\r\n> ab" );
    REQUIRE( waitUiState( [ & ] {
        return fixture.view()->rowText( 3 ).startsWith( QStringLiteral( "> ab" ) );
    } ) );
    CHECK( fixture.view()->rowText( 2 ).startsWith( QStringLiteral( "log line 2" ) ) );
    // The redraws did not move the keys away from the viewport.
    CHECK( QApplication::focusWidget() == fixture.view() );
    fixture.press( Qt::Key_Backspace );
    fixture.type( QStringLiteral( "c" ) );
    fixture.press( Qt::Key_Return );
    REQUIRE( fixture.sentBecomes( "ab\x7f"
                                  "c\r" ) );
}
#endif
