/*
 * Copyright (C) 2009, 2010, 2011, 2013, 2014 Nicolas Bonnefon and other contributors
 *
 * This file is part of glogg.
 *
 * glogg is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 *
 * glogg is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with glogg.  If not, see <http://www.gnu.org/licenses/>.
 */

/*
 * Copyright (C) 2016 -- 2019 Anton Filimonov and other contributors
 *
 * This file is part of cilogg.
 *
 * cilogg is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 *
 * cilogg is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with cilogg.  If not, see <http://www.gnu.org/licenses/>.
 */

// This file implements MainWindow. It is responsible for creating and
// managing the menus, the toolbar, and the CrawlerWidget. It also
// load/save the settings on opening/closing of the app

#include "configuration.h"
#include "containers.h"
#include "log.h"
#include <QNetworkReply>
#include <cassert>
#include <exception>

#include <iterator>
#include <qaction.h>
#include <qapplication.h>

#ifdef Q_OS_WIN
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#endif // Q_OS_WIN

#include <QAbstractButton>
#include <QClipboard>
#include <QCloseEvent>
#include <QComboBox>
#include <QCoreApplication>
#include "aiaskdock.h"
#include "regexlabdock.h"
#include "valuecountdock.h"
#include <QDateTime>
#include <QDialogButtonBox>
#include <QDir>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QInputDialog>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>
#include <QLabel>
#include <QLineEdit>
#include <QListView>
#include <QMenuBar>
#include <QMessageBox>
#include <QMimeData>
#include <QPainter>
#include <QPixmap>
#include <QPointer>
#include <QProgressDialog>
#include <QRegularExpression>
#include <QResource>
#include <QScreen>
#include <QSerialPortInfo>
#include <QShortcut>
#include <QSortFilterProxyModel>
#include <QSplitter>
#include <QStringListModel>
#include <QTabBar>
#include <QTabWidget>
#include <QTemporaryFile>
#include <QTextBrowser>
#include <QTimer>
#include <QToolBar>
#include <QToolTip>
#include <QUrl>
#include <QUrlQuery>
#include <QWindow>

#include "analysiscommands.h"
#include "analysissource.h"
#include "mainwindow.h"
#include "pluginuicontroller.h"
#include "uiautomation.h"

#include "actionparametersdialog.h"
#include "actionruntime.h"
#include "actionsmanager.h"
#include "clipboard.h"
#include "comportutils.h"
#include "crawlerwidget.h"
#include "decompressor.h"
#include "dispatch_to.h"
#include "downloader.h"
#include "encodings.h"
#include "favoritefiles.h"
#include "filewatcher.h"
#include "highlightersdialog.h"
#include "highlighterset.h"
#include "highlightersmenu.h"
#include "importactionsdialog.h"
#include "importpreviewsdialog.h"
#include "issuereporter.h"
#include "klogg_version.h"
#include "logger.h"
#include "mainwindowtext.h"
#include "opencomportdialog.h"
#include "openfilehelper.h"
#include "optionsdialog.h"
#include "predefinedfilters.h"
#include "predefinedfiltersdialog.h"
#include "previewdecodersettings.h"
#include "previewdecodersettingsdialog.h"
#include "previewmanager.h"
#include "progress.h"
#include "readablesize.h"
#include "recentfiles.h"
#include "responseslog.h"
#include "serialcaptureworker.h"
#include "sessioninfo.h"
#include "shortcuts.h"
#include "startupprogress.h"
#include "streamsession.h"
#include "styles.h"
#include "tabbedcrawlerwidget.h"
#include "versionchecker.h"

namespace {

bool applicationHasMethod( const char* signature )
{
    return qApp != nullptr && qApp->metaObject()->indexOfMethod( signature ) >= 0;
}

// #259c review round 3: the output tab views CILogg opened, in every window.
ResponseOutputViews& responseOutputViews()
{
    static ResponseOutputViews views;
    return views;
}

void signalCrawlerToFollowFile( CrawlerWidget* crawler_widget )
{
    if ( crawler_widget == nullptr ) {
        return;
    }

    QPointer<CrawlerWidget> crawler = crawler_widget;
    dispatchToObject(
        [ crawler ]() {
            if ( crawler != nullptr ) {
                crawler->followSet( true );
            }
        },
        crawler_widget );
}

void showComPortMessage( QWidget* parent, QMessageBox::Icon icon, const QString& title,
                         const QString& text, bool nonBlocking )
{
    if ( !nonBlocking ) {
        if ( icon == QMessageBox::Information ) {
            QMessageBox::information( parent, title, text );
        }
        else {
            QMessageBox::warning( parent, title, text );
        }
        return;
    }

    auto* box = new QMessageBox( icon, title, text, QMessageBox::Ok, parent );
    box->setAttribute( Qt::WA_DeleteOnClose );
    box->setWindowModality( Qt::NonModal );
    box->open();
}

void waitForCrawlerStartupPreparation( CrawlerWidget* crawler_widget, const QString& fileName )
{
    if ( crawler_widget == nullptr ) {
        return;
    }

    const auto shortName = QFileInfo( fileName ).fileName();
    StartupProgress::advance( QObject::tr( "Preparing tab" ), shortName );

    if ( !crawler_widget->isStartupPreparationPending() ) {
        StartupProgress::advance( QObject::tr( "Tab ready" ), shortName );
        return;
    }

    constexpr int StartupPrepareTimeoutMs = 120000;
    constexpr int StartupPollIntervalMs = 50;

    bool timedOut = false;
    qint64 lastReportedSecond = -1;
    QEventLoop waitLoop;
    QElapsedTimer elapsed;
    QTimer pollTimer;
    elapsed.start();
    pollTimer.setInterval( StartupPollIntervalMs );
    pollTimer.setSingleShot( false );

    const auto tryFinish = [ &waitLoop, crawler_widget ]() {
        if ( !crawler_widget->isStartupPreparationPending() ) {
            waitLoop.quit();
        }
    };

    const auto loadingFinishedConnection = QObject::connect(
        crawler_widget, &CrawlerWidget::loadingFinished, &waitLoop, [ & ]( LoadingStatus status ) {
            const auto detail = QObject::tr( "%1 (%2)" )
                                    .arg( shortName, status == LoadingStatus::Successful
                                                         ? QObject::tr( "loading completed" )
                                                         : QObject::tr( "loading failed" ) );
            StartupProgress::advance( QObject::tr( "Preparing tab" ), detail );
            tryFinish();
        } );

    const auto loadingProgressConnection = QObject::connect(
        crawler_widget, &CrawlerWidget::loadingProgressed, &waitLoop, [ & ]( int progress ) {
            StartupProgress::advance( QObject::tr( "Preparing tab" ),
                                      QObject::tr( "%1 (%2%)" ).arg( shortName ).arg( progress ) );
        } );

    const auto pollConnection = QObject::connect( &pollTimer, &QTimer::timeout, &waitLoop, [ & ]() {
        tryFinish();
        if ( !crawler_widget->isStartupPreparationPending() ) {
            return;
        }

        const auto elapsedMs = elapsed.elapsed();
        if ( elapsedMs >= StartupPrepareTimeoutMs ) {
            timedOut = true;
            waitLoop.quit();
            return;
        }

        const qint64 elapsedSeconds = elapsedMs / 1000;
        if ( elapsedSeconds != lastReportedSecond ) {
            lastReportedSecond = elapsedSeconds;
            StartupProgress::message(
                QObject::tr( "Preparing tab" ),
                QObject::tr( "%1 (waiting %2s)" ).arg( shortName ).arg( elapsedSeconds ) );
        }
    } );

    pollTimer.start();
    QCoreApplication::processEvents( QEventLoop::ExcludeUserInputEvents
                                     | QEventLoop::ExcludeSocketNotifiers );
    tryFinish();
    if ( crawler_widget->isStartupPreparationPending() ) {
        waitLoop.exec( QEventLoop::ExcludeUserInputEvents );
    }

    pollTimer.stop();
    QObject::disconnect( loadingFinishedConnection );
    QObject::disconnect( loadingProgressConnection );
    QObject::disconnect( pollConnection );

    if ( timedOut ) {
        LOG_WARNING << "Startup tab preparation timeout for " << fileName.toStdString();
        StartupProgress::advance( QObject::tr( "Preparing tab" ),
                                  QObject::tr( "%1 (timeout)" ).arg( shortName ) );
    }
    else {
        StartupProgress::advance( QObject::tr( "Tab ready" ), shortName );
    }
}

static constexpr auto ClipboardMaxTry = 5;
static const auto ActionsPortSuffix = QStringLiteral( " (actions)" );

QString translateMainWindowMenu( const char* text )
{
    return QApplication::translate( "klogg::mainwindow::menu", text );
}

QString automationDisplayText( const QObject* object )
{
    if ( object == nullptr ) {
        return {};
    }

    if ( const auto* action = qobject_cast<const QAction*>( object ) ) {
        auto text = action->text();
        text.remove( '&' );
        return text;
    }

    if ( const auto* menu = qobject_cast<const QMenu*>( object ) ) {
        auto title = menu->title();
        title.remove( '&' );
        return title;
    }

    const auto textPropertyIndex = object->metaObject()->indexOfProperty( "text" );
    if ( textPropertyIndex >= 0 ) {
        auto text = object->property( "text" ).toString();
        text.remove( '&' );
        if ( !text.isEmpty() ) {
            return text;
        }
    }

    if ( const auto* widget = qobject_cast<const QWidget*>( object ) ) {
        auto windowTitle = widget->windowTitle();
        windowTitle.remove( '&' );
        return windowTitle;
    }

    return {};
}

QString automationRole( const QObject* object )
{
    if ( qobject_cast<const QAction*>( object ) != nullptr ) {
        return QStringLiteral( "action" );
    }
    if ( qobject_cast<const QMenu*>( object ) != nullptr ) {
        return QStringLiteral( "menu" );
    }
    if ( qobject_cast<const QToolBar*>( object ) != nullptr ) {
        return QStringLiteral( "toolbar" );
    }
    if ( qobject_cast<const QTabBar*>( object ) != nullptr ) {
        return QStringLiteral( "tabbar" );
    }
    if ( qobject_cast<const QTabWidget*>( object ) != nullptr ) {
        return QStringLiteral( "tabwidget" );
    }
    if ( qobject_cast<const QComboBox*>( object ) != nullptr ) {
        return QStringLiteral( "combobox" );
    }
    if ( qobject_cast<const QLineEdit*>( object ) != nullptr ) {
        return QStringLiteral( "lineedit" );
    }
    if ( qobject_cast<const QLabel*>( object ) != nullptr ) {
        return QStringLiteral( "label" );
    }
    if ( qobject_cast<const QSplitter*>( object ) != nullptr ) {
        return QStringLiteral( "splitter" );
    }
    if ( qobject_cast<const AbstractLogView*>( object ) != nullptr ) {
        return QStringLiteral( "logview" );
    }
    if ( qobject_cast<const QWidget*>( object ) != nullptr ) {
        return QStringLiteral( "widget" );
    }

    return QString::fromLatin1( object->metaObject()->className() ).toLower();
}

QVariantMap automationBounds( const QWidget* widget, const QWidget* rootWidget )
{
    QVariantMap bounds;
    if ( widget == nullptr || rootWidget == nullptr ) {
        return bounds;
    }

    const auto topLeft
        = ( widget == rootWidget ) ? QPoint{} : widget->mapTo( rootWidget, QPoint{} );
    bounds.insert( QStringLiteral( "x" ), topLeft.x() );
    bounds.insert( QStringLiteral( "y" ), topLeft.y() );
    bounds.insert( QStringLiteral( "width" ), widget->width() );
    bounds.insert( QStringLiteral( "height" ), widget->height() );
    return bounds;
}

QVariantMap automationObjectTree( const QObject* object, const QWidget* rootWidget )
{
    QVariantMap node;
    if ( object == nullptr ) {
        return node;
    }

    node.insert( QStringLiteral( "className" ), object->metaObject()->className() );
    node.insert( QStringLiteral( "objectName" ), object->objectName() );
    node.insert( QStringLiteral( "role" ), automationRole( object ) );

    const auto text = automationDisplayText( object );
    if ( !text.isEmpty() ) {
        node.insert( QStringLiteral( "text" ), text );
    }

    if ( const auto* action = qobject_cast<const QAction*>( object ) ) {
        node.insert( QStringLiteral( "enabled" ), action->isEnabled() );
        if ( action->isCheckable() ) {
            node.insert( QStringLiteral( "checked" ), action->isChecked() );
        }
    }

    if ( const auto* widget = qobject_cast<const QWidget*>( object ) ) {
        node.insert( QStringLiteral( "enabled" ), widget->isEnabled() );
        node.insert( QStringLiteral( "visible" ), widget->isVisible() );
        node.insert( QStringLiteral( "bounds" ), automationBounds( widget, rootWidget ) );
        if ( !widget->accessibleName().isEmpty() ) {
            node.insert( QStringLiteral( "accessibleName" ), widget->accessibleName() );
        }
        if ( const auto* button = qobject_cast<const QAbstractButton*>( widget );
             button != nullptr && button->isCheckable() ) {
            node.insert( QStringLiteral( "checked" ), button->isChecked() );
        }
    }

    QVariantList children;
    const auto objectChildren = object->children();
    children.reserve( objectChildren.size() );
    for ( const auto* child : objectChildren ) {
        children.push_back( automationObjectTree( child, rootWidget ) );
    }
    node.insert( QStringLiteral( "children" ), children );

    return node;
}

QVariantMap automationActionPayload( const QAction* action )
{
    QVariantMap payload;
    if ( action == nullptr ) {
        return payload;
    }

    auto text = action->text();
    text.remove( '&' );

    payload.insert( QStringLiteral( "className" ), action->metaObject()->className() );
    payload.insert( QStringLiteral( "objectName" ), action->objectName() );
    payload.insert( QStringLiteral( "role" ), QStringLiteral( "action" ) );
    payload.insert( QStringLiteral( "text" ), text );
    payload.insert( QStringLiteral( "enabled" ), action->isEnabled() );
    if ( action->isCheckable() ) {
        payload.insert( QStringLiteral( "checked" ), action->isChecked() );
    }

    return payload;
}

} // namespace

QTranslator MainWindow::mTranslator;
QTranslator MainWindow::mQtTranslator;

MainWindow::MainWindow( WindowSession session )
    : session_( std::move( session ) )
    , mainIcon_()
    , iconLoader_( this )
    , signalMux_()
    , quickFindMux_( session_.getQuickFindPattern() )
    , paneArea_( new LogPaneArea() )
    , tempDir_( QDir::temp().filePath( "cilogg_temp_" ) )
{
    setObjectName( QStringLiteral( "mainWindow" ) );
    createRegexLab();
    createValueCounts();
    createAiAsk();
    createActions();
    createPaneActions();
    createMenus();
    createToolBars();

    setAcceptDrops( true );

    // Default geometry
    const QRect geometry = QApplication::primaryScreen()->availableGeometry();
    setGeometry( geometry.x() + 20, geometry.y() + 40, geometry.width() - 140,
                 geometry.height() - 140 );

    mainIcon_.addFile( ":/images/hicolor/16x16/cilogg.png" );
    // mainIcon_.addFile( ":/images/hicolor/24x24/cilogg.png" );
    mainIcon_.addFile( ":/images/hicolor/32x32/cilogg.png" );
    mainIcon_.addFile( ":/images/hicolor/48x48/cilogg.png" );
    mainIcon_.addFile( ":/images/hicolor/64x64/cilogg.png" );
    mainIcon_.addFile( ":/images/hicolor/128x128/cilogg.png" );
    mainIcon_.addFile( ":/images/hicolor/256x256/cilogg.png" );
    mainIcon_.addFile( ":/images/hicolor/512x512/cilogg.png" );

    setWindowIcon( mainIcon_ );
    StartupProgress::advance( tr( "Initializing main window" ),
                              tr( "Loading settings and UI state" ) );
    readSettings();

    createTrayIcon();

    // Connect the signals to the mux (they will be forwarded to the
    // "current" crawlerwidget

    // Send actions to the crawlerwidget
    signalMux_.connect( this, SIGNAL( followSet( bool ) ), SIGNAL( followSet( bool ) ) );
    signalMux_.connect( this, SIGNAL( textWrapSet( bool ) ), SIGNAL( textWrapSet( bool ) ) );
    signalMux_.connect( this, SIGNAL( optionsChanged() ), SLOT( applyConfiguration() ) );
    signalMux_.connect( this, SIGNAL( enteringQuickFind() ), SLOT( enteringQuickFind() ) );
    signalMux_.connect( &quickFindWidget_, SIGNAL( close() ), SLOT( exitingQuickFind() ) );

    // Actions from the CrawlerWidget
    signalMux_.connect( SIGNAL( followModeChanged( bool ) ), this,
                        SLOT( changeFollowMode( bool ) ) );
    signalMux_.connect(
        SIGNAL( newSelection( LineNumber, LinesCount, LineColumn, LineLength ) ), this,
        SLOT( lineNumberHandler( LineNumber, LinesCount, LineColumn, LineLength ) ) );
    signalMux_.connect( SIGNAL( saveCurrentSearchAsPredefinedFilter( QString ) ), this,
                        SLOT( newPredefinedFilterHandler( QString ) ) );

    signalMux_.connect( SIGNAL( sendToScratchpad( QString ) ), this,
                        SLOT( sendToScratchpad( QString ) ) );

    signalMux_.connect( SIGNAL( replaceDataInScratchpad( QString ) ), this,
                        SLOT( replaceDataInScratchpad( QString ) ) );

    signalMux_.connect( SIGNAL( sendToPreview( QString, QString ) ), this,
                        SLOT( sendToPreview( QString, QString ) ) );
    signalMux_.connect( SIGNAL( sendPreparedToPreview( PreparedPreview, QString ) ), this,
                        SLOT( sendPreparedToPreview( PreparedPreview, QString ) ) );
    signalMux_.connect( SIGNAL( openRegexLabRequested() ), this,
                       SLOT( showRegexLabForSelection() ) );
    signalMux_.connect( SIGNAL( askAiRequested() ), this, SLOT( showAiAskForSelection() ) );
    signalMux_.connect( SIGNAL( similarLinesRequested() ), this,
                        SLOT( showAiSimilarForSelection() ) );
    signalMux_.connect( SIGNAL( searchAllTabsRequested( CommanderRequest ) ), this,
                        SLOT( searchAllOpenTabs( CommanderRequest ) ) );
    allTabsSearchTimer_.setInterval( 200 );
    connect( &allTabsSearchTimer_, &QTimer::timeout, this, &MainWindow::reportAllTabsSearch );

    // Register for progress status bar
    signalMux_.connect( SIGNAL( loadingProgressed( int ) ), this,
                        SLOT( updateLoadingProgress( int ) ) );
    signalMux_.connect( SIGNAL( loadingFinished( LoadingStatus ) ), this,
                        SLOT( handleLoadingFinished( LoadingStatus ) ) );

    signalMux_.connect( SIGNAL( filteredViewChanged() ), this,
                        SLOT( handleFilteredViewChanged() ) );

    // Each pane configures its own tab widget (document mode, movable and closable tabs).
    scratchPad_.setWindowIcon( mainIcon_ );
    scratchPad_.setWindowTitle( tr( "CILogg - scratchpad" ) );

    previewWindow_.setWindowIcon( mainIcon_ );
    previewWindow_.setWindowTitle( tr( "CILogg - previewer" ) );
    previewWindow_.setLineSource( [ this ] { return toolSources(); },
                                  [ this ]( const QString& source, quint64 line ) {
                                      return previewSourceLine( source, line );
                                  } );
    if ( const auto scratchSize = scratchPad_.sizeHint(); scratchSize.isValid() ) {
        previewWindow_.resize( scratchSize.width() * 2, scratchSize.height() * 3 / 2 );
    }

    actionsResponsesWindow_.setWindowIcon( mainIcon_ );
    actionsResponsesWindow_.setWindowTitle( tr( "CILogg - actions" ) );
    connect( &actionsResponsesWindow_, &ActionsResponsesWindow::sendActionRequested, this,
             &MainWindow::sendActionById );
    connect( &actionsResponsesWindow_, &ActionsResponsesWindow::sendActionWithParametersRequested,
             this, &MainWindow::sendActionByIdWithParameters );
    connect( &actionsResponsesWindow_, &ActionsResponsesWindow::actionTabSelected, this,
             [ this ]( const QString& tabId ) {
                 CommanderRequest request;
                 request.tabId = tabId;
                 const auto result = commanderSelectActionsTab( request );
                 if ( !result.ok() ) {
                     LOG_DEBUG << "Ignoring unavailable Actions destination: tab_id=" << tabId
                               << " reason=" << result.message;
                     updateActionsSendState();
                 }
             } );

    responsesWindow_.setResponsesOnly( true );
    responsesWindow_.setWindowIcon( mainIcon_ );
    responsesWindow_.setWindowTitle( tr( "CILogg - responses" ) );
    connectResponseOutputTabs();

    StartupProgress::advance( tr( "Loading previews" ), tr( "Loading preview definitions" ) );
    PreviewManager::instance().loadFromRepository();
    StartupProgress::advance( tr( "Loading actions" ),
                              tr( "Loading action/response definitions" ) );
    ActionsManager::instance().loadFromRepository();

    connect( paneArea_, &LogPaneArea::tabCloseRequested, this,
             [ this ]( int index ) { this->closeTab( index, ActionInitiator::User ); } );
    connect( paneArea_, &LogPaneArea::startNewStreamFileRequested, this,
             &MainWindow::startNewStreamFileForTab );
    connect( paneArea_, &LogPaneArea::closeStreamConnectionRequested, this,
             &MainWindow::closeStreamConnectionForTab );
    connect( paneArea_, &LogPaneArea::pauseStreamConnectionRequested, this,
             &MainWindow::pauseStreamConnectionForTab );
    connect( paneArea_, &LogPaneArea::resumeStreamConnectionRequested, this,
             &MainWindow::resumeStreamConnectionForTab );
    connect( paneArea_, &LogPaneArea::actionsEnabledChangeRequested, this,
             [ this ]( const QString& tabId, bool enabled ) {
                 CommanderRequest request;
                 request.tabId = tabId;
                 request.enabled = enabled;
                 const auto result = commanderSetActionsEnabled( request );
                 if ( !result.ok() ) {
                     LOG_DEBUG << "Ignoring tab Actions toggle: tab_id=" << tabId
                               << " reason=" << result.message;
                 }
             } );
    connect( paneArea_, &LogPaneArea::autoResponsesEnabledChangeRequested, this,
             [ this ]( const QString& tabId, bool enabled ) {
                 CommanderRequest request;
                 request.tabId = tabId;
                 request.enabled = enabled;
                 const auto result = commanderSetAutoResponsesEnabled( request );
                 LOG_DEBUG << "Tab automatic responses toggle: tab_id=" << tabId
                           << " enabled=" << enabled << " success=" << result.ok();
             } );
    connect( paneArea_, &LogPaneArea::currentChanged, this,
             &MainWindow::currentTabChanged );
    connect( paneArea_, &LogPaneArea::layoutChanged, this, &MainWindow::updatePaneActions );
    connect( paneArea_, &LogPaneArea::activePaneChanged, this, &MainWindow::updatePaneActions );
    // U16c: a tab dragged onto another pane moves there; files dropped on a pane open in it.
    connect( paneArea_, &LogPaneArea::tabDropped, this,
             [ this ]( const QString& tabId, LogPane* pane, int index ) {
                 moveTabToPane( tabId, pane, index );
             } );
    connect( paneArea_, &LogPaneArea::filesDropped, this,
             [ this ]( LogPane* pane, const QStringList& paths ) {
                 openFilesInPane( pane, paths );
             } );
    paneArea_->setTabContextMenuExtension(
        [ this ]( QMenu& menu, LogPane* pane, int index ) {
            extendTabContextMenu( menu, pane, index );
        } );
    paneArea_->setEmptyPaneContextMenuExtension(
        [ this ]( QMenu& menu, LogPane* pane ) { populateEmptyPaneMenu( menu, pane ); } );

    // Establish the QuickFindWidget and mux ( to send requests from the
    // QFWidget to the right window )
    connect( &quickFindWidget_, SIGNAL( patternConfirmed( const QString&, bool, bool ) ),
             &quickFindMux_, SLOT( confirmPattern( const QString&, bool, bool ) ) );
    connect( &quickFindWidget_, SIGNAL( patternUpdated( const QString&, bool, bool ) ),
             &quickFindMux_, SLOT( setNewPattern( const QString&, bool, bool ) ) );
    connect( &quickFindWidget_, SIGNAL( cancelSearch() ), &quickFindMux_, SLOT( cancelSearch() ) );
    connect( &quickFindWidget_, SIGNAL( searchForward() ), &quickFindMux_,
             SLOT( searchForward() ) );
    connect( &quickFindWidget_, SIGNAL( searchBackward() ), &quickFindMux_,
             SLOT( searchBackward() ) );
    connect( &quickFindWidget_, SIGNAL( searchNext() ), &quickFindMux_, SLOT( searchNext() ) );

    // QuickFind changes coming from the views
    connect( &quickFindMux_, SIGNAL( patternChanged( const QString& ) ), this,
             SLOT( changeQFPattern( const QString& ) ) );
    connect( &quickFindMux_, SIGNAL( notify( const QFNotification& ) ), &quickFindWidget_,
             SLOT( notify( const QFNotification& ) ) );
    connect( &quickFindMux_, SIGNAL( clearNotification() ), &quickFindWidget_,
             SLOT( clearNotification() ) );

    // Construct the QuickFind bar
    quickFindWidget_.hide();

    QWidget* central_widget = new QWidget();
    auto* main_layout = new QVBoxLayout();
    main_layout->setContentsMargins( 0, 0, 0, 0 );
    main_layout->addWidget( paneArea_ );
    main_layout->addWidget( &quickFindWidget_ );
    central_widget->setLayout( main_layout );

    setCentralWidget( central_widget );

    updateTitleBar( "" );
    loadIcons();
    reTranslateUI();
    refreshScriptStatusIndicators();
    const auto dockState = SessionInfo::getSynced().dockState( session_.windowId() );
    if ( !dockState.isEmpty() ) {
        const bool restored = restoreState( dockState, 1 );
        LOG_DEBUG << "Regex Lab restored layout=" << restored;
    }
    updatePaneActions();
}

MainWindow::~MainWindow()
{
    // Close the tabs while the window's members still exist: tab removal reports current-tab
    // changes, which must not reach a half-destroyed window.
    QObject::disconnect( paneArea_, nullptr, this, nullptr );
    delete paneArea_;
}

void MainWindow::reloadGeometry()
{
    QByteArray geometry;

    session_.restoreGeometry( &geometry );
    restoreGeometry( geometry );
}

void MainWindow::reloadSession( int preferredFileIndex )
{
    StartupProgress::advance( tr( "Restoring session" ), tr( "Restoring opened tabs" ) );
    const auto& config = Configuration::get();
    const auto followFileOnLoad = config.followFileOnLoad() && config.anyFileWatchEnabled();

    // The pane layout refers to the saved file list, so it is read before skipped files drop out.
    PaneLayout paneLayout;
    std::map<int, LogPane*> paneBySavedIndex;
    const auto layoutApplied = applySavedPaneLayout( paneLayout, paneBySavedIndex );

    int current_file_index = -1;
    const auto openedFiles = session_.restore( [] { return new CrawlerWidget(); },
                                               &current_file_index, preferredFileIndex );

    for ( const auto& open_file : openedFiles ) {
        QString file_name = open_file.fileName;
        StartupProgress::advance( tr( "Restoring tab" ), QFileInfo( file_name ).fileName() );
        auto* crawler_widget = static_cast<CrawlerWidget*>( open_file.view );

        if ( crawler_widget ) {
            // Files the layout does not place open in the active pane.
            const auto pane = paneBySavedIndex.find( open_file.savedIndex );
            paneArea_->addCrawlerToPane(
                pane != paneBySavedIndex.end() ? pane->second : paneArea_->activePane(),
                crawler_widget, file_name );
            publishScriptLifecycleEvent( file_name, QStringLiteral( "tab_open" ) );

            if ( !open_file.streamContext.trimmed().isEmpty() ) {
                auto streamSettings = deserializeSerialCaptureSettings( open_file.streamContext );
                if ( streamSettings ) {
                    streamSettings->filePath = file_name;
                    StartupProgress::advance( tr( "Restoring COM stream" ),
                                              streamSettings->portName );
                    if ( !startComCaptureSession( *streamSettings,
                                                  ComCaptureStartOptions::restore() ) ) {
                        LOG_WARNING << "Failed to restore COM stream for "
                                    << file_name.toStdString();
                    }
                }
                else {
                    LOG_WARNING << "Skipping invalid stream context while restoring "
                                << file_name.toStdString();
                }
            }

            if ( followFileOnLoad ) {
                signalCrawlerToFollowFile( crawler_widget );
            }

            if ( !open_file.scriptContext.trimmed().isEmpty() ) {
                restoreScriptContextForTab( paneArea_->indexOf( crawler_widget ),
                                            open_file.scriptContext );
            }

            waitForCrawlerStartupPreparation( crawler_widget, file_name );
        }
    }

    restoreGlobalScriptContext();

    if ( layoutApplied ) {
        restorePaneSelection( paneLayout, openedFiles );
    }

    // Without a layout, or for an explicitly preferred entry (a project's active tab), select the
    // restored tab as before panes existed.
    if ( current_file_index >= 0 && ( !layoutApplied || preferredFileIndex >= 0 ) ) {
        paneArea_->setCurrentWidget( static_cast<CrawlerWidget*>(
            openedFiles.at( static_cast<size_t>( current_file_index ) ).view ) );
    }

    if ( paneArea_->currentIndex() >= 0 && followFileOnLoad ) {
        followAction->setChecked( true );
    }

    updateOpenedFilesMenu();
    updatePaneActions();
    StartupProgress::advance( tr( "Session restored" ), tr( "Finishing startup" ) );
}

bool MainWindow::isStartupReadyForDisplay() const
{
    if ( !loadingFileName.isEmpty() ) {
        return false;
    }

    for ( auto i = 0; i < paneArea_->count(); ++i ) {
        auto* crawler = qobject_cast<CrawlerWidget*>( paneArea_->widget( i ) );
        if ( crawler != nullptr && crawler->isStartupPreparationPending() ) {
            return false;
        }
    }

    return true;
}

void MainWindow::loadInitialFile( QString fileName, bool followFile )
{
    LOG_DEBUG << "loadInitialFile";

    // Is there a file passed as argument?
    if ( !fileName.isEmpty() ) {
        loadFile( fileName, followFile );
    }
}

CommanderResult MainWindow::executeCommanderRequest( const CommanderRequest& request )
{
    switch ( request.action ) {
    case CommanderAction::PreviewMessage:
        return commanderPreview( request );
    case CommanderAction::GetPreviewDecoder:
    case CommanderAction::SetPreviewDecoder:
    case CommanderAction::ShowPreviewDecoderSettings:
        return commanderPreviewDecoder( request );
    case CommanderAction::RegexEvaluate:
    case CommanderAction::ValueCounts:
    case CommanderAction::GetValueCount:
    case CommanderAction::ExportValueCounts:
    case CommanderAction::GetAnalysisJob:
    case CommanderAction::GetAnalysisResults:
    case CommanderAction::DescribeDataset:
    case CommanderAction::CancelAnalysisJob:
    case CommanderAction::ReleaseAnalysisJob:
        return commanderAnalysis( request );
    case CommanderAction::ApplyValueCount:
    case CommanderAction::OpenValueCount:
        return commanderValueCountResult( request );
    case CommanderAction::ShowValueCounts:
    case CommanderAction::GetValueCounts:
    case CommanderAction::SetValueCounts:
        return commanderValueCounts( request );
    case CommanderAction::ShowRegexLab:
    case CommanderAction::GetRegexLab:
    case CommanderAction::SetRegexLab:
    case CommanderAction::ApplyRegexLabPattern:
        return commanderRegexLab( request );
    case CommanderAction::AiAsk:
    case CommanderAction::AiHistory:
    case CommanderAction::AiCancel:
    case CommanderAction::AiDetectLocal:
    case CommanderAction::AiSearch:
    case CommanderAction::AiIndex:
    case CommanderAction::AiSimilar:
        return commanderAi( request );
    case CommanderAction::ListFormats:
    case CommanderAction::GetFormat:
    case CommanderAction::ValidateFormat:
    case CommanderAction::PutFormat:
        return commanderFormats( request );
    case CommanderAction::OpenFile:
        return loadFile( request.filePath, request.followFile )
                   ? commanderSuccess()
                   : commanderFailure( CommanderResultCode::ExecutionFailed,
                                       tr( "Failed to open file %1." ).arg( request.filePath ) );
    case CommanderAction::OpenUrl: {
        const auto url = QUrl::fromUserInput( request.url );
        if ( !url.isValid() || url.isEmpty() ) {
            return commanderFailure( CommanderResultCode::InvalidRequest,
                                     tr( "Invalid URL %1." ).arg( request.url ) );
        }
        return openRemoteFile( url, false, request.url );
    }
    case CommanderAction::OpenCom: {
        auto settings = resolveCommanderComSettings( request.comSettings );
        QString errorMessage;
        if ( !startComCaptureSession( settings, { false, true, false }, &errorMessage ) ) {
            return commanderFailure(
                CommanderResultCode::ExecutionFailed,
                errorMessage.isEmpty()
                    ? tr( "Failed to open COM port %1." ).arg( settings.portName )
                    : errorMessage );
        }

        if ( !loadFile( settings.filePath, true ) ) {
            if ( auto* session = paneArea_->streamSessionForPath( settings.filePath ) ) {
                session->closeConnection();
            }
            return commanderFailure(
                CommanderResultCode::ExecutionFailed,
                tr( "Failed to open capture file %1." ).arg( settings.filePath ) );
        }

        return commanderSuccess();
    }
    case CommanderAction::CloseFile:
        return closeFileByPath( request.filePath );
    case CommanderAction::CloseUrl:
        return closeUrlBySource( request.url );
    case CommanderAction::CloseCom:
        return closeComPortByName( request.portName );
    case CommanderAction::CloseAll:
        return closeAllTabsCommander();
    case CommanderAction::GetInfo:
        return commanderSuccess( {}, commanderWindowInfo() );
    case CommanderAction::GetFilters:
        return commanderFilters( request );
    case CommanderAction::SendAction:
        return commanderSendAction( request );
    case CommanderAction::SetActionsEnabled:
        return commanderSetActionsEnabled( request );
    case CommanderAction::SetAutoResponsesEnabled:
        return commanderSetAutoResponsesEnabled( request );
    case CommanderAction::SelectActionsTab:
        return commanderSelectActionsTab( request );
    case CommanderAction::WaitResponse:
        return commanderWaitResponse( request );
    case CommanderAction::StartComm:
        return commanderStartComm( request );
    case CommanderAction::PlayComm:
        return commanderPlayComm( request );
    case CommanderAction::PauseComm:
        return commanderPauseComm( request );
    case CommanderAction::StopComm:
        return commanderStopComm( request );
    case CommanderAction::StartNewCommFile:
        return commanderStartNewCommFile( request );
    case CommanderAction::GetCommStatus:
        return commanderGetCommStatus( request );
    case CommanderAction::StartLogging:
        return commanderSetLogging( request, true );
    case CommanderAction::StopLogging:
        return commanderSetLogging( request, false );
    case CommanderAction::AddComment:
        return commanderAddComment( request );
    case CommanderAction::GetResponseCounter:
        return commanderGetResponseCounter( request );
    case CommanderAction::ResetResponseCounter:
        return commanderResetResponseCounter( request );
    case CommanderAction::ClearComm:
        return commanderClearComm( request );
    case CommanderAction::SplitPane:
        return commanderSplitPane( request );
    case CommanderAction::FocusPane:
        return commanderFocusPane( request );
    case CommanderAction::ClosePane:
        return commanderClosePane( request );
    case CommanderAction::MergePanes:
        return commanderMergePanes( request );
    case CommanderAction::MoveTab:
        return commanderMoveTab( request );
    case CommanderAction::FocusTab:
        if ( !request.tabId.isEmpty() ) {
            return focusTabById( request.tabId );
        }
        if ( request.tabIndex ) {
            return focusTabByIndex( *request.tabIndex );
        }
        return commanderFailure( CommanderResultCode::InvalidRequest,
                                 tr( "focus_tab requires a tab selector." ) );
    case CommanderAction::SetFilter:
        return commanderSetFilter( request );
    case CommanderAction::CloseTab:
        if ( !request.tabId.isEmpty() ) {
            return closeTabById( request.tabId );
        }
        if ( request.tabIndex ) {
            return closeTabByIndex( *request.tabIndex );
        }
        return commanderFailure( CommanderResultCode::InvalidRequest,
                                 tr( "close_tab requires a tab selector." ) );
    case CommanderAction::Search:
        return commanderSearch( request );
    case CommanderAction::OpenPluginView:
        return commanderOpenPluginView( request );
    case CommanderAction::GetPluginTooltip:
        return commanderGetPluginTooltip( request );
    case CommanderAction::GetPluginMenus:
        return commanderGetPluginMenus( request );
    case CommanderAction::TriggerPluginMenu:
        return commanderTriggerPluginMenu( request );
    case CommanderAction::GetTerminalState:
    case CommanderAction::GetTerminalScreen:
    case CommanderAction::SetTerminalMode:
    case CommanderAction::ResizeTerminal:
    case CommanderAction::SetTerminalAutomationPermission:
    case CommanderAction::SetTerminalInput:
    case CommanderAction::SetTerminalInputPermission:
    case CommanderAction::SendTerminalKey:
    case CommanderAction::PasteTerminalText:
        return commanderTerminal( request );
    case CommanderAction::SetFollowMode:
        return commanderSetFollowMode( request );
    case CommanderAction::InvokeAction:
        return commanderInvokeAction( request );
    case CommanderAction::DumpState:
        return commanderSuccess( {}, automationSnapshot() );
    case CommanderAction::GetUi:
    case CommanderAction::SetUi:
    case CommanderAction::ActivateUi:
        return executeUiAutomation( this, request,
                                    { &scratchPad_, &previewWindow_, &actionsResponsesWindow_,
                                      &responsesWindow_ } );
    case CommanderAction::CloseKlogg:
    case CommanderAction::GetActions:
    case CommanderAction::GetResponses:
    case CommanderAction::CreateAction:
    case CommanderAction::UpdateAction:
    case CommanderAction::DeleteAction:
    case CommanderAction::CreateResponse:
    case CommanderAction::UpdateResponse:
    case CommanderAction::DeleteResponse:
    case CommanderAction::None:
    default:
        return commanderFailure( CommanderResultCode::InvalidRequest,
                                 tr( "Unsupported commander action." ) );
    }
}

QVariantMap MainWindow::commanderWindowInfo() const
{
    QVariantList tabs;

    for ( int index = 0; index < paneArea_->count(); ++index ) {
        auto* widget = qobject_cast<CrawlerWidget*>( paneArea_->widget( index ) );
        if ( widget == nullptr ) {
            continue;
        }

        const auto filePath = session_.getFilename( widget );
        if ( filePath.isEmpty() ) {
            continue;
        }

        QVariantMap tabInfo;
        const auto tabId = paneArea_->tabIdAt( index );
        tabInfo.insert( QStringLiteral( "tabId" ), tabId );
        tabInfo.insert( QStringLiteral( "tabIndex" ), index );
        tabInfo.insert( QStringLiteral( "filePath" ), filePath );
        tabInfo.insert( QStringLiteral( "displayName" ), paneArea_->tabDisplayNameAt( index ) );
        // tabIndex counts window-wide in layout order; the pane fields locate the tab's pane.
        const auto paneRef = paneArea_->tabRef( index );
        if ( paneRef.isValid() ) {
            tabInfo.insert( QStringLiteral( "paneId" ), paneRef.pane->paneId() );
            tabInfo.insert( QStringLiteral( "paneIndex" ), paneArea_->paneIndexOf( paneRef.pane ) );
            tabInfo.insert( QStringLiteral( "paneTabIndex" ), paneRef.index );
        }

        if ( auto* streamSession = paneArea_->streamSessionForPath( filePath ) ) {
            tabInfo.insert( QStringLiteral( "sourceType" ), QStringLiteral( "com" ) );
            QVariantMap comInfo;
            const auto settings = streamSession->captureSettings();
            comInfo.insert( QStringLiteral( "portName" ), settings.portName );
            comInfo.insert( QStringLiteral( "baudRate" ), settings.baudRate );
            comInfo.insert( QStringLiteral( "connected" ), streamSession->isConnectionOpen() );
            comInfo.insert( QStringLiteral( "paused" ), streamSession->isPaused() );
            comInfo.insert( QStringLiteral( "loggingEnabled" ), streamSession->isLoggingEnabled() );
            comInfo.insert( QStringLiteral( "isActionsPort" ),
                            isActionsStreamSession( streamSession ) );
            comInfo.insert( QStringLiteral( "actionsEnabled" ), streamSession->actionsEnabled() );
            comInfo.insert( QStringLiteral( "autoResponsesEnabled" ),
                            streamSession->autoResponsesEnabled() );
            comInfo.insert( QStringLiteral( "autoResponsesActive" ),
                            streamSession->autoResponsesEnabled() && streamSession->actionsEnabled()
                                && streamSession->isConnectionOpen()
                                && ActionsManager::instance().autoResponsesEnabled() );
            comInfo.insert( QStringLiteral( "selectedForActions" ),
                            streamSession == actionsStreamSession_.data()
                                && isAvailableActionsDestination( streamSession ) );
            comInfo.insert( QStringLiteral( "responseCounters" ),
                            commanderResponseCounters( streamSession ) );
            tabInfo.insert( QStringLiteral( "com" ), comInfo );
        }
        else {
            const auto remoteSource = remoteFileSources_.find( filePath );
            if ( remoteSource != remoteFileSources_.cend() ) {
                tabInfo.insert( QStringLiteral( "sourceType" ), QStringLiteral( "url" ) );
                tabInfo.insert( QStringLiteral( "sourceUrl" ), remoteSource->second );
            }
            else {
                tabInfo.insert( QStringLiteral( "sourceType" ), QStringLiteral( "file" ) );
            }
        }

        QVariantMap scriptStatus;
        if ( applicationHasMethod( "scriptStatusForTab(QString)" )
             && QMetaObject::invokeMethod( qApp, "scriptStatusForTab", Qt::DirectConnection,
                                           Q_RETURN_ARG( QVariantMap, scriptStatus ),
                                           Q_ARG( QString, tabId ) )
             && !scriptStatus.isEmpty() ) {
            tabInfo.insert( QStringLiteral( "script" ), scriptStatus );
        }

        tabs.push_back( tabInfo );
    }

    QVariantMap windowInfo;
    const auto currentTabIndex = paneArea_->currentIndex();
    windowInfo.insert( QStringLiteral( "windowId" ), session_.windowId() );
    windowInfo.insert( QStringLiteral( "windowIndex" ),
                       static_cast<int>( session_.windowIndex() ) );
    windowInfo.insert( QStringLiteral( "currentTabIndex" ), currentTabIndex );
    windowInfo.insert( QStringLiteral( "currentTabId" ),
                       currentTabIndex >= 0 ? paneArea_->tabIdAt( currentTabIndex )
                                            : QString{} );
    windowInfo.insert( QStringLiteral( "tabs" ), tabs );
    const auto* active = paneArea_->activePane();
    windowInfo.insert( QStringLiteral( "activePaneId" ),
                       active != nullptr ? active->paneId() : QString{} );
    windowInfo.insert( QStringLiteral( "panes" ), commanderPaneList() );
    return windowInfo;
}

QVariantMap MainWindow::automationSnapshot() const
{
    auto payload = automationTree();
    payload.insert( QStringLiteral( "schemaVersion" ), 1 );
    payload.insert( QStringLiteral( "windowTitle" ), windowTitle() );
    payload.insert( QStringLiteral( "windowInfo" ), commanderWindowInfo() );
    payload.insert( QStringLiteral( "actions" ), automationActions() );
    payload.insert( QStringLiteral( "ciloggState" ), automationState() );
    return payload;
}

QVariantMap MainWindow::automationTree() const
{
    return automationObjectTree( this, this );
}

QVariantList MainWindow::automationActions() const
{
    QVariantList actions;
    const auto knownActions = findChildren<QAction*>( QString{}, Qt::FindChildrenRecursively );
    for ( const auto* action : knownActions ) {
        if ( action == nullptr || action->objectName().isEmpty() ) {
            continue;
        }
        actions.push_back( automationActionPayload( action ) );
    }
    return actions;
}

QVariantMap MainWindow::automationState() const
{
    const auto windowInfo = commanderWindowInfo();
    const auto tabs = windowInfo.value( QStringLiteral( "tabs" ) ).toList();
    const auto activeTabIndex = paneArea_->currentIndex();
    const auto* crawler = currentCrawlerWidget();

    QVariantMap scratchPad;
    scratchPad.insert( QStringLiteral( "visible" ), scratchPad_.isVisible() );
    scratchPad.insert( QStringLiteral( "hasContent" ), scratchPad_.hasContent() );

    QVariantMap state;
    state.insert( QStringLiteral( "startupReady" ), isStartupReadyForDisplay() );
    state.insert( QStringLiteral( "windowId" ), windowInfo.value( QStringLiteral( "windowId" ) ) );
    state.insert( QStringLiteral( "windowIndex" ),
                  windowInfo.value( QStringLiteral( "windowIndex" ) ) );
    state.insert( QStringLiteral( "activeTabIndex" ), activeTabIndex );
    const auto* activePaneWidget = paneArea_->activePane();
    state.insert( QStringLiteral( "activePaneId" ),
                  activePaneWidget != nullptr ? activePaneWidget->paneId() : QString{} );
    state.insert( QStringLiteral( "activePaneIndex" ), paneArea_->paneIndexOf( activePaneWidget ) );
    state.insert( QStringLiteral( "paneCount" ), paneArea_->paneCount() );
    state.insert( QStringLiteral( "activeTabTitle" ),
                  activeTabIndex >= 0 ? paneArea_->tabDisplayNameAt( activeTabIndex )
                                      : QString{} );
    state.insert( QStringLiteral( "activeFile" ),
                  crawler != nullptr ? session_.getFilename( crawler ) : QString{} );
    state.insert( QStringLiteral( "sourceType" ), QStringLiteral( "file" ) );
    state.insert( QStringLiteral( "cursorLine" ),
                  crawler != nullptr ? QVariant::fromValue( static_cast<qulonglong>(
                                           crawler->currentLineNumber().get() + 1 ) )
                                     : QVariant{} );
    state.insert( QStringLiteral( "cursorColumn" ),
                  crawler != nullptr ? QVariant::fromValue( static_cast<qulonglong>(
                                           crawler->currentColumnNumber().get() + 1 ) )
                                     : QVariant{} );
    state.insert( QStringLiteral( "visibleLineStart" ), QVariant{} );
    state.insert( QStringLiteral( "visibleLineEnd" ), QVariant{} );
    state.insert( QStringLiteral( "mainVisibleLineStart" ), QVariant{} );
    state.insert( QStringLiteral( "mainVisibleLineEnd" ), QVariant{} );
    state.insert( QStringLiteral( "filteredVisibleLineStart" ), QVariant{} );
    state.insert( QStringLiteral( "filteredVisibleLineEnd" ), QVariant{} );
    state.insert( QStringLiteral( "textWrapEnabled" ),
                  crawler != nullptr ? crawler->isTextWrapEnabled() : false );
    state.insert( QStringLiteral( "focusedViewObjectName" ),
                  crawler != nullptr ? crawler->focusedViewObjectName() : QString{} );
    state.insert( QStringLiteral( "searchText" ),
                  crawler != nullptr ? crawler->searchText() : QString{} );
    state.insert( QStringLiteral( "matchCount" ), crawler != nullptr ? crawler->matchCount() : 0 );
    state.insert( QStringLiteral( "searchInProgress" ),
                  crawler != nullptr ? crawler->isSearchInProgress() : false );
    state.insert( QStringLiteral( "followMode" ),
                  crawler != nullptr ? crawler->isFollowEnabled() : false );
    state.insert( QStringLiteral( "loadingInProgress" ),
                  !loadingFileName.isEmpty()
                      || ( crawler != nullptr && crawler->isLoadingInProgress() ) );
    state.insert( QStringLiteral( "encoding" ),
                  crawler != nullptr ? crawler->encodingText() : QString{} );
    state.insert( QStringLiteral( "parserMode" ), QString{} );
    state.insert( QStringLiteral( "scratchPad" ), scratchPad );
    state.insert( QStringLiteral( "previewerVisible" ), previewWindow_.isVisible() );
    state.insert( "previewDecoder", QVariantMap{ { "enabled", PreviewDecoderSettings::instance().configuration().value( "enabled" ) },
        { "revision", PreviewDecoderSettings::instance().revision() },
        { "settingsVisible", previewDecoderSettingsDialog_ && previewDecoderSettingsDialog_->isVisible() } } );
    state.insert( QStringLiteral( "actionsResponsesVisible" ),
                  actionsResponsesWindow_.isVisible() );
    state.insert( QStringLiteral( "responsesVisible" ), responsesWindow_.isVisible() );
    state.insert( QStringLiteral( "statusBarText" ),
                  infoLine != nullptr ? infoLine->text() : QString{} );
    state.insert( QStringLiteral( "lastErrorText" ),
                  crawler != nullptr ? crawler->lastErrorText() : QString{} );

    if ( crawler != nullptr ) {
        const auto visibleRange = crawler->visibleLineRange();
        const auto mainVisibleRange = crawler->mainVisibleLineRange();
        const auto filteredVisibleRange = crawler->filteredVisibleLineRange();
        state.insert( QStringLiteral( "visibleLineStart" ),
                      visibleRange.value( QStringLiteral( "start" ) ) );
        state.insert( QStringLiteral( "visibleLineEnd" ),
                      visibleRange.value( QStringLiteral( "end" ) ) );
        state.insert( QStringLiteral( "mainVisibleLineStart" ),
                      mainVisibleRange.value( QStringLiteral( "start" ) ) );
        state.insert( QStringLiteral( "mainVisibleLineEnd" ),
                      mainVisibleRange.value( QStringLiteral( "end" ) ) );
        state.insert( QStringLiteral( "filteredVisibleLineStart" ),
                      filteredVisibleRange.value( QStringLiteral( "start" ) ) );
        state.insert( QStringLiteral( "filteredVisibleLineEnd" ),
                      filteredVisibleRange.value( QStringLiteral( "end" ) ) );
    }

    if ( activeTabIndex >= 0 ) {
        const auto match
            = std::find_if( tabs.cbegin(), tabs.cend(), [ activeTabIndex ]( const auto& tabValue ) {
                  return tabValue.toMap().value( QStringLiteral( "tabIndex" ) ).toInt()
                         == activeTabIndex;
              } );
        if ( match != tabs.cend() ) {
            const auto activeTab = match->toMap();
            state.insert( QStringLiteral( "sourceType" ),
                          activeTab.value( QStringLiteral( "sourceType" ) ).toString() );
            if ( state.value( QStringLiteral( "activeFile" ) ).toString().isEmpty() ) {
                state.insert( QStringLiteral( "activeFile" ),
                              activeTab.value( QStringLiteral( "filePath" ) ).toString() );
            }
        }
    }

    return state;
}

QVariantMap MainWindow::automationUiTree() const
{
    return automationSnapshot();
}

QVariantMap MainWindow::scriptEventContextForFile( const QString& filePath ) const
{
    if ( filePath.isEmpty() ) {
        return {};
    }

    for ( int index = 0; index < paneArea_->count(); ++index ) {
        auto* widget = qobject_cast<CrawlerWidget*>( paneArea_->widget( index ) );
        if ( widget == nullptr || session_.getFilename( widget ) != filePath ) {
            continue;
        }

        QVariantMap context;
        context.insert( QStringLiteral( "tabId" ), paneArea_->tabIdAt( index ) );
        context.insert( QStringLiteral( "tabIndex" ), index );
        context.insert( QStringLiteral( "windowId" ), session_.windowId() );
        context.insert( QStringLiteral( "windowIndex" ),
                        static_cast<int>( session_.windowIndex() ) );
        context.insert( QStringLiteral( "filePath" ), filePath );
        context.insert( QStringLiteral( "displayName" ), paneArea_->tabDisplayNameAt( index ) );
        if ( auto* streamSession = paneArea_->streamSessionForPath( filePath ) ) {
            context.insert( QStringLiteral( "portName" ),
                            streamSession->captureSettings().portName );
        }
        return context;
    }

    return {};
}

void MainWindow::publishScriptEvent( const QVariantMap& event ) const
{
    if ( event.isEmpty() ) {
        return;
    }

    if ( !applicationHasMethod( "publishScriptEvent(QVariantMap)" ) ) {
        return;
    }

    const auto invoked = QMetaObject::invokeMethod(
        qApp, "publishScriptEvent", Qt::DirectConnection, Q_ARG( QVariantMap, event ) );
    if ( !invoked ) {
        LOG_WARNING << "Failed to publish script event";
    }
}

void MainWindow::publishScriptLifecycleEvent( const QString& filePath,
                                              const QString& eventType ) const
{
    auto event = scriptEventContextForFile( filePath );
    if ( event.isEmpty() ) {
        return;
    }

    event.insert( QStringLiteral( "eventType" ), eventType );
    event.insert( QStringLiteral( "timestamp" ),
                  QDateTime::currentDateTimeUtc().toString( Qt::ISODateWithMs ) );
    publishScriptEvent( event );
}

void MainWindow::publishScriptReceiveEvent( const QString& filePath,
                                            const QByteArray& payloadBytes ) const
{
    auto event = scriptEventContextForFile( filePath );
    if ( event.isEmpty() ) {
        return;
    }

    event.insert( QStringLiteral( "eventType" ), QStringLiteral( "receive" ) );
    event.insert( QStringLiteral( "timestamp" ),
                  QDateTime::currentDateTimeUtc().toString( Qt::ISODateWithMs ) );
    event.insert( QStringLiteral( "text" ), QString::fromLatin1( payloadBytes ) );
    event.insert( QStringLiteral( "hexString" ), QString::fromLatin1( payloadBytes.toHex() ) );
    event.insert( QStringLiteral( "rawBase64" ), QString::fromLatin1( payloadBytes.toBase64() ) );
    publishScriptEvent( event );
}

void MainWindow::publishScriptResponseEvent( const QString& filePath, int responseId,
                                             const QString& responseName, int counter,
                                             const QByteArray& lineBytes,
                                             const QString& matchedText ) const
{
    auto event = scriptEventContextForFile( filePath );
    if ( event.isEmpty() ) {
        return;
    }

    event.insert( QStringLiteral( "eventType" ), QStringLiteral( "response" ) );
    event.insert( QStringLiteral( "timestamp" ),
                  QDateTime::currentDateTimeUtc().toString( Qt::ISODateWithMs ) );
    event.insert( QStringLiteral( "responseId" ), responseId );
    event.insert( QStringLiteral( "responseName" ), responseName );
    event.insert( QStringLiteral( "counter" ), counter );
    event.insert( QStringLiteral( "matchedText" ), matchedText );
    event.insert( QStringLiteral( "hexString" ), QString::fromLatin1( lineBytes.toHex() ) );
    event.insert( QStringLiteral( "rawBase64" ), QString::fromLatin1( lineBytes.toBase64() ) );
    publishScriptEvent( event );
}

void MainWindow::publishScriptTxEvent( const QString& filePath,
                                       const QByteArray& payloadBytes ) const
{
    auto event = scriptEventContextForFile( filePath );
    if ( event.isEmpty() ) {
        return;
    }

    event.insert( QStringLiteral( "eventType" ), QStringLiteral( "tx" ) );
    event.insert( QStringLiteral( "timestamp" ),
                  QDateTime::currentDateTimeUtc().toString( Qt::ISODateWithMs ) );
    event.insert( QStringLiteral( "text" ), QString::fromLatin1( payloadBytes ) );
    event.insert( QStringLiteral( "hexString" ), QString::fromLatin1( payloadBytes.toHex() ) );
    event.insert( QStringLiteral( "rawBase64" ), QString::fromLatin1( payloadBytes.toBase64() ) );
    publishScriptEvent( event );
}

void MainWindow::publishScriptActionSendEvent( const QString& filePath, int actionId,
                                               const QString& actionName, int stepIndex,
                                               const QByteArray& payloadBytes ) const
{
    auto event = scriptEventContextForFile( filePath );
    if ( event.isEmpty() ) {
        return;
    }

    event.insert( QStringLiteral( "eventType" ), QStringLiteral( "action_send" ) );
    event.insert( QStringLiteral( "timestamp" ),
                  QDateTime::currentDateTimeUtc().toString( Qt::ISODateWithMs ) );
    event.insert( QStringLiteral( "actionId" ), actionId );
    event.insert( QStringLiteral( "actionName" ), actionName );
    if ( stepIndex >= 0 ) {
        event.insert( QStringLiteral( "stepIndex" ), stepIndex );
    }
    event.insert( QStringLiteral( "text" ), QString::fromLatin1( payloadBytes ) );
    event.insert( QStringLiteral( "hexString" ), QString::fromLatin1( payloadBytes.toHex() ) );
    event.insert( QStringLiteral( "rawBase64" ), QString::fromLatin1( payloadBytes.toBase64() ) );
    publishScriptEvent( event );
}

void MainWindow::refreshScriptStatusIndicators()
{
    for ( int index = 0; index < paneArea_->count(); ++index ) {
        const auto tabId = paneArea_->tabIdAt( index );
        bool active = false;
        if ( applicationHasMethod( "hasActiveScriptForTab(QString)" ) ) {
            QMetaObject::invokeMethod( qApp, "hasActiveScriptForTab", Qt::DirectConnection,
                                       Q_RETURN_ARG( bool, active ), Q_ARG( QString, tabId ) );
        }
        paneArea_->setTabScriptActive( tabId, active );
    }
}

QString MainWindow::scriptContextForTab( int index ) const
{
    if ( index < 0 || index >= paneArea_->count() ) {
        return {};
    }

    QVariantMap scriptBinding;
    const auto tabId = paneArea_->tabIdAt( index );
    if ( !applicationHasMethod( "scriptBindingForTab(QString)" )
         || !QMetaObject::invokeMethod( qApp, "scriptBindingForTab", Qt::DirectConnection,
                                        Q_RETURN_ARG( QVariantMap, scriptBinding ),
                                        Q_ARG( QString, tabId ) )
         || scriptBinding.isEmpty() ) {
        return {};
    }

    return QString::fromUtf8(
        QJsonDocument::fromVariant( scriptBinding ).toJson( QJsonDocument::Compact ) );
}

QString MainWindow::globalScriptContext() const
{
    QVariantMap scriptBinding;
    if ( !applicationHasMethod( "globalScriptBinding()" )
         || !QMetaObject::invokeMethod( qApp, "globalScriptBinding", Qt::DirectConnection,
                                        Q_RETURN_ARG( QVariantMap, scriptBinding ) )
         || scriptBinding.isEmpty() ) {
        return {};
    }

    return QString::fromUtf8(
        QJsonDocument::fromVariant( scriptBinding ).toJson( QJsonDocument::Compact ) );
}

void MainWindow::restoreScriptContextForTab( int index, const QString& scriptContext )
{
    if ( index < 0 || index >= paneArea_->count() || scriptContext.trimmed().isEmpty() ) {
        return;
    }

    QJsonParseError parseError;
    const auto document = QJsonDocument::fromJson( scriptContext.toUtf8(), &parseError );
    if ( parseError.error != QJsonParseError::NoError || !document.isObject() ) {
        LOG_WARNING << "Invalid script context for restored tab";
        return;
    }

    auto scriptBinding = document.object().toVariantMap();
    scriptBinding.insert( QStringLiteral( "tabId" ), paneArea_->tabIdAt( index ) );
    scriptBinding.insert( QStringLiteral( "tabIndex" ), index );
    scriptBinding.insert( QStringLiteral( "windowId" ), session_.windowId() );
    scriptBinding.insert( QStringLiteral( "windowIndex" ),
                          static_cast<int>( session_.windowIndex() ) );
    scriptBinding.insert( QStringLiteral( "displayName" ),
                          paneArea_->tabDisplayNameAt( index ) );
    const auto filePath = paneArea_->tabPathAt( index );
    scriptBinding.insert( QStringLiteral( "filePath" ), filePath );
    if ( auto* streamSession = paneArea_->streamSessionForPath( filePath ) ) {
        scriptBinding.insert( QStringLiteral( "portName" ),
                              streamSession->captureSettings().portName );
    }

    if ( applicationHasMethod( "restoreScriptBindingVariant(QVariant)" ) ) {
        QMetaObject::invokeMethod( qApp, "restoreScriptBindingVariant", Qt::DirectConnection,
                                   Q_ARG( QVariant, QVariant::fromValue( scriptBinding ) ) );
    }
}

void MainWindow::restoreGlobalScriptContext()
{
    if ( applicationHasMethod( "restoreGlobalScriptBindingFromSession()" ) ) {
        QMetaObject::invokeMethod( qApp, "restoreGlobalScriptBindingFromSession",
                                   Qt::DirectConnection );
    }
}

void MainWindow::reTranslateUI()
{
    using namespace klogg::mainwindow;
    LOG_DEBUG << "Refreshing main window menu and tool action translations";
    // menu
    fileMenu->setTitle( translateMainWindowMenu( menu::fileTitle ) );
    comPortsMenu->setTitle( translateMainWindowMenu( menu::comPortsTitle ) );
    comPortsMenu->setAccessibleName( translateMainWindowMenu( menu::comPortsTitle ) );
    editMenu->setTitle( translateMainWindowMenu( menu::editTitle ) );
    viewMenu->setTitle( translateMainWindowMenu( menu::viewTitle ) );
    openedFilesMenu->setTitle( translateMainWindowMenu( menu::openedFilesTitle ) );
    toolsMenu->setTitle( translateMainWindowMenu( menu::toolsTitle ) );
    highlightersMenu->setTitle( translateMainWindowMenu( menu::highlightersTitle ) );
    favoritesMenu->setTitle( translateMainWindowMenu( menu::favoritesTitle ) );
    helpMenu->setTitle( translateMainWindowMenu( menu::helpTitle ) );

    // toolbar
    toolBar->setToolTip(
        QApplication::translate( "klogg::mainwindow::toolbar", toolbar::toolbarTitle ) );

    // action
    auto transAction = []( const char* text ) -> auto {
        return QApplication::translate( "klogg::mainwindow::action", text );
    };
    newWindowAction->setText( transAction( action::newWindowText ) );
    newWindowAction->setStatusTip( transAction( action::newWindowStatusTip ) );

    openAction->setText( transAction( action::openText ) );
    openAction->setStatusTip( transAction( action::openStatusTip ) );

    openComPortAction->setText( transAction( action::openComPortText ) );
    openComPortAction->setStatusTip( transAction( action::openComPortStatusTip ) );

    recentFilesCleanup->setText( transAction( action::recentFilesCleanupText ) );

    closeAction->setText( transAction( action::closeText ) );
    closeAction->setStatusTip( transAction( action::closeStatusTip ) );

    closeAllAction->setText( transAction( action::closeAllText ) );
    closeAllAction->setStatusTip( transAction( action::closeAllStatusTip ) );

    exitAction->setText( transAction( action::exitText ) );
    exitAction->setStatusTip( transAction( action::exitStatusTip ) );

    copyAction->setText( transAction( action::copyText ) );
    copyAction->setStatusTip( transAction( action::copyStatusTip ) );

    selectAllAction->setText( transAction( action::selectAllText ) );
    selectAllAction->setStatusTip( transAction( action::selectAllStatusTip ) );

    goToLineAction->setText( transAction( action::goToLineText ) );
    goToLineAction->setStatusTip( transAction( action::goToLineStatusTip ) );

    findAction->setText( transAction( action::findText ) );
    findAction->setStatusTip( transAction( action::findStatusTip ) );

    clearLogAction->setText( transAction( action::clearLogText ) );
    clearLogAction->setStatusTip( transAction( action::clearLogStatusTip ) );

    openContainingFolderAction->setText( transAction( action::openContainingFolderText ) );
    openContainingFolderAction->setStatusTip(
        transAction( action::openContainingFolderStatusTip ) );

    openInEditorAction->setText( transAction( action::openInEditorText ) );
    openInEditorAction->setStatusTip( transAction( action::openInEditorStatusTip ) );

    copyPathToClipboardAction->setText( transAction( action::copyPathToClipboardText ) );
    copyPathToClipboardAction->setStatusTip( transAction( action::copyPathToClipboardStatusTip ) );

    openClipboardAction->setText( transAction( action::openClipboardText ) );
    openClipboardAction->setStatusTip( transAction( action::openClipboardStatusTip ) );

    openUrlAction->setText( transAction( action::openUrlText ) );
    openUrlAction->setStatusTip( transAction( action::openUrlStatusTip ) );

    overviewVisibleAction->setText( transAction( action::overviewVisibleText ) );

    lineNumbersVisibleInMainAction->setText( transAction( action::lineNumbersVisibleInMainText ) );
    lineNumbersVisibleInFilteredAction->setText(
        transAction( action::lineNumbersVisibleInFilteredText ) );

    followAction->setText( transAction( action::followText ) );
    textWrapAction->setText( transAction( action::wrapText ) );
    showTabsBarAction->setText( transAction( action::showTabsBarText ) );
    reloadAction->setText( transAction( action::reloadText ) );
    stopAction->setText( transAction( action::stopText ) );

    optionsAction->setText( transAction( action::optionsText ) );
    optionsAction->setStatusTip( transAction( action::optionsStatusTip ) );

    editHighlightersAction->setText( transAction( action::editHighlightersText ) );
    editHighlightersAction->setStatusTip( transAction( action::editHighlightersStatusTip ) );

    showDocumentationAction->setText( transAction( action::showDocumentationText ) );
    showDocumentationAction->setStatusTip( transAction( action::showDocumentationStatusTip ) );
    pluginRepositoriesGuideAction->setText( tr( "Plugin Repositories Guide" ) );
    pluginRepositoriesGuideAction->setStatusTip(
        tr( "How to pack a plugin, create a plugin repository and use it" ) );

    checkForUpdatesAction->setText( transAction( action::checkForUpdatesText ) );
    checkForUpdatesAction->setStatusTip( transAction( action::checkForUpdatesStatusTip ) );
    checkForUpdatesAction->setToolTip( transAction( action::checkForUpdatesText ) );
    LOG_DEBUG << "Translated Help update tooltip=" << checkForUpdatesAction->toolTip();

    aboutAction->setText( transAction( action::aboutText ) );
    aboutAction->setStatusTip( transAction( action::aboutStatusTip ) );

    aboutQtAction->setText( transAction( action::aboutQtText ) );
    aboutQtAction->setStatusTip( transAction( action::aboutQtStatusTip ) );

    reportIssueAction->setText( transAction( action::reportIssueText ) );
    reportIssueAction->setStatusTip( transAction( action::reportIssueStatusTip ) );

    joinDiscordAction->setText( transAction( action::joinDiscordText ) );
    joinDiscordAction->setStatusTip( transAction( action::joinDiscordStatusTip ) );

    joinTelegramAction->setText( transAction( action::joinTelegramText ) );
    joinTelegramAction->setStatusTip( transAction( action::joinTelegramStatusTip ) );

    generateDumpAction->setText( transAction( action::generateDumpText ) );
    generateDumpAction->setStatusTip( transAction( action::generateDumpStatusTip ) );

    showScratchPadAction->setText( transAction( action::showScratchPadText ) );
    showScratchPadAction->setStatusTip( transAction( action::showScratchPadStatusTip ) );
    showPreviewerAction->setText( transAction( action::showPreviewerText ) );
    showPreviewerAction->setStatusTip( transAction( action::showPreviewerStatusTip ) );
    showActionsResponsesAction->setText( tr( "Show actions" ) );
    showActionsResponsesAction->setStatusTip( tr( "Open the action sender and editor" ) );
    showResponsesAction->setText( tr( "Show responses" ) );
    showResponsesAction->setStatusTip( tr( "Open the response definitions editor" ) );
    showScriptRunnerAction->setText( transAction( action::showScriptRunnerText ) );
    showScriptRunnerAction->setStatusTip( transAction( action::showScriptRunnerStatusTip ) );
    showScriptRunnerAction->setToolTip( transAction( action::showScriptRunnerToolTip ) );
    showScenarioRunnerAction->setText( transAction( action::showScenarioRunnerText ) );
    showScenarioRunnerAction->setStatusTip( transAction( action::showScenarioRunnerStatusTip ) );
    showScenarioRunnerAction->setToolTip( transAction( action::showScenarioRunnerToolTip ) );
    showLabQueueAction->setText( transAction( action::showLabQueueText ) );
    showLabQueueAction->setStatusTip( transAction( action::showLabQueueStatusTip ) );

    auto curFavoritesIconText = addToFavoritesAction->data().toBool()
                                    ? transAction( action::addToFavoritesText )
                                    : transAction( action::removeFromFavoritesText );
    addToFavoritesAction->setText( curFavoritesIconText );
    addToFavoritesMenuAction->setText( transAction( action::addToFavoritesText ) );

    removeFromFavoritesAction->setText( transAction( action::removeFromFavoritesText ) );

    selectOpenFileAction->setText( transAction( action::selectOpenFileText ) );

    predefinedFiltersDialogAction->setText( transAction( action::predefinedFiltersDialogText ) );
    predefinedFiltersDialogAction->setStatusTip(
        transAction( action::predefinedFiltersDialogStatusTip ) );

    importPreviewsAction->setText( transAction( action::importPreviewsDialogText ) );
    importPreviewsAction->setStatusTip( transAction( action::importPreviewsDialogStatusTip ) );
    importActionsAction->setText( transAction( action::importActionsDialogText ) );
    importActionsAction->setStatusTip( transAction( action::importActionsDialogStatusTip ) );

    retranslatePaneActions();

    // trayIcon
    trayIcon_->setToolTip( QApplication::translate( "klogg::mainwindow::trayicon",
                                                    klogg::mainwindow::trayicon::trayiconTip ) );
}

int MainWindow::installLanguage( QString lang )
{
    if ( lang.isEmpty() ) {
        return -1;
    }

    QApplication::removeTranslator( &mTranslator );
    QApplication::removeTranslator( &mQtTranslator );

    QString qtPath( ":/i18n/qt_" + lang + ".qm" );
    QResource qtTranslations( qtPath );
    if ( !mQtTranslator.load( qtTranslations.data(), (int)qtTranslations.size() ) ) {
        LOG_ERROR << "load fail";
        return -1;
    }
    if ( !QApplication::installTranslator( &mQtTranslator ) ) {
        LOG_ERROR << "install fail";
        return -1;
    }

    QString appPath( ":/i18n/" + lang + ".qm" );
    QResource appTranslations( appPath );
    if ( !mTranslator.load( appTranslations.data(), (int)appTranslations.size() ) ) {
        LOG_ERROR << "load fail";
        return -1;
    }
    if ( !QApplication::installTranslator( &mTranslator ) ) {
        LOG_ERROR << "install fail";
        return -1;
    }

    return 0;
}

// Menu actions
void MainWindow::setVersionChecker( VersionChecker& checker )
{
    LOG_DEBUG << "Binding Help update action to the application updater";
    connect( checkForUpdatesAction, &QAction::triggered, this, [ this, &checker ] {
        const auto channel = Configuration::get().updateChannel();
        LOG_INFO << "Help manual update check clicked; selected channel="
                 << ( channel == UpdateChannel::Ci ? "CI" : "Stable" );
        manualUpdateRequested_ = true;
        checker.forceCheck( channel );
    } );
    const auto updateActionState = [ this ]( UpdateState state ) {
        const bool busy = state == UpdateState::Checking || state == UpdateState::ResolvingPackage
                          || state == UpdateState::Downloading || state == UpdateState::Verifying
                          || state == UpdateState::Staging || state == UpdateState::Installing;
        checkForUpdatesAction->setEnabled( !busy );
        LOG_DEBUG << "Help update state changed; state=" << updateStateName( state )
                  << ", action-enabled=" << !busy;
    };
    connect( &checker, &VersionChecker::stateChanged, this, updateActionState );
    updateActionState( checker.state() );
    connect( &checker, &VersionChecker::checkFinished, this,
             [ this, &checker ]( bool updateAvailable, const QString& message ) {
                 if ( !manualUpdateRequested_ ) {
                     LOG_DEBUG << "Help update feedback skipped: this window did not request it";
                     return;
                 }
                 manualUpdateRequested_ = false;
                 LOG_INFO << "Help manual update check completed; available=" << updateAvailable
                          << ", status=" << message;
                 if ( !updateAvailable && checker.state() != UpdateState::Error && isVisible() ) {
                     LOG_DEBUG << "Help manual update check presents information message";
                     QMessageBox::information( this, tr( "CILogg Update" ), message );
                 }
                 else {
                     LOG_DEBUG << "Help update feedback handled by update dialog or window closed";
                 }
             } );
}

void MainWindow::createActions()
{
    const auto& config = Configuration::get();
    const auto shortcuts = config.shortcuts();

    using namespace klogg::mainwindow;

    newWindowAction = new QAction( tr( action::newWindowText ), this );
    newWindowAction->setStatusTip( tr( action::newWindowStatusTip ) );
    connect( newWindowAction, &QAction::triggered, [ = ] { Q_EMIT newWindow(); } );
    newWindowAction->setVisible( config.allowMultipleWindows() );

    openAction = new QAction( tr( action::openText ), this );
    openAction->setStatusTip( tr( action::openStatusTip ) );
    connect( openAction, &QAction::triggered, [ this ]( auto ) { this->open(); } );

    openComPortAction = new QAction( tr( action::openComPortText ), this );
    openComPortAction->setStatusTip( tr( action::openComPortStatusTip ) );
    connect( openComPortAction, &QAction::triggered, this,
             [ this ]( auto ) { this->openComPort(); } );

    recentFilesCleanup = new QAction( tr( action::recentFilesCleanupText ), this );
    connect( recentFilesCleanup, &QAction::triggered, this,
             [ this ]( auto ) { this->clearRecentFileActions(); } );

    closeAction = new QAction( tr( action::closeText ), this );
    closeAction->setStatusTip( tr( action::closeStatusTip ) );
    connect( closeAction, &QAction::triggered, this,
             [ this ]( auto ) { this->closeTab( ActionInitiator::User ); } );

    closeAllAction = new QAction( tr( action::closeAllText ), this );
    closeAllAction->setStatusTip( tr( action::closeAllStatusTip ) );
    connect( closeAllAction, &QAction::triggered, this,
             [ this ]( auto ) { this->closeAll( ActionInitiator::User ); } );

    recentFilesGroup = new QActionGroup( this );
    connect( recentFilesGroup, &QActionGroup::triggered, this, &MainWindow::openFileFromRecent );
    for ( auto i = 0u; i < recentFileActions.size(); ++i ) {
        recentFileActions[ i ] = new QAction( this );
        connect( recentFileActions[ i ], &QAction::hovered, [ this, a = recentFileActions[ i ] ]() {
            QToolTip::showText( QCursor::pos(), a->toolTip(), this );
        } );
        recentFileActions[ i ]->setVisible( false );
        recentFileActions[ i ]->setActionGroup( recentFilesGroup );
    }

    exitAction = new QAction( tr( action::exitText ), this );
    exitAction->setStatusTip( tr( action::exitStatusTip ) );
    connect( exitAction, &QAction::triggered, this, &MainWindow::exitRequested );

    copyAction = new QAction( tr( action::copyText ), this );
    copyAction->setStatusTip( tr( action::copyStatusTip ) );
    connect( copyAction, &QAction::triggered, this, [ this ]( auto ) { this->copy(); } );

    selectAllAction = new QAction( tr( action::selectAllText ), this );
    selectAllAction->setStatusTip( tr( action::selectAllStatusTip ) );
    connect( selectAllAction, &QAction::triggered, this, [ this ]( auto ) { this->selectAll(); } );

    goToLineAction = new QAction( tr( action::goToLineText ), this );
    goToLineAction->setStatusTip( tr( action::goToLineStatusTip ) );
    signalMux_.connect( goToLineAction, SIGNAL( triggered() ), SLOT( goToLine() ) );

    findAction = new QAction( tr( action::findText ), this );
    findAction->setStatusTip( tr( action::findStatusTip ) );
    connect( findAction, &QAction::triggered, this, [ this ]( auto ) { this->find(); } );

    clearLogAction = new QAction( tr( action::clearLogText ), this );
    clearLogAction->setStatusTip( tr( action::clearLogStatusTip ) );
    connect( clearLogAction, &QAction::triggered, this, [ this ]( auto ) { this->clearLog(); } );

    openContainingFolderAction = new QAction( tr( action::openContainingFolderText ), this );
    openContainingFolderAction->setStatusTip( tr( action::openContainingFolderStatusTip ) );
    connect( openContainingFolderAction, &QAction::triggered, this,
             [ this ]( auto ) { this->openContainingFolder(); } );

    openInEditorAction = new QAction( tr( action::openInEditorText ), this );
    openInEditorAction->setStatusTip( tr( action::openInEditorStatusTip ) );
    connect( openInEditorAction, &QAction::triggered, this,
             [ this ]( auto ) { this->openInEditor(); } );

    copyPathToClipboardAction = new QAction( tr( action::copyPathToClipboardText ), this );
    copyPathToClipboardAction->setStatusTip( tr( action::copyPathToClipboardStatusTip ) );
    connect( copyPathToClipboardAction, &QAction::triggered, this,
             [ this ]( auto ) { this->copyFullPath(); } );

    openClipboardAction = new QAction( tr( action::openClipboardText ), this );
    openClipboardAction->setObjectName( QStringLiteral( "openClipboardAction" ) );
    openClipboardAction->setStatusTip( tr( action::openClipboardStatusTip ) );
    connect( openClipboardAction, &QAction::triggered, this,
             [ this ]( auto ) { this->openClipboard(); } );

    openUrlAction = new QAction( tr( action::openUrlText ), this );
    openUrlAction->setObjectName( QStringLiteral( "openUrlAction" ) );
    openUrlAction->setStatusTip( tr( action::openUrlStatusTip ) );
    connect( openUrlAction, &QAction::triggered, this, [ this ]( auto ) { this->openUrl(); } );

    overviewVisibleAction = new QAction( tr( action::overviewVisibleText ), this );
    overviewVisibleAction->setCheckable( true );
    overviewVisibleAction->setChecked( config.isOverviewVisible() );
    connect( overviewVisibleAction, &QAction::toggled, this,
             &MainWindow::toggleOverviewVisibility );

    lineNumbersVisibleInMainAction
        = new QAction( tr( action::lineNumbersVisibleInMainText ), this );
    lineNumbersVisibleInMainAction->setObjectName(
        QStringLiteral( "lineNumbersVisibleInMainAction" ) );
    lineNumbersVisibleInMainAction->setCheckable( true );
    lineNumbersVisibleInMainAction->setChecked( config.mainLineNumbersVisible() );
    connect( lineNumbersVisibleInMainAction, &QAction::toggled, this,
             &MainWindow::toggleMainLineNumbersVisibility );

    lineNumbersVisibleInFilteredAction
        = new QAction( tr( action::lineNumbersVisibleInFilteredText ), this );
    lineNumbersVisibleInFilteredAction->setObjectName(
        QStringLiteral( "lineNumbersVisibleInFilteredAction" ) );
    lineNumbersVisibleInFilteredAction->setCheckable( true );
    lineNumbersVisibleInFilteredAction->setChecked( config.filteredLineNumbersVisible() );
    connect( lineNumbersVisibleInFilteredAction, &QAction::toggled, this,
             &MainWindow::toggleFilteredLineNumbersVisibility );

    followAction = new QAction( tr( action::followText ), this );
    followAction->setObjectName( QStringLiteral( "followAction" ) );
    followAction->setCheckable( true );
    followAction->setEnabled( config.anyFileWatchEnabled() );
    connect( followAction, &QAction::toggled, this, &MainWindow::followSet );
    createTerminalActions();

    textWrapAction = new QAction( tr( action::wrapText ), this );
    textWrapAction->setObjectName( QStringLiteral( "textWrapAction" ) );
    textWrapAction->setCheckable( true );
    textWrapAction->setEnabled( true );
    connect( textWrapAction, &QAction::toggled, this, &MainWindow::textWrapSet );

    showTabsBarAction = new QAction( tr( action::showTabsBarText ), this );
    showTabsBarAction->setCheckable( true );
    showTabsBarAction->setEnabled( true );
    showTabsBarAction->setChecked( config.showTabsBarByDefault() );
    connect( showTabsBarAction, &QAction::toggled, this,
             [ this ]( bool checked ) { paneArea_->setAlwaysShowTabBar( checked ); } );
    paneArea_->setAlwaysShowTabBar( showTabsBarAction->isChecked() );

    reloadAction = new QAction( tr( action::reloadText ), this );
    signalMux_.connect( reloadAction, SIGNAL( triggered() ), SLOT( reload() ) );

    stopAction = new QAction( tr( action::stopText ), this );
    stopAction->setEnabled( true );
    signalMux_.connect( stopAction, SIGNAL( triggered() ), SLOT( stopLoading() ) );

    optionsAction = new QAction( tr( action::optionsText ), this );
    optionsAction->setObjectName( QStringLiteral( "optionsAction" ) );
    optionsAction->setMenuRole( QAction::PreferencesRole );
    optionsAction->setStatusTip( tr( action::optionsStatusTip ) );
    connect( optionsAction, &QAction::triggered, this, [ this ]( auto ) { this->options(); } );

    editHighlightersAction = new QAction( tr( action::editHighlightersText ), this );
    editHighlightersAction->setMenuRole( QAction::NoRole );
    editHighlightersAction->setStatusTip( tr( action::editHighlightersStatusTip ) );
    connect( editHighlightersAction, &QAction::triggered, this,
             [ this ]( auto ) { this->editHighlighters(); } );

    showDocumentationAction = new QAction( tr( action::showDocumentationText ), this );
    showDocumentationAction->setObjectName( QStringLiteral( "showDocumentationAction" ) );
    showDocumentationAction->setStatusTip( tr( action::showDocumentationStatusTip ) );
    connect( showDocumentationAction, &QAction::triggered, this,
             [ this ]( auto ) { this->documentation(); } );

    pluginRepositoriesGuideAction = new QAction( tr( "Plugin Repositories Guide" ), this );
    pluginRepositoriesGuideAction->setObjectName(
        QStringLiteral( "pluginRepositoriesGuideAction" ) );
    pluginRepositoriesGuideAction->setStatusTip(
        tr( "How to pack a plugin, create a plugin repository and use it" ) );
    connect( pluginRepositoriesGuideAction, &QAction::triggered, this, [ this ]( auto ) {
        showDocumentation( QLatin1String( PluginRepositoriesGuideAnchor ) );
    } );

    checkForUpdatesAction = new QAction( tr( action::checkForUpdatesText ), this );
    checkForUpdatesAction->setObjectName( QStringLiteral( "checkForUpdatesAction" ) );
    checkForUpdatesAction->setMenuRole( QAction::NoRole );
    checkForUpdatesAction->setEnabled( false );
    checkForUpdatesAction->setStatusTip( tr( action::checkForUpdatesStatusTip ) );
    checkForUpdatesAction->setToolTip( tr( action::checkForUpdatesText ) );
    LOG_DEBUG << "Initialized Help update tooltip=" << checkForUpdatesAction->toolTip();
    aboutAction = new QAction( tr( action::aboutText ), this );
    aboutAction->setStatusTip( tr( action::aboutStatusTip ) );
    connect( aboutAction, &QAction::triggered, this, [ this ]( auto ) { this->about(); } );

    aboutQtAction = new QAction( tr( action::aboutQtText ), this );
    aboutQtAction->setStatusTip( tr( action::aboutQtStatusTip ) );
    connect( aboutQtAction, &QAction::triggered, this, [ this ]( auto ) { this->aboutQt(); } );

    reportIssueAction = new QAction( tr( action::reportIssueText ), this );
    reportIssueAction->setStatusTip( tr( action::reportIssueStatusTip ) );
    connect( reportIssueAction, &QAction::triggered, this,
             []( auto ) { IssueReporter::reportProblem(); } );

    joinDiscordAction = new QAction( tr( action::joinDiscordText ), this );
    joinDiscordAction->setStatusTip( tr( action::joinDiscordStatusTip ) );
    connect( joinDiscordAction, &QAction::triggered, this, []( auto ) {
        QUrl url( "https://discord.gg/DruNyQftzB" );
        QDesktopServices::openUrl( url );
    } );

    joinTelegramAction = new QAction( tr( action::joinTelegramText ), this );
    joinTelegramAction->setStatusTip( tr( action::joinTelegramStatusTip ) );
    connect( joinTelegramAction, &QAction::triggered, this, []( auto ) {
        QUrl url( "https://t.me/joinchat/JeIBxstIfp4xZTk6" );
        QDesktopServices::openUrl( url );
    } );

    generateDumpAction = new QAction( tr( action::generateDumpText ), this );
    generateDumpAction->setObjectName( QStringLiteral( "generateDumpAction" ) );
    generateDumpAction->setStatusTip( tr( action::generateDumpStatusTip ) );
    connect( generateDumpAction, &QAction::triggered, this,
             [ this ]( auto ) { this->generateDump(); } );

    showScratchPadAction = new QAction( tr( action::showScratchPadText ), this );
    showScratchPadAction->setObjectName( QStringLiteral( "showScratchPadAction" ) );
    showScratchPadAction->setStatusTip( tr( action::showScratchPadStatusTip ) );
    connect( showScratchPadAction, &QAction::triggered, this,
             [ this ]( auto ) { this->showScratchPad(); } );

    showPreviewerAction = new QAction( tr( action::showPreviewerText ), this );
    previewDecoderSettingsAction = new QAction( QIcon( ":/images/tool-preview-decoder.svg" ), tr( "TShark / Lua decoder settings…" ), this );
    previewDecoderSettingsAction->setObjectName( "previewDecoderSettingsAction" );
    previewDecoderSettingsAction->setToolTip( tr( "Configure TShark / Lua previews" ) );
    previewDecoderSettingsAction->setStatusTip( previewDecoderSettingsAction->toolTip() );
    connect( previewDecoderSettingsAction, &QAction::triggered, this, &MainWindow::showPreviewDecoderSettings );
    showPreviewerAction->setObjectName( QStringLiteral( "showPreviewerAction" ) );
    showPreviewerAction->setStatusTip( tr( action::showPreviewerStatusTip ) );
    connect( showPreviewerAction, &QAction::triggered, this,
             [ this ]( auto ) { this->showPreviewer(); } );

    showActionsResponsesAction = new QAction( tr( "Show actions" ), this );
    showActionsResponsesAction->setObjectName( QStringLiteral( "showActionsResponsesAction" ) );
    showActionsResponsesAction->setStatusTip( tr( "Open the action sender and editor" ) );
    connect( showActionsResponsesAction, &QAction::triggered, this,
             [ this ]( auto ) { this->showActionsResponses(); } );

    showResponsesAction = new QAction( tr( "Show responses" ), this );
    showResponsesAction->setObjectName( QStringLiteral( "showResponsesAction" ) );
    showResponsesAction->setStatusTip( tr( "Open the response definitions editor" ) );
    connect( showResponsesAction, &QAction::triggered, this,
             [ this ]( auto ) { this->showResponses(); } );

    showScriptRunnerAction = new QAction( tr( action::showScriptRunnerText ), this );
    showScriptRunnerAction->setObjectName( QStringLiteral( "showScriptRunnerAction" ) );
    showScriptRunnerAction->setStatusTip( tr( action::showScriptRunnerStatusTip ) );
    showScriptRunnerAction->setToolTip( tr( action::showScriptRunnerToolTip ) );
    connect( showScriptRunnerAction, &QAction::triggered, this,
             [ this ]( auto ) { this->showScriptRunner(); } );

    showScenarioRunnerAction = new QAction( tr( action::showScenarioRunnerText ), this );
    showScenarioRunnerAction->setObjectName( QStringLiteral( "showScenarioRunnerAction" ) );
    showScenarioRunnerAction->setStatusTip( tr( action::showScenarioRunnerStatusTip ) );
    showScenarioRunnerAction->setToolTip( tr( action::showScenarioRunnerToolTip ) );
    connect( showScenarioRunnerAction, &QAction::triggered, this,
             [ this ]( auto ) { this->showScenarioRunner(); } );

    showLabQueueAction = new QAction( tr( action::showLabQueueText ), this );
    showRegexLabAction = regexLabDock_->toggleViewAction();
    showValueCountsAction = valueCountDock_->toggleViewAction();
    showValueCountsAction->setObjectName( "showValueCountsAction" );
    showValueCountsAction->setToolTip( tr( "Value Counts: exact capture frequencies and literal filters" ) );
    showAiAskAction = aiAskDock_->toggleViewAction();
    showAiAskAction->setObjectName( "showAiAskAction" );
    showAiAskAction->setToolTip( tr( "Ask AI about the selected lines, a tab or the search results" ) );
    updateAiAvailability();
    showRegexLabAction->setObjectName( "showRegexLabAction" );
    showRegexLabAction->setToolTip( tr( "Regex Lab: evaluate patterns and inspect captures" ) );
    showLabQueueAction->setObjectName( QStringLiteral( "showLabQueueAction" ) );
    showLabQueueAction->setStatusTip( tr( action::showLabQueueStatusTip ) );
    connect( showLabQueueAction, &QAction::triggered, this,
             [ this ]( auto ) { this->showLabQueue(); } );

    encodingGroup = new QActionGroup( this );
    connect( encodingGroup, &QActionGroup::triggered, this, &MainWindow::encodingChanged );

    favoritesGroup = new QActionGroup( this );
    connect( favoritesGroup, &QActionGroup::triggered, this, &MainWindow::openFileFromFavorites );

    openedFilesGroup = new QActionGroup( this );
    connect( openedFilesGroup, &QActionGroup::triggered, this, &MainWindow::switchToOpenedFile );

    addToFavoritesAction = new QAction( tr( action::addToFavoritesText ), this );
    addToFavoritesAction->setData( true );
    connect( addToFavoritesAction, &QAction::triggered, this,
             [ this ]( auto ) { this->addToFavorites(); } );

    addToFavoritesMenuAction = new QAction( tr( action::addToFavoritesText ), this );
    connect( addToFavoritesMenuAction, &QAction::triggered, this,
             [ this ]( auto ) { this->addToFavorites(); } );

    removeFromFavoritesAction = new QAction( tr( action::removeFromFavoritesText ), this );
    connect( removeFromFavoritesAction, &QAction::triggered, this,
             [ this ]( auto ) { this->removeFromFavorites(); } );

    selectOpenFileAction = new QAction( tr( action::selectOpenFileText ), this );
    connect( selectOpenFileAction, &QAction::triggered, this,
             [ this ]( auto ) { this->selectOpenedFile(); } );

    predefinedFiltersDialogAction = new QAction( tr( action::predefinedFiltersDialogText ), this );
    predefinedFiltersDialogAction->setStatusTip( tr( action::predefinedFiltersDialogStatusTip ) );
    connect( predefinedFiltersDialogAction, &QAction::triggered, this,
             [ this ]( auto ) { this->editPredefinedFilters(); } );

    importPreviewsAction = new QAction( tr( action::importPreviewsDialogText ), this );
    importPreviewsAction->setStatusTip( tr( action::importPreviewsDialogStatusTip ) );
    connect( importPreviewsAction, &QAction::triggered, this,
             [ this ]( auto ) { this->openImportPreviewsDialog(); } );

    importActionsAction = new QAction( tr( action::importActionsDialogText ), this );
    importActionsAction->setStatusTip( tr( action::importActionsDialogStatusTip ) );
    connect( importActionsAction, &QAction::triggered, this,
             [ this ]( auto ) { this->openImportActionsDialog(); } );

    updateShortcuts();
}

void MainWindow::updateShortcuts()
{
    const auto& config = Configuration::get();
    const auto shortcuts = config.shortcuts();

    for ( auto& shortcut : shortcuts_ ) {
        shortcut.second->deleteLater();
    }

    shortcuts_.clear();
    ShortcutAction::registerShortcut( shortcuts, shortcuts_, this, Qt::WindowShortcut,
                                      ShortcutAction::MainWindowOpenQfForward,
                                      [ this ] { displayQuickFindBar( QuickFindMux::Forward ); } );
    ShortcutAction::registerShortcut( shortcuts, shortcuts_, this, Qt::WindowShortcut,
                                      ShortcutAction::MainWindowOpenQfBackward,
                                      [ this ] { displayQuickFindBar( QuickFindMux::Backward ); } );
    ShortcutAction::registerShortcut( shortcuts, shortcuts_, this, Qt::WindowShortcut,
                                      ShortcutAction::MainWindowFocusSearchInput, [ this ] {
                                          if ( auto crawler = currentCrawlerWidget() ) {
                                              crawler->focusSearchEdit();
                                          }
                                      } );
    ShortcutAction::registerShortcut( shortcuts, shortcuts_, this, Qt::WindowShortcut,
                                      ShortcutAction::MainWindowFullScreen,
                                      [ this ] { this->showFullScreen(); } );
    ShortcutAction::registerShortcut( shortcuts, shortcuts_, this, Qt::WindowShortcut,
                                      ShortcutAction::MainWindowMax,
                                      [ this ] { this->showMaximized(); } );
    ShortcutAction::registerShortcut( shortcuts, shortcuts_, this, Qt::WindowShortcut,
                                      ShortcutAction::MainWindowMin,
                                      [ this ] { this->showMinimized(); } );

    auto setShortcuts = [ &shortcuts ]( auto* action, const auto& actionName ) {
        action->setShortcuts( ShortcutAction::shortcutKeys( actionName, shortcuts ) );
    };

    setShortcuts( newWindowAction, ShortcutAction::MainWindowNewWindow );
    setShortcuts( openAction, ShortcutAction::MainWindowOpenFile );
    setShortcuts( closeAction, ShortcutAction::MainWindowCloseFile );
    setShortcuts( closeAllAction, ShortcutAction::MainWindowCloseAll );
    setShortcuts( exitAction, ShortcutAction::MainWindowQuit );
    setShortcuts( copyAction, ShortcutAction::MainWindowCopy );
    setShortcuts( selectAllAction, ShortcutAction::MainWindowSelectAll );
    setShortcuts( findAction, ShortcutAction::MainWindowOpenQf );
    setShortcuts( clearLogAction, ShortcutAction::MainWindowClearFile );
    setShortcuts( openContainingFolderAction, ShortcutAction::MainWindowOpenContainingFolder );
    setShortcuts( openInEditorAction, ShortcutAction::MainWindowOpenInEditor );
    setShortcuts( copyPathToClipboardAction, ShortcutAction::MainWindowCopyPathToClipboard );
    setShortcuts( openClipboardAction, ShortcutAction::MainWindowOpenFromClipboard );
    setShortcuts( openUrlAction, ShortcutAction::MainWindowOpenFromUrl );
    setShortcuts( followAction, ShortcutAction::MainWindowFollowFile );
    setShortcuts( textWrapAction, ShortcutAction::MainWindowTextWrap );
    setShortcuts( reloadAction, ShortcutAction::MainWindowReload );
    setShortcuts( stopAction, ShortcutAction::MainWindowStop );
    setShortcuts( showScratchPadAction, ShortcutAction::MainWindowScratchpad );
    setShortcuts( selectOpenFileAction, ShortcutAction::MainWindowSelectOpenFile );
    setShortcuts( goToLineAction, ShortcutAction::LogViewJumpToLine );
    setShortcuts( optionsAction, ShortcutAction::MainWindowPreference );
    // E17b: plugin shortcuts are checked against the shortcuts just set.
    updatePluginShortcuts();
}

void MainWindow::loadIcons()
{
    openAction->setIcon( iconLoader_.load( "icons8-open-file" ) );
    stopAction->setIcon( iconLoader_.load( "icons8-delete" ) );
    reloadAction->setIcon( iconLoader_.load( "icons8-restore-page" ) );
    followAction->setIcon( iconLoader_.load( "icons8-fast-forward" ) );
    showScratchPadAction->setIcon( iconLoader_.load( "icons8-create" ) );
    showPreviewerAction->setIcon( iconLoader_.load( "icons8-search" ) );
    showActionsResponsesAction->setIcon( iconLoader_.load( "icons8-venn-diagram" ) );
    showResponsesAction->setIcon( QIcon( ":/images/tool-responses.svg" ) );
    showScriptRunnerAction->setIcon( QIcon( ":/images/tool-script-runner.svg" ) );
    showScenarioRunnerAction->setIcon( QIcon( ":/images/tool-scenario-runner.svg" ) );
    showLabQueueAction->setIcon( QIcon( ":/images/tool-lab-queue.svg" ) );
    showRegexLabAction->setIcon( QIcon( ":/images/tool-regex-lab.svg" ) );
    showValueCountsAction->setIcon( QIcon( ":/images/tool-value-counts.svg" ) );
    checkForUpdatesAction->setIcon( iconLoader_.load( "icons8-search-refresh" ) );
    LOG_DEBUG << "Tool icons refreshed: responses=" << !showResponsesAction->icon().isNull()
              << ", script=" << !showScriptRunnerAction->icon().isNull()
              << ", scenario=" << !showScenarioRunnerAction->icon().isNull()
              << ", lab-queue=" << !showLabQueueAction->icon().isNull();
    addToFavoritesAction->setIcon( iconLoader_.load( "icons8-star" ) );
    addToFavoritesMenuAction->setIcon( iconLoader_.load( "icons8-star" ) );
}

void MainWindow::createMenus()
{
    using namespace klogg::mainwindow;

    fileMenu = menuBar()->addMenu( tr( menu::fileTitle ) );
    fileMenu->setObjectName( QStringLiteral( "fileMenu" ) );
    fileMenu->setToolTipsVisible( true );
    fileMenu->addAction( newWindowAction );
    fileMenu->addAction( openAction );
    fileMenu->addAction( openComPortAction );
    const auto comPortsTitle = translateMainWindowMenu( menu::comPortsTitle );
    comPortsMenu = fileMenu->addMenu( comPortsTitle );
    comPortsMenu->setObjectName( QStringLiteral( "comPortsMenu" ) );
    comPortsMenu->setAccessibleName( comPortsTitle );
    comPortsMenu->menuAction()->setVisible( false );
    connect( fileMenu, &QMenu::aboutToShow, this, &MainWindow::rebuildComPortsMenu );
    fileMenu->addAction( openClipboardAction );
    fileMenu->addAction( openUrlAction );
    recentFilesMenu = fileMenu->addMenu( tr( "Open Recent" ) );
    for ( auto i = 0u; i < recentFileActions.size(); ++i ) {
        recentFilesMenu->addAction( recentFileActions[ i ] );
    }
    recentFilesMenu->addSeparator();
    recentFilesMenu->addAction( recentFilesCleanup );
    recentFilesMenu->setEnabled( false );
    fileMenu->addSeparator();

    fileMenu->addAction( closeAction );
    fileMenu->addAction( closeAllAction );
    fileMenu->addSeparator();

    fileMenu->addAction( optionsAction );
    fileMenu->addSeparator();

    fileMenu->addSeparator();
    fileMenu->addAction( exitAction );

    editMenu = menuBar()->addMenu( tr( menu::editTitle ) );
    editMenu->setObjectName( QStringLiteral( "editMenu" ) );
    editMenu->addAction( copyAction );
    editMenu->addAction( selectAllAction );
    editMenu->addSeparator();
    editMenu->addAction( findAction );
    editMenu->addSeparator();
    editMenu->addAction( goToLineAction );
    editMenu->addSeparator();
    editMenu->addAction( copyPathToClipboardAction );
    editMenu->addAction( openContainingFolderAction );
    editMenu->addSeparator();
    editMenu->addAction( openInEditorAction );
    editMenu->addAction( clearLogAction );
    editMenu->setEnabled( false );

    viewMenu = menuBar()->addMenu( tr( menu::viewTitle ) );
    viewMenu->setObjectName( QStringLiteral( "viewMenu" ) );
    openedFilesMenu = viewMenu->addMenu( tr( menu::openedFilesTitle ) );
    openedFilesMenu->setObjectName( QStringLiteral( "openedFilesMenu" ) );
    viewMenu->addSeparator();
    viewMenu->addAction( overviewVisibleAction );
    viewMenu->addSeparator();
    viewMenu->addAction( lineNumbersVisibleInMainAction );
    viewMenu->addAction( lineNumbersVisibleInFilteredAction );
    viewMenu->addSeparator();
    viewMenu->addAction( textWrapAction );
    viewMenu->addAction( showTabsBarAction );
    viewMenu->addSeparator();
    addPaneMenuEntries();
    viewMenu->addSeparator();
    viewMenu->addAction( followAction );
    if ( terminalInspectAction_ != nullptr ) {
        viewMenu->addAction( terminalInspectAction_ );
        viewMenu->addAction( terminalAutomationAction_ );
        viewMenu->addAction( terminalInputAction_ );
        viewMenu->addAction( terminalInputPermissionAction_ );
    }
    viewMenu->addSeparator();
    viewMenu->addAction( reloadAction );

    toolsMenu = menuBar()->addMenu( tr( menu::toolsTitle ) );
    toolsMenu->setObjectName( QStringLiteral( "toolsMenu" ) );
    toolsMenu->setToolTipsVisible( true );

    highlightersMenu = new HighlightersMenu( tr( menu::highlightersTitle ), menuBar() );
    highlightersMenu->setObjectName( QStringLiteral( "highlightersMenu" ) );
    menuBar()->addMenu( highlightersMenu );
    highlightersMenu->setApplyChange( [ this ]() {
        auto crawler = currentCrawlerWidget();
        if ( crawler != nullptr ) {
            crawler->applyConfiguration();
        }
    } );
    // The enabled configuration packs' highlighter sets (E16c2): the menu and the highlighting
    // follow them.
    connect( &PackHighlighters::instance(), &PackHighlighters::changed, this, [ this ] {
        updateHighlightersMenu();
        if ( auto* crawler = currentCrawlerWidget() ) {
            crawler->applyConfiguration();
        }
    } );

    toolsMenu->addAction( predefinedFiltersDialogAction );
    toolsMenu->addAction( importPreviewsAction );
    toolsMenu->addAction( importActionsAction );
    createConfigurationActions();
    toolsMenu->addSeparator();
    toolsMenu->addAction( showPreviewerAction );
    toolsMenu->addAction( previewDecoderSettingsAction );
    toolsMenu->addAction( showActionsResponsesAction );
    toolsMenu->addAction( showResponsesAction );
    toolsMenu->addAction( showScriptRunnerAction );
    toolsMenu->addAction( showScenarioRunnerAction );
    toolsMenu->addAction( showLabQueueAction );
    toolsMenu->addAction( showRegexLabAction );
    toolsMenu->addAction( showValueCountsAction );
    toolsMenu->addAction( showAiAskAction );
    toolsMenu->addAction( showScratchPadAction );

    menuBar()->addMenu( EncodingMenu::generate( encodingGroup ) );
    menuBar()->addSeparator();

    favoritesMenu = menuBar()->addMenu( tr( menu::favoritesTitle ) );
    favoritesMenu->setObjectName( QStringLiteral( "favoritesMenu" ) );
    favoritesMenu->setToolTipsVisible( true );

    helpMenu = menuBar()->addMenu( tr( menu::helpTitle ) );
    helpMenu->setObjectName( QStringLiteral( "helpMenu" ) );
    helpMenu->addAction( showDocumentationAction );
    helpMenu->addAction( pluginRepositoriesGuideAction );
    helpMenu->addAction( checkForUpdatesAction );
    helpMenu->addSeparator();
    helpMenu->addAction( reportIssueAction );
    helpMenu->addAction( joinDiscordAction );
    helpMenu->addAction( joinTelegramAction );
    helpMenu->addSeparator();
    helpMenu->addAction( generateDumpAction );
    helpMenu->addSeparator();
    helpMenu->addAction( aboutQtAction );
    helpMenu->addAction( aboutAction );
}

void MainWindow::rebuildComPortsMenu()
{
    if ( comPortsMenu == nullptr ) {
        LOG_WARNING << "Cannot rebuild File > COM port menu: menu is not initialized";
        return;
    }

    comPortsMenu->clear();

    std::vector<const StreamSession*> includedSessions;
    int menuEntryCount = 0;
    int skippedTabCount = 0;
    for ( int tab = 0; tab < paneArea_->count(); ++tab ) {
        auto* streamSession = paneArea_->streamSessionForTab( tab );
        if ( streamSession == nullptr ) {
            ++skippedTabCount;
            continue;
        }

        const bool connectionOpen = streamSession->isConnectionOpen();
        const bool paused = streamSession->isPaused();
        if ( !connectionOpen && !paused ) {
            ++skippedTabCount;
            continue;
        }

        if ( std::find( includedSessions.cbegin(), includedSessions.cend(), streamSession )
             != includedSessions.cend() ) {
            ++skippedTabCount;
            continue;
        }

        const auto tabId = paneArea_->tabIdAt( tab );
        if ( tabId.isEmpty() ) {
            LOG_WARNING << "Skipping COM menu tab " << tab << ": tab id is empty";
            continue;
        }

        const auto portName = streamSession->sourceDisplayName();
        if ( portName.isEmpty() ) {
            LOG_WARNING << "Skipping COM menu tab " << tab << " (" << tabId.toStdString()
                        << "): port name is empty";
            continue;
        }

        includedSessions.push_back( streamSession );
        auto portTitle = portName;
        const bool actionsPort = isActionsStreamSession( streamSession );
        if ( actionsPort ) {
            portTitle += ActionsPortSuffix;
        }

        auto* portMenu = comPortsMenu->addMenu( portTitle );
        portMenu->setObjectName( QStringLiteral( "comPortMenu_%1" ).arg( tabId ) );
        portMenu->setAccessibleName( portTitle );

        auto* closePortAction = portMenu->addAction( tr( "Close" ) );
        closePortAction->setObjectName( QStringLiteral( "comPortCloseAction_%1" ).arg( tabId ) );
        closePortAction->setEnabled( connectionOpen || paused );

        auto* startNewFileAction = portMenu->addAction( tr( "Start new file" ) );
        startNewFileAction->setObjectName(
            QStringLiteral( "comPortStartNewFileAction_%1" ).arg( tabId ) );
        startNewFileAction->setEnabled( connectionOpen );

        const bool showPlayAction = paused;
        auto* playPauseAction
            = portMenu->addAction( showPlayAction ? tr( "Play" ) : tr( "Pause" ) );
        playPauseAction->setObjectName(
            QStringLiteral( "comPortPlayPauseAction_%1" ).arg( tabId ) );
        const bool playPauseEnabled = connectionOpen || ( paused && streamSession->canResume() );
        playPauseAction->setEnabled( playPauseEnabled );

        auto* actionsEnabledAction = portMenu->addAction( tr( "Actions enabled" ) );
        actionsEnabledAction->setObjectName(
            QStringLiteral( "comPortActionsEnabledAction_%1" ).arg( tabId ) );
        actionsEnabledAction->setCheckable( true );
        actionsEnabledAction->setChecked( streamSession->actionsEnabled() );
        actionsEnabledAction->setToolTip(
            tr( "Enable Actions for this tab. Disabling Actions also disables automatic responses." ) );
        QPointer<StreamSession> safeActionsSession = streamSession;
        connect( actionsEnabledAction, &QAction::triggered, this,
                 [ this, tabId, safeActionsSession ]( bool enabled ) {
                     const auto index = paneArea_->findTabById( tabId );
                     if ( index < 0 || !safeActionsSession
                          || paneArea_->streamSessionForTab( index ) != safeActionsSession ) {
                         LOG_DEBUG << "Ignoring stale COM-menu Actions toggle: tab_id=" << tabId;
                         return;
                     }
                     CommanderRequest request;
                     request.tabId = tabId;
                     request.enabled = enabled;
                     const auto result = commanderSetActionsEnabled( request );
                     LOG_DEBUG << "COM-menu Actions toggle: tab_id=" << tabId
                               << " enabled=" << enabled << " success=" << result.ok();
                 } );

        auto* autoResponsesAction = portMenu->addAction( tr( "Automatic responses enabled" ) );
        autoResponsesAction->setObjectName(
            QStringLiteral( "comPortAutoResponsesEnabledAction_%1" ).arg( tabId ) );
        autoResponsesAction->setCheckable( true );
        autoResponsesAction->setChecked( streamSession->autoResponsesEnabled() );
        autoResponsesAction->setToolTip(
            tr( "Enable automatic responses and Actions for this tab. "
                "The global response switch still applies." ) );
        LOG_DEBUG << "Created COM-menu automatic responses toggle: tab_id=" << tabId
                  << " enabled=" << autoResponsesAction->isChecked();
        connect( autoResponsesAction, &QAction::triggered, this,
                 [ this, tabId, safeActionsSession ]( bool enabled ) {
                     const auto index = paneArea_->findTabById( tabId );
                     if ( index < 0 || !safeActionsSession
                          || paneArea_->streamSessionForTab( index ) != safeActionsSession ) {
                         LOG_DEBUG << "Ignoring stale COM-menu automatic responses toggle: tab_id="
                                   << tabId;
                         return;
                     }
                     CommanderRequest request;
                     request.tabId = tabId;
                     request.enabled = enabled;
                     const auto result = commanderSetAutoResponsesEnabled( request );
                     LOG_DEBUG << "COM-menu automatic responses toggle: tab_id=" << tabId
                               << " enabled=" << enabled << " success=" << result.ok();
                 } );

        const auto resolveCurrentTab = [ this, tabId, portName ]( const char* actionName ) -> int {
            const auto currentTab = paneArea_->findTabById( tabId );
            if ( currentTab < 0 ) {
                LOG_WARNING << "Ignoring COM menu action " << actionName << " for "
                            << portName.toStdString() << ": tab " << tabId.toStdString()
                            << " no longer exists";
                return -1;
            }

            const auto* currentSession = paneArea_->streamSessionForTab( currentTab );
            if ( currentSession == nullptr ) {
                LOG_WARNING << "Ignoring COM menu action " << actionName << " for "
                            << portName.toStdString() << ": tab " << tabId.toStdString()
                            << " no longer has a stream session";
                return -1;
            }

            if ( currentSession->sourceDisplayName().compare( portName, Qt::CaseInsensitive )
                 != 0 ) {
                LOG_WARNING << "Ignoring stale COM menu action " << actionName << " for "
                            << portName.toStdString() << ": tab now controls "
                            << currentSession->sourceDisplayName().toStdString();
                return -1;
            }

            return currentTab;
        };

        connect( closePortAction, &QAction::triggered, this, [ this, resolveCurrentTab, portName ] {
            const auto currentTab = resolveCurrentTab( "Close" );
            if ( currentTab >= 0 ) {
                closeStreamConnectionForTab( currentTab );
            }
        } );
        connect( startNewFileAction, &QAction::triggered, this,
                 [ this, resolveCurrentTab, portName ] {
                     const auto currentTab = resolveCurrentTab( "Start new file" );
                     if ( currentTab >= 0 ) {
                         startNewStreamFileForTab( currentTab );
                     }
                 } );
        connect( playPauseAction, &QAction::triggered, this,
                 [ this, resolveCurrentTab, portName, showPlayAction ] {
                     const auto* actionName = showPlayAction ? "Play" : "Pause";
                     const auto currentTab = resolveCurrentTab( actionName );
                     if ( currentTab < 0 ) {
                         return;
                     }

                     if ( showPlayAction ) {
                         resumeStreamConnectionForTab( currentTab );
                     }
                     else {
                         pauseStreamConnectionForTab( currentTab );
                     }
                 } );

        ++menuEntryCount;
    }

    const bool menuVisible = menuEntryCount > 0;
    comPortsMenu->menuAction()->setVisible( menuVisible );
    LOG_DEBUG << "File > COM port menu refreshed: tabs=" << paneArea_->count()
              << ", entries=" << menuEntryCount << ", skipped=" << skippedTabCount
              << ", visible=" << menuVisible;
}

void MainWindow::createToolBars()
{
    infoLine = new PathLine();
    infoLine->setObjectName( QStringLiteral( "infoLine" ) );
    infoLine->setFrameStyle( QFrame::StyledPanel );
    infoLine->setFrameShadow( QFrame::Sunken );
    infoLine->setLineWidth( 0 );
    infoLine->setSizePolicy( QSizePolicy::Expanding, QSizePolicy::Minimum );

    sizeField = new QLabel();
    sizeField->setObjectName( QStringLiteral( "sizeField" ) );
    sizeField->setAlignment( Qt::AlignHCenter | Qt::AlignVCenter );

    dateField = new QLabel();
    dateField->setObjectName( QStringLiteral( "dateField" ) );
    dateField->setAlignment( Qt::AlignHCenter | Qt::AlignVCenter );

    encodingField = new QLabel();
    encodingField->setObjectName( QStringLiteral( "encodingField" ) );
    encodingField->setAlignment( Qt::AlignHCenter | Qt::AlignVCenter );

    comPortField = new QLabel();
    comPortField->setObjectName( QStringLiteral( "comPortField" ) );
    comPortField->setAlignment( Qt::AlignHCenter | Qt::AlignVCenter );

    lineNbField = new QLabel();
    lineNbField->setObjectName( QStringLiteral( "lineNumberField" ) );
    lineNbField->setAlignment( Qt::AlignRight | Qt::AlignVCenter );
    lineNbField->setContentsMargins( 2, 0, 2, 0 );

    toolBar = addToolBar( QApplication::translate( "klogg::mainwindow::toolbar",
                                                   klogg::mainwindow::toolbar::toolbarTitle ) );
    toolBar->setObjectName( QStringLiteral( "mainToolBar" ) );
    toolBar->setIconSize( QSize( 16, 16 ) );
    toolBar->setMovable( false );
    toolBar->setSizePolicy( QSizePolicy::Expanding, QSizePolicy::Minimum );
    toolBar->addAction( openAction );
    toolBar->addAction( reloadAction );
    toolBar->addAction( followAction );
    if ( terminalInspectAction_ != nullptr ) {
        toolBar->addAction( terminalInspectAction_ );
        if ( auto* button = toolBar->widgetForAction( terminalInspectAction_ ) ) {
            button->setAccessibleName( tr( "Session presentation" ) );
        }
    }
    toolBar->addAction( addToFavoritesAction );
    toolBar->addWidget( infoLine );
    toolBar->addAction( stopAction );

    infoToolbarSeparators.reserve( 6 );
    infoToolbarSeparators.push_back( toolBar->addSeparator() );
    toolBar->addWidget( sizeField );
    infoToolbarSeparators.push_back( toolBar->addSeparator() );
    toolBar->addWidget( dateField );
    infoToolbarSeparators.push_back( toolBar->addSeparator() );
    toolBar->addWidget( encodingField );
    infoToolbarSeparators.push_back( toolBar->addSeparator() );
    toolBar->addWidget( comPortField );
    comPortField->setVisible( false );
    infoToolbarSeparators.push_back( toolBar->addSeparator() );
    toolBar->addWidget( lineNbField );
    infoToolbarSeparators.push_back( toolBar->addSeparator() );
    toolBar->addAction( showPreviewerAction );
    toolBar->addAction( previewDecoderSettingsAction );
    toolBar->addAction( showActionsResponsesAction );
    toolBar->addAction( showResponsesAction );
    toolBar->addAction( showScriptRunnerAction );
    toolBar->addAction( showScenarioRunnerAction );
    toolBar->addAction( showLabQueueAction );
    toolBar->addAction( showRegexLabAction );
    toolBar->addAction( showValueCountsAction );
    toolBar->addAction( showScratchPadAction );
    LOG_DEBUG << "Main toolbar includes responses, script runner, scenario runner and lab queue";

    showInfoLabels( false );
}

void MainWindow::createTrayIcon()
{
    trayIcon_ = new QSystemTrayIcon( this );

    QMenu* trayMenu = new QMenu( this );
    QAction* openWindowAction = new QAction( tr( "Open window" ), this );
    QAction* quitAction = new QAction( tr( "Quit" ), this );

    trayMenu->addAction( openWindowAction );
    trayMenu->addAction( quitAction );

    connect( openWindowAction, &QAction::triggered, this, &QMainWindow::show );
    connect( quitAction, &QAction::triggered, [ this ] {
        this->isCloseFromTray_ = true;
        this->close();
    } );

    trayIcon_->setIcon( mainIcon_ );
    trayIcon_->setToolTip( tr( klogg::mainwindow::trayicon::trayiconTip ) );
    trayIcon_->setContextMenu( trayMenu );

    connect( trayIcon_, &QSystemTrayIcon::activated,
             [ this ]( QSystemTrayIcon::ActivationReason reason ) {
                 switch ( reason ) {
                 case QSystemTrayIcon::Trigger:
                     if ( !this->isVisible() ) {
                         this->show();
                     }
                     else {
                         this->hide();
                     }
                     break;
                 default:
                     break;
                 }
             } );

    if ( Configuration::get().minimizeToTray() ) {
        trayIcon_->show();
    }
}
//
// Q_SLOTS:
//

// Opens the file selection dialog to select a new log file
void MainWindow::open()
{
    QString defaultDir = ".";

    // Default to the path of the current file if there is one
    if ( auto current = currentCrawlerWidget() ) {
        QString current_file = session_.getFilename( current );
        QFileInfo fileInfo = QFileInfo( current_file );
        defaultDir = fileInfo.path();
    }

    const auto selectedFiles = QFileDialog::getOpenFileUrls(
        this, tr( "Open file" ), QUrl::fromLocalFile( defaultDir ), tr( "All files (*)" ) );

    std::vector<QUrl> localFiles;
    std::vector<QUrl> remoteFiles;

    std::partition_copy( selectedFiles.cbegin(), selectedFiles.cend(),
                         std::back_inserter( localFiles ), std::back_inserter( remoteFiles ),
                         []( const QUrl& url ) { return url.isLocalFile(); } );

    for ( const auto& localFile : localFiles ) {
        loadFile( localFile.toLocalFile() );
    }

    for ( const auto& remoteFile : remoteFiles ) {
        openRemoteFile( remoteFile );
    }
}

void MainWindow::openComPort()
{
    OpenComPortDialog dialog( this );
    if ( dialog.exec() != QDialog::Accepted ) {
        return;
    }

    auto settings = dialog.settings();
    if ( settings.portName.isEmpty() || settings.filePath.isEmpty() ) {
        return;
    }

    if ( !startComCaptureSession( settings, ComCaptureStartOptions::interactive() ) ) {
        return;
    }

    if ( !loadFile( settings.filePath, true ) ) {
        if ( auto* session = paneArea_->streamSessionForPath( settings.filePath ) ) {
            session->closeConnection();
        }
        QMessageBox::warning( this, tr( "Open COM Port" ),
                              tr( "Failed to open capture file in CILogg." ) );
        return;
    }

    updateActionsSendState();
}

bool MainWindow::startComCaptureSession( SerialCaptureSettings& settings,
                                         MainWindow::ComCaptureStartOptions options,
                                         QString* errorMessage )
{
    const auto showWarning = [ this, &options, errorMessage ]( const QString& message ) {
        if ( errorMessage != nullptr ) {
            *errorMessage = message;
        }
        if ( !options.showErrors ) {
            return;
        }
        const auto icon = options.restoreMode ? QMessageBox::Information : QMessageBox::Warning;
        showComPortMessage( this, icon, tr( "Open COM Port" ), message, options.nonBlockingErrors );
    };

    const auto showInformation = [ this, &options, errorMessage ]( const QString& message ) {
        if ( errorMessage != nullptr ) {
            *errorMessage = message;
        }
        if ( !options.showErrors ) {
            return;
        }
        showComPortMessage( this, QMessageBox::Information, tr( "Open COM Port" ), message,
                            options.nonBlockingErrors );
    };

    if ( settings.portName.isEmpty() || settings.filePath.isEmpty() ) {
        return false;
    }

    const QFileInfo info( settings.filePath );
    const auto absolutePath = info.absoluteFilePath();
    if ( absolutePath.isEmpty() ) {
        showWarning( tr( "Invalid capture file path." ) );
        return false;
    }

    const QDir dir( info.absolutePath() );
    if ( !dir.exists() ) {
        showWarning( tr( "Capture directory does not exist." ) );
        return false;
    }

    settings.filePath = absolutePath;

    const auto availablePorts = QSerialPortInfo::availablePorts();
    const bool portExists = std::any_of(
        availablePorts.cbegin(), availablePorts.cend(),
        [ &settings ]( const QSerialPortInfo& portInfo ) {
            return portInfo.portName().compare( settings.portName, Qt::CaseInsensitive ) == 0
                   || portInfo.systemLocation().compare( settings.portName, Qt::CaseInsensitive )
                          == 0;
        } );
    if ( !portExists && !options.restoreMode ) {
        showWarning( tr( "COM port %1 was not found. The capture file remains open, but the COM "
                         "connection was not restored." )
                         .arg( settings.portName ) );
        return false;
    }
    if ( !portExists ) {
        LOG_WARNING << "Restoring unavailable COM port " << settings.portName.toStdString()
                    << " as a retryable capture session for " << settings.filePath.toStdString();
    }

    QString captureFileError;
    if ( !ensureComCaptureFileWritable( settings.filePath, &captureFileError ) ) {
        showWarning( tr( "Failed to open capture file: %1" ).arg( captureFileError ) );
        return false;
    }

    const auto filePath = settings.filePath;
    if ( auto existingSession = paneArea_->streamSessionForPath( filePath ) ) {
        if ( existingSession->isConnectionOpen() || existingSession->hasActiveWorker() ) {
            existingSession->closeConnection();
            showInformation(
                tr( "The existing capture is still closing. Please try again in a moment." ) );
            return false;
        }
        if ( actionsStreamSession_ == existingSession ) {
            setActionsDestination( nullptr );
        }
        paneArea_->clearStreamSessionForPath( filePath );
        updateTerminalPresentationsForPath( filePath );
    }

    auto session = std::make_shared<StreamSession>( settings );
    QPointer<StreamSession> safeSession = session.get();
    connect( session.get(), &StreamSession::actionsEnabledChanged, this,
             [ this ]( bool ) { updateActionsSendState(); } );
    connect( session.get(), &StreamSession::connectionOpened, this, [ this, session ] {
        const auto currentFilePath = session->filePath();
        paneArea_->setStreamSessionForPath( currentFilePath, session );
        publishScriptLifecycleEvent( currentFilePath, QStringLiteral( "comm_start" ) );
        updateActionsSendState();
    } );
    connect( session.get(), &StreamSession::connectionClosed, this, [ this, session, safeSession ] {
        const auto currentFilePath = session->filePath();
        bool tabStillOpen = false;
        for ( int index = 0; index < paneArea_->count(); ++index ) {
            auto* widget = qobject_cast<CrawlerWidget*>( paneArea_->widget( index ) );
            if ( widget != nullptr && session_.getFilename( widget ) == currentFilePath ) {
                tabStillOpen = true;
                break;
            }
        }

        if ( tabStillOpen && session->isPaused() ) {
            paneArea_->setStreamSessionForPath( currentFilePath, session );
        }
        else {
            paneArea_->clearStreamSessionForPath( currentFilePath );
            updateTerminalPresentationsForPath( currentFilePath );
        }
        if ( actionsStreamSession_ == safeSession && !session->isPaused() ) {
            setActionsDestination( nullptr );
        }
        publishScriptLifecycleEvent( currentFilePath, QStringLiteral( "comm_stop" ) );
        updateActionsSendState();
    } );
    connect(
        session.get(), &StreamSession::errorOccurred, this,
        [ this, filePath, safeSession, settings, options ]( const QString& message ) {
            const auto currentFilePath = safeSession ? safeSession->filePath() : filePath;
            if ( options.showErrors ) {
                const auto text = tr( "COM port %1 is unavailable for %2.\n"
                                      "The capture file remains open. Use Play to retry.\n\n%3" )
                                      .arg( settings.portName, currentFilePath, message );
                const auto icon = options.restoreMode ? QMessageBox::Information
                                                     : QMessageBox::Warning;
                showComPortMessage( this, icon, tr( "COM connection unavailable" ), text,
                                    options.nonBlockingErrors );
            }
            else {
                LOG_WARNING << "Capture stopped for " << currentFilePath.toStdString() << ": "
                            << message.toStdString();
            }
        } );
    connect( session.get(), &StreamSession::dataObserved, this,
             [ this, safeSession ]( const QByteArray& payloadBytes ) {
                 if ( safeSession ) {
                     publishScriptReceiveEvent( safeSession->filePath(), payloadBytes );
                 }
             } );
    // Reload the tab as soon as the capture file grows: a native change notification for a file
    // that stays open for writing can arrive seconds later (or with the next write) on Windows.
    connect( session.get(), &StreamSession::captureFileUpdated, this,
             []( const QString& capturePath ) {
                 FileWatcher::getFileWatcher().fileChangedOnDisk( capturePath );
             } );
    connect( session.get(), &StreamSession::dataTransmitted, this,
             [ this, safeSession ]( const QByteArray& payloadBytes ) {
                 if ( safeSession ) {
                     publishScriptTxEvent( safeSession->filePath(), payloadBytes );
                 }
             } );
    connect( session.get(), &StreamSession::actionSent, this,
             [ this, safeSession ]( int actionId, const QString& actionName, int stepIndex,
                                    const QByteArray& payloadBytes ) {
                 if ( safeSession ) {
                     publishScriptActionSendEvent( safeSession->filePath(), actionId, actionName,
                                                   stepIndex, payloadBytes );
                 }
             } );
    connect( session.get(), &StreamSession::responseMatched, this,
             [ this, safeSession ]( int responseId, const QString& responseName, int counter,
                                    const QByteArray& lineBytes, const QString& matchedText ) {
                 if ( safeSession ) {
                     publishScriptResponseEvent( safeSession->filePath(), responseId, responseName,
                                                 counter, lineBytes, matchedText );
                 }
             } );
    session->start();
    paneArea_->setStreamSessionForPath( settings.filePath, session );

    LOG_DEBUG << "Attached independent Actions tab: port=" << settings.portName
              << " enabled=" << session->actionsEnabled();

    updateActionsSendState();
    refreshScriptStatusIndicators();
    return true;
}

CommanderResult MainWindow::openRemoteFile( const QUrl& url, bool interactiveErrors,
                                            const QString& normalizedSourceUrl )
{
    Downloader downloader;

    QProgressDialog progressDialog;
    progressDialog.setLabelText( tr( "Downloading %1" ).arg( url.toString() ) );

    connect( &downloader, &Downloader::downloadProgress,
             [ &progressDialog ]( qint64 bytesReceived, qint64 bytesTotal ) {
                 const auto progress = calculateProgress( bytesReceived, bytesTotal );
                 progressDialog.setRange( 0, 100 );
                 progressDialog.setValue( progress );
             } );

    connect( &downloader, &Downloader::finished,
             [ &progressDialog ]( bool isOk ) { progressDialog.done( isOk ? 0 : 1 ); } );

    auto tempFile = new QTemporaryFile( tempDir_.filePath( url.fileName() ), this );
    if ( tempFile->open() ) {
        downloader.download( url, tempFile );
        if ( !progressDialog.exec() ) {
            if ( loadFile( tempFile->fileName() ) ) {
                if ( !normalizedSourceUrl.isEmpty() ) {
                    registerRemoteFileSource( tempFile->fileName(), normalizedSourceUrl );
                }
                return commanderSuccess();
            }

            const auto message
                = tr( "Failed to open downloaded file %1." ).arg( tempFile->fileName() );
            if ( interactiveErrors ) {
                QMessageBox::critical( this, tr( "CILogg - File download" ), message );
            }
            return commanderFailure( CommanderResultCode::ExecutionFailed, message );
        }
        else if ( interactiveErrors ) {
            QMessageBox::critical( this, tr( "CILogg - File download" ), downloader.lastError() );
        }
        return commanderFailure( CommanderResultCode::ExecutionFailed, downloader.lastError() );
    }
    else if ( interactiveErrors ) {
        QMessageBox::critical( this, tr( "CILogg - File download" ),
                               tr( "Failed to create temp file" ) );
    }
    return commanderFailure( CommanderResultCode::ExecutionFailed,
                             tr( "Failed to create temp file." ) );
}

void MainWindow::switchToOpenedFile( QAction* action )
{
    if ( !action ) {
        return;
    }

    loadFile( action->data().toString() );
}

void MainWindow::openFileFromRecent( QAction* action )
{
    if ( !action ) {
        return;
    }

    const auto filename = action->data().toString();
    if ( QFileInfo{ filename }.isReadable() ) {
        loadFile( filename );
    }
    else {
        const auto userAction = QMessageBox::question(
            this, tr( "CILogg - remove from recent" ),
            tr( "Could not read file %1. Remove it from recent files?" ).arg( filename ),
            QMessageBox::Yes | QMessageBox::No, QMessageBox::No );

        if ( userAction == QMessageBox::Yes ) {
            removeFromRecent( filename );
        }
    }
}

void MainWindow::openFileFromFavorites( QAction* action )
{
    if ( !action ) {
        return;
    }

    const auto filename = action->data().toString();
    if ( QFileInfo{ filename }.isReadable() ) {
        loadFile( filename );
    }
    else {
        const auto userAction = QMessageBox::question(
            this, tr( "CILogg - remove from favorites" ),
            tr( "Could not read file %1. Remove it from favorites?" ).arg( filename ),
            QMessageBox::Yes | QMessageBox::No, QMessageBox::No );

        if ( userAction == QMessageBox::Yes ) {
            removeFromFavorites( filename );
        }
    }
}

// Close current tab
void MainWindow::closeTab( ActionInitiator initiator )
{
    int currentIndex = paneArea_->currentIndex();

    if ( currentIndex >= 0 ) {
        closeTab( currentIndex, initiator );
    }
    else if ( paneArea_->paneCount() > 1 ) {
        // The active pane is empty: close it instead of the window.
        closePane( paneArea_->activePane(), PaneTabsOnClose::Close );
    }
    else {
        this->close();
    }
}

// Close all tabs
void MainWindow::closeAll( ActionInitiator initiator )
{
    while ( paneArea_->count() ) {
        closeTab( 0, initiator );
    }
}

// Select all the text in the currently selected view
void MainWindow::selectAll()
{
    if ( infoLine->hasFocus() ) {
        infoLine->setSelection( 0, klogg::isize( infoLine->text() ) );
    }
    else if ( auto current = currentCrawlerWidget(); current != nullptr ) {
        current->selectAll();
    }
}

// Copy the currently selected line into the clipboard
void MainWindow::copy()
{
    try {
        if ( infoLine->hasFocus() && infoLine->hasSelectedText() ) {
            sendTextToClipboard( infoLine->selectedText() );
            return;
        }

        if ( auto current = currentCrawlerWidget(); current != nullptr ) {
            auto text = current->getSelectedText();
            text.replace( QChar::Null, QChar::Space );

            sendTextToClipboard( text, true );
        }
    } catch ( std::exception& err ) {
        LOG_ERROR << "failed to copy data to clipboard " << err.what();
    }
}

// Display the QuickFind bar
void MainWindow::find()
{
    displayQuickFindBar( QuickFindMux::Forward );
}

void MainWindow::clearLog()
{
    const auto current_file = session_.getFilename( currentCrawlerWidget() );
    if ( QMessageBox::warning(
             this, tr( "CILogg - clear file" ),
             tr( "Clear file %1? File content will be removed from disk, this is irreversible" )
                 .arg( current_file ) )
         == QMessageBox::Yes ) {
        QFile::resize( current_file, 0 );
    }
}

void MainWindow::copyFullPath()
{
    const auto current_file = session_.getFilename( currentCrawlerWidget() );
    sendTextToClipboard( QDir::toNativeSeparators( current_file ) );
}

void MainWindow::openContainingFolder()
{
    showPathInFileExplorer( session_.getFilename( currentCrawlerWidget() ) );
}

void MainWindow::openInEditor()
{
    openFileInDefaultApplication( session_.getFilename( currentCrawlerWidget() ) );
}

void MainWindow::tryOpenClipboard( int tryTimes )
{
    auto clipboard = QGuiApplication::clipboard();
    auto text = clipboard->text();

    if ( text.isEmpty() && tryTimes > 0 ) {
        QTimer::singleShot( 50, [ tryTimes, this ]() { tryOpenClipboard( tryTimes - 1 ); } );
    }
    else {
        auto tempFile = new QTemporaryFile( tempDir_.filePath( "cilogg_clipboard" ), this );
        if ( tempFile->open() ) {
            tempFile->write( text.toUtf8() );
            tempFile->flush();

            loadFile( tempFile->fileName() );
        }
    }
}

void MainWindow::openClipboard()
{
    tryOpenClipboard( ClipboardMaxTry );
}

void MainWindow::openUrl()
{
    bool ok;
    const auto urlInClipboard = QUrl::fromUserInput( QApplication::clipboard()->text() );
    const auto selectedUrl = urlInClipboard.isValid() ? urlInClipboard.toString() : QString{};

    QString url
        = QInputDialog::getText( this, tr( "Open URL as log file" ), tr( "URL to download:" ),
                                 QLineEdit::Normal, selectedUrl, &ok );
    if ( ok && !url.isEmpty() ) {
        openRemoteFile( url, true, normalizeCommanderUrl( url ) );
    }
}

// Opens the 'Highlighters' dialog box
void MainWindow::editHighlighters()
{
    HighlightersDialog dialog( this );
    connect( &dialog, &HighlightersDialog::configurationsExported, this,
             [ this ]( const QStringList& paths ) {
                 for ( const auto& path : paths ) {
                     registeredExports_.insert( QFileInfo( path ).absoluteFilePath(),
                                                tr( "Export highlights" ) );
                     LOG_DEBUG << "Registered highlight editor export: " << path;
                 }
             } );
    // Pack highlighter sets are edited in place in the set editor (E16c2, #257), and the packs
    // managed, through the plugin controller (design 4.5).
    if ( pluginController_ ) {
        dialog.setPackItemEditor(
            [ this ]( QWidget* parent, const QString& packId, const QString& path ) {
                if ( pluginController_ ) {
                    pluginController_->editPackHighlighterSet( parent, packId, path );
                }
            } );
        dialog.setPacksOpener( [ this, &dialog ] {
            if ( pluginController_ ) {
                pluginController_->openPacks( &dialog );
            }
        } );
        dialog.setPackExporter( [ this, &dialog ] {
            if ( pluginController_ ) {
                pluginController_->exportAsPack( &dialog, QStringLiteral( "highlights" ) );
            }
        } );
    }
    signalMux_.connect( &dialog, SIGNAL( optionsChanged() ), SLOT( applyConfiguration() ) );

    connect( &dialog, &HighlightersDialog::optionsChanged,
             [ this ]() { updateHighlightersMenu(); } );

    dialog.exec();
    signalMux_.disconnect( &dialog, SIGNAL( optionsChanged() ), SLOT( applyConfiguration() ) );
}

// Opens dialog to configure predefined filters
void MainWindow::editPredefinedFilters( const QString& newFilter )
{
    PredefinedFiltersDialog dialog( newFilter, this );
    // Pack filters are edited in place, and the packs managed, through the plugin controller
    // (E16c, design 4.5).
    if ( pluginController_ ) {
        dialog.setPackItemEditor(
            [ this ]( QWidget* parent, const QString& packId, const QString& path ) {
                if ( pluginController_ ) {
                    pluginController_->editPackItem( parent, packId, path );
                }
            } );
        dialog.setPacksOpener( [ this, &dialog ] {
            if ( pluginController_ ) {
                pluginController_->openPacks( &dialog );
            }
        } );
        dialog.setPackExporter( [ this, &dialog ] {
            if ( pluginController_ ) {
                pluginController_->exportAsPack( &dialog, QStringLiteral( "filters" ) );
            }
        } );
    }

    signalMux_.connect( &dialog, SIGNAL( optionsChanged() ), SLOT( applyConfiguration() ) );

    dialog.exec();
    signalMux_.disconnect( &dialog, SIGNAL( optionsChanged() ), SLOT( applyConfiguration() ) );
}

void MainWindow::openImportPreviewsDialog()
{
    ImportPreviewsDialog dialog( this );
    // Pack previews are edited in place through the plugin controller (design 4.6).
    if ( pluginController_ ) {
        dialog.setPackItemEditor(
            [ this ]( QWidget* parent, const QString& packId, const QString& path ) {
                if ( pluginController_ ) {
                    pluginController_->editPackItem( parent, packId, path );
                }
            } );
        dialog.setPackExporter( [ this, &dialog ] {
            if ( pluginController_ ) {
                pluginController_->exportAsPack( &dialog, QStringLiteral( "previews" ) );
            }
        } );
    }
    dialog.exec();
}

void MainWindow::openImportActionsDialog()
{
    ImportActionsDialog dialog( this );
    dialog.exec();
}

// Opens the 'Options' modal dialog box
void MainWindow::options()
{
    OptionsDialog dialog( this );
    signalMux_.connect( &dialog, SIGNAL( optionsChanged() ), SLOT( applyConfiguration() ) );

    connect( &dialog, &OptionsDialog::optionsChanged, [ this ]() {
        const auto& config = Configuration::get();
        logging::enableFileLogging( config.enableLogging(),
                                    static_cast<logging::LogLevel>( config.loggingLevel() ) );

        newWindowAction->setVisible( config.allowMultipleWindows() );
        followAction->setEnabled( config.anyFileWatchEnabled() );

        updateShortcuts();
        updateRecentFileActions();
    } );
    dialog.exec();

    signalMux_.disconnect( &dialog, SIGNAL( optionsChanged() ), SLOT( applyConfiguration() ) );
}

void MainWindow::about()
{
    QMessageBox::about(
        this, tr( "About CILogg" ),
        tr( "<h2>CILogg %1</h2>"
            "<p>A fast, advanced log explorer.</p>"
            "<p>Built %2 from %3</p>"
            "<p><a "
            "href=\"https://github.com/dm17ryk/klogg\">https://github.com/dm17ryk/klogg</a></p>"
            "<p>Originally forked from glogg.</p>"
            "<p>Using icons from <a href=\"https://icons8.com\">icons8.com</a> project</p>"
            "<p>Maintained by <a href=\"https://github.com/dm17ryk\">Dmitry Kokotov</a> and "
            "contributors.</p>"
            "<p>Copyright &copy; 2026 Nicolas Bonnefon, Anton Filimonov, Dmitry Kokotov and other "
            "contributors</p>"
            "<p>You may modify and redistribute the program under the terms of the GPL (version 3 "
            "or later).</p>" )
            .arg( kloggVersion(), kloggBuildDate(), kloggCommit() ) );
}

void MainWindow::aboutQt()
{
    QMessageBox::aboutQt( this, tr( "About Qt" ) );
}

void MainWindow::documentation()
{
    showDocumentation( {} );
}

void MainWindow::showDocumentation( const QString& anchor )
{
    QFile doc( ":/documentation.html" );
    if ( doc.open( QIODevice::ReadOnly | QIODevice::Text ) ) {
        const auto text = QString::fromUtf8( doc.readAll() );
        QTextBrowser* tb = new QTextBrowser();
        tb->setObjectName( QStringLiteral( "documentationBrowser" ) );
        tb->setProperty( "documentationAnchor", anchor );
        tb->setOpenExternalLinks( true );
        tb->setHtml( text );
        tb->setWindowFlags( Qt::Window );
        tb->setAttribute( Qt::WA_DeleteOnClose );
        tb->setWindowTitle( tr( "CILogg documentation" ) );
        tb->resize( this->width() / 2, this->height() );
        tb->show();
        if ( !anchor.isEmpty() ) {
            // The document is laid out once the window is shown; scroll then as well.
            tb->scrollToAnchor( anchor );
            QTimer::singleShot( 0, tb, [ tb, anchor ] { tb->scrollToAnchor( anchor ); } );
        }
    }
    else {
        LOG_ERROR << "Can't open documentation resource";
    }
}

void MainWindow::showScratchPad()
{
    auto state = scratchPad_.windowState();
    state.setFlag( Qt::WindowMinimized, false );
    scratchPad_.setWindowState( state );

    scratchPad_.show();
    scratchPad_.activateWindow();
}

void MainWindow::showPreviewer()
{
    auto state = previewWindow_.windowState();
    state.setFlag( Qt::WindowMinimized, false );
    previewWindow_.setWindowState( state );

    previewWindow_.show();
    previewWindow_.activateWindow();
}

void MainWindow::showActionsResponses()
{
    auto state = actionsResponsesWindow_.windowState();
    state.setFlag( Qt::WindowMinimized, false );
    actionsResponsesWindow_.setWindowState( state );

    updateActionsSendState();
    actionsResponsesWindow_.show();
    actionsResponsesWindow_.activateWindow();
}

void MainWindow::showResponses()
{
    auto state = responsesWindow_.windowState();
    state.setFlag( Qt::WindowMinimized, false );
    responsesWindow_.setWindowState( state );
    responsesWindow_.show();
    responsesWindow_.activateWindow();
}

void MainWindow::showScriptRunner()
{
    if ( applicationHasMethod( "showScriptRunnerWindow()" )
         || applicationHasMethod( "showScriptRunnerWindow(QString)" ) ) {
        QMetaObject::invokeMethod( qApp, "showScriptRunnerWindow", Qt::DirectConnection );
    }
}

void MainWindow::showScenarioRunner()
{
    if ( applicationHasMethod( "showScenarioRunnerWindow()" ) ) {
        QMetaObject::invokeMethod( qApp, "showScenarioRunnerWindow", Qt::DirectConnection );
    }
}

void MainWindow::showLabQueue()
{
    if ( applicationHasMethod( "showLabQueueWindow()" ) ) {
        QMetaObject::invokeMethod( qApp, "showLabQueueWindow", Qt::DirectConnection );
    }
}

void MainWindow::sendToScratchpad( QString newData )
{
    scratchPad_.addData( newData );
    showScratchPad();
}

void MainWindow::replaceDataInScratchpad( QString newData )
{
    scratchPad_.replaceData( newData );
    showScratchPad();
}

void MainWindow::sendToPreview( QString rawLine, QString previewNameOrAuto )
{
    if ( rawLine.isEmpty() ) {
        return;
    }
    previewWindow_.openMessageTab( rawLine, previewNameOrAuto );
    showPreviewer();
}

void MainWindow::sendPreparedToPreview( PreparedPreview prepared, QString previewNameOrAuto )
{
    LOG_DEBUG << "Manual preview selected source=" << prepared.snapshot.sourceId
              << " assembly=" << prepared.assembly.value( "state" ).toString();
    previewWindow_.openPreparedMessageTab( prepared, previewNameOrAuto );
    showPreviewer();
}

void MainWindow::showPreviewDecoderSettings()
{
    if ( !previewDecoderSettingsDialog_ )
        previewDecoderSettingsDialog_ = new PreviewDecoderSettingsDialog( this );
    else if ( !previewDecoderSettingsDialog_->isVisible() )
        previewDecoderSettingsDialog_->reload();
    previewDecoderSettingsDialog_->show();
    previewDecoderSettingsDialog_->raise();
    previewDecoderSettingsDialog_->activateWindow();
    LOG_DEBUG << "Preview decoder settings shown";
}

void MainWindow::sendActionById( int actionId )
{
    const auto* action = ActionsManager::instance().findActionById( actionId );
    if ( !action ) {
        QMessageBox::warning( this, tr( "Send action" ), tr( "Unknown action id." ) );
        return;
    }

    // Both the destination and definition must survive a modal parameter editor safely.
    const ActionDefinition actionSnapshot = *action;
    updateActionsSendState();
    QPointer<StreamSession> streamSession = actionsStreamSession_;
    if ( !isAvailableActionsDestination( streamSession ) ) {
        LOG_DEBUG << "Manual action rejected: no connected Actions tab";
        QMessageBox::warning( this, tr( "Send action" ), tr( "No connected Actions tab." ) );
        return;
    }
    const auto generation = streamSession->actionsGeneration();
    const auto destinationRevision = actionsDestinationRevision_;

    QVariantMap parameters;
    if ( !actionSnapshot.parameters.fields.isEmpty() ) {
        LOG_DEBUG << "Opening parameter dialog for action id=" << actionSnapshot.id
                  << ", field_count=" << actionSnapshot.parameters.fields.size();
        ActionParametersDialog dialog( actionSnapshot, this );
        if ( dialog.exec() != QDialog::Accepted ) {
            LOG_DEBUG << "Action id=" << actionSnapshot.id << " cancelled in parameter dialog";
            return;
        }
        parameters = dialog.values();
    }
    else {
        LOG_DEBUG << "Action id=" << actionSnapshot.id << " has no typed fields; sending directly";
    }

    if ( actionsDestinationRevision_ != destinationRevision
         || streamSession != actionsStreamSession_ || !isAvailableActionsDestination( streamSession )
         || streamSession->actionsGeneration() != generation ) {
        LOG_DEBUG << "Manual action cancelled: captured Actions destination changed while editing"
                  << " captured_revision=" << destinationRevision
                  << " current_revision=" << actionsDestinationRevision_;
        QMessageBox::warning(
            this, tr( "Send action" ),
            tr( "The selected Actions tab changed or disconnected. Retry the action." ) );
        return;
    }

    QString errorMessage;
    if ( !sendActionDefinition( streamSession, actionSnapshot, ActionSendOrigin::Manual, parameters,
                                -1, &errorMessage ) ) {
        QMessageBox::warning( this, tr( "Send action" ),
                              errorMessage.isEmpty() ? tr( "Failed to send action." )
                                                     : errorMessage );
        return;
    }
    rememberActionsTab( streamSession );
    updateActionsSendState();
}

void MainWindow::sendActionByIdWithParameters( int actionId, const QVariantMap& parameters )
{
    const auto* action = ActionsManager::instance().findActionById( actionId );
    if ( !action ) {
        QMessageBox::warning( this, tr( "Send action" ), tr( "Unknown action id." ) );
        return;
    }

    const ActionDefinition actionSnapshot = *action;
    updateActionsSendState();
    QPointer<StreamSession> streamSession = actionsStreamSession_;
    if ( !isAvailableActionsDestination( streamSession ) ) {
        LOG_DEBUG << "Inline manual action rejected: no connected Actions tab";
        QMessageBox::warning( this, tr( "Send action" ), tr( "No connected Actions tab." ) );
        return;
    }

    LOG_DEBUG << "Sending action id=" << actionSnapshot.id
              << " with inline parameters, parameter_count=" << parameters.size();
    QString errorMessage;
    if ( !sendActionDefinition( streamSession, actionSnapshot, ActionSendOrigin::Manual, parameters,
                                -1, &errorMessage ) ) {
        QMessageBox::warning( this, tr( "Send action" ),
                              errorMessage.isEmpty() ? tr( "Failed to send action." )
                                                     : errorMessage );
        return;
    }
    rememberActionsTab( streamSession );
    updateActionsSendState();
}

void MainWindow::encodingChanged( QAction* action )
{
    const auto mibData = action->data();
    std::optional<int> mib;
    if ( mibData.isValid() ) {
        mib = mibData.toInt();
    }

    LOG_DEBUG << "encodingChanged, encoding " << mib.value_or( 0 );
    if ( auto crawler = currentCrawlerWidget() ) {
        crawler->setEncoding( mib );
        updateInfoLine();
    }
}

void MainWindow::toggleOverviewVisibility( bool isVisible )
{
    auto& config = Configuration::get();
    config.setOverviewVisible( isVisible );
    config.save();
    Q_EMIT optionsChanged();
}

void MainWindow::toggleMainLineNumbersVisibility( bool isVisible )
{
    auto& config = Configuration::get();

    config.setMainLineNumbersVisible( isVisible );
    config.save();
    Q_EMIT optionsChanged();
}

void MainWindow::toggleFilteredLineNumbersVisibility( bool isVisible )
{
    auto& config = Configuration::get();

    config.setFilteredLineNumbersVisible( isVisible );
    config.save();
    Q_EMIT optionsChanged();
}

void MainWindow::changeFollowMode( bool follow )
{
    auto& config = Configuration::get();
    if ( follow && !( config.nativeFileWatchEnabled() || config.pollingEnabled() ) ) {
        LOG_WARNING << "File watch disabled in settings";
    }

    followAction->setChecked( follow );
}

void MainWindow::lineNumberHandler( LineNumber startLine, LinesCount nLines, LineColumn startCol,
                                    LineLength nSymbols )
{
    // The line number received is the internal (starts at 0)
    uint64_t fileSize{};
    uint64_t fileNbLine{};
    QDateTime lastModified;

    session_.getFileInfo( currentCrawlerWidget(), &fileSize, &fileNbLine, &lastModified );

    if ( fileNbLine != 0 ) {
        if ( nSymbols.get() == 0 ) {
            if ( nLines > 1_lcount ) {
                lineNbField->setText( tr( "Ln:%1/%2 Sel:%3 lines" )
                                          .arg( startLine.get() + 1 )
                                          .arg( fileNbLine )
                                          .arg( nLines.get() ) );
            }
            else {
                lineNbField->setText( tr( "Ln:%1/%2" ).arg( startLine.get() + 1 ).arg( fileNbLine ) );
            }
        }
        else {
            if ( nLines.get() == 1 ) {
                // portion selection on one line
                lineNbField->setText( tr( "Ln:%1/%2 Col:%3 Sel:%4|%5" )
                                          .arg( startLine.get() + 1 )
                                          .arg( fileNbLine )
                                          .arg( startCol.get() )
                                          .arg( nSymbols.get() )
                                          .arg( nLines.get() ) );
            }
            else {
                // multiple lines selection
                lineNbField->setText( tr( "Ln:%1/%2 Sel:%4|%5" )
                                          .arg( startLine.get() + 1 )
                                          .arg( fileNbLine )
                                          .arg( nSymbols.get() )
                                          .arg( nLines.get() ) );
            }
        }
    }
    else {
        lineNbField->clear();
    }
}

void MainWindow::newPredefinedFilterHandler( QString newFilter )
{
    editPredefinedFilters( newFilter );
}

void MainWindow::updateLoadingProgress( int progress )
{
    LOG_DEBUG << "Loading progress: " << progress;

    QString current_file
        = QDir::toNativeSeparators( session_.getFilename( currentCrawlerWidget() ) );

    // We ignore 0% and 100% to avoid a flash when the file (or update)
    // is very short.
    if ( progress > 0 && progress < 100 ) {
        infoLine->setText( current_file + tr( " - Indexing lines... (%1 %)" ).arg( progress ) );
        infoLine->displayGauge( progress );

        showInfoLabels( false );

        stopAction->setEnabled( true );
        reloadAction->setEnabled( false );
    }
}

void MainWindow::handleLoadingFinished( LoadingStatus status )
{
    LOG_DEBUG << "handleLoadingFinished success=" << ( status == LoadingStatus::Successful );

    // No file is loading
    loadingFileName.clear();

    if ( status == LoadingStatus::Successful ) {
        updateInfoLine();

        infoLine->hideGauge();
        showInfoLabels( true );
        stopAction->setEnabled( false );
        reloadAction->setEnabled( true );

        lineNumberHandler( 0_lnum, LinesCount( 0 ), LineColumn( 0 ), LineLength( 0 ) );

        // Now everything is ready, we can finally show the file!
        if ( auto* crawler = currentCrawlerWidget() ) {
            crawler->show();
        }
    }
    else {
        if ( status == LoadingStatus::NoMemory ) {
            QMessageBox alertBox;
            alertBox.setText( tr( "Not enough memory." ) );
            alertBox.setInformativeText(
                tr( "The system does not have enough memory to hold the index for this file. The "
                    "file will now be closed." ) );
            alertBox.setIcon( QMessageBox::Critical );
            alertBox.exec();
        }

        if ( paneArea_->currentIndex() >= 0 ) {
            closeTab( paneArea_->currentIndex(), ActionInitiator::App );
        }
    }

    // paneArea_->setEnabled( true );
}

void MainWindow::handleFilteredViewChanged()
{
    int currentIndex = paneArea_->currentIndex();
    if ( currentIndex >= 0 ) {
        auto* crawler_widget = static_cast<CrawlerWidget*>( paneArea_->widget( currentIndex ) );
        quickFindMux_.registerSelector( crawler_widget );
    }
}

void MainWindow::closeTab( int index, ActionInitiator initiator )
{
    auto widget = qobject_cast<CrawlerWidget*>( paneArea_->widget( index ) );

    assert( widget );

    const auto fileName = session_.getFilename( widget );
    responseOutputViews().closed( fileName );
    publishScriptLifecycleEvent( fileName, QStringLiteral( "tab_close" ) );
    if ( pluginController_ ) { pluginController_->closeFile( fileName ); }
    const auto tabId = paneArea_->tabIdAt( index );
    remoteFileSources_.erase( fileName );
    if ( auto session = paneArea_->streamSessionForPath( fileName ) ) {
        if ( session->isConnectionOpen() ) {
            session->closeConnection();
        }
        else {
            if ( actionsStreamSession_ == session ) {
                setActionsDestination( nullptr );
            }
            paneArea_->clearStreamSessionForPath( fileName );
        }
    }

    widget->stopLoading();
    if ( !tabId.isEmpty() ) {
        if ( applicationHasMethod( "forgetScriptTab(QString)" ) ) {
            QMetaObject::invokeMethod( qApp, "forgetScriptTab", Qt::DirectConnection,
                                       Q_ARG( QString, tabId ) );
        }
    }
    paneArea_->removeCrawler( index );

    if ( initiator == ActionInitiator::User ) {
        addRecentFile( session_.getFilename( widget ) );
    }

    session_.close( widget );

    updateOpenedFilesMenu();
    updateActionsSendState();
    refreshScriptStatusIndicators();

    widget->deleteLater();
}

void MainWindow::startNewStreamFileForTab( int tab )
{
    auto* crawler = qobject_cast<CrawlerWidget*>( paneArea_->widget( tab ) );
    const auto result = startNewStreamFileForCrawler( crawler );
    if ( result.ok() ) {
        return;
    }

    LOG_DEBUG << "Start new COM file from GUI failed: " << result.message.toStdString();
    showComPortMessage( this, QMessageBox::Warning, tr( "Start New COM File" ), result.message,
                        false );
}

CommanderResult MainWindow::startNewStreamFileForCrawler( CrawlerWidget* crawler )
{
    LOG_DEBUG << "Starting new COM stream file";
    if ( crawler == nullptr ) {
        LOG_DEBUG << "Start new COM stream file failed: target crawler is null";
        return commanderFailure( CommanderResultCode::NotFound,
                                 tr( "Requested live communication tab was not found." ) );
    }

    const auto oldFilePath = session_.getFilename( crawler );
    auto* streamSession = paneArea_->streamSessionForPath( oldFilePath );
    if ( streamSession == nullptr || !streamSession->isConnectionOpen() ) {
        LOG_DEBUG << "Start new COM stream file failed: no active stream for "
                  << oldFilePath.toStdString();
        return commanderFailure( CommanderResultCode::NotFound,
                                 tr( "No active COM stream is available for this tab." ) );
    }

    const auto context = crawler->context();
    const auto viewContext = context ? context->toString() : QString{};
    auto newSettings = streamSession->captureSettings();
    const auto newFilePath = suggestedNextComCapturePath( newSettings );

    QString captureFileError;
    if ( !ensureComCaptureFileWritable( newFilePath, &captureFileError ) ) {
        LOG_DEBUG << "Start new COM stream file failed: capture file is not writable: "
                  << newFilePath.toStdString() << " " << captureFileError.toStdString();
        return commanderFailure(
            CommanderResultCode::ExecutionFailed,
            tr( "Failed to open new capture file: %1" ).arg( captureFileError ) );
    }

    // The new capture file opens in the pane of the COM tab it continues.
    paneArea_->setActivePane( paneArea_->paneForWidget( crawler ) );
    if ( !loadFile( newFilePath, true ) ) {
        LOG_DEBUG << "Start new COM stream file failed: CILogg could not load "
                  << newFilePath.toStdString();
        return commanderFailure( CommanderResultCode::ExecutionFailed,
                                 tr( "Failed to open new capture file in CILogg." ) );
    }

    auto* newCrawler = static_cast<CrawlerWidget*>( session_.getViewIfOpen( newFilePath ) );
    if ( newCrawler == nullptr ) {
        LOG_DEBUG << "Start new COM stream file failed: loaded capture file has no crawler: "
                  << newFilePath.toStdString();
        return commanderFailure( CommanderResultCode::ExecutionFailed,
                                 tr( "Failed to open new capture file in CILogg." ) );
    }

    QString switchError;
    if ( !streamSession->startNewCaptureFile( newFilePath, &switchError ) ) {
        const auto newTab = paneArea_->indexOf( newCrawler );
        if ( newTab >= 0 ) {
            LOG_DEBUG << "Closing newly opened capture tab after stream switch failure";
            closeTab( newTab, ActionInitiator::App );
        }
        LOG_DEBUG << "Start new COM stream file failed: stream switch failed: "
                  << switchError.toStdString();
        return commanderFailure( CommanderResultCode::ExecutionFailed,
                                 tr( "Failed to switch capture file: %1" ).arg( switchError ) );
    }

    paneArea_->remapStreamSessionPath( oldFilePath, newFilePath );
    publishScriptLifecycleEvent( oldFilePath, QStringLiteral( "comm_stop" ) );
    publishScriptLifecycleEvent( newFilePath, QStringLiteral( "comm_start" ) );
    updateActionsSendState();
    updateComPortStatus();
    refreshComTabIndicators();
    refreshScriptStatusIndicators();
    updateOpenedFilesMenu();

    if ( newCrawler != nullptr && !viewContext.isEmpty() ) {
        QTimer::singleShot( 0, newCrawler, [ newCrawler, viewContext ] {
            newCrawler->setViewContextLazy( viewContext );
        } );
    }
    LOG_DEBUG << "Started new COM stream file: " << newFilePath.toStdString();
    return commanderSuccess();
}

void MainWindow::closeStreamConnectionForTab( int tab )
{
    auto* crawler = qobject_cast<CrawlerWidget*>( paneArea_->widget( tab ) );
    if ( crawler == nullptr ) {
        LOG_WARNING << "Close COM stream ignored for tab " << tab << ": crawler not found";
        return;
    }

    const auto filePath = session_.getFilename( crawler );
    auto* streamSession = paneArea_->streamSessionForPath( filePath );
    if ( streamSession == nullptr ) {
        LOG_WARNING << "Close COM stream ignored for tab " << tab
                    << ": stream session not found for " << filePath.toStdString();
        return;
    }

    if ( streamSession->isConnectionOpen() ) {
        streamSession->closeConnection();
    }
    else {
        if ( actionsStreamSession_ == streamSession ) {
            setActionsDestination( nullptr );
        }
        paneArea_->clearStreamSessionForPath( filePath );
        updateTerminalPresentationsForPath( filePath );
        updateActionsSendState();
        updateComPortStatus();
        refreshComTabIndicators();
        refreshScriptStatusIndicators();
    }
}

void MainWindow::pauseStreamConnectionForTab( int tab )
{
    auto* crawler = qobject_cast<CrawlerWidget*>( paneArea_->widget( tab ) );
    if ( crawler == nullptr ) {
        LOG_WARNING << "Pause COM stream ignored for tab " << tab << ": crawler not found";
        return;
    }

    const auto filePath = session_.getFilename( crawler );
    auto* streamSession = paneArea_->streamSessionForPath( filePath );
    if ( streamSession == nullptr ) {
        LOG_WARNING << "Pause COM stream ignored for tab " << tab
                    << ": stream session not found for " << filePath.toStdString();
        return;
    }

    QString errorMessage;
    if ( !streamSession->pauseConnection( &errorMessage ) ) {
        LOG_WARNING << "Pause COM stream failed for "
                    << streamSession->sourceDisplayName().toStdString() << " at tab " << tab << ": "
                    << errorMessage.toStdString();
        showComPortMessage( this, QMessageBox::Warning, tr( "Pause COM Stream" ),
                            errorMessage.isEmpty()
                                ? tr( "No active COM stream is available for this tab." )
                                : errorMessage,
                            false );
        return;
    }
}

void MainWindow::resumeStreamConnectionForTab( int tab )
{
    auto* crawler = qobject_cast<CrawlerWidget*>( paneArea_->widget( tab ) );
    if ( crawler == nullptr ) {
        LOG_WARNING << "Play COM stream ignored for tab " << tab << ": crawler not found";
        return;
    }

    const auto filePath = session_.getFilename( crawler );
    auto* streamSession = paneArea_->streamSessionForPath( filePath );
    if ( streamSession == nullptr ) {
        LOG_WARNING << "Play COM stream ignored for tab " << tab
                    << ": stream session not found for " << filePath.toStdString();
        return;
    }

    QString errorMessage;
    if ( !streamSession->resumeConnection( &errorMessage ) ) {
        LOG_WARNING << "Play COM stream failed for "
                    << streamSession->sourceDisplayName().toStdString() << " at tab " << tab << ": "
                    << errorMessage.toStdString();
        showComPortMessage(
            this, QMessageBox::Warning, tr( "Play COM Stream" ),
            errorMessage.isEmpty() ? tr( "Failed to reopen COM stream." ) : errorMessage, false );
        return;
    }

    updateActionsSendState();
    updateComPortStatus();
    refreshComTabIndicators();
    refreshScriptStatusIndicators();
}

CommanderResult MainWindow::closeTabById( const QString& tabId )
{
    const auto index = paneArea_->findTabById( tabId );
    if ( index < 0 ) {
        return commanderFailure( CommanderResultCode::NotFound,
                                 tr( "Open tab %1 was not found." ).arg( tabId ) );
    }

    return closeTabByIndex( index );
}

CrawlerWidget* MainWindow::crawlerWidgetByTabId( const QString& tabId ) const
{
    const auto index = paneArea_->findTabById( tabId );
    return crawlerWidgetByIndex( index );
}

CrawlerWidget* MainWindow::crawlerWidgetByIndex( int tabIndex ) const
{
    if ( tabIndex < 0 || tabIndex >= paneArea_->count() ) {
        return nullptr;
    }

    return qobject_cast<CrawlerWidget*>( paneArea_->widget( tabIndex ) );
}

CommanderResult MainWindow::commanderAnalysis( const CommanderRequest& request )
{
    auto* service = applicationAnalysisService();
    if ( !service ) return { CommanderResultCode::ExecutionFailed, "Analysis service unavailable.", { { "reason", "service_unavailable" } } };
    std::optional<AnalysisRequest> source;
    const auto scope = request.analysisArguments.value( "scope", "sample" ).toString();
    if ( ( request.action == CommanderAction::RegexEvaluate
           || request.action == CommanderAction::ValueCounts ) && scope != "text" ) {
        auto* crawler = commanderTargetCrawler( request );
        if ( !crawler ) return { CommanderResultCode::NotFound, "Requested source was not found.", { { "reason", "source_not_found" } } };
        QString error;
        source = crawler->analysisRequest( scope, &error );
        if ( !source ) return { CommanderResultCode::InvalidRequest, error, { { "reason", error } } };
        source->sourceDescription[ "filePath" ] = session_.getFilename( crawler );
        source->sourceDescription[ "windowId" ] = session_.windowId();
        source->sourceDescription[ "windowIndex" ] = static_cast<int>( session_.windowIndex() );
        source->sourceDescription[ "tabId" ] = paneArea_->tabIdAt( paneArea_->indexOf( crawler ) );
    }
    auto result = executeAnalysisOperation( *service, commanderActionToString( request.action ), request.analysisArguments, std::move( source ) );
    return { result.ok ? CommanderResultCode::Success : CommanderResultCode::InvalidRequest,
        result.ok ? QString{} : result.payload.value( "reason" ).toString(), std::move( result.payload ) };
}

CrawlerWidget* MainWindow::commanderTargetCrawler( const CommanderRequest& request ) const
{
    if ( !request.tabId.isEmpty() ) {
        return crawlerWidgetByTabId( request.tabId );
    }
    if ( request.tabIndex ) {
        return crawlerWidgetByIndex( *request.tabIndex );
    }
    return currentCrawlerWidget();
}

StreamSession* MainWindow::streamSessionForCrawler( const CrawlerWidget* crawler ) const
{
    if ( crawler == nullptr ) {
        return nullptr;
    }

    const auto filePath = session_.getFilename( crawler );
    if ( filePath.isEmpty() ) {
        return nullptr;
    }

    return paneArea_->streamSessionForPath( filePath );
}

StreamSession* MainWindow::commanderTargetStreamSession( const CommanderRequest& request,
                                                         bool requireOpen ) const
{
    auto* crawler = commanderTargetCrawler( request );
    if ( crawler == nullptr ) {
        return nullptr;
    }

    auto* streamSession = streamSessionForCrawler( crawler );
    if ( streamSession == nullptr ) {
        return nullptr;
    }
    if ( requireOpen && !streamSession->isConnectionOpen() ) {
        return nullptr;
    }

    return streamSession;
}

QVariantList MainWindow::commanderResponseCounters( StreamSession* streamSession,
                                                    const CommanderRequest* request ) const
{
    if ( streamSession == nullptr ) {
        return {};
    }

    auto counters = streamSession->responseCounters();
    if ( request == nullptr ) {
        return counters;
    }

    if ( request->allEntities ) {
        return counters;
    }

    const auto matchesRequestedCounter = [ request ]( const QVariant& value ) {
        const auto map = value.toMap();
        if ( request->entityId ) {
            return map.value( QStringLiteral( "responseId" ) ).toInt() == *request->entityId;
        }
        if ( !request->entityName.isEmpty() ) {
            return map.value( QStringLiteral( "responseName" ) )
                       .toString()
                       .compare( request->entityName, Qt::CaseInsensitive )
                   == 0;
        }
        return true;
    };

    QVariantList filtered;
    for ( const auto& counter : counters ) {
        if ( matchesRequestedCounter( counter ) ) {
            filtered.push_back( counter );
        }
    }
    return filtered;
}

CommanderResult MainWindow::closeTabByIndex( int tabIndex )
{
    if ( tabIndex < 0 || tabIndex >= paneArea_->count() ) {
        return commanderFailure( CommanderResultCode::NotFound,
                                 tr( "Open tab at index %1 was not found." ).arg( tabIndex ) );
    }

    closeTab( tabIndex, ActionInitiator::App );
    return commanderSuccess();
}

CommanderResult MainWindow::focusTabById( const QString& tabId )
{
    const auto index = paneArea_->findTabById( tabId );
    if ( index < 0 ) {
        return commanderFailure( CommanderResultCode::NotFound,
                                 tr( "Open tab %1 was not found." ).arg( tabId ) );
    }

    return focusTabByIndex( index );
}

CommanderResult MainWindow::focusTabByIndex( int tabIndex )
{
    if ( tabIndex < 0 || tabIndex >= paneArea_->count() ) {
        return commanderFailure( CommanderResultCode::NotFound,
                                 tr( "Open tab at index %1 was not found." ).arg( tabIndex ) );
    }

    paneArea_->setCurrentIndex( tabIndex );
    // The tab's pane becomes active; keyboard focus follows it.
    if ( auto* current = paneArea_->currentWidget() ) {
        current->setFocus();
    }
    setWindowState( windowState() & ~Qt::WindowMinimized );
    show();
    raise();
    activateWindow();
    return commanderSuccess();
}

CommanderResult MainWindow::closeAllTabsCommander()
{
    closeAll( ActionInitiator::App );
    return commanderSuccess();
}

CommanderResult MainWindow::commanderSendAction( const CommanderRequest& request )
{
    if ( !request.entityId ) {
        return commanderFailure( CommanderResultCode::InvalidRequest,
                                 tr( "send_action requires an action id." ) );
    }

    const auto* action = ActionsManager::instance().findActionById( *request.entityId );
    if ( action == nullptr ) {
        return commanderFailure( CommanderResultCode::NotFound,
                                 tr( "Action %1 was not found." ).arg( *request.entityId ) );
    }

    const ActionDefinition actionSnapshot = *action;
    const bool explicitTab = !request.tabId.isEmpty() || request.tabIndex.has_value();
    updateActionsSendState();
    QPointer<StreamSession> streamSession
        = explicitTab ? streamSessionForCrawler( commanderTargetCrawler( request ) )
                      : actionsStreamSession_.data();
    if ( streamSession == nullptr || !streamSession->isConnectionOpen() ) {
        LOG_DEBUG << "send_action rejected: explicit_tab=" << explicitTab
                  << " no connected destination";
        return commanderFailure( CommanderResultCode::NotFound,
                                 explicitTab
                                     ? tr( "Requested live communication tab was not found." )
                                     : tr( "No connected Actions tab was found." ) );
    }

    LOG_DEBUG << "send_action routing: explicit_tab=" << explicitTab
              << " tab_id=" << actionsTabIdForSession( streamSession );
    QString errorMessage;
    if ( !sendActionDefinition( streamSession, actionSnapshot, ActionSendOrigin::Manual,
                                request.actionParameters, -1, &errorMessage ) ) {
        return commanderFailure( CommanderResultCode::ExecutionFailed,
                                 errorMessage.isEmpty() ? tr( "Failed to send action." )
                                                        : errorMessage );
    }

    rememberActionsTab( streamSession );
    updateActionsSendState();
    return commanderSuccess();
}

CommanderResult MainWindow::commanderSetActionsEnabled( const CommanderRequest& request )
{
    if ( !request.enabled.has_value() ) {
        LOG_DEBUG << "set_actions_enabled rejected: enabled/disabled is missing";
        return commanderFailure( CommanderResultCode::InvalidRequest,
                                 tr( "set_actions_enabled requires enabled or disabled." ) );
    }
    auto* streamSession = commanderTargetStreamSession( request, false );
    if ( streamSession == nullptr ) {
        LOG_DEBUG << "set_actions_enabled rejected: requested tab has no communication session";
        return commanderFailure( CommanderResultCode::NotFound,
                                 tr( "Requested live communication tab was not found." ) );
    }
    LOG_DEBUG << "Setting tab Actions state: tab_id=" << actionsTabIdForSession( streamSession )
              << " enabled=" << *request.enabled;
    streamSession->setActionsEnabled( *request.enabled );
    updateActionsSendState();
    return commanderGetCommStatus( request );
}

CommanderResult MainWindow::commanderSetAutoResponsesEnabled( const CommanderRequest& request )
{
    if ( !request.enabled.has_value() ) {
        LOG_DEBUG << "set_auto_responses_enabled rejected: enabled state is missing";
        return commanderFailure( CommanderResultCode::InvalidRequest,
                                 tr( "set_auto_responses_enabled requires enabled or disabled." ) );
    }
    auto* streamSession = commanderTargetStreamSession( request, false );
    if ( streamSession == nullptr ) {
        LOG_DEBUG << "set_auto_responses_enabled rejected: no matching communication session";
        return commanderFailure( CommanderResultCode::NotFound,
                                 tr( "Requested live communication tab was not found." ) );
    }
    LOG_DEBUG << "Setting tab automatic responses: tab_id="
              << actionsTabIdForSession( streamSession ) << " enabled=" << *request.enabled;
    streamSession->setAutoResponsesEnabled( *request.enabled );
    updateActionsSendState();
    return commanderGetCommStatus( request );
}

CommanderResult MainWindow::commanderSelectActionsTab( const CommanderRequest& request )
{
    auto* streamSession = commanderTargetStreamSession( request, false );
    if ( !isAvailableActionsDestination( streamSession ) ) {
        LOG_DEBUG << "select_actions_tab rejected: destination is absent, disabled or disconnected";
        return commanderFailure( CommanderResultCode::NotFound,
                                 tr( "Requested tab must be connected with Actions enabled." ) );
    }
    rememberActionsTab( streamSession );
    setActionsDestination( streamSession );
    LOG_DEBUG << "Selected manual Actions destination: tab_id="
              << actionsTabIdForSession( streamSession );
    updateActionsSendState();
    return commanderGetCommStatus( request );
}

CommanderResult MainWindow::commanderWaitResponse( const CommanderRequest& request )
{
    if ( !request.timeoutMs || *request.timeoutMs <= 0 ) {
        return commanderFailure( CommanderResultCode::InvalidRequest,
                                 tr( "wait_response requires a positive timeout." ) );
    }

    // A copy: the lists it comes from are replaced while the loop below runs (the user edits the
    // responses, or a configuration pack is enabled, updated or disabled).
    std::optional<ResponseDefinition> response;
    const ResponseDefinition* found = nullptr;
    if ( request.entityId ) {
        found = ActionsManager::instance().findResponseById( *request.entityId );
    }
    else if ( !request.entityName.isEmpty() ) {
        found = ActionsManager::instance().findResponseByName( request.entityName );
    }
    if ( found != nullptr ) {
        response = *found;
    }

    if ( !response ) {
        return commanderFailure( CommanderResultCode::NotFound,
                                 tr( "Requested response was not found." ) );
    }

    auto* crawler = commanderTargetCrawler( request );
    if ( crawler == nullptr ) {
        return commanderFailure( CommanderResultCode::NotFound,
                                 tr( "Requested tab was not found." ) );
    }

    auto* streamSession = streamSessionForCrawler( crawler );
    if ( streamSession == nullptr || !streamSession->isConnectionOpen() ) {
        return commanderFailure( CommanderResultCode::NotFound,
                                 tr( "Requested live communication tab was not found." ) );
    }

    QEventLoop loop;
    QTimer timer;
    timer.setSingleShot( true );

    QVariantMap payload;
    payload.insert( QStringLiteral( "responseId" ), response->id );
    payload.insert( QStringLiteral( "responseName" ), response->name );

    CommanderResult result = commanderFailure( CommanderResultCode::ExecutionFailed,
                                               tr( "wait_response did not complete." ) );

    QMetaObject::Connection lineConnection;
    QMetaObject::Connection disconnectConnection;
    QObject::connect( &timer, &QTimer::timeout, &loop, [ & ]() {
        result
            = commanderFailure( CommanderResultCode::NotFound,
                                tr( "Timed out waiting for response %1." ).arg( response->name ) );
        loop.quit();
    } );
    disconnectConnection = QObject::connect( streamSession, &QObject::destroyed, &loop, [ & ]() {
        result = commanderFailure( CommanderResultCode::ExecutionFailed,
                                   tr( "COM session closed while waiting for response." ) );
        loop.quit();
    } );
    lineConnection = QObject::connect(
        streamSession, &StreamSession::lineObserved, &loop, [ & ]( const QByteArray& lineBytes ) {
            const auto match = matchResponseDefinition( *response, lineBytes );
            if ( !match.matched ) {
                return;
            }

            QVariantMap captures;
            for ( auto it = match.captures.cbegin(); it != match.captures.cend(); ++it ) {
                captures.insert( it.key(), it.value() );
            }
            payload.insert( QStringLiteral( "matchedLine" ), match.lineText );
            if ( !captures.isEmpty() ) {
                payload.insert( QStringLiteral( "captures" ), captures );
            }
            result = commanderSuccess( {}, payload );
            loop.quit();
        } );

    timer.start( *request.timeoutMs );
    loop.exec();
    QObject::disconnect( lineConnection );
    QObject::disconnect( disconnectConnection );
    return result;
}

std::optional<CommanderResult> MainWindow::commanderPauseBusy( const StreamSession* session ) const
{
    if ( session == nullptr || !pauseWaits_.contains( session ) ) {
        return std::nullopt;
    }
    LOG_DEBUG << "COM command rejected: pause_comm --wait is in progress";
    return commanderFailure( CommanderResultCode::ExecutionFailed,
                             tr( "The COM port is busy: pause_comm --wait is still waiting for it "
                                 "to close." ) );
}

CommanderResult MainWindow::commanderStartComm( const CommanderRequest& request )
{
    auto* streamSession = commanderTargetStreamSession( request, false );
    if ( streamSession == nullptr ) {
        LOG_DEBUG << "start_comm failed: requested live communication tab was not found";
        return commanderFailure( CommanderResultCode::NotFound,
                                 tr( "Requested live communication tab was not found." ) );
    }
    if ( const auto busy = commanderPauseBusy( streamSession ) ) {
        return *busy;
    }

    if ( streamSession->isConnectionOpen() ) {
        LOG_DEBUG << "start_comm succeeded: stream is already open";
        return commanderSuccess();
    }

    if ( streamSession->isPaused() ) {
        QString errorMessage;
        if ( !streamSession->resumeConnection( &errorMessage ) ) {
            LOG_DEBUG << "start_comm failed: resume failed: " << errorMessage.toStdString();
            return commanderFailure( CommanderResultCode::ExecutionFailed,
                                     errorMessage.isEmpty() ? tr( "Failed to reopen COM stream." )
                                                            : errorMessage );
        }
        LOG_DEBUG << "start_comm resumed paused stream";
    }
    else {
        LOG_DEBUG << "start_comm starting stopped stream";
        streamSession->start();
    }
    updateActionsSendState();
    return commanderSuccess();
}

CommanderResult MainWindow::commanderPlayComm( const CommanderRequest& request )
{
    LOG_DEBUG << "play_comm requested";
    return commanderStartComm( request );
}

CommanderResult MainWindow::commanderPauseComm( const CommanderRequest& request )
{
    auto* streamSession = commanderTargetStreamSession( request, false );
    if ( streamSession == nullptr ) {
        LOG_DEBUG << "pause_comm failed: requested live communication tab was not found";
        return commanderFailure( CommanderResultCode::NotFound,
                                 tr( "Requested live communication tab was not found." ) );
    }
    if ( const auto busy = commanderPauseBusy( streamSession ) ) {
        return *busy;
    }

    // --wait: return only after the worker closed the port, bounded below the client timeout.
    // Other COM commands for this stream are rejected as busy while the wait runs.
    constexpr int DefaultPauseWaitMs = 5000;
    constexpr int MaxPauseWaitMs = 25000;
    QPointer<StreamSession> guard( streamSession );
    const auto waitForRelease = [ & ]() -> CommanderResult {
        if ( !request.waitForCompletion ) {
            return commanderSuccess();
        }
        const auto timeout
            = qBound( 1, request.timeoutMs.value_or( DefaultPauseWaitMs ), MaxPauseWaitMs );
        const StreamSession* waiting = streamSession;
        pauseWaits_.insert( waiting );
        const auto released = StreamSession::waitForCondition(
            [ guard ] { return !guard || guard->isPortReleased(); }, timeout );
        pauseWaits_.remove( waiting );
        LOG_DEBUG << "pause_comm wait finished: released=" << released << " timeout_ms=" << timeout;
        if ( !released ) {
            return commanderFailure(
                CommanderResultCode::ExecutionFailed,
                tr( "Timed out after %1 ms waiting for the COM port to close." ).arg( timeout ) );
        }
        return commanderSuccess( {}, { { "portClosed", true } } );
    };

    if ( streamSession->isPaused() ) {
        LOG_DEBUG << "pause_comm succeeded: stream is already paused";
        return waitForRelease();
    }

    QString errorMessage;
    if ( !streamSession->pauseConnection( &errorMessage ) ) {
        LOG_DEBUG << "pause_comm failed: " << errorMessage.toStdString();
        return commanderFailure( CommanderResultCode::ExecutionFailed,
                                 errorMessage.isEmpty() ? tr( "Failed to pause COM stream." )
                                                        : errorMessage );
    }

    LOG_DEBUG << "pause_comm paused stream";
    updateActionsSendState();
    updateComPortStatus();
    refreshComTabIndicators();
    refreshScriptStatusIndicators();
    return waitForRelease();
}

CommanderResult MainWindow::commanderStopComm( const CommanderRequest& request )
{
    if ( const auto busy = commanderPauseBusy( commanderTargetStreamSession( request, false ) ) ) {
        return *busy;
    }
    auto* streamSession = commanderTargetStreamSession( request, true );
    if ( streamSession == nullptr ) {
        LOG_DEBUG << "stop_comm failed: requested live communication tab was not found";
        return commanderFailure( CommanderResultCode::NotFound,
                                 tr( "Requested live communication tab was not found." ) );
    }

    LOG_DEBUG << "stop_comm closing stream";
    streamSession->closeConnection();
    return commanderSuccess();
}

CommanderResult MainWindow::commanderStartNewCommFile( const CommanderRequest& request )
{
    LOG_DEBUG << "start_new_comm_file requested";
    return startNewStreamFileForCrawler( commanderTargetCrawler( request ) );
}

CommanderResult MainWindow::commanderGetCommStatus( const CommanderRequest& request ) const
{
    auto* crawler = commanderTargetCrawler( request );
    auto* streamSession = commanderTargetStreamSession( request, false );
    if ( crawler == nullptr || streamSession == nullptr ) {
        return commanderFailure( CommanderResultCode::NotFound,
                                 tr( "Requested live communication tab was not found." ) );
    }

    QVariantMap payload;
    payload.insert( QStringLiteral( "tabId" ),
                    paneArea_->tabIdAt( paneArea_->indexOf( crawler ) ) );
    payload.insert( QStringLiteral( "tabIndex" ), paneArea_->indexOf( crawler ) );
    payload.insert( QStringLiteral( "windowId" ), session_.windowId() );
    payload.insert( QStringLiteral( "windowIndex" ), static_cast<int>( session_.windowIndex() ) );
    payload.insert( QStringLiteral( "filePath" ), session_.getFilename( crawler ) );
    payload.insert( QStringLiteral( "displayName" ),
                    paneArea_->tabDisplayNameAt( paneArea_->indexOf( crawler ) ) );

    const auto& settings = streamSession->captureSettings();
    QVariantMap comInfo;
    comInfo.insert( QStringLiteral( "portName" ), settings.portName );
    comInfo.insert( QStringLiteral( "baudRate" ), settings.baudRate );
    comInfo.insert( QStringLiteral( "connected" ), streamSession->isConnectionOpen() );
    comInfo.insert( QStringLiteral( "paused" ), streamSession->isPaused() );
    comInfo.insert( QStringLiteral( "loggingEnabled" ), streamSession->isLoggingEnabled() );
    comInfo.insert( QStringLiteral( "isActionsPort" ), isActionsStreamSession( streamSession ) );
    comInfo.insert( QStringLiteral( "actionsEnabled" ), streamSession->actionsEnabled() );
    comInfo.insert( QStringLiteral( "autoResponsesEnabled" ),
                    streamSession->autoResponsesEnabled() );
    comInfo.insert( QStringLiteral( "autoResponsesActive" ),
                    streamSession->autoResponsesEnabled() && streamSession->actionsEnabled()
                        && streamSession->isConnectionOpen()
                        && ActionsManager::instance().autoResponsesEnabled() );
    comInfo.insert( QStringLiteral( "selectedForActions" ),
                    streamSession == actionsStreamSession_.data()
                        && isAvailableActionsDestination( streamSession ) );
    comInfo.insert( QStringLiteral( "responseCounters" ),
                    commanderResponseCounters( streamSession ) );
    payload.insert( QStringLiteral( "com" ), comInfo );

    return commanderSuccess( {}, payload );
}

CommanderResult MainWindow::commanderSetLogging( const CommanderRequest& request, bool enabled )
{
    auto* streamSession = commanderTargetStreamSession( request, false );
    if ( streamSession == nullptr ) {
        return commanderFailure( CommanderResultCode::NotFound,
                                 tr( "Requested live communication tab was not found." ) );
    }

    streamSession->setLoggingEnabled( enabled );
    return commanderSuccess();
}

void MainWindow::connectResponseOutputTabs()
{
    // #259c: a process step's output tab is a file CILogg writes. The window that shows the tab
    // whose line fired opens it, following, once it is made (queued: it is made while a program's
    // output is read), and every window's view of it reloads as it grows, as a capture's does.
    // The views it opens are bounded as its files are (ResponseOutputViews): a retired file's view
    // closes, or stops following when its window shows it, and opening more than MaxViews retires
    // the oldest. An open view of the same file is reused (loadFile).
    auto& tabs = ResponseOutputTabs::instance();
    connect(
        &tabs, &ResponseOutputTabs::tabFileCreated, this,
        [ this ]( const QString& filePath, const QString& sourceFilePath ) {
            if ( sourceFilePath.isEmpty()
                 || paneArea_->streamSessionForPath( sourceFilePath ) == nullptr ) {
                return;
            }
            LOG_INFO << "Opening process output tab " << filePath.toStdString();
            // A view the user opened already is reused, and stays theirs.
            const bool openAlready = session_.getViewIfOpen( filePath ) != nullptr;
            if ( !loadFile( filePath, true ) || openAlready ) {
                return;
            }
            const auto overflow = responseOutputViews().opened( filePath );
            for ( const auto& oldest : overflow ) {
                retireResponseOutputView( oldest );
            }
        },
        Qt::QueuedConnection );
    connect(
        &tabs, &ResponseOutputTabs::tabFileRetired, this,
        [ this ]( const QString& filePath ) { retireResponseOutputView( filePath ); },
        Qt::QueuedConnection );
    connect( &tabs, &ResponseOutputTabs::tabFileUpdated, this, []( const QString& filePath ) {
        FileWatcher::getFileWatcher().fileChangedOnDisk( filePath );
    } );
}

void MainWindow::retireResponseOutputView( const QString& filePath )
{
    auto& views = responseOutputViews();
    if ( !views.contains( filePath ) ) {
        return; // not one CILogg opened, or already retired (every window gets the signal)
    }
    auto* crawler = static_cast<CrawlerWidget*>( session_.getViewIfOpen( filePath ) );
    auto* owner = crawler != nullptr ? qobject_cast<MainWindow*>( crawler->window() ) : nullptr;
    const auto index = owner != nullptr ? owner->paneArea_->indexOf( crawler ) : -1;
    if ( index < 0 ) {
        views.closed( filePath );
        return;
    }
    // Shown means the current tab of its own pane, which need not be the active pane
    // (LogPaneArea::currentIndex() covers only the active one).
    const auto* pane = owner->paneArea_->paneForWidget( crawler );
    const bool shown = pane != nullptr && pane->tabs()->currentWidget() == crawler;
    switch ( views.retire( filePath, shown ) ) {
    case ResponseOutputViews::Retire::Close:
        LOG_INFO << "Closing retired process output tab " << filePath.toStdString();
        owner->closeTab( index, ActionInitiator::App );
        break;
    case ResponseOutputViews::Retire::StopFollowing:
        LOG_INFO << "Retired process output tab " << filePath.toStdString()
                 << " is shown: it stays open and stops following";
        // On the crawler itself, not followAction, which acts on the active pane's tab. When
        // that is this crawler, followModeChanged reaches the action through the signal mux.
        Q_EMIT crawler->followSet( false );
        break;
    case ResponseOutputViews::Retire::Keep:
        break;
    }
}

CommanderResult MainWindow::commanderAddComment( const CommanderRequest& request )
{
    auto* streamSession = commanderTargetStreamSession( request, true );
    if ( streamSession == nullptr ) {
        return commanderFailure( CommanderResultCode::NotFound,
                                 tr( "Requested live communication tab was not found." ) );
    }

    QString text = request.commentText.trimmed();
    if ( request.timestampComment ) {
        const auto timestamp = QDateTime::currentDateTime().toString( Qt::ISODateWithMs );
        text = text.isEmpty() ? timestamp : QStringLiteral( "%1 %2" ).arg( timestamp, text );
    }
    if ( text.isEmpty() ) {
        return commanderFailure( CommanderResultCode::InvalidRequest,
                                 tr( "add_comment requires text." ) );
    }

    QByteArray output = text.toUtf8();
    output.append( "\r\n" );
    streamSession->appendToFile( output );
    return commanderSuccess();
}

CommanderResult MainWindow::commanderGetResponseCounter( const CommanderRequest& request ) const
{
    auto* streamSession = commanderTargetStreamSession( request, false );
    if ( streamSession == nullptr ) {
        return commanderFailure( CommanderResultCode::NotFound,
                                 tr( "Requested live communication tab was not found." ) );
    }

    const auto counters = commanderResponseCounters( streamSession, &request );
    if ( counters.isEmpty() ) {
        return commanderFailure( CommanderResultCode::NotFound,
                                 tr( "Requested response counter was not found." ) );
    }

    QVariantMap payload;
    payload.insert( QStringLiteral( "responseCounters" ), counters );
    return commanderSuccess( {}, payload );
}

CommanderResult MainWindow::commanderResetResponseCounter( const CommanderRequest& request )
{
    auto* streamSession = commanderTargetStreamSession( request, false );
    if ( streamSession == nullptr ) {
        return commanderFailure( CommanderResultCode::NotFound,
                                 tr( "Requested live communication tab was not found." ) );
    }

    if ( request.allEntities ) {
        streamSession->resetAllResponseCounters();
        return commanderSuccess();
    }

    const ResponseDefinition* response = nullptr;
    if ( request.entityId ) {
        response = ActionsManager::instance().findResponseById( *request.entityId );
    }
    else if ( !request.entityName.isEmpty() ) {
        response = ActionsManager::instance().findResponseByName( request.entityName );
    }

    if ( response == nullptr ) {
        return commanderFailure( CommanderResultCode::NotFound,
                                 tr( "Requested response was not found." ) );
    }

    streamSession->resetResponseCounter( response->id );
    return commanderSuccess();
}

CommanderResult MainWindow::commanderClearComm( const CommanderRequest& request )
{
    auto* crawler = commanderTargetCrawler( request );
    auto* streamSession = commanderTargetStreamSession( request, true );
    if ( crawler == nullptr || streamSession == nullptr ) {
        return commanderFailure( CommanderResultCode::NotFound,
                                 tr( "Requested live communication tab was not found." ) );
    }

    paneArea_->setCurrentWidget( crawler );
    crawler->reload();
    return commanderSuccess( tr( "Live communication view reloaded. Non-destructive clear is not "
                                 "yet separate from reload." ) );
}

CommanderResult MainWindow::commanderFilters( const CommanderRequest& request ) const
{
    auto* crawler = commanderTargetCrawler( request );
    if ( crawler == nullptr ) {
        return commanderFailure( CommanderResultCode::NotFound,
                                 tr( "Requested tab was not found." ) );
    }

    const auto targetTabIndex = paneArea_->indexOf( crawler );
    QVariantMap payload;
    payload.insert( QStringLiteral( "windowIndex" ), static_cast<int>( session_.windowIndex() ) );
    payload.insert( QStringLiteral( "windowId" ), session_.windowId() );
    payload.insert( QStringLiteral( "tabIndex" ), targetTabIndex );
    payload.insert( QStringLiteral( "tabId" ), paneArea_->tabIdAt( targetTabIndex ) );

    auto filters = request.predefinedFilters ? crawler->commanderPredefinedFilters()
                                             : crawler->commanderFilters();
    if ( !request.filterId.isEmpty() ) {
        const auto match
            = std::find_if( filters.cbegin(), filters.cend(), [ &request ]( const auto& value ) {
                  return value.toMap().value( QStringLiteral( "filterId" ) ).toString()
                         == request.filterId;
              } );
        if ( match == filters.cend() ) {
            return commanderFailure( CommanderResultCode::NotFound,
                                     tr( "Requested filter was not found." ) );
        }
        filters = QVariantList{ *match };
    }
    else if ( request.filterIndex ) {
        const auto match
            = std::find_if( filters.cbegin(), filters.cend(), [ &request ]( const auto& value ) {
                  return value.toMap().value( QStringLiteral( "filterIndex" ) ).toInt()
                         == *request.filterIndex;
              } );
        if ( match == filters.cend() ) {
            return commanderFailure( CommanderResultCode::NotFound,
                                     tr( "Requested filter was not found." ) );
        }
        filters = QVariantList{ *match };
    }

    payload.insert( QStringLiteral( "filters" ), filters );
    payload.insert( QStringLiteral( "source" ), request.predefinedFilters
                                                    ? QStringLiteral( "predefined" )
                                                    : QStringLiteral( "history" ) );
    return commanderSuccess( {}, payload );
}

CommanderResult MainWindow::commanderSetFilter( const CommanderRequest& request )
{
    auto* crawler = commanderTargetCrawler( request );
    if ( crawler == nullptr ) {
        return commanderFailure( CommanderResultCode::NotFound,
                                 tr( "Requested tab was not found." ) );
    }

    if ( request.matchMode == QStringLiteral( "whole_line" )
         && crawler->isBooleanSearchEnabled() ) {
        return commanderFailure(
            CommanderResultCode::InvalidRequest,
            tr( "whole_line match mode cannot be combined with Boolean search." ) );
    }

    if ( !request.filterId.isEmpty() ) {
        const auto filter = request.predefinedFilters
                                ? crawler->commanderPredefinedFilterById( request.filterId )
                                : crawler->commanderFilterById( request.filterId );
        if ( !filter ) {
            return commanderFailure( CommanderResultCode::NotFound,
                                     tr( "Requested filter was not found." ) );
        }
        crawler->applyCommanderPredefinedFilter( *filter, request );
        return commanderSuccess();
    }

    if ( request.filterIndex ) {
        const auto filter = request.predefinedFilters
                                ? crawler->commanderPredefinedFilterByIndex( *request.filterIndex )
                                : crawler->commanderFilterByIndex( *request.filterIndex );
        if ( !filter ) {
            return commanderFailure( CommanderResultCode::NotFound,
                                     tr( "Requested filter was not found." ) );
        }
        crawler->applyCommanderPredefinedFilter( *filter, request );
        return commanderSuccess();
    }

    if ( !request.filterString.isEmpty() ) {
        crawler->applyCommanderSearchPattern( request.filterString, request );
        return commanderSuccess();
    }

    return commanderFailure( CommanderResultCode::InvalidRequest,
                             tr( "set_filter requires a filter selector." ) );
}

CommanderResult MainWindow::commanderSearch( const CommanderRequest& request )
{
    if ( !request.source.isEmpty() && !hasCommanderTabSelector( request ) ) {
        return commanderSearchSource( request );
    }
    auto* crawler = commanderTargetCrawler( request );
    if ( crawler == nullptr ) {
        return commanderFailure( CommanderResultCode::NotFound,
                                 tr( "Requested tab was not found." ) );
    }

    if ( request.searchText.isEmpty() ) {
        return commanderFailure( CommanderResultCode::InvalidRequest,
                                 tr( "search requires a search expression." ) );
    }

    const auto targetTabIndex = paneArea_->indexOf( crawler );
    if ( targetTabIndex >= 0 ) {
        paneArea_->setCurrentIndex( targetTabIndex );
    }

    crawler->applyCommanderAutomationSearch( request );
    return commanderSuccess( {}, automationState() );
}

QVariantMap MainWindow::tabSearchStatus( const QString& tabId ) const
{
    auto* crawler = crawlerWidgetByTabId( tabId );
    if ( crawler == nullptr ) {
        return {};
    }
    QVariantMap status{
        { QStringLiteral( "tabId" ), tabId },
        { QStringLiteral( "filePath" ), session_.getFilename( crawler ) },
        { QStringLiteral( "windowIndex" ), static_cast<int>( session_.windowIndex() ) },
        { QStringLiteral( "tabIndex" ), paneArea_->indexOf( crawler ) },
        { QStringLiteral( "matches" ), crawler->matchCount() },
        { QStringLiteral( "complete" ),
          !crawler->isLoadingInProgress() && !crawler->isSearchInProgress() },
    };
    if ( !crawler->lastErrorText().isEmpty() ) {
        status.insert( QStringLiteral( "error" ), crawler->lastErrorText() );
    }
    return status;
}

MainWindow* MainWindow::windowOwningTab( const QString& tabId )
{
    if ( crawlerWidgetByTabId( tabId ) != nullptr ) {
        return this;
    }
    return windowForTab_ ? windowForTab_( tabId ) : nullptr;
}

QStringList MainWindow::searchAllTabs( const QStringList& tabIds, const CommanderRequest& request )
{
    // Each tab's filtered view runs the search; no tab is brought to the front.
    QStringList searched;
    for ( const auto& tabId : tabIds ) {
        auto* owner = windowOwningTab( tabId );
        auto* crawler = owner ? owner->crawlerWidgetByTabId( tabId ) : nullptr;
        if ( crawler == nullptr ) {
            continue;
        }
        crawler->applyCommanderAutomationSearch( request );
        searched.append( tabId );
    }
    LOG_DEBUG << "Search in all open tabs started tabs=" << searched.size()
              << " text=" << request.searchText.toStdString();
    return searched;
}

QVariantMap MainWindow::allTabsSearchStatus( const QStringList& tabIds )
{
    QVariantList tabs;
    qint64 matches = 0;
    bool complete = true;
    for ( const auto& tabId : tabIds ) {
        auto* owner = windowOwningTab( tabId );
        auto status = owner ? owner->tabSearchStatus( tabId ) : QVariantMap{};
        if ( status.isEmpty() ) {
            status = { { QStringLiteral( "tabId" ), tabId },
                       { QStringLiteral( "closed" ), true },
                       { QStringLiteral( "matches" ), 0 },
                       { QStringLiteral( "complete" ), true } };
        }
        matches += status.value( QStringLiteral( "matches" ) ).toLongLong();
        complete = complete && status.value( QStringLiteral( "complete" ) ).toBool();
        tabs.push_back( status );
    }
    return { { QStringLiteral( "source" ), QStringLiteral( "all" ) },
             { QStringLiteral( "tabs" ), tabs },
             { QStringLiteral( "matches" ), matches },
             { QStringLiteral( "complete" ), complete } };
}

bool MainWindow::waitForAllTabsSearch( const QStringList& tabIds, qint64 timeoutMs )
{
    // The nested loop delivers other events: this window may close meanwhile.
    QPointer<MainWindow> self( this );
    QElapsedTimer elapsed;
    elapsed.start();
    QEventLoop loop;
    QTimer poll;
    poll.setInterval( 50 );
    bool complete = false;
    const auto check = [ & ] {
        if ( !self ) {
            loop.quit();
            return;
        }
        complete
            = self->allTabsSearchStatus( tabIds ).value( QStringLiteral( "complete" ) ).toBool();
        if ( complete || elapsed.elapsed() >= timeoutMs ) {
            loop.quit();
        }
    };
    QObject::connect( &poll, &QTimer::timeout, &loop, check );
    poll.start();
    check();
    if ( !complete && elapsed.elapsed() < timeoutMs ) {
        loop.exec( QEventLoop::ExcludeUserInputEvents );
    }
    return complete;
}

void MainWindow::searchAllOpenTabs( CommanderRequest request )
{
    AnalysisSource all;
    all.kind = AnalysisSource::Kind::AllOpen;
    const auto resolution
        = resolveAnalysisSource( all, OpenSource::fromVariantList( toolSources() ) );
    if ( !resolution.ok() ) {
        // Nothing else to search: the tab whose search line was used searches itself.
        if ( auto* crawler = currentCrawlerWidget() ) {
            crawler->applyCommanderAutomationSearch( request );
        }
        return;
    }
    allTabsSearchOrigin_ = currentCrawlerWidget();
    allTabsSearchTabs_ = searchAllTabs( resolution.tabIds, request );
    allTabsSearchStarted_.restart();
    allTabsSearchTimer_.start();
}

void MainWindow::reportAllTabsSearch()
{
    constexpr qint64 SummaryDeadlineMs = 60000;
    const auto status = allTabsSearchStatus( allTabsSearchTabs_ );
    const bool complete = status.value( QStringLiteral( "complete" ) ).toBool();
    if ( !complete && allTabsSearchStarted_.elapsed() < SummaryDeadlineMs ) {
        return;
    }
    allTabsSearchTimer_.stop();
    if ( !allTabsSearchOrigin_ ) {
        return;
    }
    const auto tabs = status.value( QStringLiteral( "tabs" ) ).toList();
    int withMatches = 0;
    QStringList details;
    for ( const auto& value : tabs ) {
        const auto tab = value.toMap();
        const auto matches = tab.value( QStringLiteral( "matches" ) ).toLongLong();
        withMatches += matches > 0 ? 1 : 0;
        details << tr( "%1: %2" )
                       .arg( QFileInfo( tab.value( QStringLiteral( "filePath" ) ).toString() )
                                 .fileName() )
                       .arg( matches );
    }
    const auto total = status.value( QStringLiteral( "matches" ) ).toLongLong();
    allTabsSearchOrigin_->showSearchSummary(
        complete
            ? tr( "All open tabs: %1 matches in %2 of %3 tabs" )
                  .arg( total )
                  .arg( withMatches )
                  .arg( tabs.size() )
            : tr( "All open tabs: %1 matches so far; some tabs are still searching" ).arg( total ),
        details.join( QLatin1Char( '\n' ) ) );
}

CommanderResult MainWindow::commanderSearchSource( const CommanderRequest& request )
{
    const auto refused = []( const QString& reason, const QString& message ) {
        LOG_DEBUG << "search --source rejected reason=" << reason.toStdString();
        return CommanderResult{ CommanderResultCode::InvalidRequest,
                                message,
                                { { QStringLiteral( "reason" ), reason } } };
    };
    if ( request.searchText.isEmpty() ) {
        return commanderFailure( CommanderResultCode::InvalidRequest,
                                 tr( "search requires a search expression." ) );
    }
    QString message;
    const auto source = AnalysisSource::parse( request.source, &message );
    if ( !source ) {
        return refused( QStringLiteral( "invalid_source" ), message );
    }
    auto single = request;
    single.source.clear();
    if ( source->kind == AnalysisSource::Kind::Focused ) {
        return commanderSearch( single );
    }
    const auto resolution
        = resolveAnalysisSource( *source, OpenSource::fromVariantList( toolSources() ) );
    if ( !resolution.ok() ) {
        return refused( resolution.reason, resolution.message );
    }
    if ( !resolution.fileToOpen.isEmpty() ) {
        if ( !loadFile( resolution.fileToOpen, false ) ) {
            return refused( QStringLiteral( "source_not_found" ),
                            tr( "Failed to open %1." ).arg( resolution.fileToOpen ) );
        }
        return commanderSuccess(
            tr( "Opened %1. Search again once it has loaded." ).arg( resolution.fileToOpen ),
            { { QStringLiteral( "opened" ), resolution.fileToOpen } } );
    }
    if ( source->kind != AnalysisSource::Kind::AllOpen ) {
        // One tab: searched and shown like --tab-id, in the window that holds it.
        single.windowIndex.reset();
        single.tabId = resolution.tabIds.front();
        auto* owner = windowOwningTab( single.tabId );
        if ( owner == nullptr ) {
            return refused( QStringLiteral( "source_not_found" ),
                            tr( "The selected tab is closed." ) );
        }
        return owner == this ? commanderSearch( single ) : owner->executeCommanderRequest( single );
    }
    QPointer<MainWindow> self( this );
    QElapsedTimer waited;
    waited.start();
    // --wait is bounded below the client's 30 s response deadline (as pause_comm --wait is), so
    // the reply always reaches the sender.
    constexpr qint64 DefaultSearchWaitMs = 20000;
    constexpr qint64 MaxSearchWaitMs = 25000;
    const qint64 requestedMs
        = request.timeoutMs ? static_cast<qint64>( *request.timeoutMs ) : DefaultSearchWaitMs;
    const qint64 timeoutMs = qBound<qint64>( 1, requestedMs, MaxSearchWaitMs );
    if ( request.waitForCompletion ) {
        // Tabs still loading (or still running an earlier search) finish first, so the
        // counts cover whole files.
        waitForAllTabsSearch( resolution.tabIds, timeoutMs );
        if ( !self ) {
            return commanderFailure( CommanderResultCode::ExecutionFailed,
                                     tr( "The window closed during the search." ) );
        }
    }
    const auto searched = searchAllTabs( resolution.tabIds, single );
    bool finished = true;
    if ( request.waitForCompletion ) {
        finished
            = waitForAllTabsSearch( searched, qMax<qint64>( 0, timeoutMs - waited.elapsed() ) );
        if ( !self ) {
            return commanderFailure( CommanderResultCode::ExecutionFailed,
                                     tr( "The window closed during the search." ) );
        }
    }
    auto payload = allTabsSearchStatus( searched );
    payload.insert( QStringLiteral( "text" ), request.searchText );
    LOG_DEBUG << "Search in all open tabs reported tabs=" << searched.size()
              << " matches=" << payload.value( QStringLiteral( "matches" ) ).toLongLong()
              << " complete=" << payload.value( QStringLiteral( "complete" ) ).toBool();
    if ( request.waitForCompletion
         && ( !finished || !payload.value( QStringLiteral( "complete" ) ).toBool() ) ) {
        // The partial counts stay in the payload; the search keeps running in the GUI.
        payload.insert( QStringLiteral( "reason" ), QStringLiteral( "timeout" ) );
        return {
            CommanderResultCode::ExecutionFailed,
            tr( "Timed out after %1 ms waiting for the search in all open tabs." ).arg( timeoutMs ),
            payload
        };
    }
    return commanderSuccess( {}, payload );
}

CommanderResult MainWindow::commanderSetFollowMode( const CommanderRequest& request )
{
    auto* crawler = commanderTargetCrawler( request );
    if ( crawler == nullptr ) {
        return commanderFailure( CommanderResultCode::NotFound,
                                 tr( "Requested tab was not found." ) );
    }
    if ( !request.enabled.has_value() ) {
        return commanderFailure( CommanderResultCode::InvalidRequest,
                                 tr( "set_follow_mode requires an explicit state." ) );
    }

    const auto targetTabIndex = paneArea_->indexOf( crawler );
    if ( targetTabIndex >= 0 ) {
        paneArea_->setCurrentIndex( targetTabIndex );
    }

    followAction->setChecked( *request.enabled );
    return commanderSuccess( {}, automationState() );
}

CommanderResult MainWindow::commanderInvokeAction( const CommanderRequest& request )
{
    if ( request.objectName.isEmpty() ) {
        return commanderFailure( CommanderResultCode::InvalidRequest,
                                 tr( "invoke_action requires an object name." ) );
    }

    auto* action = findChild<QAction*>( request.objectName, Qt::FindChildrenRecursively );
    if ( action == nullptr ) {
        return commanderFailure( CommanderResultCode::NotFound,
                                 tr( "Action %1 was not found." ).arg( request.objectName ) );
    }
    if ( !action->isEnabled() ) {
        return commanderFailure( CommanderResultCode::ExecutionFailed,
                                 tr( "Action %1 is disabled." ).arg( request.objectName ) );
    }
    if ( isUiUserOnly( action ) ) {
        LOG_DEBUG << "Commander invoke_action refused: user-only action "
                  << request.objectName.toStdString();
        return commanderFailure( CommanderResultCode::ExecutionFailed,
                                 tr( "Only the user can operate %1." ).arg( request.objectName ) );
    }

    // Dialog actions may enter a modal event loop. Acknowledge the command first so
    // the caller can inspect and operate that dialog with subsequent UI commands.
    LOG_DEBUG << "Commander invoke_action queued: " << request.objectName.toStdString();
    queueUiActivation( action );
    return commanderSuccess( {}, { { QStringLiteral( "queued" ), true },
                                  { QStringLiteral( "objectName" ), request.objectName } } );
}

CommanderResult MainWindow::closeFileByPath( const QString& filePath )
{
    for ( int index = 0; index < paneArea_->count(); ++index ) {
        auto* widget = qobject_cast<CrawlerWidget*>( paneArea_->widget( index ) );
        if ( widget == nullptr ) {
            continue;
        }

        if ( session_.getFilename( widget ) == filePath ) {
            closeTab( index, ActionInitiator::App );
            return commanderSuccess();
        }
    }

    return commanderFailure( CommanderResultCode::NotFound,
                             tr( "Open file %1 was not found." ).arg( filePath ) );
}

CommanderResult MainWindow::closeUrlBySource( const QString& url )
{
    const auto target
        = std::find_if( remoteFileSources_.cbegin(), remoteFileSources_.cend(),
                        [ &url ]( const auto& entry ) { return entry.second == url; } );
    if ( target == remoteFileSources_.cend() ) {
        return commanderFailure( CommanderResultCode::NotFound,
                                 tr( "Open URL %1 was not found." ).arg( url ) );
    }

    return closeFileByPath( target->first );
}

CommanderResult MainWindow::closeComPortByName( const QString& portName )
{
    for ( int index = 0; index < paneArea_->count(); ++index ) {
        auto* widget = qobject_cast<CrawlerWidget*>( paneArea_->widget( index ) );
        if ( widget == nullptr ) {
            continue;
        }

        const auto fileName = session_.getFilename( widget );
        auto* streamSession = paneArea_->streamSessionForPath( fileName );
        if ( streamSession != nullptr
             && streamSession->captureSettings().portName.compare( portName, Qt::CaseInsensitive )
                    == 0 ) {
            if ( const auto busy = commanderPauseBusy( streamSession ) ) {
                return *busy;
            }
        }
        if ( streamSession == nullptr || !streamSession->isConnectionOpen() ) {
            continue;
        }

        if ( streamSession->captureSettings().portName.compare( portName, Qt::CaseInsensitive )
             == 0 ) {
            streamSession->closeConnection();
            return commanderSuccess();
        }
    }

    return commanderFailure( CommanderResultCode::NotFound,
                             tr( "Open COM port %1 was not found." ).arg( portName ) );
}

void MainWindow::currentTabChanged( int index )
{
    LOG_DEBUG << "currentTabChanged";

    if ( index >= 0 ) {
        auto* crawler_widget = static_cast<CrawlerWidget*>( paneArea_->widget( index ) );
        signalMux_.setCurrentDocument( crawler_widget );
        quickFindMux_.registerSelector( crawler_widget );

        // New tab is set up with fonts etc...
        Q_EMIT optionsChanged();

        updateMenuBarFromDocument( crawler_widget );
        updateTerminalActions();
        updateTitleBar( session_.getFilename( crawler_widget ) );
        updateFavoritesMenu();

        editMenu->setEnabled( true );
    }
    else {
        // No tab left
        signalMux_.setCurrentDocument( nullptr );
        quickFindMux_.registerSelector( nullptr );

        infoLine->hideGauge();
        infoLine->clear();
        showInfoLabels( false );

        updateTitleBar( QString() );

        editMenu->setEnabled( false );
        addToFavoritesAction->setEnabled( false );
        addToFavoritesMenuAction->setEnabled( false );
    }

    updateActionsSendState();
}

void MainWindow::changeQFPattern( const QString& newPattern )
{
    quickFindWidget_.changeDisplayedPattern( newPattern, true );
}

void MainWindow::loadFileNonInteractive( const QString& file_name )
{
    LOG_DEBUG << "loadFileNonInteractive( " << file_name.toStdString() << " )";

    loadFile( file_name );

    // Try to get the window to the front
    // This is a bit of a hack but has been tested on:
    // Qt 5.3 / Gnome / Linux
    // Qt 5.11 / Win10
#ifdef Q_OS_WIN
    const auto isMaximized = isMaximized_;

    if ( isMaximized ) {
        showMaximized();
    }
    else {
        showNormal();
    }

    activateWindow();
    raise();
#else
    Qt::WindowFlags window_flags = windowFlags();
    window_flags |= Qt::WindowStaysOnTopHint;
    setWindowFlags( window_flags );

    raise();
    activateWindow();

    window_flags = windowFlags();
    window_flags &= ~Qt::WindowStaysOnTopHint;
    setWindowFlags( window_flags );
    show();
#endif

    if ( auto currentCrawler = currentCrawlerWidget() ) {
        currentCrawler->setFocus();
    }
}

void MainWindow::registerRemoteFileSource( const QString& filePath,
                                           const QString& normalizedSourceUrl )
{
    if ( filePath.isEmpty() || normalizedSourceUrl.isEmpty() ) {
        return;
    }

    remoteFileSources_[ QFileInfo{ filePath }.absoluteFilePath() ] = normalizedSourceUrl;
}

//
// Events
//

// Closes the application
void MainWindow::closeEvent( QCloseEvent* event )
{
    if ( !isCloseFromTray_ && this->isVisible() && Configuration::get().minimizeToTray() ) {
        event->ignore();
        trayIcon_->show();
        this->hide();
    }
    else {
        scratchPad_.close();
        previewWindow_.close();
        actionsResponsesWindow_.close();
        responsesWindow_.close();

        const auto saveSettings = session_.close();
        if ( saveSettings ) {
            writeSettings();
        }

        closeAll( ActionInitiator::App );
        trayIcon_->hide();
        Q_EMIT windowClosed();

        event->accept();
    }
}

// Minimize handling the application
void MainWindow::changeEvent( QEvent* event )
{
    if ( event->type() == QEvent::WindowStateChange ) {
        isMaximized_ = windowState().testFlag( Qt::WindowMaximized );

        if ( this->windowState() & Qt::WindowMinimized ) {
            if ( Configuration::get().minimizeToTray() ) {
                dispatchToObject(
                    [ this ] {
                        trayIcon_->show();
                        this->hide();
                    },
                    this );
            }
        }
    }
    else if ( event->type() == QEvent::StyleChange ) {
        dispatchToObject(
            [ this ] {
                loadIcons();
                updateOpenedFilesMenu();
                updateFavoritesMenu();
                updateHighlightersMenu();
            },
            this );
    }
    else if ( event->type() == QEvent::LanguageChange ) {
        reTranslateUI();
    }

    QMainWindow::changeEvent( event );
}

// Accepts the drag event if it looks like a filename
void MainWindow::dragEnterEvent( QDragEnterEvent* event )
{
    if ( event->mimeData()->hasFormat( "text/uri-list" ) )
        event->acceptProposedAction();
}

// Tries and loads the file if the URL dropped is local
void MainWindow::dropEvent( QDropEvent* event )
{
    const QList<QUrl> urls = event->mimeData()->urls();

    for ( const auto& url : urls ) {
        auto fileName = url.toLocalFile();
        if ( fileName.isEmpty() )
            continue;

        loadFile( fileName );
    }
}

bool MainWindow::event( QEvent* event )
{
    if ( event->type() == QEvent::WindowActivate ) {
        Q_EMIT windowActivated();
    }
    else if ( event->type() == QEvent::Show ) {
        if ( this->windowHandle() ) {
            std::call_once( screenChangesConnect_, [ this ]() {
                logScreenInfo( this->windowHandle()->screen() );
                connect( this->windowHandle(), &QWindow::screenChanged,
                         [ this ]( QScreen* screen ) { logScreenInfo( screen ); } );
            } );
        }
    }

    return QMainWindow::event( event );
}

//
// Private functions
//

bool MainWindow::extractAndLoadFile( const QString& fileName )
{
    const auto& config = Configuration::get();

    if ( !config.extractArchives() ) {
        return false;
    }

    if ( !config.extractArchivesAlways() ) {
        const auto userChoice = QMessageBox::question( this, tr( "CILogg" ),
                                                       tr( "Extract archive to temp folder?" ) );
        if ( userChoice == QMessageBox::No ) {
            return false;
        }
    }

    const auto decompressAction = Decompressor::action( fileName );

    Decompressor decompressor;
    AtomicFlag decompressInterrupt;

    QProgressDialog progressDialog;
    progressDialog.setLabelText( tr( "Extracting %1" ).arg( fileName ) );
    progressDialog.setRange( 0, 0 );

    connect( &decompressor, &Decompressor::finished,
             [ &progressDialog ]( bool isOk ) { progressDialog.done( isOk ? 0 : 1 ); } );
    connect( &progressDialog, &QProgressDialog::canceled,
             [ &decompressInterrupt, &decompressor ]() {
                 decompressInterrupt.set();
                 decompressor.waitForResult();
             } );

    if ( decompressAction == DecompressAction::Decompress ) {

        auto tempFile = new QTemporaryFile(
            this->tempDir_.filePath( QFileInfo( fileName ).fileName() ), this );

        if ( tempFile->open() && decompressor.decompress( fileName, tempFile, decompressInterrupt )
             && !progressDialog.exec() ) {

            if ( decompressInterrupt ) {
                return false;
            }

            return this->loadFile( tempFile->fileName() );
        }
        else {
            QMessageBox::warning(
                this, tr( "CILogg" ),
                tr( "Failed to decompress %1" ).arg( QDir::toNativeSeparators( fileName ) ) );
        }
    }
    else if ( decompressAction == DecompressAction::Extract ) {
        QTemporaryDir archiveDir{ this->tempDir_.filePath( QFileInfo( fileName ).fileName() ) };
        archiveDir.setAutoRemove( false );
        if ( decompressor.extract( fileName, archiveDir.path(), decompressInterrupt )
             && !progressDialog.exec() ) {

            if ( decompressInterrupt ) {
                return false;
            }

            const auto selectedFiles = QFileDialog::getOpenFileNames(
                this, tr( "Open file from archive" ), archiveDir.path(), tr( "All files (*)" ) );

            for ( const auto& extractedFile : selectedFiles ) {
                this->loadFile( extractedFile );
            }

            return true;
        }
        else {
            QMessageBox::warning(
                this, tr( "CILogg" ),
                tr( "Failed to extract %1" ).arg( QDir::toNativeSeparators( fileName ) ) );
        }
    }

    return false;
}

// Create a CrawlerWidget for the passed file, start its loading
// and update the title bar.
// The loading is done asynchronously.
bool MainWindow::loadFile( const QString& fileName, bool followFile )
{
    LOG_DEBUG << "loadFile ( " << fileName.toStdString() << " )";

    // First check if the file is already open...
    auto* existing_crawler = static_cast<CrawlerWidget*>( session_.getViewIfOpen( fileName ) );

    if ( existing_crawler ) {
        auto* crawlerWindow = qobject_cast<MainWindow*>( existing_crawler->window() );
        crawlerWindow->paneArea_->setCurrentWidget( existing_crawler );
        crawlerWindow->activateWindow();
        return true;
    }

    const auto decompressAction = Decompressor::action( fileName );

    if ( decompressAction == DecompressAction::None || !Configuration::get().extractArchives() ) {
        // Load the file
        loadingFileName = fileName;

        try {
            const auto previousViewContext = [ &fileName ]() {
                const auto& session = SessionInfo::getSynced();
                const auto& windows = session.windows();
                for ( const auto& windowId : windows ) {
                    const auto openedFiles = session.openFiles( windowId );
                    const auto existingContext
                        = std::find_if( openedFiles.begin(), openedFiles.end(),
                                        [ &fileName ]( const auto& context ) {
                                            return context.fileName == fileName;
                                        } );
                    if ( existingContext != openedFiles.end() ) {
                        return existingContext->viewContext;
                    }
                }
                return QString{};
            }();

            CrawlerWidget* crawler_widget = static_cast<CrawlerWidget*>(
                session_.open( fileName, []() { return new CrawlerWidget(); } ) );

            if ( !crawler_widget ) {
                LOG_ERROR << "Can't create crawler for " << fileName.toStdString();
                return false;
            }

            // We won't show the widget until the file is fully loaded
            crawler_widget->hide();

            if ( !previousViewContext.isEmpty() ) {
                LOG_INFO << "Found existing context";
                crawler_widget->setViewContext( previousViewContext );
            }

            // We disable the tab widget to avoid having someone switch
            // tab during loading. (maybe FIXME)
            // paneArea_->setEnabled( false );

            int index = paneArea_->addCrawler( crawler_widget, fileName );
            publishScriptLifecycleEvent( fileName, QStringLiteral( "tab_open" ) );

            // Setting the new tab, the user will see a blank page for the duration
            // of the loading, with no way to switch to another tab
            paneArea_->setCurrentIndex( index );

            addRecentFile( fileName );
            updateOpenedFilesMenu();

            const auto& config = Configuration::get();
            if ( config.anyFileWatchEnabled() && ( followFile || config.followFileOnLoad() ) ) {
                signalCrawlerToFollowFile( crawler_widget );
                followAction->setChecked( true );
            }
        } catch ( ... ) {
            LOG_ERROR << "Can't open file " << fileName.toStdString();
            return false;
        }

        LOG_DEBUG << "Success loading file " << fileName.toStdString();
        return true;
    }
    else {
        return extractAndLoadFile( fileName );
    }
}

// Strips the passed filename from its directory part.
QString MainWindow::strippedName( const QString& fullFileName ) const
{
    return QFileInfo( fullFileName ).fileName();
}

// Return the currently active CrawlerWidget, or NULL if none
CrawlerWidget* MainWindow::currentCrawlerWidget() const
{
    auto current = qobject_cast<CrawlerWidget*>( paneArea_->currentWidget() );

    return current;
}

StreamSession* MainWindow::currentStreamSession() const
{
    const auto* crawler = currentCrawlerWidget();
    if ( !crawler ) {
        return nullptr;
    }
    const auto fileName = session_.getFilename( crawler );
    if ( fileName.isEmpty() ) {
        return nullptr;
    }
    return paneArea_->streamSessionForPath( fileName );
}

void MainWindow::updateActionsSendState()
{
    refreshComTabIndicators();
    updateTerminalActions();
    actionTabsMru_.erase(
        std::remove_if( actionTabsMru_.begin(), actionTabsMru_.end(),
                        [ this ]( const QPointer<StreamSession>& candidate ) {
                            return !candidate || actionsTabIdForSession( candidate ).isEmpty();
                        } ),
        actionTabsMru_.end() );

    QVariantList tabs;
    std::vector<StreamSession*> eligible;
    for ( int index = 0; index < paneArea_->count(); ++index ) {
        auto* candidate = paneArea_->streamSessionForTab( index );
        if ( !isOpenActionsStreamSession( candidate )
             || std::find( eligible.cbegin(), eligible.cend(), candidate ) != eligible.cend() ) {
            continue;
        }
        const auto tabId = paneArea_->tabIdAt( index );
        if ( tabId.isEmpty() ) {
            LOG_DEBUG << "Skipping Actions destination with no stable tab id: index=" << index;
            continue;
        }
        eligible.push_back( candidate );
        tabs.push_back( QVariantMap{
            { QStringLiteral( "tabId" ), tabId },
            { QStringLiteral( "label" ), tr( "%1 (%2)" )
                                             .arg( paneArea_->tabDisplayNameAt( index ),
                                                   candidate->sourceDisplayName() ) } } );
    }

    StreamSession* selected = nullptr;
    for ( const auto& candidate : actionTabsMru_ ) {
        if ( std::find( eligible.cbegin(), eligible.cend(), candidate.data() )
             != eligible.cend() ) {
            selected = candidate.data();
            break;
        }
    }
    if ( selected == nullptr
         && std::find( eligible.cbegin(), eligible.cend(), actionsStreamSession_.data() )
                != eligible.cend() ) {
        selected = actionsStreamSession_.data();
    }
    if ( selected == nullptr && !eligible.empty() ) {
        selected = eligible.front();
    }
    setActionsDestination( selected );
    const auto selectedTabId = actionsTabIdForSession( selected );
    actionsResponsesWindow_.setActionTabs( tabs, selectedTabId );
    actionsResponsesWindow_.setSendAvailable( selected != nullptr );
    LOG_DEBUG << "Actions destinations refreshed: eligible=" << eligible.size()
              << " remembered=" << actionTabsMru_.size() << " selected_tab=" << selectedTabId;
    updateComPortStatus();
}

void MainWindow::setActionsDestination( StreamSession* streamSession )
{
    if ( actionsStreamSession_.data() == streamSession ) {
        return;
    }
    const auto previousTabId = actionsTabIdForSession( actionsStreamSession_ );
    actionsStreamSession_ = streamSession;
    ++actionsDestinationRevision_;
    LOG_DEBUG << "Manual Actions destination changed: previous_tab=" << previousTabId
              << " selected_tab=" << actionsTabIdForSession( streamSession )
              << " revision=" << actionsDestinationRevision_;
}

QString MainWindow::actionsTabIdForSession( const StreamSession* streamSession ) const
{
    if ( streamSession != nullptr ) {
        for ( int index = 0; index < paneArea_->count(); ++index ) {
            if ( paneArea_->streamSessionForTab( index ) == streamSession ) {
                return paneArea_->tabIdAt( index );
            }
        }
    }
    return {};
}

bool MainWindow::isAvailableActionsDestination( const StreamSession* streamSession ) const
{
    return isOpenActionsStreamSession( streamSession )
           && !actionsTabIdForSession( streamSession ).isEmpty();
}

void MainWindow::rememberActionsTab( StreamSession* streamSession )
{
    if ( !isAvailableActionsDestination( streamSession ) ) {
        LOG_DEBUG << "Actions destination was not remembered: no eligible attached tab";
        return;
    }
    actionTabsMru_.erase(
        std::remove_if( actionTabsMru_.begin(), actionTabsMru_.end(),
                        [ streamSession ]( const QPointer<StreamSession>& candidate ) {
                            return !candidate || candidate.data() == streamSession;
                        } ),
        actionTabsMru_.end() );
    actionTabsMru_.insert( actionTabsMru_.begin(), QPointer<StreamSession>{ streamSession } );
    LOG_DEBUG << "Remembered manual Actions destination: tab_id="
              << actionsTabIdForSession( streamSession );
}

void MainWindow::updateComPortStatus()
{
    if ( !comPortField ) {
        return;
    }

    const auto* streamSession = currentStreamSession();
    if ( streamSession && streamSession->isConnectionOpen() ) {
        const auto settings = streamSession->captureSettings();
        auto text = tr( "%1 @ %2" ).arg( settings.portName ).arg( settings.baudRate );
        if ( isOpenActionsStreamSession( streamSession ) ) {
            text += ActionsPortSuffix;
        }
        comPortField->setText( text );
        comPortField->setVisible( true );
    }
    else {
        comPortField->clear();
        comPortField->setVisible( false );
    }
}

void MainWindow::refreshComTabIndicators()
{
    for ( int index = 0; index < paneArea_->count(); ++index ) {
        auto* widget = qobject_cast<CrawlerWidget*>( paneArea_->widget( index ) );
        if ( widget == nullptr ) {
            continue;
        }

        const auto filePath = session_.getFilename( widget );
        if ( filePath.isEmpty() ) {
            continue;
        }

        const auto* streamSession = paneArea_->streamSessionForPath( filePath );
        paneArea_->setTabActionsPort( filePath, isActionsStreamSession( streamSession ) );
    }
}

bool MainWindow::isActionsStreamSession( const StreamSession* streamSession ) const
{
    return streamSession != nullptr && streamSession->actionsEnabled();
}

bool MainWindow::isOpenActionsStreamSession( const StreamSession* streamSession ) const
{
    return isActionsStreamSession( streamSession ) && streamSession->isConnectionOpen();
}

// Update the title bar.
void MainWindow::updateTitleBar( const QString& file_name )
{
    QString shownName = tr( "Untitled" );
    if ( !file_name.isEmpty() ) {
        shownName = strippedName( file_name );
    }

    QString indexPart = "";
    if ( session_.windowIndex() > 0 ) {
        indexPart = QString( " #%1" ).arg( session_.windowIndex() + 1 );
    }

    setWindowTitle( tr( "%1 - %2%3" ).arg( shownName, tr( "CILogg" ), indexPart ) + tr( " (build " )
                    + kloggVersion() + ")" );
}

void MainWindow::addRecentFile( const QString& fileName )
{
    auto& recentFiles = RecentFiles::getSynced();
    recentFiles.addRecent( fileName );
    recentFiles.save();
    updateRecentFileActions();
}

// Updates the actions for the recent files.
// Must be called after having added a new name to the list.
void MainWindow::updateRecentFileActions()
{
    auto& recentFiles = RecentFiles::get();
    QStringList recent_files = recentFiles.recentFiles();
    int recent_files_max_items = recentFiles.getNumberItemsToShow();

    if ( recentFiles.recentFiles().count() > 0 ) {
        recentFilesMenu->setEnabled( true );
        for ( auto j = 0; j < MAX_RECENT_FILES; ++j ) {
            const auto actionIndex = static_cast<size_t>( j );
            if ( j < recent_files_max_items ) {
                int key = j + ( ( j < 9 ) ? 0x31 : ( 0x61 - 9 ) ); // shortcuts: 1..9 next a,b...
                QString text
                    = tr( "&%1 %2" ).arg( QChar( key ) ).arg( strippedName( recent_files[ j ] ) );
                recentFileActions[ actionIndex ]->setText( text );
                recentFileActions[ actionIndex ]->setToolTip( recent_files[ j ] );
                recentFileActions[ actionIndex ]->setData( recent_files[ j ] );
                recentFileActions[ actionIndex ]->setVisible( true );
            }
            else {
                recentFileActions[ actionIndex ]->setVisible( false );
            }
        }
    }
    else {
        recentFilesMenu->setEnabled( false );
    }

    // separatorAction->setVisible(!recentFiles.isEmpty());
}

// Clear the list of the recent files
void MainWindow::clearRecentFileActions()
{
    auto& recentFiles = RecentFiles::getSynced();
    recentFiles.removeAll();
    recentFiles.save();
    updateRecentFileActions();
}
// Update our menu bar to match the settings of the crawler
// (used when the tab is changed)
void MainWindow::updateMenuBarFromDocument( const CrawlerWidget* crawler )
{
    const auto encodingMib = crawler->encodingMib();

    auto encodingActions = encodingGroup->actions();
    auto encodingItem = std::find_if( encodingActions.begin(), encodingActions.end(),
                                      [ &encodingMib ]( const auto& action ) {
                                          return ( !encodingMib && !action->data().isValid() )
                                                 || ( encodingMib && action->data().isValid()
                                                      && *encodingMib == action->data().toInt() );
                                      } );

    if ( encodingItem != encodingActions.end() ) {
        ( *encodingItem )->setChecked( true );
    }

    followAction->setChecked( crawler->isFollowEnabled() );
    textWrapAction->setChecked( crawler->isTextWrapEnabled() );
}

// Update the top info line from the session
void MainWindow::updateInfoLine()
{
    QLocale defaultLocale;

    // Following should always work as we will only receive enter
    // this slot if there is a crawler connected.
    QString current_file
        = QDir::toNativeSeparators( session_.getFilename( currentCrawlerWidget() ) );

    uint64_t fileSize;
    uint64_t fileNbLine;
    QDateTime lastModified;

    session_.getFileInfo( currentCrawlerWidget(), &fileSize, &fileNbLine, &lastModified );

    infoLine->setText( current_file );
    infoLine->setPath( current_file );
    sizeField->setText( readableSize( fileSize ) );
    encodingField->setText( currentCrawlerWidget()->encodingText() );

    if ( lastModified.isValid() ) {
        const QString date = defaultLocale.toString( lastModified, QLocale::NarrowFormat );
        dateField->setText( tr( "modified on %1" ).arg( date ) );
        dateField->show();
    }
    else {
        dateField->hide();
    }
}

void MainWindow::updateOpenedFilesMenu()
{
    openedFilesMenu->clear();

    const auto& files = session_.openedFiles();

    openedFilesMenu->setEnabled( !files.empty() );

    openedFilesMenu->addAction( selectOpenFileAction );
    openedFilesMenu->addSeparator();

    for ( const auto& file : files ) {
        const auto displayFile = DisplayFilePath{ file };
        auto action = openedFilesMenu->addAction( displayFile.displayName() );

        action->setActionGroup( openedFilesGroup );
        action->setToolTip( displayFile.nativeFullPath() );
        action->setData( displayFile.fullPath() );
    }

    selectOpenFileAction->setDisabled( files.empty() );
}

void MainWindow::updateHighlightersMenu()
{
    highlightersMenu->clearHighlightersMenu();
    highlightersMenu->createHighlightersMenu();
    highlightersMenu->addAction( editHighlightersAction, true );
    highlightersMenu->populateHighlightersMenu();
}

void MainWindow::updateFavoritesMenu()
{
    favoritesMenu->clear();

    favoritesMenu->addAction( addToFavoritesMenuAction );
    favoritesMenu->addAction( removeFromFavoritesAction );

    addToFavoritesMenuAction->setIcon( iconLoader_.load( "icons8-star" ) );

    using namespace klogg::mainwindow;

    addToFavoritesAction->setText(
        QApplication::translate( "klogg::mainwindow::action", action::addToFavoritesText ) );
    addToFavoritesAction->setIcon( iconLoader_.load( "icons8-star" ) );
    addToFavoritesAction->setData( true );

    const auto& favorites = FavoriteFiles::getSynced().favorites();
    auto crawler = currentCrawlerWidget();

    addToFavoritesAction->setEnabled( crawler != nullptr );
    addToFavoritesMenuAction->setEnabled( crawler != nullptr );
    removeFromFavoritesAction->setEnabled( !favorites.empty() );

    if ( crawler ) {
        const auto path = session_.getFilename( crawler );
        if ( std::any_of( favorites.begin(), favorites.end(), FullPathComparator( path ) ) ) {

            addToFavoritesAction->setText( QApplication::translate(
                "klogg::mainwindow::action", action::removeFromFavoritesText ) );
            addToFavoritesAction->setIcon( iconLoader_.load( "icons8-star-filled" ) );
            addToFavoritesAction->setData( false );

            addToFavoritesMenuAction->setEnabled( false );
            addToFavoritesMenuAction->setIcon( iconLoader_.load( "icons8-star-filled" ) );
        }
    }

    favoritesMenu->addSeparator();

    for ( const auto& file : favorites ) {
        auto action = favoritesMenu->addAction( file.displayName() );

        action->setActionGroup( favoritesGroup );
        action->setToolTip( file.nativeFullPath() );
        action->setData( file.fullPath() );
    }
}

void MainWindow::addToFavorites()
{
    if ( const auto crawler = currentCrawlerWidget() ) {
        auto& favorites = FavoriteFiles::get();
        const auto path = session_.getFilename( crawler );

        if ( addToFavoritesAction->data().toBool() ) {
            favorites.add( path );
        }
        else {
            favorites.remove( path );
        }

        favorites.save();

        updateFavoritesMenu();
    }
}

void MainWindow::removeFromFavorites()
{
    const auto& favoriteFiles = FavoriteFiles::get();
    const auto& favorites = favoriteFiles.favorites();
    QStringList files;
    std::transform( favorites.cbegin(), favorites.cend(), std::back_inserter( files ),
                    []( const auto& f ) { return f.nativeFullPath(); } );

    auto currentIndex = 0;

    if ( const auto crawler = currentCrawlerWidget() ) {
        const auto currentPath = session_.getFilename( crawler );
        const auto currentItem
            = std::find_if( favorites.begin(), favorites.end(), FullPathComparator( currentPath ) );
        if ( currentItem != favorites.end() ) {
            currentIndex = static_cast<int>( std::distance( favorites.begin(), currentItem ) );
        }
    }

    bool ok = false;
    const auto pathToRemove = QInputDialog::getItem( this, tr( "Remove from favorites" ),
                                                     tr( "Select item to remove from favorites" ),
                                                     files, currentIndex, false, &ok );
    if ( ok ) {
        removeFromFavorites( pathToRemove );
    }
}

void MainWindow::removeFromFavorites( const QString& pathToRemove )
{
    auto& favoriteFiles = FavoriteFiles::get();
    const auto& favorites = favoriteFiles.favorites();
    const auto selectedFile = std::find_if( favorites.begin(), favorites.end(),
                                            [ pathToRemove ]( const DisplayFilePath& f ) {
                                                return f.nativeFullPath() == pathToRemove;
                                            } );

    if ( selectedFile != favorites.end() ) {
        favoriteFiles.remove( selectedFile->fullPath() );
        favoriteFiles.save();
        updateFavoritesMenu();
    }
}

void MainWindow::removeFromRecent( const QString& pathToRemove )
{
    auto& recentFiles = RecentFiles::get();
    recentFiles.removeRecent( pathToRemove );
    recentFiles.save();
    updateRecentFileActions();
}

void MainWindow::selectOpenedFile()
{
    auto openedFilesPaths = session_.openedFiles();
    std::vector<DisplayFilePath> openedFiles;
    openedFiles.reserve( openedFilesPaths.size() );
    std::transform( openedFilesPaths.cbegin(), openedFilesPaths.cend(),
                    std::back_inserter( openedFiles ),
                    []( const auto& path ) { return DisplayFilePath{ path }; } );

    QStringList filesToShow;
    std::transform( openedFiles.cbegin(), openedFiles.cend(), std::back_inserter( filesToShow ),
                    []( const auto& f ) { return f.nativeFullPath(); } );

    auto selectFileDialog = std::make_unique<QDialog>( this );
    selectFileDialog->setWindowTitle( tr( "CILogg -- switch to file" ) );
    selectFileDialog->setMinimumWidth( 800 );
    selectFileDialog->setMinimumHeight( 600 );

    auto filesModel = std::make_unique<QStringListModel>( filesToShow, selectFileDialog.get() );
    auto filteredModel = std::make_unique<QSortFilterProxyModel>( selectFileDialog.get() );
    filteredModel->setSourceModel( filesModel.get() );

    auto filesView = std::make_unique<QListView>();
    filesView->setModel( filteredModel.get() );
    filesView->setEditTriggers( QAbstractItemView::NoEditTriggers );
    filesView->setSelectionMode( QAbstractItemView::SingleSelection );

    auto filterEdit = std::make_unique<QLineEdit>();
    auto buttonBox
        = std::make_unique<QDialogButtonBox>( QDialogButtonBox::Ok | QDialogButtonBox::Cancel );

    connect( buttonBox.get(), &QDialogButtonBox::accepted, selectFileDialog.get(),
             &QDialog::accept );
    connect( buttonBox.get(), &QDialogButtonBox::rejected, selectFileDialog.get(),
             &QDialog::reject );

    connect( filterEdit.get(), &QLineEdit::textEdited,
             [ model = filteredModel.get(), view = filesView.get() ]( const QString& filter ) {
                 model->setFilterWildcard( filter );
                 model->invalidate();
                 view->selectionModel()->select( model->index( 0, 0 ),
                                                 QItemSelectionModel::SelectCurrent );
             } );

    dispatchToObject( [ edit = filterEdit.get() ]() { edit->setFocus(); }, filterEdit.get() );

    connect( selectFileDialog.get(), &QDialog::finished,
             [ this, openedFiles, dialog = selectFileDialog.get(), model = filteredModel.get(),
               view = filesView.get() ]( auto result ) {
                 dialog->deleteLater();
                 if ( result != QDialog::Accepted || !view->selectionModel()->hasSelection() ) {
                     return;
                 }
                 const auto& selectedPath
                     = model->data( view->selectionModel()->selectedIndexes().front() ).toString();
                 const auto selectedFile
                     = std::find_if( openedFiles.begin(), openedFiles.end(),
                                     [ selectedPath ]( const DisplayFilePath& f ) {
                                         return f.nativeFullPath() == selectedPath;
                                     } );

                 if ( selectedFile != openedFiles.end() ) {
                     loadFile( selectedFile->fullPath() );
                 }
             } );

    auto layout = std::make_unique<QVBoxLayout>();
    layout->addWidget( filesView.release() );
    layout->addWidget( filterEdit.release() );
    layout->addWidget( buttonBox.release() );

    selectFileDialog->setLayout( layout.release() );
    selectFileDialog->setModal( true );
    selectFileDialog->open();

    filesModel.release();
    filteredModel.release();
    selectFileDialog.release();
}

void MainWindow::showInfoLabels( bool show )
{
    for ( auto separator : infoToolbarSeparators ) {
        separator->setVisible( show );
    }
    if ( comPortField ) {
        comPortField->setVisible( show && !comPortField->text().isEmpty() );
    }
    if ( !show ) {
        sizeField->clear();
        dateField->clear();
        encodingField->clear();
        lineNbField->clear();
        if ( comPortField ) {
            comPortField->clear();
        }
    }
}

// Write settings to permanent storage
void MainWindow::writeSettings()
{
    // Save the session
    // Generate the ordered list of widgets and their topLine
    std::vector<SaveFileInfo> widget_list;
    std::map<const QWidget*, int> savedIndexByWidget;
    for ( int i = 0; i < paneArea_->count(); ++i ) {
        auto view = qobject_cast<const CrawlerWidget*>( paneArea_->widget( i ) );
        if ( view == nullptr ) {
            LOG_WARNING << "Skipping non-crawler tab while saving session at index " << i;
            continue;
        }

        auto context = view->context();
        if ( !context ) {
            LOG_WARNING << "Skipping tab with missing context while saving session at index " << i;
            continue;
        }

        QString streamContext;
        QString scriptContext;
        const auto fileName = session_.getFilename( view );
        if ( auto* streamSession = paneArea_->streamSessionForPath( fileName ) ) {
            if ( streamSession->isConnectionOpen() || streamSession->isPaused() ) {
                streamContext = serializeSerialCaptureSettings( streamSession->captureSettings() );
                LOG_DEBUG << "Saving COM session for " << fileName.toStdString()
                          << ", paused=" << streamSession->isPaused();
            }
        }
        scriptContext = scriptContextForTab( i );

        savedIndexByWidget.emplace( view, static_cast<int>( widget_list.size() ) );
        widget_list.emplace_back( view, 0UL, std::move( context ), streamContext, scriptContext );
    }
    auto& sessionInfo = SessionInfo::getSynced();
    sessionInfo.setGlobalScriptContext( globalScriptContext() );
    sessionInfo.setDockState( session_.windowId(), saveState( 1 ) );
    sessionInfo.setPaneLayout( session_.windowId(), capturePaneLayout( savedIndexByWidget ) );
    // WindowSession::save() reloads SessionInfo; publish these fields first.
    sessionInfo.save();
    session_.save( widget_list, saveGeometry() );
}

// Read settings from permanent storage
void MainWindow::readSettings()
{
    // Get and restore the session
    // auto& session = SessionInfo::getSynced();
    /*
     * FIXME: should be in the session
    crawlerWidget->restoreState( session.crawlerState() );
    */

    // History of recent files
    StartupProgress::advance( tr( "Loading recent files" ), tr( "Restoring recent files list" ) );
    RecentFiles::getSynced();
    updateRecentFileActions();

    StartupProgress::advance( tr( "Loading favorites" ), tr( "Restoring favorite files list" ) );
    FavoriteFiles::getSynced();
    updateFavoritesMenu();

    StartupProgress::advance( tr( "Loading highlighters" ),
                              tr( "Restoring and compiling highlighter sets" ) );
    LOG_DEBUG << "Using the initialized highlighter collection for this main window";
    auto& highlighterCollection = HighlighterSetCollection::get();
    auto& highlighterSets = highlighterCollection.highlighterSets();
    for ( auto& highlighterSet : highlighterSets ) {
        StartupProgress::advance( tr( "Loading highlighter set" ), highlighterSet.name() );
        auto& highlighters = highlighterSet.highlighters();
        for ( auto& highlighter : highlighters ) {
            const auto highlighterName
                = highlighter.pattern().isEmpty() ? tr( "<empty pattern>" ) : highlighter.pattern();
            StartupProgress::advance( tr( "Compiling highlighter" ), highlighterName );
            highlighter.compile();
        }
        // The views highlight with the combined active set, which compiles in the background
        // (#246); compiling each set here only cost startup time on the GUI thread.
    }
    updateHighlightersMenu();

    StartupProgress::advance( tr( "Loading predefined filters" ),
                              tr( "Restoring predefined filters" ) );
    auto& predefinedFiltersCollection = PredefinedFiltersCollection::getSynced();
    const auto predefinedFilters = predefinedFiltersCollection.getFilters();
    for ( const auto& filter : predefinedFilters ) {
        const auto filterName = filter.name.isEmpty() ? filter.pattern.left( 64 ) : filter.name;
        StartupProgress::advance( tr( "Loading predefined filter" ), filterName );
        if ( filter.useRegex ) {
            QRegularExpression expression( filter.pattern,
                                           QRegularExpression::UseUnicodePropertiesOption );
            if ( !expression.isValid() ) {
                LOG_WARNING << "Invalid predefined filter regex " << filterName << ": "
                            << expression.errorString();
            }
        }
    }
}

void MainWindow::displayQuickFindBar( QuickFindMux::QFDirection direction )
{
    LOG_DEBUG << "MainWindow::displayQuickFindBar";

    // Warn crawlers so they can save the position of the focus in order
    // to do incremental search in the right view.
    Q_EMIT enteringQuickFind();

    const auto crawler = currentCrawlerWidget();
    if ( crawler != nullptr && crawler->isPartialSelection() ) {
        auto selection = crawler->getSelectedText();
        if ( !selection.isEmpty() ) {
            quickFindWidget_.changeDisplayedPattern( selection, false );
        }
    }

    quickFindMux_.setDirection( direction );
    quickFindWidget_.userActivate();
}

void MainWindow::logScreenInfo( QScreen* screen )
{
    LOG_INFO << "screen changed for " << session_.windowIndex();
    if ( screen == nullptr ) {
        return;
    }

    LOG_INFO << "screen name " << screen->name();
    LOG_INFO << "screen size " << screen->size().width() << "x" << screen->size().height();
    LOG_INFO << "screen ratio " << screen->devicePixelRatio();
    LOG_INFO << "screen logical dpi " << screen->logicalDotsPerInch();
    LOG_INFO << "screen physical dpi " << screen->physicalDotsPerInch();
}

void MainWindow::generateDump()
{
    const auto userAction = QMessageBox::warning(
        this, tr( "CILogg - generate crash dump" ),
        tr( "This will shutdown CILogg and generate diagnostic crash dump. Continue?" ),
        QMessageBox::Yes | QMessageBox::No, QMessageBox::No );

    if ( userAction == QMessageBox::Yes ) {
        throw std::logic_error( "test dump" );
    }
}
