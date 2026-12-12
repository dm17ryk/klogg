/*
 * Copyright (C) 2009, 2010, 2011, 2012, 2013, 2017 Nicolas Bonnefon
 * and other contributors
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
 * Copyright (C) 2016 -- 2021 Anton Filimonov and other contributors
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

#ifndef ABSTRACTLOGVIEW_H
#define ABSTRACTLOGVIEW_H

#include <array>
#include <cstddef>
#include <functional>
#include <limits>
#include <map>
#include <optional>
#include <qchar.h>
#include <string_view>
#include <utility>
#include <vector>

#include <QAbstractScrollArea>
#include <QBasicTimer>
#include <QColor>
#include <QEvent>
#include <QFontMetrics>
#include <QPointer>
#include <QVariantMap>
#include <QTimer>

#ifdef GLOGG_PERF_MEASURE_FPS
#include "perfcounter.h"
#endif

#include "abstractlogdata.h"
#include "linetypes.h"
#include "overviewwidget.h"
#include "pluginmenuhost.h"
#include "quickfind.h"
#include "quickfindmux.h"
#include "regularexpressionpattern.h"
#include "selection.h"
#include "viewtools.h"
#include "wrappedstring.h"

class QMenu;
class QAction;
class QShortcut;
class QProcess;
class HighlightersMenu;

// Utility class representing a buffer for number entered on the keyboard
// The buffer keep at most 7 digits, and reset itself after a timeout.
class DigitsBuffer : public QObject {
    Q_OBJECT

public:
    // Reset the buffer.
    void reset();
    // Add a single digit to the buffer (discarded if it's not a digit),
    // the timeout timer is reset.
    void add( char character );
    // Get the content of the buffer (0 if empty) and reset it.
    LineNumber::UnderlyingType content();

    bool isEmpty() const;

protected:
    void timerEvent( QTimerEvent* event ) override;

private:
    // Duration of the timeout in milliseconds.
    static constexpr int DigitsTimeout = 2000;

    QString digits_;

    QBasicTimer timer_;
};

class Overview;

// Base class representing the log view widget.
// It can be either the top (full) or bottom (filtered) view.
class AbstractLogView : public QAbstractScrollArea, public SearchableWidgetInterface {
    Q_OBJECT

public:
    // Constructor of the widget, the data set is passed.
    // The caller retains ownership of the data set.
    // The pointer to the QFP is used for colouring and QuickFind searches
    AbstractLogView( const AbstractLogData* newLogData, const QuickFindPattern* const quickFind,
                     QWidget* parent = nullptr );

    ~AbstractLogView() override;

    // rule of 5
    AbstractLogView( const AbstractLogView& ) = delete;
    AbstractLogView( AbstractLogView&& ) = delete;
    AbstractLogView& operator=( const AbstractLogView& ) = delete;
    AbstractLogView& operator=( AbstractLogView&& ) = delete;

    void updateFont( const QFont& font );

    // Refresh the widget when the data set has changed.
    void updateData();
    // Instructs the widget to update it's content geometry,
    // used when the font is changed.
    void updateDisplaySize();
    // Return the line number of the top line of the view
    LineNumber getTopLine() const;
    LineNumber visibleLineStart() const;
    LineNumber visibleLineEnd() const;
    // Return the text of the current selection.
    QString getSelectedText() const;
    klogg::vector<std::pair<LineNumber, LinesCount>> selectedLineRanges() const
    {
        return selection_.getLineRanges();
    }
    // True for partial selection
    bool isPartialSelection() const;
    // Instructs the widget to select the whole text.
    void selectAll();

    bool isFollowEnabled() const
    {
        return followMode_;
    }

    bool isTextWrapEnabled() const
    {
        return useTextWrap_;
    }

    bool areLineNumbersVisible() const
    {
        return lineNumbersVisible_;
    }

    void allowFollowMode( bool allow );

    void setSearchPattern( const RegularExpressionPattern& pattern );

    using QuickHighlighters = QStringList;
    void setQuickHighlighters( const std::vector<QuickHighlighters>& wordHighlighters );

    void registerShortcuts();

    LineNumber previewPhysicalLine( LineNumber viewRow ) const;
    void clearLinePreview();
    void trackLinePreview( quint64 serial, QProcess* process, std::function<bool()> valid );
    void presentLinePreview( quint64 serial, const QVariantMap& result );

    // E17b plugin menus (docs/plugin-sdk-advanced.md 7.2): "main" or "filtered".
    virtual QString pluginViewKind() const
    {
        return QStringLiteral( "main" );
    }
    // The selection with file line numbers (1-based, at most 64 ranges) and the line under the
    // pointer; the text is read only when a plugin entry is picked.
    PluginMenuHost::LogSelection pluginSelection( OptionalLineNumber pointer ) const;
    // The text of file lines (1-based ranges) of a view that shows every line, cut after about
    // `maxChars` characters.
    QString pluginLinesText( const QList<QPair<qint64, qint64>>& fileRanges, int maxChars ) const;
    // The lines of the data this view shows (file lines in the main view).
    qint64 pluginLineCount() const
    {
        return static_cast<qint64>( logData_->getNbLine().get() );
    }

protected:
    bool isWrappedLayoutPending() const;

    void mousePressEvent( QMouseEvent* mouseEvent ) override;
    void mouseMoveEvent( QMouseEvent* mouseEvent ) override;
    void mouseReleaseEvent( QMouseEvent* ) override;
    void mouseDoubleClickEvent( QMouseEvent* mouseEvent ) override;
    void timerEvent( QTimerEvent* timerEvent ) override;
    void changeEvent( QEvent* changeEvent ) override;
    void paintEvent( QPaintEvent* paintEvent ) override;
    void resizeEvent( QResizeEvent* resizeEvent ) override;
    void scrollContentsBy( int dx, int dy ) override;
    void keyPressEvent( QKeyEvent* keyEvent ) override;
    void wheelEvent( QWheelEvent* wheelEvent ) override;
    bool event( QEvent* e ) override;
    bool viewportEvent( QEvent* event ) override;

    // Must be implemented to return what LineType the line number is
    // (used for coloured bullets)
    virtual AbstractLogData::LineType lineType( LineNumber lineNumber ) const = 0;
    virtual bool groupSeparatorBefore( LineNumber lineNumber ) const;

    // Line number to display for line at the given index
    virtual LineNumber displayLineNumber( LineNumber lineNumber ) const;
    virtual LineNumber lineIndex( LineNumber lineNumber ) const;
    virtual LineNumber maxDisplayLineNumber() const;

    // An optional column at the right edge of the view, for example the text that selected a
    // filtered line. A width of zero characters hides it. Called for visible lines only. Resting
    // the mouse on a line's annotation shows lineAnnotationToolTip(), or, without one, the
    // annotation in full when the column cuts it short.
    virtual int annotationColumnChars() const
    {
        return 0;
    }
    virtual QString lineAnnotationToolTip( LineNumber lineNumber, const QString& lineText ) const
    {
        Q_UNUSED( lineNumber );
        Q_UNUSED( lineText );
        return {};
    }
    virtual QString lineAnnotation( LineNumber lineNumber, const QString& lineText ) const
    {
        Q_UNUSED( lineNumber );
        Q_UNUSED( lineText );
        return {};
    }
    // A view whose annotation column is resizable is resized by dragging the column's left edge:
    // it is given the width under the mouse, in characters, while the mouse moves and once more,
    // `finished`, when the button is released. A double click on the edge resets the width.
    virtual bool isAnnotationColumnResizable() const
    {
        return false;
    }
    virtual void resizeAnnotationColumn( int chars, bool finished )
    {
        Q_UNUSED( chars );
        Q_UNUSED( finished );
    }
    virtual void resetAnnotationColumnWidth() {}
    // Width of `text` in the font of the view, in characters, rounded up.
    int textWidthInChars( const QString& text ) const;

    // The context menu, for subclasses that add their own entries.
    QMenu* popupMenu() const
    {
        return popupMenu_;
    }

    // Get the overview associated with this view, or NULL if there is none
    Overview* getOverview() const
    {
        return overview_;
    }
    // Set the Overview and OverviewWidget
    void setOverview( Overview* overview, OverviewWidget* overviewWidget );

    // Returns the current "position" of the view as a line number,
    // it is either the selected line or the middle of the view.
    LineNumber getViewPosition() const;

    virtual void doRegisterShortcuts();
    void registerShortcut( const std::string& action, std::function<void()> func );

Q_SIGNALS:
    void linePreviewRequested( quint64 physicalLine, const QPoint& globalPosition, quint64 serial );
    // Sent up to the MainWindow to enable/disable the follow mode
    void followModeChanged( bool enabled );
    // Sent when the view wants the QuickFind widget pattern to change.
    void changeQuickFind( const QString& newPattern, QuickFindMux::QFDirection newDirection );
    // Sent when a new line has been selected by the user. Row-set gestures report
    // nSymbols as zero; a normal range drag delivers its final count on release.
    void newSelection( LineNumber startLine, LinesCount nLines, LineColumn startCol,
                       LineLength nSymbols );
    // Sent up when quickFind wants to show a message to the user.
    void notifyQuickFind( const QFNotification& message );
    // Sent up when quickFind wants to clear the notification.
    void clearQuickFindNotification();
    // Sent when the view ask for a line to be marked
    // (click in the left margin).
    void markLines( const klogg::vector<LineNumber>& lines );
    // Sent up when the user wants to add the selection to the search
    void addToSearch( const QString& selection );
    // Sent up when the user wants to replace the search with the selection
    void replaceSearch( const QString& selection );
    void excludeFromSearch( const QString& selection );
    // Sent up when the mouse is hovered over a line's margin
    void mouseHoveredOverLine( LineNumber line );
    // Sent up when the mouse leaves a line's margin
    void mouseLeftHoveringZone();
    // Sent up for view initiated quickfind searches
    void searchNext();
    void searchPrevious();
    // Sent up when the user has moved within the view
    void activity();
    // Sent up when the user want to exit this view
    // (switch to the next one)
    void exitView();

    void changeSearchLimits( LineNumber startLine, LineNumber endLine );
    void clearSearchLimits();

    void saveDefaultSplitterSizes();
    void sendSelectionToScratchpad();
    void replaceScratchpadWithSelection();
    void sendSelectionToPreview( const QString& previewNameOrAuto );
    void analyzeSelectionRequested();
    // Ask AI (#261) about the selected lines.
    void askAiRequested();
    // Lines similar in meaning to the selected one (#351).
    void similarLinesRequested();
    void changeFontSize( bool increase );

    void addColorLabel( size_t label );
    void addNextColorLabel();
    void clearColorLabels();
    void highlightersChange();

public Q_SLOTS:
    // Makes the widget select and display the passed line.
    // Scrolling as necessary
    void trySelectLine( LineNumber newLine );
    void selectAndDisplayLine( LineNumber line );
    void selectPortionAndDisplayLine( LineNumber line, LinesCount nLines, LineColumn startCol,
                                      LineLength nSymbols );

    // Use the current QFP to go and select the next match.
    void searchForward() override;
    // Use the current QFP to go and select the previous match.
    void searchBackward() override;

    // Use the current QFP to go and select the next match (incremental)
    void incrementallySearchForward() override;
    // Use the current QFP to go and select the previous match (incremental)
    void incrementallySearchBackward() override;
    // Stop the current incremental search (typically when user press return)
    void incrementalSearchStop() override;
    // Abort the current incremental search (typically when user press esc)
    void incrementalSearchAbort() override;

    // Signals the follow mode has been enabled.
    void followSet( bool checked );

    // Signals the text wrap mode has been enabled.
    void textWrapSet( bool checked );

    // Signal the on/off status of the overview has been changed.
    void refreshOverview();

    // Make the view jump to the specified line, regardless of it
    // being on the screen or not. (does NOT Q_EMIT followDisabled() )
    void jumpToLine( LineNumber line );

    // Configure the setting of whether to show line number margin
    void setLineNumbersVisible( bool lineNumbersVisible );

    // Force the next refresh to fully redraw the view by invalidating the cache.
    // To be used if the data might have changed.
    void forceRefresh();

    void setSearchLimits( LineNumber startLine, LineNumber endLine );

private Q_SLOTS:
    void handlePatternUpdated();
    void addToSearch();
    void replaceSearch();
    void excludeFromSearch();
    void findNextSelected();
    void findPreviousSelected();
    void copy();
    void copyWithLineNumbers();
    void markSelected();
    void saveToFile();
    void saveSelectedToFile();
    void setSearchStart();
    void setSearchEnd();
    void setSelectionStart();
    void setSelectionEnd();
    void setQuickFindResult( bool hasMatch, const Portion& selection );
    void setColorLabel( QAction* action );

private:
    bool linePreviewCurrent() const;
    // The tooltip is one for the whole application: a view hides only the tooltip it showed last
    // (no other view or widget showed one since), so another view's update (a follow-mode scroll
    // on new lines) never closes it. `area` is where the mouse may stay, in viewport coordinates.
    void showViewToolTip( const QPoint& globalPosition, const QString& text, const QRect& area );
    void hideViewToolTip();
    QString shownToolTip_;
    quint64 linePreviewSerial_ = 0;
    quint64 linePreviewPhysical_ = 0;
    bool linePreviewActive_ = false;
    bool linePreviewConnectionsReady_ = false;
    QPoint linePreviewPosition_;
    QPointer<QProcess> linePreviewProcess_;
    QTimer* linePreviewTimer_ = nullptr;
    std::function<bool()> linePreviewValid_;
    // Graphic parameters
    static constexpr int OverviewWidth = 27;
    static constexpr int HookThreshold = 300;
    static constexpr int PullToFollowHookedHeight = 10;

    // Width of the bullet zone, including decoration
    int bulletZoneWidthPx_;

    // Total size of all margins and decorations in pixels
    int leftMarginPx_ = 0;
    // Width of the annotation column at the right edge, as last painted
    int rightMarginPx_ = 0;
    // Where the annotation column's text was last painted (for its tooltips)
    int annotationTextStartPx_ = 0;
    int annotationTextWidthPx_ = 0;
    // Width of the annotation column in pixels, 0 when it is hidden
    int annotationAreaWidthPx() const;
    // Width left for the text between the margins
    int textAreaWidthPx() const;
    // The tooltip of the annotation under `position` (see lineAnnotationToolTip)
    QString annotationToolTipAt( const QPoint& position ) const;
    // The annotation column's cell of the line under `position`, in viewport coordinates: every
    // row of a wrapped line. Null outside the rows of lines.
    QRect annotationCellAt( const QPoint& position ) const;
    // `position` is on the left edge of a resizable annotation column, where a drag resizes it.
    bool isOnAnnotationColumnEdge( const QPoint& position ) const;
    // The width, in characters, of an annotation column whose left edge is at `xPos`. The text
    // keeps a few characters.
    int annotationColumnCharsForEdgeAt( int xPos ) const;
    // The widest the annotation column is painted in the current viewport, in characters: the
    // text beside it keeps a few characters, whatever width the view asks for.
    int maxAnnotationColumnChars() const;
    // The edge cursor shows while the mouse is on the column's edge or drags it.
    void updateAnnotationEdgeCursor( const QPoint& position );
    bool annotationColumnResizing_ = false;
    // The edge moved since the press: the release sets the width.
    bool annotationColumnDragged_ = false;
    bool annotationEdgeCursorShown_ = false;
    // Pane commands of the window, filled when the context menu opens
    QMenu* paneMenu_ = nullptr;
    // Wrap text, Show line numbers and Follow file (issue #292): checkable entries that mirror
    // the window's View menu actions when the context menu opens and trigger them when picked.
    QAction* wrapTextEntry_ = nullptr;
    QAction* lineNumbersEntry_ = nullptr;
    QAction* followEntry_ = nullptr;
    QPointer<QAction> wrapTextSource_;
    QPointer<QAction> lineNumbersSource_;
    QPointer<QAction> followSource_;

    // Digits buffer (for numeric keyboard entry)
    DigitsBuffer digitsBuffer_;

    // Follow mode
    bool followMode_ = false;

    // ElasticHook for follow mode
    ElasticHook followElasticHook_;

    // Whether to show line numbers or not
    bool lineNumbersVisible_ = false;

    // Pointer to the CrawlerWidget's data set
    const AbstractLogData* logData_;

    // Pointer to the Overview object
    Overview* overview_ = nullptr;

    // Pointer to the OverviewWidget, this class doesn't own it,
    // but is responsible for displaying it (for purely aesthetic
    // reasons).
    OverviewWidget* overviewWidget_ = nullptr;

    bool selectionStarted_ = false;
    bool rowSetGesture_ = false;
    // Start of the selection (characters)
    FilePosition selectionStartPos_;
    // Current end of the selection (characters)
    FilePosition selectionCurrentEndPos_;
    QBasicTimer autoScrollTimer_;

    // Hovering state
    // Last line that has been hoovered on, -1 if none
    OptionalLineNumber lastHoveredLine_;

    // Marks (left margin click)
    bool markingClickInitiated_ = false;
    OptionalLineNumber markingClickLine_;

    Selection selection_;
    RegularExpressionPattern searchPattern_;

    std::vector<QuickHighlighters> quickHighlighters_ = std::vector<QuickHighlighters>{ 9 };

    // Position of the view, those are crucial to control drawing
    // firstLine gives the position of the view,
    // lastLineAligned == true make the bottom of the last line aligned
    // rather than the top of the top one.
    LineNumber firstLine_;
    size_t firstWrappedRow_ = 0;
    bool lastLineAligned_ = false;
    bool useTextWrap_ = false;
    LineColumn firstCol_ = 0_lcol;

    struct WrappedLineData {
        LineNumber lineNumber;
        size_t wrappedLineIndex;
        WrappedString wrappedString;
        mutable std::map<std::pair<qsizetype, int>, int> prefixWidths;
        mutable std::optional<QFontMetrics> prefixMetrics;
    };
    struct VisibleLayoutInfo {
        LinesCount logicalLines = 0_lcount;
        LinesCount visualLines = 0_lcount;
        OptionalLineNumber lastVisibleLine;
    };
    klogg::vector<WrappedLineData> wrappedLinesInfo_;
    mutable std::map<LineNumber::UnderlyingType, WrappedString> wrappedLayouts_;
    // Publish row counts together with the scrollbar range. Layout discovery during
    // painting must not change the interpretation of an already displayed slider value.
    std::map<LineNumber::UnderlyingType, size_t> wrappedScrollRows_;
    mutable QTimer wrappedLayoutTimer_;
    mutable int wrappedLayoutWidth_ = -1;
    std::optional<LineColumn> pendingWrapAnchor_;
    bool pendingWrapBottom_ = false;
    size_t pendingWrapBackRows_ = 0;
    bool wrappedAbsoluteJump_ = false;
    mutable LineNumber wrappedTailStart_;

    LineNumber searchStart_;
    LineNumber searchEnd_;

    OptionalLineNumber selectionStart_;

    // Text handling
    int charWidth_ = 1;
    int charHeight_ = 10;

    // Popup menu
    QMenu* popupMenu_;
    QAction* copyAction_;
    QAction* copyWithLineNumbersAction_;
    QAction* markAction_;
    QAction* sendToScratchpadAction_;
    QAction* replaceInScratchpadAction_;
    QAction* askAiAction_ = nullptr;
    QAction* similarLinesAction_ = nullptr;
    QMenu* sendToPreviewMenu_ = nullptr;
    QAction* saveToFileAction_;
    QAction* saveSelectedToFileAction_;
    QAction* findNextAction_;
    QAction* findPreviousAction_;
    QAction* addToSearchAction_;
    QAction* replaceSearchAction_;
    QAction* excludeFromSearchAction_;
    QAction* setSearchStartAction_;
    QAction* setSearchEndAction_;
    QAction* clearSearchLimitAction_;
    QAction* setSelectionStartAction_;
    QAction* setSelectionEndAction_;
    QAction* saveDefaultSplitterSizesAction_;
    HighlightersMenu* highlightersMenu_;
    QMenu* colorLabelsMenu_;

    std::map<QString, QShortcut*> shortcuts_;

    // Pointer to the CrawlerWidget's QFP object
    const QuickFindPattern* const quickFindPattern_;
    // Our own QuickFind object
    QuickFind* quickFind_;

#ifdef GLOGG_PERF_MEASURE_FPS
    // Performance measurement
    PerfCounter perfCounter_;
#endif

    // Vertical offset (in pixels) at which the first line of text is written
    int drawingTopOffset_ = 0;

    // Cache pixmap and associated info
    struct TextAreaCache {
        QPixmap pixmap_;
        bool invalid_;
        LineNumber first_line_;
        LineNumber last_line_;
        LineColumn first_column_;
        size_t first_wrapped_row_;
    };
    struct PullToFollowCache {
        QPixmap pixmap_;
        LineLength nb_columns_;
    };
    TextAreaCache textAreaCache_ = { {}, true, 0_lnum, 0_lnum, 0_lcol, 0 };
    PullToFollowCache pullToFollowCache_ = { {}, 0_length };
    QFontMetrics pixmapFontMetrics_;

    LinesCount getNbVisibleLines() const;
    LinesCount getNbBottomWrappedVisibleLines() const;
    LineLength getNbVisibleCols() const;
    LinesCount visualRowsForLine( LineNumber line, size_t maxRows ) const;
    LinesCount visualRowsForRange( LineNumber startLine, LinesCount logicalLines ) const;
    VisibleLayoutInfo visibleLayoutFor( LineNumber startLine, LinesCount maxVisualLines,
                                        size_t firstRow = 0 ) const;
    WrappedString& wrappedLayoutForLine( LineNumber line ) const;
    void indexWrappedLayouts();
    void invalidateWrappedLayouts();
    void advanceWrappedRows( int rows );
    void revealWrappedColumn( LineNumber line, LineColumn column );
    LinesCount::UnderlyingType discoveredVisualRows() const;
    std::pair<LineNumber, size_t> verticalScrollToWrappedPosition( int position ) const;

    FilePosition convertCoordToFilePos( const QPoint& pos ) const;
    OptionalLineNumber convertCoordToLine( int yPos ) const;
    LineColumn convertCoordToColumn( int xPos ) const;

    void displayLine( LineNumber line );
    void moveSelection( LinesCount delta, bool isDeltaNegative );
    void moveSelectionUp();
    void moveSelectionDown();
    void jumpToStartOfLine();
    void jumpToEndOfLine();
    void jumpToRightOfScreen();
    void jumpToTop();
    void jumpToBottom();
    void selectWordAtPosition( const FilePosition& pos );

    void updateSearchLimits();

    void createMenu();
    void updatePreviewMenu();
    // Fills the Panes submenu from the window, or hides it outside a window with panes.
    void updatePaneMenu();
    // Mirrors the window's View menu settings in the context menu, or hides the entries outside
    // a window that has them.
    void updateViewToggleEntries();
    // Asks the window for the actions behind those entries; the window makes this view's tab
    // the current one.
    void resolveViewToggleSources();

    void considerMouseHovering( int xPos, int yPos );

    LineLength maxLineLength( const klogg::vector<LineNumber>& lines ) const;

    // Save specified lines in range [begin, end) to a file
    void saveLinesToFile( LineNumber begin, LineNumber end );
    void saveLineRangesToFile( const klogg::vector<std::pair<LineNumber, LinesCount>>& ranges );

    // Search functions (for n/N)
    using QuickFindSearchFn = void ( QuickFind::* )( Selection, QuickFindMatcher );
    void searchUsingFunction( QuickFindSearchFn searchFunction );

    void updateScrollBars();

    LineNumber verticalScrollToLineNumber( int scrollPosition ) const;
    int lineNumberToVerticalScroll( LineNumber line, size_t wrappedRow = 0 ) const;
    double verticalScrollMultiplicator() const;

    void drawTextArea( QPaintDevice* paintDevice );
    QPixmap drawPullToFollowBar( int width, qreal pixelRatio );

    void disableFollow();

    // Utils functions
    void updateGlobalSelection();

    void selectAndDisplayRange( FilePosition pos );
};

#endif
