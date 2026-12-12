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

#ifndef MAINWINDOW_H
#define MAINWINDOW_H

#include <QElapsedTimer>
#include <QMainWindow>
#include <QMap>
#include <QMenu>
#include <QPointer>
#include <QSystemTrayIcon>
#include <QTemporaryDir>
#include <QTimer>

#include <QTranslator>
#include <array>
#include <map>
#include <memory>
#include <mutex>
#include <vector>

#include "actionsresponseswindow.h"
#include "commander.h"
#include "configuration.h"
#include "crawlerwidget.h"
#include "downloader.h"
#include "iconloader.h"
#include "logpane.h"
#include "panemenuhost.h"
#include "pathline.h"
#include "pluginmenuhost.h"
#include "previewwindow.h"
#include "quickfindmux.h"
#include "quickfindwidget.h"
#include "session.h"
#include "signalmux.h"
#include "tabbedcrawlerwidget.h"
#include "tabbedscratchpad.h"
#include "viewmenuhost.h"
class RegexLabDock;
class PreviewDecoderSettingsDialog;
class ValueCountDock;
class AiAskDock;

class QAction;
class QActionGroup;
class QLabel;
class Session;
class RecentFiles;
class HighlightersMenu;
class StreamSession;
class ScriptSupervisor;
class VersionChecker;
class PluginUiController;
struct PluginMenuContext;
namespace cilogg::plugins { class PluginManager; }
struct SerialCaptureSettings;

// Main window of the application, creates menus, toolbar and
// the CrawlerWidget
class MainWindow : public QMainWindow,
                   public PaneMenuHost,
                   public PluginMenuHost,
                   public ViewMenuHost {
    Q_OBJECT

  public:
    explicit MainWindow( WindowSession session );
    ~MainWindow() override;

    // The pane commands in the context menu of a log view.
    void populatePaneMenu( QMenu& menu, QWidget* origin ) override;
    // Issue #292: the View menu settings in the context menu of a log view.
    ViewToggles viewToggles( QWidget* origin, bool filteredView ) override;
    // E17b: the plugin entries of a log view's context menu (location `log`).
    bool hasPluginLogEntries() const override;
    QList<QAction*> addPluginLogEntries( QMenu& menu, QAction* before, QWidget* origin,
                                         const LogSelection& selection ) override;
    void removePluginLogEntries( QMenu& menu, const QList<QAction*>& entries ) override;
    // The context of a plugin menu location for a tab of this window (the focused tab when
    // `tabId` is empty); for `log`, the selection of that tab's focused log view, or `lines` (file
    // line ranges) when given.
    PluginMenuContext pluginMenuContext( const QString& location, const QString& tabId = {},
                                         const QList<QPair<qint64, qint64>>& lines = {} ) const;
    // CILogg's own shortcuts in portable text with what owns them (for plugin shortcuts).
    std::map<QString, QString> hostShortcutKeys() const;
    // Registers the plugin shortcuts of this window again (plugins or shortcuts changed).
    void updatePluginShortcuts();

    // Split panes. The current tab of the active pane is the window's focused tab; tab indices
    // count tabs pane by pane in layout order.
    enum class PaneTabsOnClose { Ask, Close, Move };
    LogPane* activePane() const;
    std::vector<LogPane*> panes() const;
    LogPane* paneForTabId( const QString& tabId ) const;
    // Returns the new pane, or nullptr when the window already has the maximum of panes.
    LogPane* splitPane( LogPane* pane, Qt::Orientation orientation );
    // Moves a tab to `target` at `index` of its tab row (-1: at the end).
    bool moveTabToPane( const QString& tabId, LogPane* target, int index = -1 );
    LogPane* moveTabToNewPane( const QString& tabId, Qt::Orientation orientation );
    // U16c: opens local files in `pane` (files dropped on it); a file already open is shown where
    // it is.
    void openFilesInPane( LogPane* pane, const QStringList& paths );
    // A pane with tabs asks whether to close its tabs or move them to the neighbouring pane
    // (PaneTabsOnClose::Ask); automation passes Close or Move.
    bool closePane( LogPane* pane, PaneTabsOnClose tabs = PaneTabsOnClose::Ask );
    void mergeAllPanes();

    // Re-install the geometry stored in config file
    // (should be done before 'Widget::show()')
    void reloadGeometry();
    // Re-load the files from the previous session
    void reloadSession( int preferredFileIndex = -1 );
    bool saveProject( const QString& path, QString* errorMessage = nullptr );
    bool loadProject( const QString& path, QString* errorMessage = nullptr );
    // Loads the initial file (parameter passed or from config file)
    void loadInitialFile( QString fileName, bool followFile );
    bool isStartupReadyForDisplay() const;
    CommanderResult executeCommanderRequest( const CommanderRequest& request );
    QVariantMap commanderWindowInfo() const;
    QVariantMap automationSnapshot() const;
    QVariantMap automationTree() const;
    QVariantList automationActions() const;
    QVariantMap automationState() const;
    QVariantMap automationUiTree() const;
    void refreshScriptStatusIndicators();
    void setVersionChecker( VersionChecker& checker );
    void setPluginManager( cilogg::plugins::PluginManager& manager,
                           std::function<CommanderResult( const CommanderRequest& )> executor );
    QVariantMap pluginContext( const CommanderRequest& request ) const;

    // Lets the analysis docks list the tabs of every window and reach them: `sources` lists all
    // open tabs (see analysisSources()), `executor` routes a request to the window that owns its
    // tab, and `windowForTab` finds that window.
    void setApplicationSources( std::function<QVariantList()> sources,
                                std::function<CommanderResult( const CommanderRequest& )> executor,
                                std::function<MainWindow*( const QString& tabId )> windowForTab );
    // This window's tabs as analysis sources: tabId, filePath, label, windowIndex, tabIndex and
    // focused (the current tab of the active window).
    QVariantList analysisSources( int windowIndex, bool activeWindow ) const;
    // Shows result `physicalLine` of analysis job `jobId` in the tab the job ran on.
    CommanderResult navigateToAnalysisResult( const QString& jobId, quint64 physicalLine );
    // Applies a Regex Lab pattern to the request's tab (the current tab when empty), in the
    // window that holds it, keeping that viewer's search options.
    CommanderResult applyAnalysisSearch( const CommanderRequest& request );
    bool hasTab( const QString& tabId ) const;
    // U15b: every window's tabs for the source pickers of this window's tools; "focused" is this
    // window's current tab (the active pane's).
    QVariantList toolSources() const;
    // The plugin context of a source (focused, tab:<id>, file:<path>) for a plugin view of this
    // window: the chosen tab's context with this window's id. A file that is not open is opened
    // here first. Empty, with *error, when the source cannot be used.
    QVariantMap pluginContextForSource( const QString& source, QString* error );
    // Search state of one of this window's tabs: tabId, filePath, windowIndex, tabIndex,
    // matches, complete. Empty if the tab is not here.
    QVariantMap tabSearchStatus( const QString& tabId ) const;
    // Opens a line of a source in the Preview window (U15b Preview picker).
    CommanderResult previewSourceLine( const QString& source, quint64 line );

    void reTranslateUI();

    // The anchor of "Plugins: packing, repositories and updates" in DOCUMENTATION.md.
    static constexpr const char* PluginRepositoriesGuideAnchor = "plugin-repositories-guide";
    // Help > Documentation in its own window, scrolled to `anchor` when one is given.
    void showDocumentation( const QString& anchor );

    static int installLanguage( QString lang );

  public Q_SLOTS:
    // Load a file in a new tab (non-interactive)
    // (for use from e.g. IPC)
    void loadFileNonInteractive( const QString& file_name );

  protected:
    void closeEvent( QCloseEvent* event ) override;
    void changeEvent( QEvent* event ) override;

    // Drag and drop support
    void dragEnterEvent( QDragEnterEvent* event ) override;
    void dropEvent( QDropEvent* event ) override;

    bool event( QEvent* event ) override;

  private:
    enum class ActionInitiator { User, App };

  private Q_SLOTS:
    void open();
    void openComPort();
    void openFileFromRecent( QAction* action );
    void openFileFromFavorites( QAction* action );
    void switchToOpenedFile( QAction* action );
    void closeTab( ActionInitiator initiator );
    void closeAll( ActionInitiator initiator );
    void selectAll();
    void copy();
    void find();
    void clearLog();
    void copyFullPath();
    void openContainingFolder();
    void openInEditor();
    void openClipboard();
    void openUrl();
    void editHighlighters();
    void editPredefinedFilters( const QString& newFilter = {} );
    void openImportPreviewsDialog();
    void openImportActionsDialog();
    void options();
    void about();
    void aboutQt();
    void documentation();
    void showScratchPad();
    void showPreviewer();
    void showActionsResponses();
    void showResponses();
    void showScriptRunner();
    void showScenarioRunner();
    void showLabQueue();
    void showRegexLabForSelection();
    // Ask AI (#261) from the log view context menu.
    void showAiAskForSelection();
    void showAiSimilarForSelection();
    // The current tab finished loading: preview it again if the Ask AI panel is open.
    void refreshAiPreview();
    void sendToScratchpad( QString );
    void replaceDataInScratchpad( QString );
    void sendToPreview( QString rawLine, QString previewNameOrAuto );
    void sendPreparedToPreview( PreparedPreview prepared, QString previewNameOrAuto );
    // The search line's "In all open tabs" option (U15b).
    void searchAllOpenTabs( CommanderRequest request );
    void showPreviewDecoderSettings();
    void sendActionById( int actionId );
    void sendActionByIdWithParameters( int actionId, const QVariantMap& parameters );
    void encodingChanged( QAction* action );
    void addToFavorites();
    void removeFromFavorites();
    void selectOpenedFile();
    void generateDump();

    // Change the view settings
    void toggleOverviewVisibility( bool isVisible );
    void toggleMainLineNumbersVisibility( bool isVisible );
    void toggleFilteredLineNumbersVisibility( bool isVisible );

    // Change the follow mode checkbox and send the followSet signal down
    void changeFollowMode( bool follow );

    // Update the selection information displayed in the status bar.
    // Must be passed as the internal (starts at 0) line number.
    void lineNumberHandler( LineNumber startLine, LinesCount nLines, LineColumn startCol,
                            LineLength nSymbols );

    // Save current search in line edit as predefined filter.
    // Opens dialog with new entry.
    void newPredefinedFilterHandler( QString newFilter );

    // Instructs the widget to update the loading progress gauge
    void updateLoadingProgress( int progress );
    // Instructs the widget to display the 'normal' status bar,
    // without the progress gauge and with file info
    // or an error recovery when loading is finished
    void handleLoadingFinished( LoadingStatus status );

    // Update quick find searchable
    void handleFilteredViewChanged();

    // Close the tab with the passed index
    void closeTab( int index, ActionInitiator initiator );
    // Setup the tab with current index for view
    void currentTabChanged( int index );
    void startNewStreamFileForTab( int tab );
    void closeStreamConnectionForTab( int tab );
    void pauseStreamConnectionForTab( int tab );
    void resumeStreamConnectionForTab( int tab );

    // Instructs the widget to change the pattern in the QuickFind widget
    // and confirm it.
    void changeQFPattern( const QString& newPattern );

  Q_SIGNALS:
    // Is emitted when new settings must be used
    void optionsChanged();
    // Is emitted when the 'follow' option is enabled/disabled
    void followSet( bool checked );
    // Is emitted when the 'text wrap' option is enabled/disabled
    void textWrapSet( bool checked );
    // Is emitted before the QuickFind box is activated,
    // to allow crawlers to get search in the right view.
    void enteringQuickFind();
    // Emitted when the quickfind bar is closed.
    void exitingQuickFind();

    void newWindow();
    void windowActivated();
    void windowClosed();
    void exitRequested();

  private:
    struct ComCaptureStartOptions {
        static ComCaptureStartOptions interactive() { return { true, false, false }; }
        static ComCaptureStartOptions restore() { return { true, true, true }; }

        bool showErrors = true;
        bool nonBlockingErrors = false;
        bool restoreMode = false;
    };

    void createActions();
    void createPaneActions();
    void retranslatePaneActions();
    void addPaneMenuEntries();
    void updatePaneActions();
    void populateMoveToPaneMenu( QMenu* menu, const QString& tabId );
    void extendTabContextMenu( QMenu& menu, LogPane* pane, int index );
    // Split, move this tab (when `tabId` is set), close, equalize and merge, for `pane`.
    void addPaneCommands( QMenu& menu, LogPane* pane, const QString& tabId,
                          const QString& moveMenuObjectName );
    // The context menu of a pane without tabs.
    void populateEmptyPaneMenu( QMenu& menu, LogPane* pane );
    QString paneTitle( const LogPane* pane ) const;
    QString paneLimitMessage() const;
    // Closing tabs on behalf of automation (ActionInitiator::App) leaves the recent files alone.
    bool closePane( LogPane* pane, PaneTabsOnClose tabs, ActionInitiator initiator );
    // Pane state for get_info / dump_state and the pane commands (U16b).
    QVariantList commanderPaneList() const;
    QVariantList paneOrientationPath( LogPane* pane ) const;
    QVariantMap commanderPaneLayout() const;
    QVariantMap commanderPanePayload( LogPane* pane ) const;
    LogPane* commanderTargetPane( const CommanderRequest& request, bool allowTab, bool allowActive,
                                  CommanderResult* failure ) const;
    std::optional<CommanderResult> commanderRejectTabSelector( const CommanderRequest& request ) const;
    CommanderResult commanderSplitPane( const CommanderRequest& request );
    CommanderResult commanderFocusPane( const CommanderRequest& request );
    CommanderResult commanderClosePane( const CommanderRequest& request );
    CommanderResult commanderMergePanes( const CommanderRequest& request );
    CommanderResult commanderMoveTab( const CommanderRequest& request );
    // UT02a read-only terminal inspection (mainwindowterminal.cpp). The GUI controls exist only
    // in builds with KLOGG_ENABLE_TERMINAL; without it the commands report feature_disabled.
    CommanderResult commanderTerminal( const CommanderRequest& request );
    void createTerminalActions();
    void updateTerminalActions();
    void updateTerminalPresentation( CrawlerWidget* crawler );
    // After a tab lost its session: every tab of that file shows its log again.
    void updateTerminalPresentationsForPath( const QString& filePath );
    CommanderResult runTerminalGuiRequest( CrawlerWidget* crawler, CommanderRequest request );
    // UT03a typing commands (terminal builds only); the GUI controls use the same route.
    CommanderResult commanderTerminalInput( const CommanderRequest& request, CrawlerWidget* crawler,
                                            StreamSession* session, const QString& tabId );
    void runTerminalGuiSwitch( CommanderAction action, bool checked, const QString& refusal );
    QAction* terminalInspectAction_ = nullptr;
    QAction* terminalAutomationAction_ = nullptr;
    // UT03a: "Type into device" (arms the viewport) and "Allow automation to type".
    QAction* terminalInputAction_ = nullptr;
    QAction* terminalInputPermissionAction_ = nullptr;
    QString capturePaneLayout( const std::map<const QWidget*, int>& savedIndexByWidget ) const;
    bool applySavedPaneLayout( PaneLayout& layout, std::map<int, LogPane*>& paneBySavedIndex );
    void restorePaneSelection( const PaneLayout& layout, const OpenedFilesList& openedFiles );
    void createRegexLab();
    void createValueCounts();
    void createAiAsk();
    void updateAiAvailability();
    CommanderResult commanderAi( const CommanderRequest& request );
    CommanderResult commanderFormats( const CommanderRequest& request );
    // Semantic search with local embeddings (#351), mainwindowaiembed.cpp.
    CommanderResult commanderAiIndex( const CommanderRequest& request );
    CommanderResult commanderAiSimilar( const CommanderRequest& request );
    CommanderResult navigateToAiLine( const QString& entryId, quint64 line );
    CommanderResult commanderValueCounts( const CommanderRequest& request );
    CommanderResult commanderValueCountResult( const CommanderRequest& request );
    CommanderResult commanderRegexLab( const CommanderRequest& request );
    void loadIcons();
    void createMenus();
    void createConfigurationActions();
    void exportConfiguration( int kind );
    QMap<QString, QString> registeredExports_;
    QString projectPath_;
    bool projectWindowActive_ = true;
    void rebuildComPortsMenu();
    void createToolBars();
    void createTrayIcon();
    void readSettings();
    void writeSettings();
    CommanderResult closeTabById( const QString& tabId );
    CommanderResult closeTabByIndex( int tabIndex );
    CommanderResult focusTabById( const QString& tabId );
    CommanderResult focusTabByIndex( int tabIndex );
    CommanderResult closeAllTabsCommander();
    CommanderResult closeComPortByName( const QString& portName );
    CommanderResult closeFileByPath( const QString& filePath );
    CommanderResult closeUrlBySource( const QString& url );
    CommanderResult commanderFilters( const CommanderRequest& request ) const;
    CommanderResult commanderSetFilter( const CommanderRequest& request );
    CommanderResult commanderSearch( const CommanderRequest& request );
    // search --source (U15b): one chosen tab, a file, or every open tab of every window.
    CommanderResult commanderSearchSource( const CommanderRequest& request );
    CommanderResult commanderOpenPluginView( const CommanderRequest& request );
    // E17a get_plugin_tooltip (docs/plugin-sdk-advanced.md section 9.5).
    CommanderResult commanderGetPluginTooltip( const CommanderRequest& request );
    CommanderResult commanderGetPluginMenus( const CommanderRequest& request );
    CommanderResult commanderTriggerPluginMenu( const CommanderRequest& request );
    // E17d: the context of an `element` menu named by --view-id, --element-id and --row-id.
    bool pluginElementMenuContext( const CommanderRequest& request, PluginMenuContext* context,
                                   QString* error ) const;
    // Adds the plugin section of `location` for `tabId` (and its pane) to a context menu.
    void addPluginMenuSection( QMenu& menu, const QString& location, const QString& tabId,
                               LogPane* pane );
    // This window, or the window holding the tab.
    MainWindow* windowOwningTab( const QString& tabId );
    // Runs the search in each tab (any window) without bringing a tab to the front; returns the
    // tabs searched.
    QStringList searchAllTabs( const QStringList& tabIds, const CommanderRequest& request );
    // Per-tab match counts and completion, plus the total.
    QVariantMap allTabsSearchStatus( const QStringList& tabIds );
    bool waitForAllTabsSearch( const QStringList& tabIds, qint64 timeoutMs );
    void reportAllTabsSearch();
    QTimer allTabsSearchTimer_;
    QElapsedTimer allTabsSearchStarted_;
    QStringList allTabsSearchTabs_;
    QPointer<CrawlerWidget> allTabsSearchOrigin_;
    CommanderResult commanderSetFollowMode( const CommanderRequest& request );
    CommanderResult commanderInvokeAction( const CommanderRequest& request );
    CommanderResult commanderSendAction( const CommanderRequest& request );
    CommanderResult commanderSetActionsEnabled( const CommanderRequest& request );
    CommanderResult commanderSetAutoResponsesEnabled( const CommanderRequest& request );
    CommanderResult commanderSelectActionsTab( const CommanderRequest& request );
    CommanderResult commanderWaitResponse( const CommanderRequest& request );
    CommanderResult commanderStartComm( const CommanderRequest& request );
    CommanderResult commanderPlayComm( const CommanderRequest& request );
    CommanderResult commanderPauseComm( const CommanderRequest& request );
    CommanderResult commanderStopComm( const CommanderRequest& request );
    CommanderResult commanderStartNewCommFile( const CommanderRequest& request );
    CommanderResult commanderGetCommStatus( const CommanderRequest& request ) const;
    CommanderResult commanderSetLogging( const CommanderRequest& request, bool enabled );
    CommanderResult commanderAddComment( const CommanderRequest& request );
    // #259c: opens and reloads the tabs process steps write their kept output to.
    void connectResponseOutputTabs();
    // #259c review round 3: applies ResponseOutputViews::retire to the view of `filePath`, in
    // whichever window shows it.
    void retireResponseOutputView( const QString& filePath );
    CommanderResult commanderGetResponseCounter( const CommanderRequest& request ) const;
    CommanderResult commanderResetResponseCounter( const CommanderRequest& request );
    CommanderResult commanderClearComm( const CommanderRequest& request );
    bool loadFile( const QString& fileName, bool followFile = false );
    bool extractAndLoadFile( const QString& fileName );
    CommanderResult openRemoteFile( const QUrl& url, bool interactiveErrors = true,
                                    const QString& normalizedSourceUrl = {} );
    void updateTitleBar( const QString& fileName );
    void addRecentFile( const QString& fileName );
    void updateRecentFileActions();
    void clearRecentFileActions();
    void updateFavoritesMenu();
    void updateOpenedFilesMenu();
    void updateHighlightersMenu();
    void updateActionsSendState();
    void setActionsDestination( StreamSession* streamSession );
    QString actionsTabIdForSession( const StreamSession* streamSession ) const;
    bool isAvailableActionsDestination( const StreamSession* streamSession ) const;
    void rememberActionsTab( StreamSession* streamSession );
    bool startComCaptureSession( SerialCaptureSettings& settings,
                                 ComCaptureStartOptions options,
                                 QString* errorMessage = nullptr );
    QString strippedName( const QString& fullFileName ) const;
    CrawlerWidget* currentCrawlerWidget() const;
    StreamSession* currentStreamSession() const;
    void displayQuickFindBar( QuickFindMux::QFDirection direction );
    void updateMenuBarFromDocument( const CrawlerWidget* crawler );
    void updateInfoLine();
    void updateComPortStatus();
    void refreshComTabIndicators();
    bool isActionsStreamSession( const StreamSession* streamSession ) const;
    bool isOpenActionsStreamSession( const StreamSession* streamSession ) const;
    void showInfoLabels( bool show );
    void logScreenInfo( QScreen* screen );
    void removeFromFavorites( const QString& pathToRemove );
    void removeFromRecent( const QString& pathToRemove );
    void tryOpenClipboard( int tryTimes );
    void updateShortcuts();
    bool startComCaptureSession( SerialCaptureSettings& settings ) {
        return startComCaptureSession( settings, ComCaptureStartOptions{} );
    }
    void registerRemoteFileSource( const QString& filePath, const QString& normalizedSourceUrl );
    CrawlerWidget* crawlerWidgetByTabId( const QString& tabId ) const;
    CrawlerWidget* crawlerWidgetByIndex( int tabIndex ) const;
    CrawlerWidget* commanderTargetCrawler( const CommanderRequest& request ) const;
    CommanderResult commanderAnalysis( const CommanderRequest& request );
    CommanderResult commanderPreview( const CommanderRequest& request );
    // The tab of a Preview source (focused, tab:<id>, file:<path>; "all" is refused). Returns a
    // result instead when the source fails or a file had to be opened first.
    std::optional<CommanderResult> resolvePreviewSource( const QString& source, QString* tabId );
    CommanderResult commanderPreviewDecoder( const CommanderRequest& request );
    CommanderResult startNewStreamFileForCrawler( CrawlerWidget* crawler );
    StreamSession* streamSessionForCrawler( const CrawlerWidget* crawler ) const;
    StreamSession* commanderTargetStreamSession( const CommanderRequest& request,
                                                 bool requireOpen ) const;
      QVariantList commanderResponseCounters( StreamSession* streamSession,
                                              const CommanderRequest* request = nullptr ) const;
        QVariantMap scriptEventContextForFile( const QString& filePath ) const;
        void publishScriptEvent( const QVariantMap& event ) const;
        void publishScriptLifecycleEvent( const QString& filePath, const QString& eventType ) const;
        void publishScriptReceiveEvent( const QString& filePath, const QByteArray& payloadBytes ) const;
      void publishScriptResponseEvent( const QString& filePath,
                                       int responseId,
                                       const QString& responseName,
                                       int counter,
                                       const QByteArray& lineBytes,
                                       const QString& matchedText ) const;
      void publishScriptTxEvent( const QString& filePath, const QByteArray& payloadBytes ) const;
      void publishScriptActionSendEvent( const QString& filePath,
                                         int actionId,
                                         const QString& actionName,
                                         int stepIndex,
                                         const QByteArray& payloadBytes ) const;
        QString scriptContextForTab( int index ) const;
        void restoreScriptContextForTab( int index, const QString& scriptContext );
        QString globalScriptContext() const;
        void restoreGlobalScriptContext();

    WindowSession session_;
    PluginUiController* pluginController_ = nullptr;
    // Streams with a pause_comm --wait in progress; other comm commands for them are busy.
    QSet<const StreamSession*> pauseWaits_;
    std::optional<CommanderResult> commanderPauseBusy( const StreamSession* session ) const;
    QString loadingFileName;

    std::array<QAction*, MAX_RECENT_FILES> recentFileActions;
    QActionGroup* recentFilesGroup;

    QMenu* fileMenu;
    QMenu* recentFilesMenu;
    QMenu* comPortsMenu = nullptr;
    QMenu* editMenu;
    QMenu* viewMenu;
    QMenu* toolsMenu;
    QMenu* favoritesMenu;
    HighlightersMenu* highlightersMenu;
    QMenu* openedFilesMenu;
    QMenu* helpMenu;

    PathLine* infoLine;
    QLabel* lineNbField;
    QLabel* sizeField;
    QLabel* dateField;
    QLabel* encodingField;
    QLabel* comPortField;
    std::vector<QAction*> infoToolbarSeparators;

    QToolBar* toolBar;

    QAction* newWindowAction;
    QAction* openAction;
    QAction* openComPortAction;
    QAction* closeAction;
    QAction* closeAllAction;
    QAction* exitAction;
    QAction* copyAction;
    QAction* selectAllAction;
    QAction* goToLineAction;
    QAction* findAction;
    QAction* clearLogAction;
    QAction* copyPathToClipboardAction;
    QAction* openContainingFolderAction;
    QAction* openInEditorAction;
    QAction* openClipboardAction;
    QAction* openUrlAction;
    QAction* overviewVisibleAction;
    QAction* lineNumbersVisibleInMainAction;
    QAction* lineNumbersVisibleInFilteredAction;
    QAction* followAction;
    QAction* textWrapAction;
    QAction* showTabsBarAction;
    QAction* splitPaneRightAction = nullptr;
    QAction* splitPaneDownAction = nullptr;
    QAction* closePaneAction = nullptr;
    QAction* equalizePanesAction = nullptr;
    QAction* mergePanesAction = nullptr;
    QMenu* moveTabToPaneMenu = nullptr;
    QAction* reloadAction;
    QAction* stopAction;
    QAction* editHighlightersAction;
    QAction* optionsAction;
    QAction* showScratchPadAction;
    QAction* showPreviewerAction;
    QAction* previewDecoderSettingsAction = nullptr;
    PreviewDecoderSettingsDialog* previewDecoderSettingsDialog_ = nullptr;
    QAction* showActionsResponsesAction;
    QAction* showResponsesAction;
    QAction* showScriptRunnerAction;
    QAction* showScenarioRunnerAction;
    QAction* showLabQueueAction;
    QAction* showRegexLabAction;
    RegexLabDock* regexLabDock_ = nullptr;
    ValueCountDock* valueCountDock_ = nullptr;
    AiAskDock* aiAskDock_ = nullptr;
    std::function<QVariantList()> applicationSources_;
    std::function<CommanderResult( const CommanderRequest& )> applicationExecutor_;
    std::function<MainWindow*( const QString& )> windowForTab_;
    // Analysis sources for the docks: every window's tabs when the application provides them.
    QVariantList dockAnalysisSources() const;
    // Runs a dock request here, or in the window that owns its tab.
    CommanderResult executeDockRequest( const CommanderRequest& request );
    QAction* showValueCountsAction = nullptr;
    QAction* showAiAskAction = nullptr;
    QAction* importPreviewsAction;
    QAction* importActionsAction;
    QAction* showDocumentationAction;
    QAction* pluginRepositoriesGuideAction = nullptr;
    QAction* checkForUpdatesAction;
    bool manualUpdateRequested_ = false;
    QAction* aboutAction;
    QAction* aboutQtAction;
    QAction* predefinedFiltersDialogAction;
    QAction* reportIssueAction;
    QAction* joinDiscordAction;
    QAction* joinTelegramAction;
    QAction* generateDumpAction;
    QActionGroup* encodingGroup;
    QAction* addToFavoritesAction;
    QAction* addToFavoritesMenuAction;
    QAction* removeFromFavoritesAction;
    QAction* selectOpenFileAction;
    QAction* recentFilesCleanup;
    QActionGroup* favoritesGroup;
    QActionGroup* openedFilesGroup;
    QActionGroup* highlightersActionGroup = nullptr;

    std::map<QString, QShortcut*> shortcuts_;

    QSystemTrayIcon* trayIcon_;

    QIcon mainIcon_;

    IconLoader iconLoader_;

    // Multiplex signals to any of the CrawlerWidgets
    SignalMux signalMux_;

    static QTranslator mTranslator;
    static QTranslator mQtTranslator;

    // QuickFind widget
    QuickFindWidget quickFindWidget_;

    // Multiplex signals to/from the QuickFindWidget
    QuickFindMux quickFindMux_;

    // The main widget: the split panes with their tabs (owned by the central widget).
    LogPaneArea* paneArea_;

    TabbedScratchPad scratchPad_;
    PreviewWindow previewWindow_;
    ActionsResponsesWindow actionsResponsesWindow_;
    ActionsResponsesWindow responsesWindow_;
    // Manual destination only. Each session owns its independent Actions enable flag.
    QPointer<StreamSession> actionsStreamSession_;
    quint64 actionsDestinationRevision_ = 0;
    std::vector<QPointer<StreamSession>> actionTabsMru_;

    QTemporaryDir tempDir_;
    std::map<QString, QString> remoteFileSources_;

    bool isMaximized_ = false;
    bool isCloseFromTray_ = false;

    std::once_flag screenChangesConnect_;
};

#endif
                                                                                                                                                                                                                                                 
