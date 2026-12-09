/*
 * Copyright (C) 2026 CILogg contributors
 *
 * This file is part of klogg.
 *
 * klogg is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 *
 * klogg is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with klogg.  If not, see <http://www.gnu.org/licenses/>.
 */

// U16a: split panes in the main window.

#include <catch2/catch.hpp>

#include <QAction>
#include <QApplication>
#include <QComboBox>
#include <QDir>
#include <QContextMenuEvent>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QLabel>
#include <QMenu>
#include <QMimeData>
#include <QUrl>
#include <QToolButton>

#include <QFile>
#include <QMessageBox>
#include <QPushButton>
#include <QSignalSpy>
#include <QSplitter>
#include <QStatusBar>
#include <QTabBar>
#include <QTemporaryDir>
#include <QTest>
#include <QTimer>
#include <QTranslator>
#include <functional>

#include "test_utils.h"

#include "../streamsession_testaccess.h"
#include "abstractlogview.h"
#include "configuration.h"
#include "crawlerwidget.h"
#include "filewatcher.h"
#include "logpane.h"
#include "mainwindow.h"
#include "responseslog.h"
#include "serialcaptureworker.h"
#include "session.h"
#include "sessioninfo.h"
#include "streamsession.h"

namespace {
struct SessionRestoreGuard {
    SessionInfo previous = SessionInfo::getSynced();
    ~SessionRestoreGuard()
    {
        previous.save();
        SessionInfo::getSynced();
    }
};

QString writeLog( const QTemporaryDir& directory, const QString& name,
                  const QByteArray& content = "first line\nERROR one\nthird line\nERROR two\n" )
{
    const auto path = directory.filePath( name );
    QFile file( path );
    REQUIRE( file.open( QIODevice::WriteOnly ) );
    REQUIRE( file.write( content ) == content.size() );
    file.close();
    return path;
}

class PaneFixture {
  public:
    explicit PaneFixture( const QString& windowId )
        : window_( WindowSession( session_, windowId, 0 ) )
    {
        window_.show();
    }

    MainWindow& window()
    {
        return window_;
    }

    QString open( const QString& path )
    {
        CommanderRequest request;
        request.action = CommanderAction::OpenFile;
        request.filePath = path;
        const auto result = window_.executeCommanderRequest( request );
        INFO( result.message.toStdString() );
        REQUIRE( result.ok() );
        REQUIRE( waitUiState( [ this ] { return window_.isStartupReadyForDisplay(); } ) );
        const auto tabId = tabIdForPath( path );
        REQUIRE_FALSE( tabId.isEmpty() );
        return tabId;
    }

    QVariantList tabs() const
    {
        return window_.commanderWindowInfo().value( "tabs" ).toList();
    }

    QString tabIdForPath( const QString& path ) const
    {
        for ( const auto& value : tabs() ) {
            const auto tab = value.toMap();
            if ( tab.value( "filePath" ).toString() == path ) {
                return tab.value( "tabId" ).toString();
            }
        }
        return {};
    }

    QVariantMap tabInfo( const QString& tabId ) const
    {
        for ( const auto& value : tabs() ) {
            const auto tab = value.toMap();
            if ( tab.value( "tabId" ).toString() == tabId ) {
                return tab;
            }
        }
        return {};
    }

    QStringList tabOrder() const
    {
        QStringList ids;
        for ( const auto& value : tabs() ) {
            ids.append( value.toMap().value( "tabId" ).toString() );
        }
        return ids;
    }

    QString currentTabId() const
    {
        return window_.commanderWindowInfo().value( "currentTabId" ).toString();
    }

    CommanderResult focusTab( const QString& tabId, std::optional<int> tabIndex = {} )
    {
        CommanderRequest request;
        request.action = CommanderAction::FocusTab;
        request.tabId = tabId;
        request.tabIndex = tabIndex;
        return window_.executeCommanderRequest( request );
    }

    QAction* action( const char* name )
    {
        auto* found = window_.findChild<QAction*>( name );
        REQUIRE( found != nullptr );
        return found;
    }

  private:
    std::shared_ptr<Session> session_ = std::make_shared<Session>();
    MainWindow window_;
};

QStringList paneTabIds( const LogPane* pane )
{
    QStringList ids;
    for ( int index = 0; index < pane->tabs()->count(); ++index ) {
        ids.append( pane->tabs()->tabIdAt( index ) );
    }
    return ids;
}

QStringList panePaths( const LogPane* pane )
{
    QStringList paths;
    for ( int index = 0; index < pane->tabs()->count(); ++index ) {
        paths.append( pane->tabs()->tabPathAt( index ) );
    }
    return paths;
}

// Answers the next close-pane confirmation with one of its buttons. Any other modal message
// box, or a confirmation without the requested button, is rejected so a test fails instead of
// waiting forever.
class ClosePaneDialogDriver {
  public:
    explicit ClosePaneDialogDriver( const QString& answer )
    {
        timer_.setInterval( 20 );
        QObject::connect( &timer_, &QTimer::timeout, &timer_, [ this, answer ] {
            auto* box = qobject_cast<QMessageBox*>( QApplication::activeModalWidget() );
            if ( box == nullptr ) {
                return;
            }
            if ( box->objectName() != "closePaneDialog" ) {
                box->reject();
                return;
            }
            seen_ = true;
            text_ = box->text();
            for ( const auto* name : { "closePaneCloseTabsButton", "closePaneMoveTabsButton",
                                       "closePaneCancelButton" } ) {
                if ( box->findChild<QPushButton*>( name ) != nullptr ) {
                    ++buttons_;
                }
            }
            timer_.stop();
            if ( auto* button = box->findChild<QPushButton*>( answer ) ) {
                button->click();
            }
            else {
                box->reject();
            }
        } );
        timer_.start();
    }

    bool seen() const
    {
        return seen_;
    }

    int buttons() const
    {
        return buttons_;
    }

    QString text() const
    {
        return text_;
    }

  private:
    QTimer timer_;
    bool seen_ = false;
    int buttons_ = 0;
    QString text_;
};
} // namespace

TEST_CASE( "layout_round_trip: the pane layout is saved and restored with the session",
           "[ui][workbench][U16]" )
{
    SessionRestoreGuard restoreSession;
    QTemporaryDir directory;
    REQUIRE( directory.isValid() );
    const auto a = writeLog( directory, "a.log" );
    const auto b = writeLog( directory, "b.log" );
    const auto c = writeLog( directory, "c.log" );
    const auto d = writeLog( directory, "d.log" );
    const QString windowId = "U16Layout";

    QStringList savedPaneIds;
    QString savedActivePane;
    {
        PaneFixture fixture( windowId );
        auto& window = fixture.window();
        fixture.open( a );
        const auto tabB = fixture.open( b );
        const auto tabC = fixture.open( c );
        fixture.open( d );

        // H[ pane 1 (a, d), V[ pane 2 (b), pane 3 (c) ] ]
        auto* right = window.moveTabToNewPane( tabB, Qt::Horizontal );
        REQUIRE( right != nullptr );
        auto* below = window.splitPane( right, Qt::Vertical );
        REQUIRE( below != nullptr );
        REQUIRE( window.moveTabToPane( tabC, below ) );
        auto* first = window.panes().front();
        first->tabs()->setCurrentIndex( 0 );
        REQUIRE( fixture.focusTab( tabB ).ok() );
        REQUIRE( window.activePane() == right );
        REQUIRE( window.panes().size() == 3 );

        for ( const auto* pane : window.panes() ) {
            savedPaneIds.append( pane->paneId() );
        }
        savedActivePane = right->paneId();

        QTemporaryDir projectDirectory;
        REQUIRE( projectDirectory.isValid() );
        QString error;
        REQUIRE( window.saveProject( projectDirectory.filePath( "layout.cilogproj" ), &error ) );
        const auto stored = SessionInfo::getSynced().paneLayout( windowId );
        const auto parsed = PaneLayoutFormat::parse( stored, 4 );
        INFO( stored.toStdString() );
        REQUIRE( parsed.status == PaneLayoutFormat::Status::Valid );
        REQUIRE( parsed.layout.paneCount() == 3 );
        REQUIRE( parsed.layout.activePaneId == savedActivePane );
    }

    PaneFixture restored( windowId );
    auto& window = restored.window();
    auto* firstTabs = window.findChild<TabbedCrawlerWidget*>();
    window.reloadSession();
    REQUIRE( waitUiState( [ & ] {
        return window.isStartupReadyForDisplay() && restored.tabs().size() == 4;
    } ) );

    const auto panes = window.panes();
    REQUIRE( panes.size() == 3 );
    // The first pane keeps the window's original tab widget.
    REQUIRE( panes.at( 0 )->tabs() == firstTabs );
    for ( size_t index = 0; index < panes.size(); ++index ) {
        REQUIRE( panes.at( index )->paneId() == savedPaneIds.at( static_cast<int>( index ) ) );
    }
    REQUIRE( panePaths( panes.at( 0 ) ) == QStringList{ a, d } );
    REQUIRE( panePaths( panes.at( 1 ) ) == QStringList{ b } );
    REQUIRE( panePaths( panes.at( 2 ) ) == QStringList{ c } );
    REQUIRE( panes.at( 0 )->tabs()->currentIndex() == 0 );
    REQUIRE( window.activePane()->paneId() == savedActivePane );
    REQUIRE( restored.currentTabId() == restored.tabIdForPath( b ) );

    auto* outer = qobject_cast<QSplitter*>( panes.at( 0 )->parentWidget() );
    auto* inner = qobject_cast<QSplitter*>( panes.at( 1 )->parentWidget() );
    REQUIRE( outer != nullptr );
    REQUIRE( inner != nullptr );
    REQUIRE( outer->orientation() == Qt::Horizontal );
    REQUIRE( inner->orientation() == Qt::Vertical );
    REQUIRE( inner->parentWidget() == outer );

    // Merging back to one pane keeps the tab order and saves no layout.
    REQUIRE( restored.tabOrder()
             == QStringList{ restored.tabIdForPath( a ), restored.tabIdForPath( d ),
                             restored.tabIdForPath( b ), restored.tabIdForPath( c ) } );
    const auto orderBefore = restored.tabOrder();
    restored.action( "mergePanesAction" )->trigger();
    REQUIRE( window.panes().size() == 1 );
    REQUIRE( window.panes().front()->tabs() == firstTabs );
    REQUIRE( restored.tabOrder() == orderBefore );
    QTemporaryDir projectDirectory;
    REQUIRE( projectDirectory.isValid() );
    QString error;
    REQUIRE( window.saveProject( projectDirectory.filePath( "single.cilogproj" ), &error ) );
    REQUIRE( SessionInfo::getSynced().paneLayout( windowId ).isEmpty() );
}

TEST_CASE( "moved_tab_keeps_id_search_follow_capture: moving a tab keeps everything it owns",
           "[ui][workbench][U16]" )
{
    QTemporaryDir directory;
    REQUIRE( directory.isValid() );
    const auto capturePath = writeLog( directory, "capture.log" );
    const auto otherPath = writeLog( directory, "other.log" );

    PaneFixture fixture( "U16Move" );
    auto& window = fixture.window();
    const auto tabId = fixture.open( capturePath );
    fixture.open( otherPath );

    auto* source = window.paneForTabId( tabId );
    REQUIRE( source != nullptr );
    auto* sourceTabs = source->tabs();
    auto* crawler
        = qobject_cast<CrawlerWidget*>( sourceTabs->widget( sourceTabs->findTabById( tabId ) ) );
    REQUIRE( crawler != nullptr );

    // A logical COM capture: the session is open without a device or worker.
    SerialCaptureSettings settings;
    settings.portName = QStringLiteral( "CILOGG_TEST_U16_MOVE" );
    settings.filePath = capturePath;
    settings.useForActions = false;
    auto stream = std::make_shared<StreamSession>( settings );
    StreamSessionTestAccess::openConnection( *stream );
    sourceTabs->setStreamSessionForPath( capturePath, stream );

    CommanderRequest actions;
    actions.action = CommanderAction::SetActionsEnabled;
    actions.tabId = tabId;
    actions.enabled = true;
    REQUIRE( window.executeCommanderRequest( actions ).ok() );

    CommanderRequest search;
    search.action = CommanderAction::Search;
    search.tabId = tabId;
    search.searchText = QStringLiteral( "ERROR" );
    REQUIRE( window.executeCommanderRequest( search ).ok() );
    REQUIRE( waitUiState( [ & ] { return crawler->matchCount() > 0; } ) );
    const auto matches = crawler->matchCount();

    CommanderRequest follow;
    follow.action = CommanderAction::SetFollowMode;
    follow.tabId = tabId;
    follow.enabled = true;
    REQUIRE( window.executeCommanderRequest( follow ).ok() );
    REQUIRE( crawler->isFollowEnabled() );

    // A running tab script is shown in the tab's metadata.
    sourceTabs->setTabScriptActive( tabId, true );
    const auto before = sourceTabs->tabData( sourceTabs->findTabById( tabId ) );
    REQUIRE( before.value( "connected" ).toBool() );
    REQUIRE( before.value( "actionsPort" ).toBool() );
    REQUIRE( before.value( "scriptActive" ).toBool() );

    auto* target = window.moveTabToNewPane( tabId, Qt::Horizontal );
    REQUIRE( target != nullptr );
    REQUIRE( target != source );
    auto* targetTabs = target->tabs();
    const auto index = targetTabs->findTabById( tabId );
    REQUIRE( index >= 0 );
    REQUIRE( sourceTabs->findTabById( tabId ) < 0 );

    // Same tab id, the same views, the same metadata and the same live session.
    REQUIRE( targetTabs->widget( index ) == crawler );
    const auto after = targetTabs->tabData( index );
    for ( const auto* key : { "tabId", "path", "connected", "actionsPort", "scriptActive",
                              "portName", "baudRate" } ) {
        INFO( key );
        REQUIRE( after.value( key ) == before.value( key ) );
    }
    REQUIRE( targetTabs->streamSessionForPath( capturePath ) == stream.get() );
    REQUIRE( sourceTabs->streamSessionForPath( capturePath ) == nullptr );
    REQUIRE( stream->isConnectionOpen() );
    REQUIRE( stream->actionsEnabled() );
    REQUIRE( targetTabs->tabText( index ).contains( "(actions)" ) );
    REQUIRE( targetTabs->tabText( index ).contains( "(py)" ) );
    REQUIRE( crawler->searchText() == QStringLiteral( "ERROR" ) );
    REQUIRE( crawler->matchCount() == matches );
    REQUIRE( crawler->isFollowEnabled() );

    // Commander and the info payload still reach the tab by its id.
    const auto info = fixture.tabInfo( tabId );
    REQUIRE( info.value( "filePath" ).toString() == capturePath );
    REQUIRE( info.value( "com" ).toMap().value( "connected" ).toBool() );
    REQUIRE( info.value( "com" ).toMap().value( "actionsEnabled" ).toBool() );
    REQUIRE( fixture.focusTab( fixture.tabIdForPath( otherPath ) ).ok() );
    REQUIRE( window.activePane() == source );
    REQUIRE( fixture.focusTab( tabId ).ok() );
    REQUIRE( window.activePane() == target );
    REQUIRE( fixture.currentTabId() == tabId );

    // Moving it back keeps it as well.
    REQUIRE( window.moveTabToPane( tabId, source ) );
    REQUIRE( sourceTabs->streamSessionForPath( capturePath ) == stream.get() );
    REQUIRE( sourceTabs->tabData( sourceTabs->findTabById( tabId ) ).value( "tabId" ) == tabId );
}

TEST_CASE( "retired_output_tab_in_inactive_pane: a process output tab shown in another pane stays "
           "open and only it stops following",
           "[ui][workbench][U16][responses]" )
{
    QTemporaryDir directory;
    REQUIRE( directory.isValid() );
    const auto capturePath = writeLog( directory, "capture.log" );
    const auto outputPath = writeLog( directory, "capture.output.log", "process output\n" );

    PaneFixture fixture( "U16RetireOutput" );
    auto& window = fixture.window();
    const auto captureId = fixture.open( capturePath );
    auto* source = window.paneForTabId( captureId );
    REQUIRE( source != nullptr );

    // #259c opens output tabs only for the live capture they came from.
    SerialCaptureSettings settings;
    settings.portName = QStringLiteral( "CILOGG_TEST_U16_RETIRE" );
    settings.filePath = capturePath;
    settings.useForActions = false;
    auto stream = std::make_shared<StreamSession>( settings );
    StreamSessionTestAccess::openConnection( *stream );
    source->tabs()->setStreamSessionForPath( capturePath, stream );

    auto& outputTabs = ResponseOutputTabs::instance();
    Q_EMIT outputTabs.tabFileCreated( outputPath, capturePath );
    REQUIRE( waitUiState( [ & ] { return !fixture.tabIdForPath( outputPath ).isEmpty(); } ) );
    const auto outputId = fixture.tabIdForPath( outputPath );

    // The output tab is the current tab of its own pane, while the capture's pane is active.
    auto* target = window.moveTabToNewPane( outputId, Qt::Horizontal );
    REQUIRE( target != nullptr );
    REQUIRE( target != source );
    auto* outputCrawler = qobject_cast<CrawlerWidget*>( target->tabs()->currentWidget() );
    REQUIRE( outputCrawler != nullptr );
    REQUIRE( target->tabs()->tabIdAt( target->tabs()->currentIndex() ) == outputId );

    for ( const auto& id : { outputId, captureId } ) {
        CommanderRequest follow;
        follow.action = CommanderAction::SetFollowMode;
        follow.tabId = id;
        follow.enabled = true;
        REQUIRE( window.executeCommanderRequest( follow ).ok() );
    }
    REQUIRE( fixture.focusTab( captureId ).ok() );
    REQUIRE( window.activePane() == source );
    auto* captureCrawler = qobject_cast<CrawlerWidget*>( source->tabs()->currentWidget() );
    REQUIRE( captureCrawler != nullptr );
    REQUIRE( outputCrawler->isFollowEnabled() );
    REQUIRE( captureCrawler->isFollowEnabled() );

    // The output limit evicts the file (or a deleted file is replaced): the tab the user can see
    // stays open and stops following; the active pane's tab keeps following.
    Q_EMIT outputTabs.tabFileRetired( outputPath );
    REQUIRE( waitUiState( [ & ] { return !outputCrawler->isFollowEnabled(); } ) );
    QTest::qWait( 50 );
    REQUIRE( fixture.tabIdForPath( outputPath ) == outputId );
    REQUIRE( window.paneForTabId( outputId ) == target );
    REQUIRE( captureCrawler->isFollowEnabled() );
    REQUIRE( fixture.action( "followAction" )->isChecked() );
}

TEST_CASE( "close_pane_asks_close_or_move: closing a pane with tabs asks what to do with them",
           "[ui][workbench][U16]" )
{
    QTemporaryDir directory;
    REQUIRE( directory.isValid() );
    PaneFixture fixture( "U16Close" );
    auto& window = fixture.window();
    const auto a = fixture.open( writeLog( directory, "a.log" ) );
    const auto b = fixture.open( writeLog( directory, "b.log" ) );
    const auto c = fixture.open( writeLog( directory, "c.log" ) );
    auto* closePane = fixture.action( "closePaneAction" );
    REQUIRE_FALSE( closePane->isEnabled() );

    REQUIRE( window.moveTabToNewPane( c, Qt::Horizontal ) != nullptr );
    REQUIRE( closePane->isEnabled() );

    {
        ClosePaneDialogDriver cancel( "closePaneCancelButton" );
        closePane->trigger();
        REQUIRE( cancel.seen() );
        REQUIRE( cancel.buttons() == 3 );
        REQUIRE( cancel.text().contains( "1 tab" ) );
        REQUIRE( window.panes().size() == 2 );
        REQUIRE( fixture.tabs().size() == 3 );
    }

    {
        ClosePaneDialogDriver move( "closePaneMoveTabsButton" );
        closePane->trigger();
        REQUIRE( move.seen() );
        REQUIRE( window.panes().size() == 1 );
        REQUIRE( fixture.tabs().size() == 3 );
        REQUIRE( window.paneForTabId( c ) == window.panes().front() );
        REQUIRE( fixture.currentTabId() == c );
    }

    REQUIRE( window.moveTabToNewPane( b, Qt::Vertical ) != nullptr );
    {
        ClosePaneDialogDriver closeTabs( "closePaneCloseTabsButton" );
        closePane->trigger();
        REQUIRE( closeTabs.seen() );
        REQUIRE( window.panes().size() == 1 );
        REQUIRE( fixture.tabs().size() == 2 );
        REQUIRE( fixture.tabInfo( b ).isEmpty() );
        REQUIRE_FALSE( fixture.tabInfo( a ).isEmpty() );
    }

    // An empty pane closes without asking.
    REQUIRE( window.splitPane( window.activePane(), Qt::Horizontal ) != nullptr );
    REQUIRE( window.activePane()->tabs()->count() == 0 );
    {
        ClosePaneDialogDriver unexpected( "closePaneCancelButton" );
        closePane->trigger();
        REQUIRE_FALSE( unexpected.seen() );
        REQUIRE( window.panes().size() == 1 );
    }
    REQUIRE_FALSE( closePane->isEnabled() );

    // Automation chooses explicitly and never sees the dialog.
    REQUIRE( window.moveTabToNewPane( a, Qt::Horizontal ) != nullptr );
    REQUIRE( window.closePane( window.paneForTabId( a ), MainWindow::PaneTabsOnClose::Move ) );
    REQUIRE( window.panes().size() == 1 );
    REQUIRE( fixture.tabs().size() == 2 );
}

TEST_CASE( "focused_tab_is_active_pane: the focused tab is the current tab of the active pane",
           "[ui][workbench][U16]" )
{
    QTemporaryDir directory;
    REQUIRE( directory.isValid() );
    PaneFixture fixture( "U16Focus" );
    auto& window = fixture.window();
    const auto a = fixture.open( writeLog( directory, "a.log" ) );
    const auto b = fixture.open( writeLog( directory, "b.log" ) );

    auto* second = window.moveTabToNewPane( b, Qt::Horizontal );
    REQUIRE( second != nullptr );
    auto* first = window.panes().front();
    REQUIRE( window.activePane() == second );
    REQUIRE( fixture.currentTabId() == b );

    // Requests without a tab selector act on the active pane's tab.
    CommanderRequest filters;
    filters.action = CommanderAction::GetFilters;
    auto result = window.executeCommanderRequest( filters );
    REQUIRE( result.ok() );
    REQUIRE( result.payload.value( "tabId" ).toString() == b );
    REQUIRE( window.automationState().value( "activeTabTitle" ).toString().startsWith( "b.log" ) );

    // A click on the other pane's tab row activates that pane.
    auto* tabBar = first->tabs()->tabBar();
    REQUIRE( tabBar->isVisible() );
    QTest::mouseClick( tabBar, Qt::LeftButton, {}, tabBar->tabRect( 0 ).center() );
    REQUIRE( waitUiState( [ & ] { return window.activePane() == first; } ) );
    REQUIRE( fixture.currentTabId() == a );
    result = window.executeCommanderRequest( filters );
    REQUIRE( result.ok() );
    REQUIRE( result.payload.value( "tabId" ).toString() == a );

    // An empty active pane has no focused tab.
    REQUIRE( window.splitPane( first, Qt::Vertical ) != nullptr );
    REQUIRE( fixture.currentTabId().isEmpty() );
    REQUIRE_FALSE( window.executeCommanderRequest( filters ).ok() );
}

TEST_CASE( "tab_index_counts_across_panes: tab indices count pane by pane in layout order",
           "[ui][workbench][U16]" )
{
    QTemporaryDir directory;
    REQUIRE( directory.isValid() );
    PaneFixture fixture( "U16Index" );
    auto& window = fixture.window();
    const auto a = fixture.open( writeLog( directory, "a.log" ) );
    const auto b = fixture.open( writeLog( directory, "b.log" ) );
    const auto c = fixture.open( writeLog( directory, "c.log" ) );

    // Pane 1 holds b and c, pane 2 (right of it) holds a.
    auto* second = window.moveTabToNewPane( a, Qt::Horizontal );
    REQUIRE( second != nullptr );
    auto* first = window.panes().front();
    REQUIRE( paneTabIds( first ) == QStringList{ b, c } );
    REQUIRE( fixture.tabOrder() == QStringList{ b, c, a } );
    const auto tabs = fixture.tabs();
    for ( int index = 0; index < tabs.size(); ++index ) {
        REQUIRE( tabs.at( index ).toMap().value( "tabIndex" ).toInt() == index );
    }

    REQUIRE( fixture.focusTab( {}, 0 ).ok() );
    REQUIRE( fixture.currentTabId() == b );
    REQUIRE( window.activePane() == first );
    REQUIRE( fixture.focusTab( {}, 2 ).ok() );
    REQUIRE( fixture.currentTabId() == a );
    REQUIRE( window.activePane() == second );
    REQUIRE_FALSE( fixture.focusTab( {}, 3 ).ok() );

    CommanderRequest filters;
    filters.action = CommanderAction::GetFilters;
    filters.tabIndex = 1;
    const auto result = window.executeCommanderRequest( filters );
    REQUIRE( result.ok() );
    REQUIRE( result.payload.value( "tabId" ).toString() == c );
    REQUIRE( result.payload.value( "tabIndex" ).toInt() == 1 );

    // --tab-id keeps its meaning.
    REQUIRE( fixture.focusTab( c ).ok() );
    REQUIRE( fixture.currentTabId() == c );
    REQUIRE( window.activePane() == first );
}

TEST_CASE( "ninth_pane_is_refused: a window holds at most eight panes",
           "[ui][workbench][U16]" )
{
    PaneFixture fixture( "U16Limit" );
    auto& window = fixture.window();
    for ( int split = 1; split < LogPaneArea::MaxPanes; ++split ) {
        REQUIRE( window.splitPane( window.activePane(),
                                   split % 2 == 0 ? Qt::Vertical : Qt::Horizontal )
                 != nullptr );
    }
    REQUIRE( window.panes().size() == 8 );

    fixture.action( "splitPaneRightAction" )->trigger();
    REQUIRE( window.panes().size() == 8 );
    REQUIRE( window.statusBar()->currentMessage().contains( "at most 8 panes" ) );
    REQUIRE( window.splitPane( window.activePane(), Qt::Vertical ) == nullptr );
    REQUIRE( fixture.action( "splitPaneRightAction" )->shortcut()
             == QKeySequence( Qt::CTRL | Qt::ALT | Qt::Key_Right ) );
    REQUIRE( fixture.action( "splitPaneDownAction" )->shortcut()
             == QKeySequence( Qt::CTRL | Qt::ALT | Qt::Key_Down ) );

    fixture.action( "equalizePanesAction" )->trigger();
    fixture.action( "mergePanesAction" )->trigger();
    REQUIRE( window.panes().size() == 1 );
}

TEST_CASE( "old_session_loads_into_one_pane: sessions without a usable layout open in one pane",
           "[ui][workbench][U16]" )
{
    SessionRestoreGuard restoreSession;
    QTemporaryDir directory;
    REQUIRE( directory.isValid() );
    const auto a = writeLog( directory, "a.log" );
    const auto b = writeLog( directory, "b.log" );
    const QString windowId = "U16OldSession";

    QString layout;
    SECTION( "A session saved before split panes" ) {}
    SECTION( "A malformed layout" )
    {
        layout = QStringLiteral( "{not json" );
    }
    SECTION( "A newer layout version" )
    {
        layout = QStringLiteral( R"({"version":2,"root":{"type":"pane","id":"x"}})" );
    }
    SECTION( "A layout naming a file the session does not have" )
    {
        layout = QStringLiteral(
            R"({"version":1,"root":{"type":"split","orientation":"horizontal","children":[)"
            R"({"type":"pane","id":"p1","files":[0]},{"type":"pane","id":"p2","files":[5]}]}})" );
    }

    auto& sessionInfo = SessionInfo::getSynced();
    sessionInfo.add( windowId );
    sessionInfo.setOpenFiles( windowId, { SessionInfo::OpenFile{ a, 0, {} },
                                          SessionInfo::OpenFile{ b, 0, {} } } );
    sessionInfo.setPaneLayout( windowId, layout );
    sessionInfo.save();

    PaneFixture fixture( windowId );
    auto& window = fixture.window();
    auto* tabs = window.findChild<TabbedCrawlerWidget*>();
    REQUIRE( tabs != nullptr );
    window.reloadSession();
    REQUIRE( waitUiState( [ & ] {
        return window.isStartupReadyForDisplay() && fixture.tabs().size() == 2;
    } ) );
    REQUIRE( window.panes().size() == 1 );
    REQUIRE( tabs->count() == 2 );
    REQUIRE( tabs->currentIndex() == 1 );
}

TEST_CASE( "Keyboard focus follows the active pane and pane commands follow the language",
           "[ui][workbench][U16]" )
{
    QTemporaryDir directory;
    REQUIRE( directory.isValid() );
    PaneFixture fixture( "U16FocusLanguage" );
    auto& window = fixture.window();
    const auto a = fixture.open( writeLog( directory, "a.log" ) );
    const auto b = fixture.open( writeLog( directory, "b.log" ) );

    const auto focusIsIn = [ &window ]( const LogPane* pane ) {
        auto* focused = window.focusWidget();
        return focused != nullptr && ( focused == pane || pane->isAncestorOf( focused ) );
    };

    // A split moves the keyboard focus into the new, empty pane.
    fixture.action( "splitPaneRightAction" )->trigger();
    REQUIRE( window.panes().size() == 2 );
    auto* created = window.activePane();
    REQUIRE( created->tabs()->count() == 0 );
    REQUIRE( focusIsIn( created ) );

    // focus_tab activates the tab's pane and moves the focus there.
    REQUIRE( fixture.focusTab( a ).ok() );
    REQUIRE( window.activePane() == window.panes().front() );
    REQUIRE( focusIsIn( window.panes().front() ) );
    REQUIRE( window.moveTabToPane( b, created ) );
    REQUIRE( focusIsIn( created ) );

    class PaneTranslator final : public QTranslator {
      public:
        bool isEmpty() const override
        {
            return false;
        }
        QString translate( const char* context, const char* sourceText, const char* = nullptr,
                           int = -1 ) const override
        {
            return qstrcmp( context, "MainWindow" ) == 0 || qstrcmp( context, "LogPane" ) == 0
                       ? QStringLiteral( "translated: " ) + QString::fromUtf8( sourceText )
                       : QString{};
        }
    } translator;
    struct TranslatorGuard {
        QTranslator* installed;
        ~TranslatorGuard()
        {
            QApplication::removeTranslator( installed );
        }
    } guard{ &translator };
    REQUIRE( QApplication::installTranslator( &translator ) );
    QEvent languageChange( QEvent::LanguageChange );
    QApplication::sendEvent( &window, &languageChange );

    REQUIRE( fixture.action( "splitPaneRightAction" )->text()
             == QStringLiteral( "translated: Split Right" ) );
    REQUIRE( fixture.action( "mergePanesAction" )->statusTip()
             == QStringLiteral( "translated: Move all tabs back into one pane" ) );
    auto* moveMenu = window.findChild<QMenu*>( "moveTabToPaneMenu" );
    REQUIRE( moveMenu != nullptr );
    REQUIRE( moveMenu->title() == QStringLiteral( "translated: Move Tab to Pane" ) );

    REQUIRE( window.splitPane( created, Qt::Vertical ) != nullptr );
    auto* placeholder = window.activePane()->findChild<QLabel*>( "logPanePlaceholder" );
    REQUIRE( placeholder != nullptr );
    QApplication::sendEvent( &window, &languageChange );
    REQUIRE( placeholder->text().startsWith( QStringLiteral( "translated: " ) ) );
}

// U16b: pane state and pane operations for Commander, CLI, native MCP and Python.

namespace {
CommanderRequest paneRequest( CommanderAction action )
{
    CommanderRequest request;
    request.action = action;
    return request;
}

QVariantMap paneEntry( const QVariantMap& windowInfo, const QString& paneId )
{
    for ( const auto& value : windowInfo.value( "panes" ).toList() ) {
        const auto pane = value.toMap();
        if ( pane.value( "paneId" ).toString() == paneId ) {
            return pane;
        }
    }
    return {};
}

QVariantList orientationPath( std::initializer_list<std::pair<const char*, int>> steps )
{
    QVariantList path;
    for ( const auto& [ orientation, position ] : steps ) {
        path.append( QVariantMap{ { "orientation", QString::fromLatin1( orientation ) },
                                  { "position", position } } );
    }
    return path;
}

// Records (and closes) any modal dialog a request opens, so the test fails instead of
// blocking.
class NoModalDialogGuard {
  public:
    NoModalDialogGuard()
    {
        timer_.setInterval( 20 );
        QObject::connect( &timer_, &QTimer::timeout, &timer_, [ this ] {
            if ( auto* modal = QApplication::activeModalWidget() ) {
                seen_ = true;
                modal->close();
            }
        } );
        timer_.start();
    }

    bool seen() const
    {
        return seen_;
    }

  private:
    QTimer timer_;
    bool seen_ = false;
};
} // namespace

TEST_CASE( "pane_fields_in_get_info: get_info and state dumps report panes and each tab's pane",
           "[ui][workbench][U16]" )
{
    QTemporaryDir directory;
    REQUIRE( directory.isValid() );
    PaneFixture fixture( "U16PaneInfo" );
    auto& window = fixture.window();
    const auto a = fixture.open( writeLog( directory, "a.log" ) );

    // One pane: the layout is reported without splits.
    auto info = window.commanderWindowInfo();
    auto panes = info.value( "panes" ).toList();
    REQUIRE( panes.size() == 1 );
    const auto firstId = window.panes().front()->paneId();
    REQUIRE( info.value( "activePaneId" ).toString() == firstId );
    auto entry = panes.front().toMap();
    REQUIRE( entry.value( "paneId" ).toString() == firstId );
    REQUIRE( entry.value( "paneIndex" ).toInt() == 0 );
    REQUIRE( entry.value( "orientationPath" ).toList().isEmpty() );
    REQUIRE( entry.value( "tabIds" ).toStringList() == QStringList{ a } );
    REQUIRE( entry.value( "currentTabId" ).toString() == a );
    REQUIRE( entry.value( "isActive" ).toBool() );

    const auto b = fixture.open( writeLog( directory, "b.log" ) );
    const auto c = fixture.open( writeLog( directory, "c.log" ) );
    // H[ pane 0 (a, c), V[ pane 1 (b), pane 2 (empty, active) ] ]
    auto* second = window.moveTabToNewPane( b, Qt::Horizontal );
    REQUIRE( second != nullptr );
    auto* third = window.splitPane( second, Qt::Vertical );
    REQUIRE( third != nullptr );
    auto* first = window.panes().front();

    info = window.commanderWindowInfo();
    panes = info.value( "panes" ).toList();
    REQUIRE( panes.size() == 3 );
    REQUIRE( info.value( "activePaneId" ).toString() == third->paneId() );
    REQUIRE( info.value( "currentTabId" ).toString().isEmpty() );

    const auto p0 = paneEntry( info, first->paneId() );
    const auto p1 = paneEntry( info, second->paneId() );
    const auto p2 = paneEntry( info, third->paneId() );
    REQUIRE( p0.value( "paneIndex" ).toInt() == 0 );
    REQUIRE( p1.value( "paneIndex" ).toInt() == 1 );
    REQUIRE( p2.value( "paneIndex" ).toInt() == 2 );
    REQUIRE( p0.value( "tabIds" ).toStringList() == QStringList{ a, c } );
    REQUIRE( p1.value( "tabIds" ).toStringList() == QStringList{ b } );
    REQUIRE( p2.value( "tabIds" ).toStringList().isEmpty() );
    REQUIRE( p1.value( "currentTabId" ).toString() == b );
    REQUIRE( p2.value( "currentTabId" ).toString().isEmpty() );
    REQUIRE_FALSE( p0.value( "isActive" ).toBool() );
    REQUIRE( p2.value( "isActive" ).toBool() );
    REQUIRE( p0.value( "orientationPath" ).toList() == orientationPath( { { "horizontal", 0 } } ) );
    REQUIRE( p1.value( "orientationPath" ).toList()
             == orientationPath( { { "horizontal", 1 }, { "vertical", 0 } } ) );
    REQUIRE( p2.value( "orientationPath" ).toList()
             == orientationPath( { { "horizontal", 1 }, { "vertical", 1 } } ) );

    // Every tab names its pane; tabIndex stays window-wide in layout order.
    const auto expectTab = [ & ]( const QString& tabId, int tabIndex, const LogPane* pane,
                                  int paneIndex, int paneTabIndex ) {
        const auto tab = fixture.tabInfo( tabId );
        INFO( tabId.toStdString() );
        REQUIRE( tab.value( "tabIndex" ).toInt() == tabIndex );
        REQUIRE( tab.value( "paneId" ).toString() == pane->paneId() );
        REQUIRE( tab.value( "paneIndex" ).toInt() == paneIndex );
        REQUIRE( tab.value( "paneTabIndex" ).toInt() == paneTabIndex );
    };
    expectTab( a, 0, first, 0, 0 );
    expectTab( c, 1, first, 0, 1 );
    expectTab( b, 2, second, 1, 0 );

    // State dumps carry the same pane fields.
    const auto state = window.automationState();
    REQUIRE( state.value( "activePaneId" ).toString() == third->paneId() );
    REQUIRE( state.value( "activePaneIndex" ).toInt() == 2 );
    REQUIRE( state.value( "paneCount" ).toInt() == 3 );
    const auto snapshot = window.automationSnapshot();
    REQUIRE( snapshot.value( "windowInfo" ).toMap().value( "panes" ).toList().size() == 3 );
    REQUIRE( snapshot.value( "ciloggState" ).toMap().value( "activePaneId" ).toString()
             == third->paneId() );
}

TEST_CASE( "pane_operations: Commander splits, focuses, moves, closes and merges panes",
           "[ui][workbench][U16]" )
{
    QTemporaryDir directory;
    REQUIRE( directory.isValid() );
    PaneFixture fixture( "U16PaneCommander" );
    auto& window = fixture.window();
    const auto a = fixture.open( writeLog( directory, "a.log" ) );
    const auto b = fixture.open( writeLog( directory, "b.log" ) );
    const auto c = fixture.open( writeLog( directory, "c.log" ) );
    NoModalDialogGuard noDialogs;
    auto* first = window.panes().front();

    // split_pane without a selector splits the active pane to the right.
    auto result = window.executeCommanderRequest( paneRequest( CommanderAction::SplitPane ) );
    INFO( result.message.toStdString() );
    REQUIRE( result.ok() );
    REQUIRE( window.panes().size() == 2 );
    auto* right = window.panes().at( 1 );
    REQUIRE( result.payload.value( "paneId" ).toString() == right->paneId() );
    REQUIRE( result.payload.value( "paneIndex" ).toInt() == 1 );
    REQUIRE( result.payload.value( "activePaneId" ).toString() == right->paneId() );
    REQUIRE( result.payload.value( "panes" ).toList().size() == 2 );
    REQUIRE( window.activePane() == right );
    REQUIRE( paneEntry( window.commanderWindowInfo(), right->paneId() )
                 .value( "orientationPath" )
                 .toList()
             == orientationPath( { { "horizontal", 1 } } ) );

    // A tab selector splits the tab's pane; "down" stacks the new pane below it.
    auto split = paneRequest( CommanderAction::SplitPane );
    split.tabId = a;
    split.paneDirection = "down";
    result = window.executeCommanderRequest( split );
    REQUIRE( result.ok() );
    REQUIRE( window.panes().size() == 3 );
    auto* below = window.panes().at( 1 );
    REQUIRE( result.payload.value( "paneId" ).toString() == below->paneId() );
    REQUIRE( paneEntry( window.commanderWindowInfo(), below->paneId() )
                 .value( "orientationPath" )
                 .toList()
             == orientationPath( { { "horizontal", 0 }, { "vertical", 1 } } ) );

    split.tabId.clear();
    split.paneDirection = "left";
    REQUIRE( window.executeCommanderRequest( split ).code == CommanderResultCode::InvalidRequest );
    split.paneDirection.clear();
    split.paneId = "no-such-pane";
    REQUIRE( window.executeCommanderRequest( split ).code == CommanderResultCode::NotFound );
    split.paneId.clear();
    split.paneIndex = 7;
    REQUIRE( window.executeCommanderRequest( split ).code == CommanderResultCode::NotFound );
    // One selector kind at a time, also for requests that do not come through the CLI.
    split.paneIndex.reset();
    split.paneId = first->paneId();
    split.tabId = a;
    REQUIRE( window.executeCommanderRequest( split ).code == CommanderResultCode::InvalidRequest );
    REQUIRE( window.panes().size() == 3 );

    // focus_pane activates a pane and makes its current tab the focused tab.
    auto focus = paneRequest( CommanderAction::FocusPane );
    focus.paneIndex = 0;
    result = window.executeCommanderRequest( focus );
    REQUIRE( result.ok() );
    REQUIRE( window.activePane() == first );
    REQUIRE( fixture.currentTabId() == c );
    REQUIRE( result.payload.value( "paneId" ).toString() == first->paneId() );
    REQUIRE( result.payload.value( "currentTabId" ).toString() == c );
    focus.paneIndex.reset();
    focus.paneId = right->paneId();
    REQUIRE( window.executeCommanderRequest( focus ).ok() );
    REQUIRE( window.activePane() == right );
    REQUIRE( fixture.currentTabId().isEmpty() );
    focus.paneId = "no-such-pane";
    REQUIRE( window.executeCommanderRequest( focus ).code == CommanderResultCode::NotFound );
    REQUIRE( window.executeCommanderRequest( paneRequest( CommanderAction::FocusPane ) ).code
             == CommanderResultCode::InvalidRequest );
    focus.paneId = first->paneId();
    focus.tabId = a;
    REQUIRE( window.executeCommanderRequest( focus ).code == CommanderResultCode::InvalidRequest );
    REQUIRE( window.activePane() == right );

    // move_tab keeps the tab id; the destination is a pane id, a pane index or a new pane.
    auto move = paneRequest( CommanderAction::MoveTab );
    move.tabId = b;
    move.paneId = right->paneId();
    result = window.executeCommanderRequest( move );
    REQUIRE( result.ok() );
    REQUIRE( paneTabIds( right ) == QStringList{ b } );
    REQUIRE( result.payload.value( "tabId" ).toString() == b );
    REQUIRE( result.payload.value( "paneId" ).toString() == right->paneId() );
    REQUIRE( result.payload.value( "paneIndex" ).toInt() == 2 );
    REQUIRE( result.payload.value( "paneTabIndex" ).toInt() == 0 );
    REQUIRE( result.payload.value( "tabIndex" ).toInt() == 2 );
    REQUIRE( fixture.currentTabId() == b );
    REQUIRE( window.activePane() == right );

    move.tabId = c;
    move.paneId.clear();
    move.paneIndex = 1;
    REQUIRE( window.executeCommanderRequest( move ).ok() );
    REQUIRE( paneTabIds( below ) == QStringList{ c } );
    REQUIRE( fixture.tabOrder() == QStringList{ a, c, b } );

    // Moving a tab into its own pane changes nothing.
    REQUIRE( window.executeCommanderRequest( move ).ok() );
    REQUIRE( paneTabIds( below ) == QStringList{ c } );

    move.paneIndex.reset();
    move.paneDirection = "down";
    move.tabId = b;
    result = window.executeCommanderRequest( move );
    REQUIRE( result.ok() );
    REQUIRE( window.panes().size() == 4 );
    auto* created = window.paneForTabId( b );
    REQUIRE( created != right );
    REQUIRE( right->tabs()->count() == 0 );
    REQUIRE( result.payload.value( "paneId" ).toString() == created->paneId() );
    REQUIRE( paneEntry( window.commanderWindowInfo(), created->paneId() )
                 .value( "orientationPath" )
                 .toList()
             == orientationPath( { { "horizontal", 1 }, { "vertical", 1 } } ) );

    move.paneDirection.clear();
    REQUIRE( window.executeCommanderRequest( move ).code == CommanderResultCode::InvalidRequest );
    move.paneId = first->paneId();
    move.paneDirection = "down";
    REQUIRE( window.executeCommanderRequest( move ).code == CommanderResultCode::InvalidRequest );
    move.paneDirection.clear();
    move.tabId = "no-such-tab";
    REQUIRE( window.executeCommanderRequest( move ).code == CommanderResultCode::NotFound );
    // The tab is in this window, so a missing destination pane is a wrong request: routing
    // stops here instead of asking other windows.
    move.tabId = b;
    move.paneId = "no-such-pane";
    result = window.executeCommanderRequest( move );
    REQUIRE( result.code == CommanderResultCode::InvalidRequest );
    REQUIRE( result.message.contains( "no-such-pane" ) );

    // --tab-index keeps counting tabs pane by pane in layout order.
    REQUIRE( fixture.focusTab( {}, 2 ).ok() );
    REQUIRE( fixture.currentTabId() == b );
    REQUIRE( window.activePane() == created );

    // close_pane never asks: a pane with tabs needs tabs=close or tabs=move.
    auto close = paneRequest( CommanderAction::ClosePane );
    close.paneId = below->paneId();
    result = window.executeCommanderRequest( close );
    REQUIRE( result.code == CommanderResultCode::InvalidRequest );
    REQUIRE( result.message.contains( "tabs" ) );
    REQUIRE( window.panes().size() == 4 );
    close.paneTabs = "keep";
    REQUIRE( window.executeCommanderRequest( close ).code == CommanderResultCode::InvalidRequest );

    close.paneTabs = "move";
    result = window.executeCommanderRequest( close );
    REQUIRE( result.ok() );
    REQUIRE( window.panes().size() == 3 );
    REQUIRE( result.payload.value( "closedPaneId" ).toString() == below->paneId() );
    REQUIRE( result.payload.value( "movedTabIds" ).toStringList() == QStringList{ c } );
    REQUIRE( paneTabIds( first ) == QStringList{ a, c } );

    // An empty pane closes without tabs=...
    close.paneTabs.clear();
    close.paneId = right->paneId();
    REQUIRE( window.executeCommanderRequest( close ).ok() );
    REQUIRE( window.panes().size() == 2 );

    close.paneId = created->paneId();
    close.paneTabs = "close";
    result = window.executeCommanderRequest( close );
    REQUIRE( result.ok() );
    REQUIRE( result.payload.value( "closedTabIds" ).toStringList() == QStringList{ b } );
    REQUIRE( window.panes().size() == 1 );
    REQUIRE( fixture.tabInfo( b ).isEmpty() );

    close.paneId = first->paneId();
    close.paneTabs = "move";
    result = window.executeCommanderRequest( close );
    REQUIRE( result.code == CommanderResultCode::InvalidRequest );
    REQUIRE( window.panes().size() == 1 );

    // merge_panes moves every tab back into one pane and keeps the focused tab.
    REQUIRE( window.executeCommanderRequest( paneRequest( CommanderAction::SplitPane ) ).ok() );
    move = paneRequest( CommanderAction::MoveTab );
    move.tabId = a;
    move.paneIndex = 1;
    REQUIRE( window.executeCommanderRequest( move ).ok() );
    REQUIRE( fixture.tabOrder() == QStringList{ c, a } );
    // merge_panes acts on a whole window and refuses pane or tab selectors.
    auto merge = paneRequest( CommanderAction::MergePanes );
    merge.tabId = a;
    REQUIRE( window.executeCommanderRequest( merge ).code == CommanderResultCode::InvalidRequest );
    REQUIRE( window.panes().size() == 2 );
    result = window.executeCommanderRequest( paneRequest( CommanderAction::MergePanes ) );
    REQUIRE( result.ok() );
    REQUIRE( window.panes().size() == 1 );
    REQUIRE( fixture.tabOrder() == QStringList{ c, a } );
    REQUIRE( fixture.currentTabId() == a );
    REQUIRE( result.payload.value( "panes" ).toList().size() == 1 );
    REQUIRE( window.executeCommanderRequest( paneRequest( CommanderAction::MergePanes ) ).ok() );

    // A ninth pane is refused with the reason.
    for ( int panes = 1; panes < LogPaneArea::MaxPanes; ++panes ) {
        REQUIRE( window.executeCommanderRequest( paneRequest( CommanderAction::SplitPane ) ).ok() );
    }
    result = window.executeCommanderRequest( paneRequest( CommanderAction::SplitPane ) );
    REQUIRE( result.code == CommanderResultCode::ExecutionFailed );
    REQUIRE( result.message.contains( "at most 8 panes" ) );
    REQUIRE( window.panes().size() == 8 );
    move.paneIndex.reset();
    move.paneDirection = "right";
    REQUIRE( window.executeCommanderRequest( move ).code == CommanderResultCode::ExecutionFailed );

    REQUIRE_FALSE( noDialogs.seen() );
}

// Dmitry's 2026-11-16 report: pane commands in every context menu, a menu for an empty pane,
// a usable search bar in a narrow pane and narrower panes.

namespace {
// Runs `inspect` on the next popup menu that opens, then closes it.
class PopupMenuDriver {
public:
    explicit PopupMenuDriver( std::function<void( QMenu& )> inspect )
        : inspect_( std::move( inspect ) )
    {
        timer_.setInterval( 20 );
        QObject::connect( &timer_, &QTimer::timeout, &timer_, [ this ] {
            auto* menu = qobject_cast<QMenu*>( QApplication::activePopupWidget() );
            if ( menu == nullptr ) {
                return;
            }
            timer_.stop();
            seen_ = menu->objectName();
            inspect_( *menu );
            menu->close();
        } );
        timer_.start();
    }

    QString seen() const
    {
        return seen_;
    }

private:
    std::function<void( QMenu& )> inspect_;
    QTimer timer_;
    QString seen_;
};

QStringList actionNames( const QMenu& menu )
{
    QStringList names;
    for ( const auto* action : menu.actions() ) {
        if ( action->menu() != nullptr ) {
            names.append( action->menu()->objectName() );
        }
        else if ( !action->isSeparator() ) {
            names.append( action->objectName() );
        }
    }
    return names;
}
} // namespace

TEST_CASE( "pane_context_menus: log views and empty panes offer the pane commands",
           "[ui][workbench][U16]" )
{
    QTemporaryDir directory;
    REQUIRE( directory.isValid() );
    PaneFixture fixture( "U16PaneMenus" );
    auto& window = fixture.window();
    const auto a = fixture.open( writeLog( directory, "a.log" ) );

    // The log view's context menu has a Panes submenu with the commands of the View menu.
    auto* crawler = qobject_cast<CrawlerWidget*>( window.panes().front()->tabs()->widget( 0 ) );
    REQUIRE( crawler != nullptr );
    auto* view = crawler->findChild<AbstractLogView*>();
    REQUIRE( view != nullptr );
    REQUIRE( view->findChild<QMenu*>( "logViewPaneMenu" ) != nullptr );
    QMenu viewMenu;
    window.populatePaneMenu( viewMenu, view );
    const auto viewEntries = actionNames( viewMenu );
    INFO( viewEntries.join( ", " ).toStdString() );
    CHECK( viewEntries.contains( "logViewMoveToPaneMenu" ) );
    CHECK( viewEntries.contains( "paneMenuSplitRightAction" ) );
    CHECK( viewEntries.contains( "paneMenuSplitDownAction" ) );
    CHECK( viewEntries.contains( "paneMenuCloseAction" ) );
    CHECK( viewEntries.contains( "paneMenuMergeAction" ) );
    auto* splitRight = viewMenu.findChild<QAction*>( "paneMenuSplitRightAction" );
    REQUIRE( splitRight != nullptr );
    splitRight->trigger();
    REQUIRE( window.panes().size() == 2 );
    auto* empty = window.panes().back();
    REQUIRE( empty->tabs()->count() == 0 );

    // An empty pane opens its own menu; its Move Tab Here entry brings a tab over.
    QStringList emptyEntries;
    PopupMenuDriver driver( [ &emptyEntries ]( QMenu& menu ) {
        emptyEntries = actionNames( menu );
        auto* moveHere = menu.findChild<QMenu*>( "emptyPaneMoveTabHereMenu" );
        if ( moveHere != nullptr && !moveHere->actions().isEmpty() ) {
            moveHere->actions().front()->trigger();
        }
    } );
    auto* placeholder = empty->findChild<QLabel*>( "logPanePlaceholder" );
    REQUIRE( placeholder != nullptr );
    REQUIRE( placeholder->isVisible() );
    QContextMenuEvent request( QContextMenuEvent::Mouse, placeholder->rect().center(),
                               placeholder->mapToGlobal( placeholder->rect().center() ) );
    QApplication::sendEvent( placeholder, &request );
    REQUIRE( driver.seen() == QStringLiteral( "emptyPaneContextMenu" ) );
    INFO( emptyEntries.join( ", " ).toStdString() );
    CHECK( emptyEntries.contains( "emptyPaneOpenFileAction" ) );
    CHECK( emptyEntries.contains( "emptyPaneOpenComPortAction" ) );
    CHECK( emptyEntries.contains( "emptyPaneMoveTabHereMenu" ) );
    CHECK( emptyEntries.contains( "paneMenuCloseAction" ) );
    CHECK( emptyEntries.contains( "paneMenuMergeAction" ) );
    REQUIRE( waitUiState( [ empty, a ] { return paneTabIds( empty ) == QStringList{ a }; } ) );
}

namespace {
// Issue #292: the state of one view-toggle entry of a log view's context menu.
struct ViewToggleEntry {
    bool found = false;
    bool visible = false;
    bool enabled = false;
    bool checked = false;
    QString text;
};

// Right-clicks `view`, reads the entry `name` of its context menu and, with `pick`, picks it;
// `beforePick` runs while the menu is open, just before the pick.
ViewToggleEntry useViewToggle( AbstractLogView* view, const QString& name, bool pick,
                               const std::function<void()>& beforePick = {} )
{
    ViewToggleEntry seen;
    PopupMenuDriver driver( [ & ]( QMenu& menu ) {
        auto* entry = menu.findChild<QAction*>( name );
        if ( entry == nullptr ) {
            return;
        }
        seen = { true, entry->isVisible(), entry->isEnabled(), entry->isChecked(),
                 entry->text() };
        if ( pick ) {
            if ( beforePick ) {
                beforePick();
            }
            entry->trigger();
        }
    } );
    const QPoint point( view->viewport()->width() / 2, view->fontMetrics().height() / 2 );
    QTest::mousePress( view->viewport(), Qt::RightButton, Qt::NoModifier, point );
    QTest::mouseRelease( view->viewport(), Qt::RightButton, Qt::NoModifier, point );
    REQUIRE( driver.seen() == QStringLiteral( "logViewContextMenu" ) );
    REQUIRE( seen.found );
    return seen;
}

AbstractLogView* visibleView( CrawlerWidget* crawler, const QString& kind )
{
    for ( auto* view : crawler->findChildren<AbstractLogView*>() ) {
        if ( view->pluginViewKind() == kind && view->isVisible() ) {
            return view;
        }
    }
    return nullptr;
}

// Restores the global line-number settings the test changes.
struct LineNumbersRestoreGuard {
    bool main = Configuration::get().mainLineNumbersVisible();
    bool filtered = Configuration::get().filteredLineNumbersVisible();
    ~LineNumbersRestoreGuard()
    {
        auto& config = Configuration::get();
        config.setMainLineNumbersVisible( main );
        config.setFilteredLineNumbersVisible( filtered );
        config.save();
    }
};

QByteArray numberedLines( int first, int count )
{
    QByteArray lines;
    for ( int line = first; line < first + count; ++line ) {
        lines += "ERROR line " + QByteArray::number( line ) + '\n';
    }
    return lines;
}
} // namespace

// Issue #292: Wrap text, Show line numbers and Follow file in the context menu of both views,
// in a file tab and a live COM tab, from a pane that is not the active one.
TEST_CASE( "view_toggle_context_menu: Wrap text, Show line numbers and Follow file in both views",
           "[ui][workbench][U16][issue292]" )
{
    SessionRestoreGuard sessionGuard;
    LineNumbersRestoreGuard lineNumbersGuard;
    QTemporaryDir directory;
    REQUIRE( directory.isValid() );
    const auto filePath = writeLog( directory, "file.log", numberedLines( 0, 300 ) );
    const auto capturePath = writeLog( directory, "capture.log", numberedLines( 0, 300 ) );

    PaneFixture fixture( "U292ViewToggles" );
    auto& window = fixture.window();
    auto* textWrap = fixture.action( "textWrapAction" );
    auto* follow = fixture.action( "followAction" );
    auto* mainLineNumbers = fixture.action( "lineNumbersVisibleInMainAction" );
    auto* filteredLineNumbers = fixture.action( "lineNumbersVisibleInFilteredAction" );
    REQUIRE( follow->isEnabled() );

    const auto fileTab = fixture.open( filePath );
    const auto captureTab = fixture.open( capturePath );
    const auto crawlerOf = [ & ]( const QString& tabId ) {
        auto* pane = window.paneForTabId( tabId );
        REQUIRE( pane != nullptr );
        auto* crawler = qobject_cast<CrawlerWidget*>(
            pane->tabs()->widget( pane->tabs()->findTabById( tabId ) ) );
        REQUIRE( crawler != nullptr );
        return crawler;
    };

    // The capture tab is a live COM tab: a logical session without a device or worker.
    SerialCaptureSettings settings;
    settings.portName = QStringLiteral( "CILOGG_TEST_ISSUE_292" );
    settings.filePath = capturePath;
    settings.useForActions = false;
    auto stream = std::make_shared<StreamSession>( settings );
    StreamSessionTestAccess::openConnection( *stream );
    window.paneForTabId( captureTab )->tabs()->setStreamSessionForPath( capturePath, stream );

    // The file tab goes to a pane of its own, so each menu is opened on a pane that is not the
    // active one.
    REQUIRE( window.moveTabToNewPane( fileTab, Qt::Horizontal ) != nullptr );
    // Each pane gets a second tab, so a tab of the same pane can be selected while a menu is open.
    REQUIRE( fixture.focusTab( fileTab ).ok() );
    const auto fileNeighbour = fixture.open( writeLog( directory, "file-neighbour.log" ) );
    REQUIRE( window.paneForTabId( fileNeighbour ) == window.paneForTabId( fileTab ) );
    REQUIRE( fixture.focusTab( captureTab ).ok() );
    const auto captureNeighbour = fixture.open( writeLog( directory, "capture-neighbour.log" ) );
    REQUIRE( window.paneForTabId( captureNeighbour ) == window.paneForTabId( captureTab ) );

    for ( const auto& [ tabId, path ] :
          { std::pair{ fileTab, filePath }, std::pair{ captureTab, capturePath } } ) {
        INFO( "tab " << path.toStdString() );
        REQUIRE( fixture.focusTab( tabId ).ok() );
        auto* crawler = crawlerOf( tabId );
        CommanderRequest search;
        search.action = CommanderAction::Search;
        search.tabId = tabId;
        search.searchText = QStringLiteral( "ERROR" );
        search.searchAutoRefresh = true; // the filtered view gets the appended matches
        REQUIRE( window.executeCommanderRequest( search ).ok() );
        REQUIRE( waitUiState( [ & ] { return crawler->matchCount() == 300; } ) );
        auto* mainView = visibleView( crawler, QStringLiteral( "main" ) );
        auto* filteredView = visibleView( crawler, QStringLiteral( "filtered" ) );
        REQUIRE( mainView != nullptr );
        REQUIRE( filteredView != nullptr );

        // The other tab is current: the context menu acts on the tab it was opened on.
        const auto other = tabId == fileTab ? captureTab : fileTab;
        REQUIRE( fixture.focusTab( other ).ok() );
        REQUIRE( fixture.currentTabId() == other );

        // Wrap text: per tab; the View menu shows the current tab.
        const auto wrapBefore = crawler->isTextWrapEnabled();
        auto entry = useViewToggle( mainView, QStringLiteral( "logViewWrapTextAction" ), true );
        CHECK( fixture.currentTabId() == tabId );
        CHECK( entry.visible );
        CHECK( entry.enabled );
        CHECK( entry.checked == wrapBefore );
        CHECK( entry.text.startsWith( QStringLiteral( "Wrap text" ) ) );
        if ( !textWrap->shortcut().isEmpty() ) {
            CHECK( entry.text.endsWith(
                QLatin1Char( '\t' ) + textWrap->shortcut().toString( QKeySequence::NativeText ) ) );
        }
        REQUIRE( waitUiState( [ & ] { return crawler->isTextWrapEnabled() != wrapBefore; } ) );
        CHECK( textWrap->isChecked() == !wrapBefore );
        CHECK( mainView->isTextWrapEnabled() == !wrapBefore );
        CHECK( filteredView->isTextWrapEnabled() == !wrapBefore );
        entry = useViewToggle( filteredView, QStringLiteral( "logViewWrapTextAction" ), true );
        CHECK( entry.checked == !wrapBefore );
        REQUIRE( waitUiState( [ & ] { return crawler->isTextWrapEnabled() == wrapBefore; } ) );
        CHECK( textWrap->isChecked() == wrapBefore );
        CHECK( filteredView->isTextWrapEnabled() == wrapBefore );

        // The window itself makes the view's tab the current one (not only the mouse press),
        // and hands out the actions of the View menu.
        REQUIRE( fixture.focusTab( other ).ok() );
        const auto toggles = window.viewToggles( filteredView, true );
        CHECK( fixture.currentTabId() == tabId );
        CHECK( toggles.textWrap == textWrap );
        CHECK( toggles.lineNumbers == filteredLineNumbers );
        CHECK( toggles.follow == follow );
        CHECK( window.viewToggles( mainView, false ).lineNumbers == mainLineNumbers );

        // Another tab becomes the current one while the menu is open (a Commander request, a
        // new COM tab): the pick still changes the tab the menu was opened on, and only it.
        auto* otherCrawler = crawlerOf( other );
        const auto otherWrap = otherCrawler->isTextWrapEnabled();
        entry = useViewToggle( mainView, QStringLiteral( "logViewWrapTextAction" ), true,
                               [ & ] { static_cast<void>( fixture.focusTab( other ) ); } );
        CHECK( entry.checked == wrapBefore );
        REQUIRE( waitUiState( [ & ] { return crawler->isTextWrapEnabled() != wrapBefore; } ) );
        CHECK( fixture.currentTabId() == tabId );
        CHECK( textWrap->isChecked() == !wrapBefore );
        CHECK( otherCrawler->isTextWrapEnabled() == otherWrap );
        useViewToggle( mainView, QStringLiteral( "logViewWrapTextAction" ), true );
        REQUIRE( waitUiState( [ & ] { return crawler->isTextWrapEnabled() == wrapBefore; } ) );

        // ... or another tab of the same pane is selected meanwhile: the view's own tab is
        // selected again, and the pick changes it.
        const auto sibling = tabId == fileTab ? fileNeighbour : captureNeighbour;
        auto* siblingCrawler = crawlerOf( sibling );
        const auto siblingWrap = siblingCrawler->isTextWrapEnabled();
        entry = useViewToggle( mainView, QStringLiteral( "logViewWrapTextAction" ), true,
                               [ & ] { static_cast<void>( fixture.focusTab( sibling ) ); } );
        CHECK( entry.checked == wrapBefore );
        REQUIRE( waitUiState( [ & ] { return crawler->isTextWrapEnabled() != wrapBefore; } ) );
        CHECK( fixture.currentTabId() == tabId );
        CHECK( textWrap->isChecked() == !wrapBefore );
        CHECK( siblingCrawler->isTextWrapEnabled() == siblingWrap );
        useViewToggle( mainView, QStringLiteral( "logViewWrapTextAction" ), true );
        REQUIRE( waitUiState( [ & ] { return crawler->isTextWrapEnabled() == wrapBefore; } ) );

        // Show line numbers: one global setting per view kind, as in the View menu.
        for ( auto* view : { mainView, filteredView } ) {
            auto* source = view == mainView ? mainLineNumbers : filteredLineNumbers;
            auto* otherSource = view == mainView ? filteredLineNumbers : mainLineNumbers;
            const auto before = source->isChecked();
            const auto otherBefore = otherSource->isChecked();
            INFO( "view " << view->pluginViewKind().toStdString() );
            entry = useViewToggle( view, QStringLiteral( "logViewLineNumbersAction" ), true );
            CHECK( entry.visible );
            CHECK( entry.checked == before );
            CHECK( entry.text.startsWith( QStringLiteral( "Show line numbers" ) ) );
            CHECK( source->isChecked() == !before );
            CHECK( otherSource->isChecked() == otherBefore );
            const auto saved = view == mainView ? Configuration::get().mainLineNumbersVisible()
                                                : Configuration::get().filteredLineNumbersVisible();
            CHECK( saved == !before );
            REQUIRE( waitUiState( [ & ] { return view->areLineNumbersVisible() == !before; } ) );
            // The View menu turns it back, and the context menu shows that.
            source->trigger();
            REQUIRE( waitUiState( [ & ] { return view->areLineNumbersVisible() == before; } ) );
            entry = useViewToggle( view, QStringLiteral( "logViewLineNumbersAction" ), false );
            CHECK( entry.checked == before );
        }

        // Follow file: the toolbar button's action; the view follows new lines. With file
        // watching off the window disables the action, and the entry shows it disabled.
        REQUIRE( fixture.focusTab( other ).ok() );
        REQUIRE_FALSE( crawler->isFollowEnabled() );
        follow->setEnabled( false );
        entry = useViewToggle( mainView, QStringLiteral( "logViewFollowAction" ), true );
        CHECK_FALSE( entry.enabled );
        CHECK_FALSE( crawler->isFollowEnabled() );
        CHECK_FALSE( follow->isChecked() );
        follow->setEnabled( true );
        REQUIRE( fixture.focusTab( other ).ok() );
        entry = useViewToggle( filteredView, QStringLiteral( "logViewFollowAction" ), true );
        CHECK( entry.enabled );
        CHECK_FALSE( entry.checked );
        CHECK( entry.text.startsWith( QStringLiteral( "Follow file" ) ) );
        REQUIRE( waitUiState( [ & ] { return crawler->isFollowEnabled(); } ) );
        CHECK( follow->isChecked() );
        QFile file( path );
        REQUIRE( file.open( QIODevice::Append ) );
        REQUIRE( file.write( numberedLines( 300, 200 ) ) > 0 );
        file.close();
        FileWatcher::getFileWatcher().fileChangedOnDisk( QDir::toNativeSeparators( path ) );
        REQUIRE( waitUiState( [ & ] { return crawler->matchCount() == 500; } ) );
        INFO( "main end=" << mainView->visibleLineEnd().get()
                          << " filtered end=" << filteredView->visibleLineEnd().get() );
        REQUIRE( waitUiState( [ & ] { return mainView->visibleLineEnd().get() == 499u; } ) );
        REQUIRE( waitUiState( [ & ] { return filteredView->visibleLineEnd().get() == 499u; } ) );
        entry = useViewToggle( mainView, QStringLiteral( "logViewFollowAction" ), true );
        CHECK( entry.checked );
        REQUIRE( waitUiState( [ & ] { return !crawler->isFollowEnabled(); } ) );
        CHECK_FALSE( follow->isChecked() );
        // The toolbar button turns it back on, and the context menu shows that.
        follow->trigger();
        REQUIRE( waitUiState( [ & ] { return crawler->isFollowEnabled(); } ) );
        entry = useViewToggle( mainView, QStringLiteral( "logViewFollowAction" ), false );
        CHECK( entry.checked );
        follow->trigger();
        REQUIRE( waitUiState( [ & ] { return !crawler->isFollowEnabled(); } ) );
    }
}

TEST_CASE( "narrow_pane_search_bar: a narrow pane folds buttons, keeps the pattern box usable",
           "[ui][workbench][U16]" )
{
    QTemporaryDir directory;
    REQUIRE( directory.isValid() );
    PaneFixture fixture( "U16NarrowSearch" );
    auto& window = fixture.window();
    fixture.open( writeLog( directory, "a.log" ) );
    auto* crawler = qobject_cast<CrawlerWidget*>( window.panes().front()->tabs()->widget( 0 ) );
    REQUIRE( crawler != nullptr );
    auto* bar = crawler->findChild<QWidget*>( "searchBar" );
    auto* pattern = crawler->findChild<QComboBox*>( "searchLineEdit" );
    auto* overflow = crawler->findChild<QToolButton*>( "searchBarOverflowButton" );
    auto* keep = crawler->findChild<QToolButton*>( "keepSearchResultsButton" );
    REQUIRE( bar != nullptr );
    REQUIRE( pattern != nullptr );
    REQUIRE( overflow != nullptr );
    REQUIRE( keep != nullptr );

    // The unfolded bar: every control at its full size, nothing in the overflow menu.
    window.resize( 4000, 700 );
    REQUIRE( waitUiState( [ overflow ] { return overflow->isHidden(); } ) );
    // As the layout lays it out: controls, the spacing between them and the margins.
    const auto margins = bar->layout()->contentsMargins();
    int unfolded = margins.left() + margins.right();
    for ( const auto* child :
          bar->findChildren<QWidget*>( QString{}, Qt::FindDirectChildrenOnly ) ) {
        if ( child != overflow && !child->isHidden() ) {
            unfolded += std::max( child->sizeHint().width(), child->minimumWidth() )
                        + bar->layout()->spacing();
        }
    }

    // A pane may now get half as narrow as the unfolded search bar.
    const auto paneMinimum = window.panes().front()->minimumSizeHint().width();
    INFO( "pane minimum " << paneMinimum << " px, unfolded search bar " << unfolded << " px" );
    CHECK( paneMinimum <= unfolded / 2 + 30 );

    // At the minimum, buttons fold into the overflow menu and the pattern box keeps its room.
    window.resize( 100, 700 );
    REQUIRE( waitUiState( [ bar ] { return bar->width() <= bar->minimumWidth() + 40; } ) );
    REQUIRE( waitUiState( [ overflow ] { return !overflow->isHidden(); } ) );
    CHECK( keep->isHidden() );
    CHECK( pattern->width() >= pattern->minimumWidth() );
    CHECK( pattern->minimumWidth() >= pattern->fontMetrics().averageCharWidth() * 15 );
}

namespace {
// Sends a drag over `pane` and a drop at `position` (pane coordinates), as Qt does when the
// mouse is released there. Returns whether the pane accepted the drag.
bool dropOnPane( LogPane* pane, const QPoint& position, QMimeData* mimeData, Qt::DropAction action )
{
    // Qt 6.12 takes the position as QPointF and deprecates the QPoint form.
#if QT_VERSION >= QT_VERSION_CHECK( 6, 12, 0 )
    QDragEnterEvent enter( QPointF( position ), action, mimeData, Qt::LeftButton, Qt::NoModifier );
#else
    QDragEnterEvent enter( position, action, mimeData, Qt::LeftButton, Qt::NoModifier );
#endif
    QApplication::sendEvent( pane, &enter );
    if ( !enter.isAccepted() ) {
        return false;
    }
    QDropEvent drop( QPointF( position ), action, mimeData, Qt::LeftButton, Qt::NoModifier );
    QApplication::sendEvent( pane, &drop );
    return drop.isAccepted();
}

// The position of `pane`'s tab `index`, left or right of its middle, in pane coordinates.
// Waits until a pane's tab row is shown and laid out, so tab positions are where they are drawn.
bool tabBarLaidOut( LogPane* pane )
{
    return waitUiState( [ pane ] {
        auto* bar = pane->tabs()->tabBar();
        return bar->isVisible() && bar->count() > 0 && bar->width() > 0
               && bar->rect().contains( bar->tabRect( 0 ).center() );
    } );
}

QPoint tabPosition( LogPane* pane, int index, bool rightHalf )
{
    auto* bar = pane->tabs()->tabBar();
    const auto rect = bar->tabRect( index );
    const QPoint onBar( rightHalf ? rect.right() - 2 : rect.left() + 2, rect.center().y() );
    return bar->mapTo( pane, onBar );
}
} // namespace

TEST_CASE( "drag_and_drop: tabs dragged onto another pane move there, files dropped open there",
           "[ui][workbench][U16][U16c]" )
{
    SessionRestoreGuard restoreSession;
    QTemporaryDir directory;
    REQUIRE( directory.isValid() );
    const auto a = writeLog( directory, "a.log" );
    const auto b = writeLog( directory, "b.log" );
    const auto c = writeLog( directory, "c.log" );
    const auto d = writeLog( directory, "d.log" );
    PaneFixture fixture( "U16DragDrop" );
    auto& window = fixture.window();
    const auto tabA = fixture.open( a );
    const auto tabB = fixture.open( b );
    const auto tabC = fixture.open( c );
    auto* first = window.panes().front();
    auto* second = window.splitPane( first, Qt::Horizontal );
    REQUIRE( second != nullptr );
    REQUIRE( paneTabIds( second ).isEmpty() );

    // A tab dropped on the empty pane moves there with its tab id, and that pane becomes active.
    std::unique_ptr<QMimeData> dragB( tabDragMimeData( tabB, &window ) );
    REQUIRE( dropOnPane( second, second->rect().center(), dragB.get(), Qt::MoveAction ) );
    CHECK( paneTabIds( second ) == QStringList{ tabB } );
    CHECK( paneTabIds( first ) == QStringList{ tabA, tabC } );
    CHECK( window.activePane() == second );
    CHECK( fixture.currentTabId() == tabB );

    // Dropped on the pane body it goes to the end; on a tab, before or after it by side.
    std::unique_ptr<QMimeData> dragA( tabDragMimeData( tabA, &window ) );
    REQUIRE( dropOnPane( second, second->rect().center(), dragA.get(), Qt::MoveAction ) );
    REQUIRE( paneTabIds( second ) == QStringList{ tabB, tabA } );
    REQUIRE( tabBarLaidOut( second ) );
    std::unique_ptr<QMimeData> dragC( tabDragMimeData( tabC, &window ) );
    REQUIRE( dropOnPane( second, tabPosition( second, 0, false ), dragC.get(), Qt::MoveAction ) );
    CHECK( paneTabIds( second ) == QStringList{ tabC, tabB, tabA } );
    CHECK( paneTabIds( first ).isEmpty() );

    // Into the emptied first pane, then back right of tab C's middle: after C.
    std::unique_ptr<QMimeData> toFirst( tabDragMimeData( tabA, &window ) );
    REQUIRE( dropOnPane( first, first->rect().center(), toFirst.get(), Qt::MoveAction ) );
    CHECK( paneTabIds( first ) == QStringList{ tabA } );
    CHECK( paneTabIds( second ) == QStringList{ tabC, tabB } );
    REQUIRE( tabBarLaidOut( second ) );
    std::unique_ptr<QMimeData> afterC( tabDragMimeData( tabA, &window ) );
    REQUIRE( dropOnPane( second, tabPosition( second, 0, true ), afterC.get(), Qt::MoveAction ) );
    CHECK( paneTabIds( second ) == QStringList{ tabC, tabA, tabB } );
    // Both back to the first pane.
    std::unique_ptr<QMimeData> backA( tabDragMimeData( tabA, &window ) );
    REQUIRE( dropOnPane( first, first->rect().center(), backA.get(), Qt::MoveAction ) );
    std::unique_ptr<QMimeData> backB( tabDragMimeData( tabB, &window ) );
    REQUIRE( dropOnPane( first, first->rect().center(), backB.get(), Qt::MoveAction ) );
    CHECK( paneTabIds( first ) == QStringList{ tabA, tabB } );
    CHECK( paneTabIds( second ) == QStringList{ tabC } );

    // A pane refuses its own tab (the tab bar reorders it), a tab of another window and a drag
    // that is neither a tab nor local files.
    std::unique_ptr<QMimeData> own( tabDragMimeData( tabC, &window ) );
    CHECK_FALSE( dropOnPane( second, second->rect().center(), own.get(), Qt::MoveAction ) );
    QWidget otherWindow;
    std::unique_ptr<QMimeData> foreign( tabDragMimeData( tabA, &otherWindow ) );
    CHECK_FALSE( dropOnPane( second, second->rect().center(), foreign.get(), Qt::MoveAction ) );
    QMimeData text;
    text.setText( "not a tab" );
    CHECK_FALSE( dropOnPane( second, second->rect().center(), &text, Qt::CopyAction ) );
    // A remote address is not a file of a pane (the window, which takes any address list, opens
    // nothing for it).
    QMimeData remote;
    remote.setUrls( { QUrl( "https://example.com/x.log" ) } );
    dropOnPane( second, second->rect().center(), &remote, Qt::CopyAction );
    CHECK( fixture.tabs().size() == 3 );
    CHECK( paneTabIds( first ) == QStringList{ tabA, tabB } );
    CHECK( paneTabIds( second ) == QStringList{ tabC } );

    // Local files dropped on a pane open in that pane.
    QMimeData files;
    files.setUrls( { QUrl::fromLocalFile( d ) } );
    REQUIRE( dropOnPane( second, second->rect().center(), &files, Qt::CopyAction ) );
    REQUIRE( waitUiState( [ & ] { return !fixture.tabIdForPath( d ).isEmpty(); } ) );
    CHECK( window.paneForTabId( fixture.tabIdForPath( d ) ) == second );
    CHECK( window.activePane() == second );
    // A file already open is shown where it is, not opened twice.
    QMimeData again;
    again.setUrls( { QUrl::fromLocalFile( a ) } );
    REQUIRE( dropOnPane( second, second->rect().center(), &again, Qt::CopyAction ) );
    CHECK( fixture.tabs().size() == 4 );
    CHECK( window.paneForTabId( tabA ) == first );
    // Several files at once, an open one first: the new one still opens in the drop pane (Codex
    // review of #254).
    const auto e = writeLog( directory, "e.log" );
    QMimeData mixed;
    mixed.setUrls( { QUrl::fromLocalFile( a ), QUrl::fromLocalFile( e ) } );
    REQUIRE( dropOnPane( second, second->rect().center(), &mixed, Qt::CopyAction ) );
    REQUIRE( waitUiState( [ & ] { return !fixture.tabIdForPath( e ).isEmpty(); } ) );
    CHECK( window.paneForTabId( fixture.tabIdForPath( e ) ) == second );
    CHECK( window.paneForTabId( tabA ) == first );
}
