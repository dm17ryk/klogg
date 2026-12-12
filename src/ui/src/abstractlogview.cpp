/*
 * Copyright (C) 2009, 2010, 2011, 2012, 2013, 2015 Nicolas Bonnefon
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

// This file implements the AbstractLogView base class.
// Most of the actual drawing and event management common to the two views
// is implemented in this class.  The class only calls protected virtual
// functions when view specific behaviour is desired, using the template
// pattern.

#include <algorithm>
#include <cassert>
#include <cmath>
#include <complex>
#include <cstdint>
#include <iterator>
#include <limits>
#include <memory>
#include <numeric>
#include <optional>
#include <qchar.h>
#include <qcolor.h>
#include <qscreen.h>
#include <utility>
#include <vector>

#include <QApplication>
#include "aiservice.h"
#include <QClipboard>
#include <QFileDialog>
#include <QFontMetrics>
#include <QGestureEvent>
#include <QInputDialog>
#include <QMenu>
#include <QPaintEvent>
#include <QPainter>
#include <QPalette>
#include <QProgressDialog>
#include <QRect>
#include <QScrollBar>
#include <QShortcut>
#include <QStringView>
#include <QtCore>

#include <tbb/flow_graph.h>

#include "abstractlogview.h"
#include "containers.h"
#include "highlightedmatch.h"
#include "linetypes.h"

#include "active_screen.h"
#include "clipboard.h"
#include "configuration.h"
#include "highlighterset.h"
#include "highlightersmenu.h"
#include "log.h"
#include "overview.h"
#include "panemenuhost.h"
#include "viewmenuhost.h"
#include "previewmanager.h"
#include "quickfind.h"
#include "quickfindpattern.h"
#include "regularexpressionpattern.h"
#include "shortcuts.h"

#ifdef Q_OS_WIN

#ifdef _MSC_VER
#pragma warning( disable : 4244 )
#endif

#include <intrin.h>

#if _WIN64
inline int countLeadingZeroes( uint64_t value )
{
    unsigned long leading_zero = 0;

    if ( _BitScanReverse64( &leading_zero, value ) ) {
        return static_cast<int>( 63ul - leading_zero );
    }
    else {
        return 64;
    }
}
#else
inline int countLeadingZeroes( uint64_t value )
{
    unsigned long leading_zero = 0;

    if ( _BitScanReverse( &leading_zero, static_cast<uint32_t>( value ) ) ) {
        return 63ul - leading_zero;
    }
    else {
        return 64;
    }
}
#endif

#else
inline int countLeadingZeroes( uint64_t value )
{
    return __builtin_clzll( value );
}
#endif

namespace {

int mapPullToFollowLength( int length );

int intLog2( uint64_t x )
{
    return 63 - countLeadingZeroes( x | 1 );
}

// see https://lemire.me/blog/2021/05/28/computing-the-number-of-digits-of-an-integer-quickly/
int countDigits( uint64_t x )
{
    int l2 = intLog2( x );
    int ans = ( ( 77 * l2 ) >> 8 );
    static uint64_t table[] = { 9,
                                99,
                                999,
                                9999,
                                99999,
                                999999,
                                9999999,
                                99999999,
                                999999999,
                                9999999999,
                                99999999999,
                                999999999999,
                                9999999999999,
                                99999999999999,
                                999999999999999,
                                9999999999999999,
                                99999999999999999,
                                999999999999999999,
                                9999999999999999999u,
                                0xFFFFFFFFFFFFFF };
    if ( x > table[ ans ] ) {
        ans += 1;
    }
    return ans + 1;
}

int textWidth( const QFontMetrics& fm, const QString& text )
{
    return fm.horizontalAdvance( text );
}

int textWidth( const QFontMetrics& fm, const QStringView& text )
{
    if ( text.isEmpty() ) {
        return 0;
    }
    return textWidth( fm, QString::fromRawData( text.data(), klogg::isize( text ) ) );
}

std::unique_ptr<QPainter> pixmapPainter( QPaintDevice* paintDevice, const QFont& font )
{
    auto painter = std::make_unique<QPainter>( paintDevice );
    // LOG_DEBUG << "font: " << viewport()->font().family().toStdString();
    // LOG_DEBUG << "font painter: " << painter->font().family().toStdString();

    painter->setFont( font );
    painter->setRenderHints( QPainter::Antialiasing | QPainter::TextAntialiasing );

    return painter;
}

QFontMetrics pixmapFontMetrics( const QFont& font )
{
    QPixmap pm{ 1, 1 };
    auto devicePainter = pixmapPainter( &pm, font );
    return devicePainter->fontMetrics();
}

class LineChunk {
public:
    LineChunk( LineColumn firstCol, LineColumn endCol, QColor foreColor, QColor backColor )
        : start_{ firstCol }
        , end_{ endCol }
        , foreColor_{ foreColor }
        , backColor_{ backColor }
    {
    }

    LineColumn start() const
    {
        return start_;
    }
    LineColumn end() const
    {
        return end_;
    }

    LineLength size() const
    {
        auto length = end_.get() - start_.get() + 1;
        return length >= 0 ? LineLength{ length } : 0_length;
    }

    QColor foreColor() const
    {
        return foreColor_;
    }

    QColor backColor() const
    {
        return backColor_;
    }

private:
    LineColumn start_ = {};
    LineColumn end_ = {};

    QColor foreColor_;
    QColor backColor_;
};

// Utility class for syntax colouring.
// It stores the chunks of line to draw
// each chunk having a different colour
class LineDrawer {
public:
    explicit LineDrawer( const QColor& backColor )
        : backColor_( backColor )
    {
    }

    // Add a chunk of line using the given colours.
    // Both first_col and last_col are included
    // An empty chunk will be ignored.
    // the first column will be set to 0 if negative
    // The column are relative to the screen
    void addChunk( LineColumn firstCol, LineColumn lastCol, QColor fore, QColor back )
    {
        // LOG_INFO << "addChunk " << firstCol.get() << " " << lastCol.get();
        const auto length = lastCol.get() - firstCol.get() + 1;

        if ( length > 0 ) {
            chunks_.emplace_back( firstCol, lastCol, fore, back );
        }

        // LOG_INFO << "added Chunk of  " << length;
    }

    LineColumn endColumn() const
    {
        return chunks_.empty() ? 0_lcol : chunks_.back().end();
    }

    bool empty() const
    {
        return chunks_.empty();
    }

    // Draw the current line of text using the given painter,
    // in the passed block (in pixels)
    // The line must be cut to fit on the screen.
    // leftExtraBackgroundPx is the an extra margin to start drawing
    // the coloured // background, going all the way to the element
    // left of the line looks better.
    void draw( QPainter* painter, int initialXPos, int initialYPos, int lineWidth,
               const WrappedString& wrappedLines, int leftExtraBackgroundPx,
               LineColumn firstVisibleColumn )
    {
        QFontMetrics fm = painter->fontMetrics();
        const int fontHeight = fm.height();
        const int fontAscent = fm.ascent();

        auto firstChunk = chunks_.begin();
        for ( size_t rowIndex = 0; rowIndex < wrappedLines.wrappedLinesCount(); ++rowIndex ) {
            const auto sourceBegin = wrappedLines.sourceColumn( rowIndex );
            const auto rowBegin = std::max( sourceBegin, firstVisibleColumn );
            const auto row
                = wrappedLines.wrappedLine( rowIndex ).mid( ( rowBegin - sourceBegin ).get() );
            const auto rowEnd = rowBegin + LineLength{ klogg::isize( row ) };
            const auto yPos = initialYPos + static_cast<int>( rowIndex ) * fontHeight;
            painter->fillRect( initialXPos - leftExtraBackgroundPx, yPos,
                               lineWidth - initialXPos + leftExtraBackgroundPx, fontHeight,
                               backColor_ );
            while ( firstChunk != chunks_.end() && firstChunk->end() < rowBegin ) {
                ++firstChunk;
            }
            for ( auto chunk = firstChunk; chunk != chunks_.end() && chunk->start() < rowEnd;
                  ++chunk ) {
                const auto first = std::max( chunk->start(), rowBegin );
                const auto last = std::min( chunk->end() + 1_length, rowEnd );
                if ( first >= last ) {
                    continue;
                }
                const auto offset = ( first - rowBegin ).get();
                const auto part = row.mid( offset, ( last - first ).get() );
                const auto xPos = initialXPos + textWidth( fm, row.left( offset ) );
                const auto width = textWidth( fm, part );
                const auto extra = first == rowBegin ? leftExtraBackgroundPx : 0;
                painter->fillRect( xPos - extra, yPos, width + extra, fontHeight,
                                   chunk->backColor() );
                painter->setPen( chunk->foreColor() );
                painter->drawText( xPos, yPos + fontAscent,
                                   QString::fromRawData( part.data(), klogg::isize( part ) ) );
            }
        }
    }

private:
    klogg::vector<LineChunk> chunks_;
    QColor backColor_;
};

} // namespace

void DigitsBuffer::reset()
{
    LOG_DEBUG << "DigitsBuffer::reset()";

    timer_.stop();
    digits_.clear();
}

void DigitsBuffer::add( char character )
{
    LOG_DEBUG << "DigitsBuffer::add()";

    digits_.append( QChar( character ) );
    timer_.start( DigitsTimeout, this );
}

LineNumber::UnderlyingType DigitsBuffer::content()
{
    const auto result = digits_.toULongLong();
    reset();

    return result;
}

bool DigitsBuffer::isEmpty() const
{
    return digits_.isEmpty();
}

void DigitsBuffer::timerEvent( QTimerEvent* event )
{
    if ( event->timerId() == timer_.timerId() ) {
        reset();
    }
    else {
        QObject::timerEvent( event );
    }
}

AbstractLogView::AbstractLogView( const AbstractLogData* newLogData,
                                  const QuickFindPattern* const quickFindPattern, QWidget* parent )
    : QAbstractScrollArea( parent )
    , followElasticHook_( HookThreshold )
    , logData_( newLogData )
    , searchEnd_( newLogData->getNbLine().get() )
    , quickFindPattern_( quickFindPattern )
    , quickFind_( new QuickFind( *newLogData ) )
    , pixmapFontMetrics_( this->font() )
{
    setViewport( nullptr );

    wrappedLayoutTimer_.setSingleShot( true );
    connect( &wrappedLayoutTimer_, &QTimer::timeout, this, &AbstractLogView::indexWrappedLayouts );

    useTextWrap_ = Configuration::get().useTextWrap();

    // Hovering
    setMouseTracking( true );

    createMenu();

    connect( quickFindPattern_, SIGNAL( patternUpdated() ), this, SLOT( handlePatternUpdated() ) );
    connect( quickFind_, SIGNAL( notify( const QFNotification& ) ), this,
             SIGNAL( notifyQuickFind( const QFNotification& ) ) );
    connect( quickFind_, SIGNAL( clearNotification() ), this,
             SIGNAL( clearQuickFindNotification() ) );

    connect( quickFind_, &QuickFind::searchDone, this, &AbstractLogView::setQuickFindResult,
             Qt::QueuedConnection );

    connect( &followElasticHook_, SIGNAL( lengthChanged() ), this, SLOT( repaint() ) );
    connect( &followElasticHook_, SIGNAL( hooked( bool ) ), this,
             SIGNAL( followModeChanged( bool ) ) );

    connect( verticalScrollBar(), &QAbstractSlider::actionTriggered, this, [ this ]( int action ) {
        if ( useTextWrap_ ) {
            const auto page = static_cast<int>( getNbVisibleLines().get() );
            switch ( action ) {
            case QAbstractSlider::SliderSingleStepAdd:
                advanceWrappedRows( 1 );
                break;
            case QAbstractSlider::SliderSingleStepSub:
                advanceWrappedRows( -1 );
                break;
            case QAbstractSlider::SliderPageStepAdd:
                advanceWrappedRows( page );
                break;
            case QAbstractSlider::SliderPageStepSub:
                advanceWrappedRows( -page );
                break;
            default:
                break;
            }
        }
        if ( !followMode_ ) {
            return;
        }

        if ( action == QAbstractSlider::SliderPageStepSub
             || action == QAbstractSlider::SliderSingleStepSub ) {
            disableFollow();
        }
    } );

    // Lines painted while the highlighters still compiled in the background have no highlighting
    // yet (#246): paint them again, not from the text-area cache, once the compilation is done.
    connect( &HighlighterCompilation::instance(), &HighlighterCompilation::finished, this,
             [ this ]() {
                 forceRefresh();
                 viewport()->update();
             } );
}

AbstractLogView::~AbstractLogView()
{
    // The popup references actions parented directly to this view. Destroy it before QObject
    // starts deleting those sibling actions, otherwise QMenu teardown can observe actions that
    // have already been destroyed (seen as a release-only Windows CI crash).
    LOG_DEBUG << "AbstractLogView teardown: deleting popup menu before child actions";
    delete popupMenu_;
    popupMenu_ = nullptr;
    highlightersMenu_ = nullptr;
    colorLabelsMenu_ = nullptr;
    sendToPreviewMenu_ = nullptr;

    try {
        if ( quickFind_ ) {
            quickFind_->stopSearch();
            delete quickFind_;
        }
    } catch ( const std::exception& e ) {
        LOG_ERROR << "Failed to stop search: " << e.what();
        delete quickFind_;
    }
}

//
// Received events
//

void AbstractLogView::changeEvent( QEvent* changeEvent )
{
    QAbstractScrollArea::changeEvent( changeEvent );

    // Stop the timer if the widget becomes inactive
    if ( changeEvent->type() == QEvent::ActivationChange ) {
        if ( !isActiveWindow() )
            autoScrollTimer_.stop();
    }
    viewport()->update();
}

void AbstractLogView::mousePressEvent( QMouseEvent* mouseEvent )
{
    if ( mouseEvent->button() == Qt::LeftButton && isOnAnnotationColumnEdge( mouseEvent->pos() ) ) {
        annotationColumnResizing_ = true;
        updateAnnotationEdgeCursor( mouseEvent->pos() );
        LOG_DEBUG << "Annotation column resize started at x=" << mouseEvent->pos().x();
        Q_EMIT activity();
        return;
    }

    auto line = convertCoordToLine( mouseEvent->pos().y() );

    if ( mouseEvent->button() == Qt::LeftButton ) {
        // Invalidate our cache
        textAreaCache_.invalid_ = true;
        selectionStarted_ = false;
        rowSetGesture_ = false;

        if ( line && *line < logData_->getNbLine()
             && mouseEvent->pos().x() < bulletZoneWidthPx_ ) {
            markingClickInitiated_ = true;
            markingClickLine_ = line;
            LOG_DEBUG << "Mouse mark-gutter press row=" << *line
                      << " modifiers=" << static_cast<int>( mouseEvent->modifiers() );
        }
        else if ( line && *line < logData_->getNbLine()
             && mouseEvent->modifiers().testFlag( Qt::ShiftModifier ) ) {
            const auto additive = mouseEvent->modifiers().testFlag( Qt::ControlModifier );
            selection_.selectRangeFromPrevious( *line, additive );
            selectionStartPos_ = FilePosition{ selection_.anchorLine().value_or( 0_lnum ), 0_lcol };
            selectionCurrentEndPos_ = convertCoordToFilePos( mouseEvent->pos() );
            rowSetGesture_ = true;
            LOG_DEBUG << "Mouse anchored row selection end=" << *line << " additive=" << additive;
            Q_EMIT newSelection( *line, selection_.getSelectedLinesCount(), 0_lcol, 0_length );
            update();
        }
        else if ( line && *line < logData_->getNbLine()
                  && mouseEvent->pos().x() >= bulletZoneWidthPx_
                  && mouseEvent->modifiers().testFlag( Qt::ControlModifier ) ) {
            selection_.toggleLine( *line );
            selectionCurrentEndPos_ = convertCoordToFilePos( mouseEvent->pos() );
            selectionStartPos_ = selectionCurrentEndPos_;
            rowSetGesture_ = true;
            LOG_DEBUG << "Mouse toggled row=" << *line
                      << " selectedRows=" << selection_.getSelectedLinesCount();
            Q_EMIT newSelection( *line, selection_.getSelectedLinesCount(), 0_lcol, 0_length );
            update();
        }
        else if ( line && *line < logData_->getNbLine() ) {
            selection_.selectLine( *line );
            Q_EMIT newSelection( *line, 1_lcount, 0_lcol, 0_length );
            selectionStarted_ = true;
            selectionStartPos_ = convertCoordToFilePos( mouseEvent->pos() );
            selectionCurrentEndPos_ = selectionStartPos_;
        }
    }
    else if ( mouseEvent->button() == Qt::RightButton ) {
        if ( line.has_value() && line >= logData_->getNbLine() ) {
            line = {};
        }

        const auto filePos = convertCoordToFilePos( mouseEvent->pos() );

        if ( line.has_value()
             && !selection_.isPortionSelected( *line, filePos.column(), filePos.column() ) ) {
            selection_.selectLine( *line );
            Q_EMIT newSelection( *line, 1_lcount, 0_lcol, 0_length );
            textAreaCache_.invalid_ = true;
        }

        if ( selection_.isSingleLine() ) {
            copyAction_->setText( tr( "&Copy this line" ) );
            copyWithLineNumbersAction_->setText( tr( "Copy this line with line number" ) );

            setSearchStartAction_->setEnabled( true );
            setSearchEndAction_->setEnabled( true );

            setSelectionStartAction_->setEnabled( true );
            setSelectionEndAction_->setEnabled( !!selectionStart_ );
        }
        else {
            copyAction_->setText( tr( "&Copy" ) );
            copyAction_->setStatusTip( tr( "Copy the selection" ) );

            copyWithLineNumbersAction_->setText( tr( "Copy with line numbers" ) );

            setSearchStartAction_->setEnabled( false );
            setSearchEndAction_->setEnabled( false );

            setSelectionStartAction_->setEnabled( false );
            setSelectionEndAction_->setEnabled( false );
        }

        bool hasUnmarkedLines = false;
        for ( const auto& range : selection_.getLineRanges() ) {
            auto row = range.first;
            auto remaining = range.second;
            while ( remaining > 0_lcount ) {
                using LineTypeFlags = AbstractLogData::LineTypeFlags;
                if ( !lineType( row ).testFlag( LineTypeFlags::Mark ) ) {
                    hasUnmarkedLines = true;
                    break;
                }
                remaining -= 1_lcount;
                if ( remaining > 0_lcount ) {
                    row += 1_lcount;
                }
            }
            if ( hasUnmarkedLines ) {
                break;
            }
        }
        LOG_DEBUG << "Context-menu selection mark state: hasUnmarked=" << hasUnmarkedLines;
        markAction_->setText( hasUnmarkedLines ? tr( "&Mark" ) : tr( "Unmark" ) );

        if ( selection_.isPortion() ) {
            findNextAction_->setEnabled( true );
            findPreviousAction_->setEnabled( true );
            addToSearchAction_->setEnabled( true );
            replaceSearchAction_->setEnabled( true );
        }
        else {
            findNextAction_->setEnabled( false );
            findPreviousAction_->setEnabled( false );
            addToSearchAction_->setEnabled( false );
            replaceSearchAction_->setEnabled( false );
        }

        highlightersMenu_->createHighlightersMenu();
        highlightersMenu_->populateHighlightersMenu();
        highlightersMenu_->setApplyChange( [ this ]() { Q_EMIT highlightersChange(); } );

        auto colorLablesActionGroup = new QActionGroup( this );
        connect( colorLablesActionGroup, &QActionGroup::triggered, this,
                 &AbstractLogView::setColorLabel );
        colorLabelsMenu_->clear();
        colorLabelsMenu_->setEnabled( selection_.isPortion() || selection_.isSingleLine() );
        if ( colorLabelsMenu_->isEnabled() ) {
            auto selectedText = selection_.getSelectedText( logData_ );
            std::optional<size_t> currentLabel;
            for ( auto i = 0u; i < quickHighlighters_.size(); ++i ) {
                if ( quickHighlighters_[ i ].contains( selectedText ) ) {
                    currentLabel = i;
                    break;
                }
            }

            auto noneAction = colorLabelsMenu_->addAction( tr( "None" ) );
            noneAction->setActionGroup( colorLablesActionGroup );
            noneAction->setCheckable( true );
            noneAction->setChecked( !currentLabel.has_value() );
            if ( currentLabel ) {
                noneAction->setData( static_cast<unsigned>( *currentLabel ) );
            }

            const auto& quickHighlightersConfiguration
                = HighlighterSetCollection::get().quickHighlighters();

            colorLabelsMenu_->addSeparator();
            const auto maxLabel
                = std::min( quickHighlighters_.size(),
                            static_cast<size_t>( quickHighlightersConfiguration.size() ) );
            for ( auto i = 0u; i < maxLabel; ++i ) {

                const auto& currentLabelConfiguration
                    = quickHighlightersConfiguration.at( static_cast<int>( i ) );
                auto colorLabelAction
                    = colorLabelsMenu_->addAction( currentLabelConfiguration.name );
                colorLabelAction->setActionGroup( colorLablesActionGroup );
                colorLabelAction->setCheckable( true );
                colorLabelAction->setChecked( currentLabel == i );
                colorLabelAction->setData( i );

                QPixmap pixmap( 20, 10 );
                auto fillColor = currentLabelConfiguration.color.backColor;
                fillColor.setAlphaF( 1.0 );
                pixmap.fill( fillColor );
                colorLabelAction->setIcon( QIcon( pixmap ) );
                colorLabelAction->setIconVisibleInMenu( true );
            }
            colorLabelsMenu_->addSeparator();
            auto clearAllAction = colorLabelsMenu_->addAction( tr( "Clear all" ) );
            connect( clearAllAction, &QAction::triggered, this,
                     &AbstractLogView::clearColorLabels );
        }
        updatePaneMenu();
        updateViewToggleEntries();
        // E17b: the plugin entries of location `log`, before the Panes submenu.
        QList<QAction*> pluginEntries;
        QPointer<QWidget> menuHostWindow = window();
        if ( auto* pluginHost = dynamic_cast<PluginMenuHost*>( menuHostWindow.data() );
             pluginHost != nullptr && pluginHost->hasPluginLogEntries() ) {
            pluginEntries = pluginHost->addPluginLogEntries(
                *popupMenu_, paneMenu_ ? paneMenu_->menuAction() : nullptr, this,
                pluginSelection( line ) );
        }
        // Display the popup (blocking)
        askAiAction_->setVisible( cilogg::ai::AiService::instance().isEnabled() );
        similarLinesAction_->setVisible( cilogg::ai::AiService::instance().embeddingsEnabled() );
        popupMenu_->exec( QCursor::pos( activeScreen( this ) ) );
        if ( auto* pluginHost = dynamic_cast<PluginMenuHost*>( menuHostWindow.data() ) ) {
            pluginHost->removePluginLogEntries( *popupMenu_, pluginEntries );
        }

        highlightersMenu_->clearHighlightersMenu();
        colorLablesActionGroup->deleteLater();
    }

    Q_EMIT activity();
}

void AbstractLogView::mouseMoveEvent( QMouseEvent* mouseEvent )
{
    if ( annotationColumnResizing_ ) {
        annotationColumnDragged_ = true;
        resizeAnnotationColumn( annotationColumnCharsForEdgeAt( mouseEvent->pos().x() ), false );
        return;
    }

    // Selection implementation
    if ( selectionStarted_ ) {
        // Invalidate our cache
        textAreaCache_.invalid_ = true;

        const auto thisEndPos = convertCoordToFilePos( mouseEvent->pos() );

        if ( thisEndPos != selectionCurrentEndPos_ ) {
            const auto lineNumber = thisEndPos.line();
            // Are we on a different line?
            if ( selectionStartPos_.line() != thisEndPos.line() ) {
                if ( thisEndPos.line() != selectionCurrentEndPos_.line() ) {
                    // This is a 'range' selection
                    selection_.selectRange( selectionStartPos_.line(), lineNumber );
                    LOG_DEBUG << "Selection drag: range lines="
                              << selection_.getSelectedLinesCount()
                              << " symbol count deferred until release";

                    Q_EMIT newSelection(
                        lineNumber, selection_.getSelectedLinesCount(),
                        0_lcol,     // portion selection always starts from the first column
                        0_length ); // Count text after the drag, not on every mouse move.

                    update();
                }
            }
            // So we are on the same line. Are we moving horizontaly?
            else if ( thisEndPos.column() != selectionCurrentEndPos_.column() ) {
                // This is a 'portion' selection
                selection_.selectPortion( lineNumber, selectionStartPos_.column(),
                                          thisEndPos.column() );
                const auto portion = selection_.getPortionForLine( lineNumber );
                LOG_DEBUG << "Selection drag: portion line=" << lineNumber
                          << " start=" << portion.startColumn() << " symbols=" << portion.size();
                Q_EMIT newSelection( lineNumber, 1_lcount, portion.startColumn(), portion.size() );
                update();
            }
            // On the same line, and moving vertically then
            else {
                // This is a 'line' selection
                selection_.selectLine( lineNumber );
                Q_EMIT newSelection( lineNumber, 1_lcount, 0_lcol, 0_length );
                update();
            }
            selectionCurrentEndPos_ = thisEndPos;
        }

        // Do we need to scroll while extending the selection?
        QRect visible = viewport()->rect();
        visible.setLeft( leftMarginPx_ );
        if ( visible.contains( mouseEvent->pos() ) )
            autoScrollTimer_.stop();
        else if ( !autoScrollTimer_.isActive() )
            autoScrollTimer_.start( 100, this );
    }
    else {
        updateAnnotationEdgeCursor( mouseEvent->pos() );
        considerMouseHovering( mouseEvent->pos().x(), mouseEvent->pos().y() );
    }
}

void AbstractLogView::mouseReleaseEvent( QMouseEvent* mouseEvent )
{
    if ( annotationColumnResizing_ ) {
        annotationColumnResizing_ = false;
        // A click on the edge (or the first of a double click) keeps the width as it is.
        if ( std::exchange( annotationColumnDragged_, false ) ) {
            const auto chars = annotationColumnCharsForEdgeAt( mouseEvent->pos().x() );
            LOG_DEBUG << "Annotation column resized to " << chars << " characters";
            resizeAnnotationColumn( chars, true );
        }
        updateAnnotationEdgeCursor( mouseEvent->pos() );
        return;
    }
    if ( markingClickInitiated_ ) {
        markingClickInitiated_ = false;
        const auto line = convertCoordToLine( mouseEvent->pos().y() );
        if ( line.has_value() && line == markingClickLine_ ) {
            // Invalidate our cache
            textAreaCache_.invalid_ = true;

            Q_EMIT markLines( { *line } );
        }
    }
    else {
        const bool updatePrimarySelection = selectionStarted_ && !rowSetGesture_;
        if ( rowSetGesture_ ) {
            LOG_DEBUG << "Row-set gesture completed: rows=" << selection_.getSelectedLinesCount()
                      << " character count and primary-clipboard update deferred until copy";
            Q_EMIT newSelection( selectionCurrentEndPos_.line(), selection_.getSelectedLinesCount(),
                                 0_lcol, 0_length );
        }
        else if ( selectionStarted_ && selection_.getSelectedLinesCount() > 1_lcount ) {
            const auto symbols = LineLength{ getSelectedText().size() };
            LOG_DEBUG << "Selection drag completed: lines=" << selection_.getSelectedLinesCount()
                      << " symbols=" << symbols;
            Q_EMIT newSelection( selectionCurrentEndPos_.line(), selection_.getSelectedLinesCount(),
                                 0_lcol, symbols );
        }
        else {
            LOG_DEBUG << "Selection drag completed without a range count";
        }
        selectionStarted_ = false;
        if ( autoScrollTimer_.isActive() )
            autoScrollTimer_.stop();
        if ( updatePrimarySelection ) {
            updateGlobalSelection();
        }
        rowSetGesture_ = false;
    }
}

void AbstractLogView::mouseDoubleClickEvent( QMouseEvent* mouseEvent )
{
    if ( mouseEvent->button() == Qt::LeftButton && isOnAnnotationColumnEdge( mouseEvent->pos() ) ) {
        annotationColumnResizing_ = false;
        annotationColumnDragged_ = false;
        LOG_DEBUG << "Annotation column width reset";
        resetAnnotationColumnWidth();
        Q_EMIT activity();
        return;
    }
    if ( mouseEvent->button() == Qt::LeftButton ) {
        // Invalidate our cache
        textAreaCache_.invalid_ = true;

        const auto pos = convertCoordToFilePos( mouseEvent->pos() );
        selectWordAtPosition( pos );
    }

    Q_EMIT activity();
}

void AbstractLogView::timerEvent( QTimerEvent* timerEvent )
{
    if ( timerEvent->timerId() == autoScrollTimer_.timerId() ) {
        QRect visible = viewport()->rect();
        visible.setLeft( leftMarginPx_ );
        const QPoint globalPos = QCursor::pos( activeScreen( this ) );
        const QPoint pos = viewport()->mapFromGlobal( globalPos );
        QMouseEvent ev( QEvent::MouseMove, pos, globalPos, Qt::LeftButton, Qt::LeftButton,
                        Qt::NoModifier );
        mouseMoveEvent( &ev );
        int deltaX = qMax( pos.x() - visible.left(), visible.right() - pos.x() ) - visible.width();
        int deltaY = qMax( pos.y() - visible.top(), visible.bottom() - pos.y() ) - visible.height();
        int delta = qMax( deltaX, deltaY );

        if ( delta >= 0 ) {
            if ( delta < 7 )
                delta = 7;
            int timeout = 4900 / ( delta * delta );
            autoScrollTimer_.start( timeout, this );

            if ( deltaX > 0 )
                horizontalScrollBar()->triggerAction( pos.x() < visible.center().x()
                                                          ? QAbstractSlider::SliderSingleStepSub
                                                          : QAbstractSlider::SliderSingleStepAdd );

            if ( deltaY > 0 )
                verticalScrollBar()->triggerAction( pos.y() < visible.center().y()
                                                        ? QAbstractSlider::SliderSingleStepSub
                                                        : QAbstractSlider::SliderSingleStepAdd );
        }
    }
    QAbstractScrollArea::timerEvent( timerEvent );
}

void AbstractLogView::moveSelectionUp()
{
    const auto delta = qMax( LineNumber::UnderlyingType{ 1 }, digitsBuffer_.content() );
    disableFollow();
    moveSelection( LinesCount( delta ), true );
}

void AbstractLogView::moveSelectionDown()
{
    const auto delta = qMax( LineNumber::UnderlyingType{ 1 }, digitsBuffer_.content() );
    disableFollow();
    moveSelection( LinesCount( delta ), false );
}

void AbstractLogView::registerShortcut( const std::string& action, std::function<void()> func )
{
    const auto& config = Configuration::get();
    const auto& configuredShortcuts = config.shortcuts();

    // A key the user presses in the view, such as a page or arrow key that scrolls it, ends the
    // hover preview.
    ShortcutAction::registerShortcut( configuredShortcuts, shortcuts_, this, Qt::WidgetShortcut,
                                      action, [ this, func = std::move( func ) ] {
                                          clearLinePreview();
                                          func();
                                      } );
}

void AbstractLogView::registerShortcuts()
{
    doRegisterShortcuts();
}

void AbstractLogView::doRegisterShortcuts()
{
    LOG_INFO << "Reloading shortcuts";

    for ( auto& shortcut : shortcuts_ ) {
        shortcut.second->deleteLater();
    }

    shortcuts_.clear();

    registerShortcut( ShortcutAction::LogViewSelectionUp, [ this ]() { moveSelectionUp(); } );
    registerShortcut( ShortcutAction::LogViewSelectionDown, [ this ]() { moveSelectionDown(); } );

    registerShortcut( ShortcutAction::LogViewScrollUp, [ this ]() {
        verticalScrollBar()->triggerAction( QScrollBar::SliderPageStepSub );
    } );
    registerShortcut( ShortcutAction::LogViewScrollDown, [ this ]() {
        verticalScrollBar()->triggerAction( QScrollBar::SliderPageStepAdd );
    } );
    registerShortcut( ShortcutAction::LogViewScrollLeft, [ this ]() {
        horizontalScrollBar()->triggerAction( QScrollBar::SliderPageStepSub );
    } );
    registerShortcut( ShortcutAction::LogViewScrollRight, [ this ]() {
        horizontalScrollBar()->triggerAction( QScrollBar::SliderPageStepAdd );
    } );

    registerShortcut( ShortcutAction::LogViewJumpToTop,
                      [ this ]() { selectAndDisplayLine( 0_lnum ); } );
    registerShortcut( ShortcutAction::LogViewJumpToBottom, [ this ]() {
        const bool wasAtBottom = verticalScrollBar()->value() == verticalScrollBar()->maximum()
                                 && !isWrappedLayoutPending();
        if ( !wasAtBottom ) {
            selectAndDisplayLine( maxDisplayLineNumber() - 1_lcount );
            jumpToBottom();
        }
        else {
            Q_EMIT followModeChanged( true );
            followElasticHook_.hook( true );
        }
    } );

    registerShortcut( ShortcutAction::LogViewJumpToStartOfLine,
                      [ this ]() { jumpToStartOfLine(); } );
    registerShortcut( ShortcutAction::LogViewJumpToEndOfLine, [ this ]() { jumpToEndOfLine(); } );
    registerShortcut( ShortcutAction::LogViewJumpToRightOfScreen,
                      [ this ]() { jumpToRightOfScreen(); } );

    registerShortcut( ShortcutAction::LogViewQfForward, [ this ]() { Q_EMIT searchNext(); } );
    registerShortcut( ShortcutAction::LogViewQfBackward, [ this ]() { Q_EMIT searchPrevious(); } );
    registerShortcut( ShortcutAction::LogViewQfSelectedForward,
                      [ this ]() { findNextSelected(); } );
    registerShortcut( ShortcutAction::LogViewQfSelectedBackward,
                      [ this ]() { findPreviousSelected(); } );

    registerShortcut( ShortcutAction::LogViewMark, [ this ]() { markSelected(); } );

    registerShortcut( ShortcutAction::LogViewJumpToLineNumber, [ this ]() {
        const auto newLine = qMax( 0ull, digitsBuffer_.content() - 1ull );
        trySelectLine( LineNumber( newLine ) );
    } );

    registerShortcut( ShortcutAction::LogViewExitView, [ this ]() { Q_EMIT exitView(); } );

    registerShortcut( ShortcutAction::LogViewSendSelectionToScratchpad,
                      [ this ]() { Q_EMIT sendSelectionToScratchpad(); } );

    registerShortcut( ShortcutAction::LogViewReplaceScratchpadWithSelection,
                      [ this ]() { Q_EMIT replaceScratchpadWithSelection(); } );

    registerShortcut( ShortcutAction::LogViewAddToSearch, [ this ]() { addToSearch(); } );
    registerShortcut( ShortcutAction::LogViewExcludeFromSearch,
                      [ this ]() { excludeFromSearch(); } );
    registerShortcut( ShortcutAction::LogViewReplaceSearch, [ this ]() { replaceSearch(); } );

    registerShortcut( ShortcutAction::LogViewSelectLinesUp, [ this ]() {
        auto newPosition = selectionCurrentEndPos_;
        if ( newPosition.line() == 0_lnum ) {
            // Reached the begin
            return;
        }
        newPosition = FilePosition( selectionCurrentEndPos_.line() - 1_lcount,
                                    selectionCurrentEndPos_.column() );
        selectAndDisplayRange( newPosition );
    } );

    registerShortcut( ShortcutAction::LogViewSelectLinesDown, [ this ]() {
        auto newPosition = selectionCurrentEndPos_;
        if ( newPosition.line() >= maxDisplayLineNumber() - 1_lcount ) {
            // Reached the end
            return;
        }
        newPosition = FilePosition( selectionCurrentEndPos_.line() + 1_lcount,
                                    selectionCurrentEndPos_.column() );
        selectAndDisplayRange( newPosition );
    } );
}

void AbstractLogView::keyPressEvent( QKeyEvent* keyEvent )
{
    LOG_DEBUG << "keyPressEvent received " << keyEvent->text();
    clearLinePreview();

    const auto text = keyEvent->text();

    if ( keyEvent->modifiers() == Qt::NoModifier && text.size() == 1 ) {
        const auto character = text.at( 0 ).toLatin1();
        if ( ( ( character > '0' ) && ( character <= '9' ) )
             || ( !digitsBuffer_.isEmpty() && character == '0' ) ) {
            // Adds the digit to the timed buffer
            digitsBuffer_.add( character );
            keyEvent->accept();
        }
        else if ( digitsBuffer_.isEmpty() && character == '0' ) {
            jumpToStartOfLine();
            keyEvent->accept();
        }
    }
    else {
        keyEvent->ignore();
    }

    if ( keyEvent->isAccepted() ) {
        Q_EMIT activity();
    }
    else {
        // Only pass bare keys to the superclass this is so that
        // shortcuts such as Ctrl+Alt+Arrow are handled by the parent.
        if ( keyEvent->modifiers() == Qt::NoModifier
             || keyEvent->modifiers() == Qt::KeypadModifier ) {
            QAbstractScrollArea::keyPressEvent( keyEvent );
        }
    }
}

void AbstractLogView::wheelEvent( QWheelEvent* wheelEvent )
{
    Q_EMIT activity();

    int yDelta = 0;
    const auto pixelDelta = wheelEvent->pixelDelta();

    if ( pixelDelta.isNull() ) {
        yDelta = static_cast<int>(
            std::floor( static_cast<float>( wheelEvent->angleDelta().y() ) / 0.7f ) );
    }
    else {
        yDelta = pixelDelta.y();
    }

    if ( yDelta == 0 ) {
        QAbstractScrollArea::wheelEvent( wheelEvent );
        return;
    }

    if ( wheelEvent->modifiers().testFlag( Qt::ControlModifier ) ) {
        Q_EMIT changeFontSize( yDelta > 0 );
        return;
    }

    // LOG_DEBUG << "wheelEvent";

    // This is to handle the case where follow mode is on, but the user
    // has moved using the scroll bar. We take them back to the bottom.
    if ( followMode_ )
        jumpToBottom();

    const auto allowFollowOnScroll = Configuration::get().allowFollowOnScroll();
    if ( verticalScrollBar()->value() == verticalScrollBar()->maximum()
         && !isWrappedLayoutPending() ) {
        if ( allowFollowOnScroll || yDelta > 0 ) {
            // First see if we need to block the elastic (on Mac)
            if ( wheelEvent->phase() == Qt::ScrollBegin ) {
                followElasticHook_.hold();
            }
            else if ( wheelEvent->phase() == Qt::ScrollEnd
                      || wheelEvent->phase() == Qt::ScrollMomentum ) {
                followElasticHook_.release();
            }

            followElasticHook_.move( -yDelta );
        }

        // LOG_DEBUG << "Elastic " << y_delta;
    }

    // LOG_DEBUG << "Length = " << followElasticHook_.size();
    if ( !allowFollowOnScroll
         || ( followElasticHook_.size() == 0 && !followElasticHook_.isHooked() ) ) {
        QAbstractScrollArea::wheelEvent( wheelEvent );
    }
}

void AbstractLogView::resizeEvent( QResizeEvent* )
{
    if ( logData_ == nullptr )
        return;

    LOG_DEBUG << "resizeEvent received";

    updateDisplaySize();
}

bool AbstractLogView::event( QEvent* e )
{
    LOG_DEBUG << "Event! Type: " << e->type();

    // Make sure we ignore the gesture events as
    // they seem to be accepted by default.
    if ( e->type() == QEvent::Gesture ) {
        const auto gestureEvent = static_cast<QGestureEvent*>( e );
        if ( gestureEvent ) {
            const auto gestures = gestureEvent->gestures();
            for ( QGesture* gesture : gestures ) {
                LOG_DEBUG << "Gesture: " << gesture->gestureType();
                gestureEvent->ignore( gesture );
            }

            // Ensure the event is sent up to parents who might care
            return false;
        }
    }

    return QAbstractScrollArea::event( e );
}

int AbstractLogView::lineNumberToVerticalScroll( LineNumber line, size_t wrappedRow ) const
{
    auto position = line.get();
    if ( useTextWrap_ ) {
        for ( const auto& entry : wrappedScrollRows_ ) {
            if ( entry.first >= line.get() ) {
                break;
            }
            position += static_cast<LineNumber::UnderlyingType>( entry.second - 1 );
        }
        position += static_cast<LineNumber::UnderlyingType>( wrappedRow );
    }
    return static_cast<int>(
        std::round( static_cast<double>( position ) * verticalScrollMultiplicator() ) );
}

LineNumber AbstractLogView::verticalScrollToLineNumber( int scrollPosition ) const
{
    if ( useTextWrap_ ) {
        return verticalScrollToWrappedPosition( scrollPosition ).first;
    }
    return LineNumber( static_cast<LineNumber::UnderlyingType>(
        std::round( static_cast<double>( scrollPosition ) / verticalScrollMultiplicator() ) ) );
}

double AbstractLogView::verticalScrollMultiplicator() const
{
    return verticalScrollBar()->maximum() < std::numeric_limits<int>::max()
               ? 1.0
               : static_cast<double>( std::numeric_limits<int>::max() )
                     / static_cast<double>( useTextWrap_ ? discoveredVisualRows()
                                                         : logData_->getNbLine().get() );
}

void AbstractLogView::scrollContentsBy( int dx, int dy )
{
    LOG_DEBUG << "scrollContentsBy received " << dy << "position " << verticalScrollBar()->value();

    const auto lastTopLine = ( logData_->getNbLine() - getNbVisibleLines() );

    const auto scrollPosition = verticalScrollToLineNumber( verticalScrollBar()->value() );

    if ( useTextWrap_ ) {
        const auto page = static_cast<int64_t>( getNbVisibleLines().get() );
        // A small move steps through the visual rows. The ends of the range are places, not
        // steps: the start is the first row of the first line (the scroll bar's "Scroll to
        // top"), as the end is the bottom. Stepping there could stop short of the first line at
        // a record still being laid out (#255).
        if ( dy && !wrappedAbsoluteJump_ && !verticalScrollBar()->isSliderDown()
             && verticalScrollBar()->value() != verticalScrollBar()->maximum()
             && verticalScrollBar()->value() != verticalScrollBar()->minimum()
             && std::abs( static_cast<int64_t>( dy ) ) <= page * 3 ) {
            advanceWrappedRows( -dy );
            return;
        }
        const auto position = verticalScrollToWrappedPosition( verticalScrollBar()->value() );
        firstLine_ = position.first;
        firstWrappedRow_ = position.second;
        pendingWrapAnchor_.reset();
        pendingWrapBackRows_ = 0;
        pendingWrapBottom_ = verticalScrollBar()->value() == verticalScrollBar()->maximum()
                             && isWrappedLayoutPending();
        lastLineAligned_ = verticalScrollBar()->value() == verticalScrollBar()->maximum();
        LOG_DEBUG << "Wrapped scroll anchor: line=" << firstLine_ << " row=" << firstWrappedRow_
                  << " pendingBottom=" << pendingWrapBottom_;
    }
    else if ( ( lastTopLine.get() > 0 ) && scrollPosition.get() > lastTopLine.get() ) {
        // The user is going further than the last line, we need to lock the last line at the bottom
        LOG_DEBUG << "scrollContentsBy beyond!";
        firstLine_ = scrollPosition;
        lastLineAligned_ = true;
    }
    else {
        firstLine_ = scrollPosition;
        lastLineAligned_ = false;
    }

    firstCol_ = ( firstCol_.get() - dx ) >= 0 ? LineColumn{ firstCol_.get() - dx } : 0_lcol;

    // Update the overview if we have one
    if ( overview_ != nullptr ) {
        const auto lastLine = firstLine_ + getNbVisibleLines();
        overview_->updateCurrentPosition( firstLine_, lastLine );
    }

    // Are we hovering over a new line?
    const auto mousePos = mapFromGlobal( QCursor::pos( activeScreen( this ) ) );
    considerMouseHovering( mousePos.x(), mousePos.y() );

    // Redraw
    update();
}

void AbstractLogView::paintEvent( QPaintEvent* paintEvent )
{
    const QRect invalidRect = paintEvent->rect();
    if ( ( invalidRect.isEmpty() ) || ( logData_ == nullptr ) )
        return;

    LOG_DEBUG << "paintEvent received, firstLine_=" << firstLine_
              << " lastLineAligned_=" << lastLineAligned_ << " rect: " << invalidRect.topLeft().x()
              << ", " << invalidRect.topLeft().y() << ", " << invalidRect.bottomRight().x() << ", "
              << invalidRect.bottomRight().y();

#ifdef GLOGG_PERF_MEASURE_FPS
    static uint32_t maxline = logData_->getNbLine();
    if ( !perfCounter_.addEvent() && logData_->getNbLine() > maxline ) {
        LOG_WARNING << "Redraw per second: " << perfCounter_.readAndReset()
                    << " lines: " << logData_->getNbLine();
        perfCounter_.addEvent();
        maxline = logData_->getNbLine();
    }
#endif

    auto start = std::chrono::system_clock::now();

    // Can we use our cache?
    auto deltaY = textAreaCache_.first_line_.get() - firstLine_.get();

    if ( textAreaCache_.invalid_ || ( textAreaCache_.first_column_ != firstCol_ )
         || textAreaCache_.first_wrapped_row_ != firstWrappedRow_ ) {
        // Force a full redraw
        deltaY = std::numeric_limits<decltype( deltaY )>::max();
    }

    if ( deltaY != 0 ) {
        // Full or partial redraw
        drawTextArea( &textAreaCache_.pixmap_ );

        textAreaCache_.invalid_ = false;
        textAreaCache_.first_line_ = firstLine_;
        textAreaCache_.first_column_ = firstCol_;
        textAreaCache_.first_wrapped_row_ = firstWrappedRow_;

        LOG_DEBUG << "End of writing "
                  << std::chrono::duration_cast<std::chrono::microseconds>(
                         std::chrono::system_clock::now() - start )
                         .count();
    }
    else {
        // Use the cache as is: nothing to do!
    }

    // Height including the potentially invisible last line
    const auto wholeHeight = static_cast<int>( getNbVisibleLines().get() ) * charHeight_;
    // Height in pixels of the "pull to follow" bottom bar.
    const auto pullToFollowHeight
        = mapPullToFollowLength( followElasticHook_.size() )
          + ( followElasticHook_.isHooked()
                  ? ( wholeHeight - viewport()->height() ) + PullToFollowHookedHeight
                  : 0 );

    if ( pullToFollowHeight && ( pullToFollowCache_.nb_columns_ != getNbVisibleCols() ) ) {
        LOG_DEBUG << "Drawing pull to follow bar";
        pullToFollowCache_.pixmap_
            = drawPullToFollowBar( viewport()->width(), viewport()->devicePixelRatio() );
        pullToFollowCache_.nb_columns_ = getNbVisibleCols();
    }

    QPainter devicePainter( viewport() );
    int drawingTopPosition = -pullToFollowHeight;
    int drawingPullToFollowTopPosition = drawingTopPosition + wholeHeight;

    // This is to cover the special case where there is less than a screenful
    // worth of data, we want to see the document from the top, rather than
    // pushing the first couple of lines above the viewport.
    if ( followElasticHook_.isHooked()
         && ( logData_->getNbLine() + LinesCount( 1 ) < getNbVisibleLines() ) ) {
        drawingTopOffset_ = 0;
        drawingTopPosition += ( wholeHeight - viewport()->height() ) + PullToFollowHookedHeight;
        drawingPullToFollowTopPosition
            = drawingTopPosition + viewport()->height() - PullToFollowHookedHeight;
    }
    // This is the case where the user is on the 'extra' slot at the end
    // and is aligned on the last line (but no elastic shown)
    else if ( lastLineAligned_ && !followElasticHook_.isHooked() ) {
        drawingTopOffset_ = -( wholeHeight - viewport()->height() );
        drawingTopPosition += drawingTopOffset_;
        drawingPullToFollowTopPosition = drawingTopPosition + wholeHeight;
    }
    else {
        drawingTopOffset_ = -pullToFollowHeight;
    }

    devicePainter.drawPixmap( 0, drawingTopPosition, textAreaCache_.pixmap_ );

    // Draw the "pull to follow" zone if needed
    if ( pullToFollowHeight ) {
        devicePainter.drawPixmap( 0, drawingPullToFollowTopPosition, pullToFollowCache_.pixmap_ );
    }

    LOG_DEBUG << "End of repaint "
              << std::chrono::duration_cast<std::chrono::microseconds>(
                     std::chrono::system_clock::now() - start )
                     .count();
}

// These two functions are virtual and this implementation is clearly
// only valid for a non-filtered display.
// We count on the 'filtered' derived classes to override them.
LineNumber AbstractLogView::displayLineNumber( LineNumber lineNumber ) const
{
    return lineNumber + 1_lcount; // show a 1-based index
}

bool AbstractLogView::groupSeparatorBefore( LineNumber ) const
{
    return false;
}

LineNumber AbstractLogView::lineIndex( LineNumber lineNumber ) const
{
    return lineNumber;
}

LineNumber AbstractLogView::maxDisplayLineNumber() const
{
    return LineNumber( logData_->getNbLine().get() );
}

void AbstractLogView::setOverview( Overview* overview, OverviewWidget* overviewWidget )
{
    overview_ = overview;
    overviewWidget_ = overviewWidget;

    if ( overviewWidget_ ) {
        connect( overviewWidget_, &OverviewWidget::lineClicked, this,
                 &AbstractLogView::jumpToLine );
    }
    refreshOverview();
}

LineNumber AbstractLogView::getViewPosition() const
{
    LineNumber line;

    const auto selectedLine = selection_.selectedLine();
    if ( selectedLine.has_value() ) {
        line = *selectedLine;
    }
    else {
        // Middle of the view
        line = firstLine_ + LinesCount( getNbVisibleLines().get() / 2 );
    }

    return line;
}

void AbstractLogView::searchUsingFunction( QuickFindSearchFn searchFunction )
{
    disableFollow();
    ( quickFind_->*searchFunction )( selection_, quickFindPattern_->getMatcher() );
}

void AbstractLogView::setQuickFindResult( bool hasMatch, const Portion& portion )
{
    if ( portion.isValid() ) {
        LOG_DEBUG << "search " << portion.line();
        selection_.selectPortion( portion );
        selectionStartPos_ = FilePosition{ portion.line(), portion.startColumn() };
        selectionCurrentEndPos_ = FilePosition{ portion.line(), portion.endColumn() };
        LOG_DEBUG << "QuickFind synchronized range navigation: anchor=" << portion.line()
                  << " startColumn=" << portion.startColumn()
                  << " endColumn=" << portion.endColumn();
        displayLine( portion.line() );
        Q_EMIT newSelection( portion.line(), 1_lcount, 0_lcol, 0_length );
    }
    else if ( !hasMatch ) {
        selection_.clear();
    }
}

void AbstractLogView::searchForward()
{
    searchUsingFunction( &QuickFind::searchForward );
}

void AbstractLogView::searchBackward()
{
    searchUsingFunction( &QuickFind::searchBackward );
}

void AbstractLogView::incrementallySearchForward()
{
    searchUsingFunction( &QuickFind::incrementallySearchForward );
}

void AbstractLogView::incrementallySearchBackward()
{
    searchUsingFunction( &QuickFind::incrementallySearchBackward );
}

void AbstractLogView::incrementalSearchAbort()
{
    selection_ = quickFind_->incrementalSearchAbort();
    Q_EMIT changeQuickFind( "", QuickFindMux::Forward );
}

void AbstractLogView::incrementalSearchStop()
{
    auto oldSelection = quickFind_->incrementalSearchStop();
    if ( selection_.isEmpty() ) {
        selection_ = oldSelection;
    }
}

void AbstractLogView::allowFollowMode( bool allow )
{
    followElasticHook_.allowHook( allow );
}

void AbstractLogView::setSearchPattern( const RegularExpressionPattern& pattern )
{
    searchPattern_ = pattern;
    forceRefresh();
}

void AbstractLogView::setQuickHighlighters(
    const std::vector<QuickHighlighters>& quickHighlighters )
{
    quickHighlighters_ = quickHighlighters;
    forceRefresh();
}

void AbstractLogView::followSet( bool checked )
{
    followMode_ = checked;
    followElasticHook_.hook( checked );
    forceRefresh();

    if ( checked )
        jumpToBottom();
}

void AbstractLogView::textWrapSet( bool checked )
{
    invalidateWrappedLayouts();
    useTextWrap_ = checked;
    pendingWrapBottom_ = false;
    if ( !checked ) {
        pendingWrapAnchor_.reset();
    }
    updateScrollBars();
    forceRefresh();
}

void AbstractLogView::refreshOverview()
{
    assert( overviewWidget_ );

    // Create space for the Overview if needed
    if ( ( getOverview() != nullptr ) && getOverview()->isVisible() ) {
        setViewportMargins( 0, 0, OverviewWidth, 0 );
        overviewWidget_->show();
    }
    else {
        setViewportMargins( 0, 0, 0, 0 );
        overviewWidget_->hide();
    }
}

// Reset the QuickFind when the pattern is changed.
void AbstractLogView::handlePatternUpdated()
{
    LOG_DEBUG << "AbstractLogView::handlePatternUpdated()";

    quickFind_->resetLimits();
    forceRefresh();
}

// OR the current selection with the current search expression
void AbstractLogView::addToSearch()
{
    if ( selection_.isPortion() ) {
        LOG_DEBUG << "AbstractLogView::addToSearch()";
        Q_EMIT addToSearch( selection_.getSelectedText( logData_ ) );
    }
    else {
        LOG_ERROR << "AbstractLogView::addToSearch called for a wrong type of selection";
    }
}

// Replace the current search expression with the current selection
void AbstractLogView::replaceSearch()
{
    if ( selection_.isPortion() ) {
        LOG_DEBUG << "AbstractLogView::replaceSearch()";
        Q_EMIT replaceSearch( selection_.getSelectedText( logData_ ) );
    }
    else {
        LOG_ERROR << "AbstractLogView::replaceSearch called for a wrong type of selection";
    }
}

void AbstractLogView::excludeFromSearch()
{
    if ( selection_.isPortion() ) {
        LOG_DEBUG << "AbstractLogView::excludeFromSearch()";
        Q_EMIT excludeFromSearch( selection_.getSelectedText( logData_ ) );
    }
    else {
        LOG_ERROR << "AbstractLogView::excludeFromSearch called for a wrong type of selection";
    }
}

// Find next occurrence of the selected text (*)
void AbstractLogView::findNextSelected()
{
    // Use the selected 'word' and search forward
    if ( selection_.isPortion() ) {
        Q_EMIT changeQuickFind( selection_.getSelectedText( logData_ ), QuickFindMux::Forward );
        Q_EMIT searchNext();
    }
}

// Find next previous of the selected text (#)
void AbstractLogView::findPreviousSelected()
{
    if ( selection_.isPortion() ) {
        Q_EMIT changeQuickFind( selection_.getSelectedText( logData_ ), QuickFindMux::Backward );
        Q_EMIT searchNext();
    }
}

// Copy the selection to the clipboard
void AbstractLogView::copy()
{

    try {
        auto text = selection_.getSelectedText( logData_ );
        text.replace( QChar::Null, QChar::Space );
        sendTextToClipboard( text );
    } catch ( std::exception& err ) {
        LOG_ERROR << "failed to copy data to clipboard " << err.what();
    }
}

// Copy the selection with line numbers to the clipboard
void AbstractLogView::copyWithLineNumbers()
{
    try {
        auto text = selection_.getSelectedText( logData_, true );
        text.replace( QChar::Null, QChar::Space );
        sendTextToClipboard( text );
    } catch ( std::exception& err ) {
        LOG_ERROR << "failed to copy data to clipboard " << err.what();
    }
}

void AbstractLogView::markSelected()
{
    auto lines = selection_.getLines();
    if ( !lines.empty() ) {
        Q_EMIT markLines( lines );
    }
}

void AbstractLogView::saveToFile()
{
    auto start = 0_lnum;
    const auto totalLines = logData_->getNbLine();
    auto end = LineNumber{ totalLines.get() };

    saveLinesToFile( start, end );
}

void AbstractLogView::saveSelectedToFile()
{
    const auto ranges = selection_.getLineRanges();
    if ( ranges.empty() ) {
        LOG_DEBUG << "Save selection skipped: no selected rows";
        return;
    }
    saveLineRangesToFile( ranges );
}

void AbstractLogView::saveLinesToFile( LineNumber begin, LineNumber end )
{
    if ( begin >= end ) {
        LOG_DEBUG << "Save range skipped: empty range";
        return;
    }
    saveLineRangesToFile( { { begin, end - begin } } );
}

void AbstractLogView::saveLineRangesToFile(
    const klogg::vector<std::pair<LineNumber, LinesCount>>& ranges )
{
    auto filename = QFileDialog::getSaveFileName( this, "Save content" );
    if ( filename.isEmpty() ) {
        return;
    }

    QSaveFile saveFile{ filename };
    if ( !saveFile.open( QIODevice::WriteOnly | QIODevice::Truncate ) ) {
        LOG_ERROR << "Failed to open file to save";
        return;
    }

    QProgressDialog progressDialog( this );
    progressDialog.setLabelText( tr( "Saving content to %1" ).arg( filename ) );
    klogg::vector<std::pair<LineNumber, LinesCount>> offsets;
    const auto chunkSize = 5000_lcount;
    for ( const auto& range : ranges ) {
        auto lineOffset = range.first;
        auto remaining = range.second;
        while ( remaining > 0_lcount ) {
            const auto count = std::min( remaining, chunkSize );
            offsets.emplace_back( lineOffset, count );
            lineOffset += count;
            remaining -= count;
        }
    }
    LOG_DEBUG << "Saving selected row ranges=" << ranges.size() << " chunks=" << offsets.size();

    const QTextCodec* codec = logData_->getDisplayEncoding();
    if ( !codec ) {
        codec = QTextCodec::codecForName( "utf-8" );
    }

    AtomicFlag interruptRequest;

    progressDialog.setRange( 0, 1000 );
    connect( &progressDialog, &QProgressDialog::canceled,
             [ &interruptRequest ]() { interruptRequest.set(); } );

    tbb::flow::graph saveFileGraph;
    using LinesData = std::pair<klogg::vector<QString>, bool>;
    auto lineReader = tbb::flow::input_node<LinesData>(
        saveFileGraph,
        [ this, &offsets, &interruptRequest, &progressDialog, offsetIndex = 0u,
          finalLine = false ]( tbb::flow_control& fc ) mutable -> LinesData {
            if ( !interruptRequest && offsetIndex < offsets.size() ) {
                const auto& offset = offsets.at( offsetIndex );
                LinesData lines{ logData_->getLines( offset.first, offset.second ), true };
                for ( auto& l : lines.first ) {
#if !defined( Q_OS_WIN )
                    l.append( QChar::CarriageReturn );
#endif
                    l.append( QChar::LineFeed );
                }

                offsetIndex++;
                progressDialog.setValue( static_cast<int>(
                    std::floor( static_cast<float>( offsetIndex )
                                / static_cast<float>( offsets.size() + 1 ) * 1000.f ) ) );
                return lines;
            }
            else if ( !finalLine ) {
                finalLine = true;
            }
            else {
                fc.stop();
            }

            return {};
        } );

    auto lineWriter = tbb::flow::function_node<LinesData, tbb::flow::continue_msg>(
        saveFileGraph, 1,
        [ &interruptRequest, &codec, &saveFile,
          &progressDialog ]( const LinesData& lines ) mutable {
            if ( !lines.second ) {
                if ( !interruptRequest ) {
                    saveFile.commit();
                }

                progressDialog.finished( 0 );
                return tbb::flow::continue_msg{};
            }

            for ( const auto& l : lines.first ) {

                const auto encodedLine = codec->fromUnicode( l );
                const auto written = saveFile.write( encodedLine );

                if ( written != encodedLine.size() ) {
                    LOG_ERROR << "Saving file write failed";
                    interruptRequest.set();
                    return tbb::flow::continue_msg{};
                }
            }
            return tbb::flow::continue_msg{};
        } );

    tbb::flow::make_edge( lineReader, lineWriter );

    progressDialog.setWindowModality( Qt::ApplicationModal );
    progressDialog.open();

    lineReader.activate();
    saveFileGraph.wait_for_all();
}

void AbstractLogView::updateSearchLimits()
{
    forceRefresh();

    Q_EMIT changeSearchLimits( searchStart_, searchEnd_ );
}

void AbstractLogView::setSearchStart()
{
    const auto selectedLine = selection_.selectedLine();
    searchStart_
        = selectedLine.has_value() ? displayLineNumber( *selectedLine ) - 1_lcount : 0_lnum;
    updateSearchLimits();
}

void AbstractLogView::setSearchEnd()
{
    const auto selectedLine = selection_.selectedLine();
    searchEnd_ = selectedLine.has_value() ? displayLineNumber( *selectedLine )
                                          : LineNumber( logData_->getNbLine().get() );
    updateSearchLimits();
}

void AbstractLogView::setSelectionStart()
{
    selectionStart_ = selection_.selectedLine();
}

void AbstractLogView::setSelectionEnd()
{
    const auto selectionEnd = selection_.selectedLine();

    if ( selectionStart_ && selectionEnd ) {
        selection_.selectRange( *selectionStart_, *selectionEnd );
        selectionStart_ = {};

        forceRefresh();
    }
}

//
// Public functions
//

void AbstractLogView::updateData()
{
    LOG_DEBUG << "AbstractLogView::updateData";
    // Appending unrelated records must not restart the earlier record's index.
    // Compare retained decoded content so replacement/truncation/encoding changes
    // still invalidate precisely the affected records.
    if ( useTextWrap_ ) {
        for ( auto it = wrappedLayouts_.begin(); it != wrappedLayouts_.end(); ) {
            const auto line = LineNumber{ it->first };
            const bool gone = line >= logData_->getNbLine();
            const auto text = gone ? QString{} : logData_->getExpandedLineString( line );
            if ( gone || QStringView( text ) != it->second.unwrappedLine() ) {
                if ( line == firstLine_ && firstWrappedRow_ < it->second.wrappedLinesCount() ) {
                    pendingWrapAnchor_ = it->second.sourceColumn( firstWrappedRow_ );
                    firstWrappedRow_ = 0;
                }
                LOG_DEBUG << "Discarded changed wrapped record: line=" << line
                          << " removed=" << gone;
                it = wrappedLayouts_.erase( it );
            }
            else {
                ++it;
            }
        }
    }

    const auto lastLineNumber = LineNumber( logData_->getNbLine().get() );

    // Check the top Line is within range
    if ( firstLine_ >= lastLineNumber ) {
        firstLine_ = 0_lnum;
        pendingWrapAnchor_.reset();
        firstCol_ = 0_lcol;
        verticalScrollBar()->setValue( 0 );
        horizontalScrollBar()->setValue( 0 );
    }

    // Crop selection if it become out of range
    if ( lastLineNumber == 0_lnum ) {
        selection_.clear();
        selectionStartPos_ = {};
        selectionCurrentEndPos_ = {};
        LOG_DEBUG << "Selection cleared after source became empty";
    }
    else {
        selection_.crop( lastLineNumber - 1_lcount );
        if ( selectionStartPos_.line() >= lastLineNumber ) {
            selectionStartPos_ = FilePosition{ lastLineNumber - 1_lcount, 0_lcol };
        }
        if ( selectionCurrentEndPos_.line() >= lastLineNumber ) {
            selectionCurrentEndPos_ = FilePosition{ lastLineNumber - 1_lcount, 0_lcol };
        }
    }

    // Adapt the scroll bars to the new content
    updateScrollBars();

    // Reset the QuickFind in case we have new stuff to search into
    quickFind_->resetLimits();

    if ( followMode_ )
        jumpToBottom();

    // Update the overview if we have one
    if ( overview_ != nullptr ) {
        // Calculate the index of the last line shown
        const LineNumber lastLine = qMin( lastLineNumber, firstLine_ + getNbVisibleLines() );
        overview_->updateCurrentPosition( firstLine_, lastLine );
    }

    forceRefresh();
}

void AbstractLogView::updateFont( const QFont& font )
{
    setFont( font );
    pixmapFontMetrics_ = pixmapFontMetrics( font );
    updateDisplaySize();
    update();
}

void AbstractLogView::updateDisplaySize()
{
    invalidateWrappedLayouts();
    // Font is assumed to be mono-space (is restricted by options dialog)
    charHeight_ = std::max( pixmapFontMetrics_.height(), 1 );
    charWidth_ = textWidth( pixmapFontMetrics_, QString( "m" ) );

    // Update the scroll bars
    updateScrollBars();
    verticalScrollBar()->setPageStep( static_cast<int>( getNbVisibleLines().get() ) );

    if ( followMode_ )
        jumpToBottom();

    LOG_DEBUG << "viewport.width()=" << viewport()->width();
    LOG_DEBUG << "viewport.height()=" << viewport()->height();
    LOG_DEBUG << "width()=" << width();
    LOG_DEBUG << "height()=" << height();

    if ( overviewWidget_ )
        overviewWidget_->setGeometry( viewport()->width() + 2, 1, OverviewWidth - 1,
                                      viewport()->height() );

    // Our text area cache is now invalid
    textAreaCache_.invalid_ = true;
    textAreaCache_.pixmap_ = QPixmap{
        static_cast<int>( std::ceil( viewport()->width() * viewport()->devicePixelRatio() ) ),
        static_cast<int>( std::ceil( static_cast<int>( getNbVisibleLines().get() ) * charHeight_
                                     * viewport()->devicePixelRatio() ) )
    };
    textAreaCache_.pixmap_.setDevicePixelRatio( viewport()->devicePixelRatio() );
}

LineNumber AbstractLogView::getTopLine() const
{
    return firstLine_;
}

LineNumber AbstractLogView::visibleLineStart() const
{
    return firstLine_;
}

LineNumber AbstractLogView::visibleLineEnd() const
{
    if ( logData_ == nullptr || logData_->getNbLine() == 0_lcount ) {
        return 0_lnum;
    }

    const auto layout = visibleLayoutFor( firstLine_, getNbVisibleLines(), firstWrappedRow_ );
    if ( layout.lastVisibleLine.has_value() ) {
        return *layout.lastVisibleLine;
    }

    return firstLine_;
}

QString AbstractLogView::getSelectedText() const
{
    return selection_.getSelectedText( logData_ );
}

bool AbstractLogView::isPartialSelection() const
{
    return selection_.isPortion();
}

void AbstractLogView::selectAll()
{
    const auto count = logData_->getNbLine();
    if ( count == 0_lcount ) {
        selection_.clear();
        LOG_DEBUG << "Select all skipped: source is empty";
    }
    else {
        selection_.selectRange( 0_lnum, LineNumber( count.get() ) - 1_lcount );
        selectionStartPos_ = FilePosition{ 0_lnum, 0_lcol };
        selectionCurrentEndPos_ = FilePosition{ LineNumber( count.get() ) - 1_lcount, 0_lcol };
    }
    forceRefresh();
}

void AbstractLogView::trySelectLine( LineNumber lineToSelect )
{
    const auto count = logData_->getNbLine();
    if ( count == 0_lcount ) {
        selection_.clear();
        LOG_DEBUG << "Line navigation skipped: source is empty";
        return;
    }
    if ( lineToSelect >= count ) {
        lineToSelect = LineNumber{ count.get() } - 1_lcount;
    }

    selectAndDisplayLine( lineToSelect );
}

void AbstractLogView::selectAndDisplayLine( LineNumber line )
{
    if ( logData_->getNbLine() == 0_lcount ) {
        selection_.clear();
        LOG_DEBUG << "Selection navigation skipped: source is empty";
        return;
    }
    disableFollow();
    selection_.selectLine( line );
    selectionStartPos_ = FilePosition{ line, 0_lcol };
    selectionCurrentEndPos_ = selectionStartPos_;
    displayLine( line );
    Q_EMIT newSelection( line, 1_lcount, 0_lcol, 0_length );
}

void AbstractLogView::selectPortionAndDisplayLine( LineNumber line, LinesCount nLines,
                                                   LineColumn startCol, LineLength nSymbols )
{
    disableFollow();
    selection_.selectLine( line );
    selectionStartPos_ = FilePosition{ line, startCol };
    selectionCurrentEndPos_ = FilePosition{ line, startCol + nSymbols };
    if ( useTextWrap_ ) {
        revealWrappedColumn( line, startCol );
    }
    else {
        displayLine( line );
    }
    Q_EMIT newSelection( line, nLines, startCol, nSymbols );
}

// The difference between this function and displayLine() is quite
// subtle: this one always jump, even if the line passed is visible.
void AbstractLogView::jumpToLine( LineNumber line )
{
    const QScopedValueRollback<bool> absoluteJump( wrappedAbsoluteJump_, true );
    pendingWrapAnchor_.reset();
    pendingWrapBottom_ = false;
    pendingWrapBackRows_ = 0;
    firstWrappedRow_ = 0;
    // Put the selected line in the middle if possible
    auto newTopLine = line - LinesCount( getNbVisibleLines().get() / 2 );
    if ( useTextWrap_ ) {
        const auto centeredLayout = visibleLayoutFor( newTopLine, getNbVisibleLines() );
        if ( centeredLayout.lastVisibleLine && line > *centeredLayout.lastVisibleLine ) {
            LOG_DEBUG << "Jump to line: wrapped centering would hide target=" << line.get()
                      << " centeredTop=" << newTopLine.get()
                      << " centeredLast=" << centeredLayout.lastVisibleLine->get();
            newTopLine = line;
        }
        else {
            LOG_DEBUG << "Jump to line: wrapped target fits centered viewport target=" << line.get()
                      << " top=" << newTopLine.get();
        }
    }
    // This will also trigger a scrollContents event
    verticalScrollBar()->setValue( lineNumberToVerticalScroll( newTopLine ) );
    forceRefresh();
}

void AbstractLogView::setLineNumbersVisible( bool lineNumbersVisible )
{
    lineNumbersVisible_ = lineNumbersVisible;
}

void AbstractLogView::forceRefresh()
{
    // Invalidate our cache
    textAreaCache_.invalid_ = true;
    update();
}

void AbstractLogView::setSearchLimits( LineNumber startLine, LineNumber endLine )
{
    searchStart_ = startLine;
    searchEnd_ = endLine;

    forceRefresh();
}

//
// Private functions
//

// Returns the number of lines visible in the viewport
LinesCount AbstractLogView::getNbVisibleLines() const
{
    return LinesCount(
        static_cast<LinesCount::UnderlyingType>( viewport()->height() / charHeight_ + 1 ) );
}

// Returns the number of columns visible in the viewport
LineLength AbstractLogView::getNbVisibleCols() const
{
    const auto scrollBarWidth = verticalScrollBar()->isVisible() ? verticalScrollBar()->width() : 0;
    return LineLength{ ( textAreaWidthPx() - scrollBarWidth ) / charWidth_ + 1 };
}

namespace {
// Same padding as the line numbers on each side of the annotation text.
constexpr int AnnotationPaddingPx = 3;
// Half the width of the annotation column's edge that a drag resizes.
constexpr int AnnotationEdgeGripPx = 3;
// Characters of text an annotation column dragged wider still leaves.
constexpr int MinTextCharsBesideAnnotation = 8;
} // namespace

int AbstractLogView::annotationAreaWidthPx() const
{
    const auto chars = annotationColumnChars();
    if ( chars <= 0 ) {
        return 0;
    }
    // A width chosen in a wider window still leaves the text its few characters here.
    return 2 * AnnotationPaddingPx + charWidth_ * std::min( chars, maxAnnotationColumnChars() );
}

int AbstractLogView::maxAnnotationColumnChars() const
{
    if ( charWidth_ <= 0 ) {
        return 1;
    }
    const auto maxChars
        = ( viewport()->width() - leftMarginPx_ - 2 * AnnotationPaddingPx ) / charWidth_
          - MinTextCharsBesideAnnotation;
    return std::max( 1, maxChars );
}

int AbstractLogView::textWidthInChars( const QString& text ) const
{
    if ( text.isEmpty() || charWidth_ <= 0 ) {
        return 0;
    }
    const auto width = textWidth( pixmapFontMetrics_, text );
    return ( width + charWidth_ - 1 ) / charWidth_;
}

bool AbstractLogView::isOnAnnotationColumnEdge( const QPoint& position ) const
{
    if ( rightMarginPx_ <= 0 || !isAnnotationColumnResizable() ) {
        return false;
    }
    const auto edgeX = viewport()->width() - rightMarginPx_;
    return std::abs( position.x() - edgeX ) <= AnnotationEdgeGripPx;
}

int AbstractLogView::annotationColumnCharsForEdgeAt( int xPos ) const
{
    if ( charWidth_ <= 0 ) {
        return 1;
    }
    const auto textPx = viewport()->width() - xPos - 2 * AnnotationPaddingPx;
    const auto chars = ( textPx + charWidth_ / 2 ) / charWidth_;
    return std::clamp( chars, 1, maxAnnotationColumnChars() );
}

void AbstractLogView::updateAnnotationEdgeCursor( const QPoint& position )
{
    const auto onEdge = annotationColumnResizing_ || isOnAnnotationColumnEdge( position );
    if ( onEdge == annotationEdgeCursorShown_ ) {
        return;
    }
    annotationEdgeCursorShown_ = onEdge;
    if ( onEdge ) {
        viewport()->setCursor( Qt::SplitHCursor );
    }
    else {
        viewport()->unsetCursor();
    }
}

int AbstractLogView::textAreaWidthPx() const
{
    return viewport()->width() - leftMarginPx_ - annotationAreaWidthPx();
}

QString AbstractLogView::annotationToolTipAt( const QPoint& position ) const
{
    if ( rightMarginPx_ <= 0 || annotationTextWidthPx_ <= 0 || charHeight_ <= 0
         || position.x() < viewport()->width() - rightMarginPx_ ) {
        return {};
    }
    const auto row = convertCoordToLine( position.y() );
    if ( !row || *row >= logData_->getNbLine() ) {
        return {};
    }
    const auto lineText = logData_->getLineString( *row );
    if ( auto toolTip = lineAnnotationToolTip( *row, lineText ); !toolTip.isEmpty() ) {
        return toolTip;
    }
    const auto annotation = lineAnnotation( *row, lineText );
    const QFontMetrics metrics( font() );
    if ( annotation.isEmpty()
         || metrics.horizontalAdvance( annotation ) <= annotationTextWidthPx_ ) {
        return {};
    }
    return annotation;
}

QRect AbstractLogView::annotationCellAt( const QPoint& position ) const
{
    if ( rightMarginPx_ <= 0 || charHeight_ <= 0 || position.y() < drawingTopOffset_ ) {
        return {};
    }
    const auto row = static_cast<size_t>( ( position.y() - drawingTopOffset_ ) / charHeight_ );
    if ( row >= wrappedLinesInfo_.size() ) {
        return {};
    }
    // A wrapped line takes several rows; its cell takes them all.
    const auto line = wrappedLinesInfo_[ row ].lineNumber;
    auto first = row;
    while ( first > 0 && wrappedLinesInfo_[ first - 1 ].lineNumber == line ) {
        --first;
    }
    auto last = row;
    while ( last + 1 < wrappedLinesInfo_.size()
            && wrappedLinesInfo_[ last + 1 ].lineNumber == line ) {
        ++last;
    }
    return QRect( viewport()->width() - rightMarginPx_,
                  drawingTopOffset_ + static_cast<int>( first ) * charHeight_, rightMarginPx_,
                  static_cast<int>( last - first + 1 ) * charHeight_ );
}

// Converts the mouse x, y coordinates to the line number in the file
OptionalLineNumber AbstractLogView::convertCoordToLine( int yPos ) const
{
    const auto offset = std::abs( ( yPos - drawingTopOffset_ ) / charHeight_ );
    const auto wrappedLineInfoIndex = static_cast<size_t>( std::floor( offset ) );
    if ( wrappedLineInfoIndex < wrappedLinesInfo_.size() && !wrappedLinesInfo_.empty() ) {
        return wrappedLinesInfo_[ wrappedLineInfoIndex ].lineNumber;
    }
    else {
        return OptionalLineNumber{};
    }
}

// Converts the mouse x, y coordinates to the char coordinates (in the file)
// This function ensure the pos exists in the file.
FilePosition AbstractLogView::convertCoordToFilePos( const QPoint& pos ) const
{
    const auto offset = std::abs( ( pos.y() - drawingTopOffset_ ) / charHeight_ );

    if ( wrappedLinesInfo_.empty() ) {
        return FilePosition{ 0_lnum, 0_lcol };
    }

    const auto wrappedLineInfoIndex = wrappedLinesInfo_.size() > 1
                                          ? std::clamp( static_cast<size_t>( std::floor( offset ) ),
                                                        size_t{ 0 }, wrappedLinesInfo_.size() - 1 )
                                          : 0;

    const auto& wrappedLineData = wrappedLinesInfo_[ wrappedLineInfoIndex ];
    const auto lineIndex = wrappedLineData.lineNumber;
    const auto wrappedLineIndex = wrappedLineData.wrappedLineIndex;
    const auto& wrappedString = wrappedLineData.wrappedString;

    auto clampedLineIndex = lineIndex;
    if ( clampedLineIndex >= logData_->getNbLine() ) {
        clampedLineIndex = LineNumber( logData_->getNbLine().get() ) - 1_lcount;
    }

    const WrappedString::WrappedStringPart lineText = wrappedString.unwrappedLine();

    if ( lineText.size() <= 1 ) {
        return FilePosition{ clampedLineIndex, 0_lcol };
    }

    const WrappedString::WrappedStringPart visibleText
        = useTextWrap_ ? wrappedString.wrappedLine( wrappedLineIndex )
                       : lineText.mid( firstCol_.get(), getNbVisibleCols().get() );

    if ( visibleText.isEmpty() ) {
        LOG_DEBUG << "Hit testing past the visible text: line=" << clampedLineIndex;
        return FilePosition{ clampedLineIndex,
                             LineColumn{ type_safe::narrow_cast<LineColumn::UnderlyingType>(
                                 lineText.size() - 1 ) } };
    }
    if ( !wrappedLineData.prefixMetrics || *wrappedLineData.prefixMetrics != pixmapFontMetrics_ ) {
        wrappedLineData.prefixWidths.clear();
        wrappedLineData.prefixMetrics = pixmapFontMetrics_;
    }

    int low = 0;
    int high = klogg::isize( visibleText );
    while ( low < high ) {
        const auto middle = low + ( high - low ) / 2;
        const auto key = std::make_pair(
            static_cast<qsizetype>( visibleText.data() - lineText.data() ), middle );
        auto cached = wrappedLineData.prefixWidths.find( key );
        if ( cached == wrappedLineData.prefixWidths.end() ) {
            cached
                = wrappedLineData.prefixWidths
                      .emplace( key, textWidth( pixmapFontMetrics_, visibleText.left( middle ) ) )
                      .first;
        }
        if ( cached->second + leftMarginPx_ < pos.x() ) {
            low = middle + 1;
        }
        else {
            high = middle;
        }
    }
    auto column = LineColumn{ low } - 1_length;
    if ( useTextWrap_ ) {
        column += LineLength{ type_safe::narrow_cast<LineLength::UnderlyingType>(
            visibleText.data() - lineText.data() ) };
    }
    else {
        column += LineLength{ firstCol_.get() };
    }

    const auto maxColumn
        = LineColumn( type_safe::narrow_cast<LineColumn::UnderlyingType>( std::min(
              lineText.size(), static_cast<decltype( lineText.size() )>(
                                   std::numeric_limits<LineColumn::UnderlyingType>::max() ) ) ) )
          - 1_length;

    column = std::clamp( column, 0_lcol, maxColumn );

    LOG_DEBUG << "AbstractLogView::convertCoordToFilePos col=" << column
              << " line=" << clampedLineIndex;
    return FilePosition{ clampedLineIndex, column };
}

// Makes the widget adjust itself to display the passed line.
// Doing so, it will throw itself a scrollContents event.
void AbstractLogView::displayLine( LineNumber line )
{
    if ( useTextWrap_ ) {
        const auto portion = selection_.getPortionForLine( line );
        if ( portion.isValid() ) {
            revealWrappedColumn( line, portion.startColumn() );
            return;
        }
        const auto visible = visibleLayoutFor( firstLine_, getNbVisibleLines(), firstWrappedRow_ );
        if ( ( line == firstLine_
               && ( firstWrappedRow_ != 0 || pendingWrapAnchor_ || pendingWrapBottom_ ) )
             || line < firstLine_ || !visible.lastVisibleLine || line > *visible.lastVisibleLine ) {
            LOG_DEBUG << "Reveal wrapped whole-line navigation: target=" << line
                      << " first=" << firstLine_ << " firstRow=" << firstWrappedRow_;
            revealWrappedColumn( line, 0_lcol );
        }
        else {
            LOG_DEBUG << "Wrapped navigation target already visible: line=" << line;
            forceRefresh();
        }
        return;
    }
    // If the line is already the screen
    if ( ( line >= firstLine_ ) && ( line < ( firstLine_ + getNbVisibleLines() ) ) ) {
        // Invalidate our cache
        forceRefresh();
    }
    else {
        jumpToLine( line );
    }

    const auto portion = selection_.getPortionForLine( line );
    if ( portion.isValid() ) {
        horizontalScrollBar()->setValue( type_safe::narrow_cast<int>(
            portion.endColumn().get() - getNbVisibleCols().get() + 1 ) );
    }
}

// Move the selection up and down by the passed number of lines
void AbstractLogView::moveSelection( LinesCount delta, bool isDeltaNegative )
{
    LOG_DEBUG << "AbstractLogView::moveSelection delta=" << delta;
    if ( logData_->getNbLine() == 0_lcount ) {
        selection_.clear();
        LOG_DEBUG << "Selection movement skipped: source is empty";
        return;
    }

    const auto ranges = selection_.getLineRanges();
    LineNumber newLine;

    if ( !ranges.empty() ) {
        if ( isDeltaNegative )
            newLine = ranges.front().first - delta;
        else
            newLine = ranges.back().first + ranges.back().second - 1_lcount + delta;
    }

    if ( newLine >= logData_->getNbLine() ) {
        newLine = LineNumber( logData_->getNbLine().get() ) - 1_lcount;
    }

    // Select and display the new line
    selection_.selectLine( newLine );
    displayLine( newLine );
    selectionStartPos_ = FilePosition{ newLine, 0_lcol };
    selectionCurrentEndPos_ = selectionStartPos_;
    Q_EMIT newSelection( newLine, selection_.getSelectedLinesCount(), 0_lcol,
                         LineLength{ getSelectedText().size() } );
}

// Make the start of the lines visible
void AbstractLogView::jumpToStartOfLine()
{
    horizontalScrollBar()->setValue( 0 );
}

LineLength AbstractLogView::maxLineLength( const klogg::vector<LineNumber>& lines ) const
{
    if ( lines.empty() ) {
        LOG_DEBUG << "Maximum selected line length: selection is empty";
        return 0_length;
    }
    const auto longestLine = std::max_element(
        lines.cbegin(), lines.cend(), [ this ]( const auto& lhs, const auto& rhs ) {
            const auto lhsLength = logData_->getLineLength( lhs );
            const auto rhsLength = logData_->getLineLength( rhs );
            return lhsLength < rhsLength;
        } );

    return logData_->getLineLength( LineNumber( *longestLine ) );
}

// Make the end of the lines in the selection visible
void AbstractLogView::jumpToEndOfLine()
{
    const auto selection = selection_.getLines();
    horizontalScrollBar()->setValue( type_safe::narrow_cast<int>( maxLineLength( selection ).get()
                                                                  - getNbVisibleCols().get() ) );
}

// Make the end of the lines on the screen visible
void AbstractLogView::jumpToRightOfScreen()
{
    const auto nbVisibleLines = getNbVisibleLines();

    klogg::vector<LineNumber::UnderlyingType> visibleLinesNumbers( nbVisibleLines.get() );
    std::iota( visibleLinesNumbers.begin(), visibleLinesNumbers.end(), firstLine_.get() );

    klogg::vector<LineNumber> visibleLines( nbVisibleLines.get() );
    std::transform( visibleLinesNumbers.cbegin(), visibleLinesNumbers.cend(), visibleLines.begin(),
                    []( auto number ) { return LineNumber{ number }; } );
    horizontalScrollBar()->setValue( type_safe::narrow_cast<int>(
        maxLineLength( visibleLines ).get() - getNbVisibleCols().get() ) );
}

// Jump to the first line
void AbstractLogView::jumpToTop()
{
    // This will also trigger a scrollContents event
    verticalScrollBar()->setValue( 0 );
    forceRefresh(); // in case the screen hasn't moved
}

// Jump to the last line
void AbstractLogView::jumpToBottom()
{
    const QScopedValueRollback<bool> absoluteJump( wrappedAbsoluteJump_, true );
    pendingWrapAnchor_.reset();
    pendingWrapBottom_ = useTextWrap_ && isWrappedLayoutPending();
    // This will also trigger a scrollContents event
    verticalScrollBar()->setValue( verticalScrollBar()->maximum() );

    forceRefresh();
}

// Select the word under the given position
void AbstractLogView::selectWordAtPosition( const FilePosition& pos )
{
    const QString line = logData_->getExpandedLineString( pos.line() );

    const int clickPos = type_safe::narrow_cast<int>( pos.column().get() );

    const auto isWordSeparator = []( QChar c ) {
        return !c.isLetterOrNumber() && c.category() != QChar::Punctuation_Connector;
    };

    if ( line.isEmpty() || isWordSeparator( line[ clickPos ] ) ) {
        return;
    }

    const auto wordStart
        = std::find_if( line.rbegin() + line.size() - clickPos, line.rend(), isWordSeparator );
    const auto selectionStart = LineColumn{ type_safe::narrow_cast<LineColumn::UnderlyingType>(
        std::distance( line.begin(), wordStart.base() ) ) };

    const auto wordEnd = std::find_if( line.begin() + clickPos, line.end(), isWordSeparator );
    const auto selectionEnd = LineColumn{ type_safe::narrow_cast<LineColumn::UnderlyingType>(
        std::distance( line.begin(), wordEnd ) - 1 ) };

    selection_.selectPortion( pos.line(), selectionStart, selectionEnd );
    updateGlobalSelection();
    forceRefresh();
}

// Update the system global (middle click) selection (X11 only)
void AbstractLogView::updateGlobalSelection()
{
    try {
        auto clipboard = QApplication::clipboard();
        // Updating it only for "non-trivial" (range or portion) selections
        if ( !selection_.isSingleLine() )
            clipboard->setText( selection_.getSelectedText( logData_ ), QClipboard::Selection );
    } catch ( std::exception& err ) {
        LOG_ERROR << "failed to copy data to clipboard " << err.what();
    }
}

void AbstractLogView::selectAndDisplayRange( FilePosition pos )
{
    disableFollow();
    selection_.selectRangeFromPrevious( pos.line() );
    selectionStartPos_ = FilePosition{ selection_.anchorLine().value_or( 0_lnum ), 0_lcol };
    selectionCurrentEndPos_ = pos;
    displayLine( pos.line() );
    LOG_DEBUG << "Keyboard row range selected: anchor=" << selectionStartPos_.line()
              << " end=" << pos.line() << " rows=" << selection_.getSelectedLinesCount();
    Q_EMIT newSelection( pos.line(), selection_.getSelectedLinesCount(), 0_lcol, 0_length );
}

// Create the pop-up menu
void AbstractLogView::createMenu()
{
    copyAction_ = new QAction( tr( "&Copy" ), this );
    // No text as this action title depends on the type of selection
    connect( copyAction_, &QAction::triggered, this, [ this ]( auto ) { this->copy(); } );

    copyWithLineNumbersAction_ = new QAction( tr( "Copy with line numbers" ), this );
    // No text as this action title depends on the type of selection
    connect( copyWithLineNumbersAction_, &QAction::triggered, this,
             [ this ]( auto ) { this->copyWithLineNumbers(); } );

    markAction_ = new QAction( tr( "&Mark" ), this );
    connect( markAction_, &QAction::triggered, this, [ this ]( auto ) { this->markSelected(); } );

    saveToFileAction_ = new QAction( tr( "Save to file" ), this );
    connect( saveToFileAction_, &QAction::triggered, this,
             [ this ]( auto ) { this->saveToFile(); } );

    saveSelectedToFileAction_ = new QAction( tr( "Save selected to file" ), this );
    connect( saveSelectedToFileAction_, &QAction::triggered, this,
             [ this ]( auto ) { this->saveSelectedToFile(); } );

    // For '#' and '*', shortcuts doesn't seem to work but
    // at least it displays them in the menu, we manually handle those keys
    // as keys event anyway (in keyPressEvent).
    findNextAction_ = new QAction( tr( "Find &next" ), this );
    findNextAction_->setShortcut( Qt::Key_Asterisk );
    findNextAction_->setStatusTip( tr( "Find the next occurrence" ) );
    connect( findNextAction_, &QAction::triggered, this,
             [ this ]( auto ) { this->findNextSelected(); } );

    findPreviousAction_ = new QAction( tr( "Find &previous" ), this );
    findPreviousAction_->setShortcut( tr( "/" ) );
    findPreviousAction_->setStatusTip( tr( "Find the previous occurrence" ) );
    connect( findPreviousAction_, &QAction::triggered,
             [ this ]( auto ) { this->findPreviousSelected(); } );

    replaceSearchAction_ = new QAction( tr( "&Replace search" ), this );
    replaceSearchAction_->setStatusTip( tr( "Replace the search expression with the selection" ) );
    connect( replaceSearchAction_, &QAction::triggered, this,
             [ this ]( auto ) { this->replaceSearch(); } );

    addToSearchAction_ = new QAction( tr( "&Add to search" ), this );
    addToSearchAction_->setStatusTip( tr( "Add the selection to the current search" ) );
    connect( addToSearchAction_, &QAction::triggered, this,
             [ this ]( auto ) { this->addToSearch(); } );

    excludeFromSearchAction_ = new QAction( tr( "&Exclude from search" ), this );
    excludeFromSearchAction_->setStatusTip( tr( "Excludes the selection from search" ) );
    connect( excludeFromSearchAction_, &QAction::triggered, this,
             [ this ]( auto ) { this->excludeFromSearch(); } );

    setSearchStartAction_ = new QAction( tr( "Set search start" ), this );
    connect( setSearchStartAction_, &QAction::triggered, this,
             [ this ]( auto ) { this->setSearchStart(); } );

    setSearchEndAction_ = new QAction( tr( "Set search end" ), this );
    connect( setSearchEndAction_, &QAction::triggered, this,
             [ this ]( auto ) { this->setSearchEnd(); } );

    clearSearchLimitAction_ = new QAction( tr( "Clear search limits" ), this );
    connect( clearSearchLimitAction_, &QAction::triggered, this,
             [ this ]( auto ) { this->clearSearchLimits(); } );

    setSelectionStartAction_ = new QAction( tr( "Set selection start" ), this );
    connect( setSelectionStartAction_, &QAction::triggered, this,
             [ this ]( auto ) { this->setSelectionStart(); } );

    setSelectionEndAction_ = new QAction( tr( "Set selection end" ), this );
    connect( setSelectionEndAction_, &QAction::triggered, this,
             [ this ]( auto ) { this->setSelectionEnd(); } );

    saveDefaultSplitterSizesAction_ = new QAction( tr( "Save splitter position" ), this );
    connect( saveDefaultSplitterSizesAction_, &QAction::triggered, this,
             [ this ]( auto ) { Q_EMIT saveDefaultSplitterSizes(); } );

    sendToScratchpadAction_ = new QAction( tr( "Send to scratchpad" ), this );
    connect( sendToScratchpadAction_, &QAction::triggered, this,
             [ this ]( auto ) { Q_EMIT sendSelectionToScratchpad(); } );

    replaceInScratchpadAction_ = new QAction( tr( "Replace scratchpad" ), this );
    connect( replaceInScratchpadAction_, &QAction::triggered, this,
             [ this ]( auto ) { Q_EMIT replaceScratchpadWithSelection(); } );

    popupMenu_ = new QMenu( this );
    popupMenu_->setObjectName( QStringLiteral( "logViewContextMenu" ) );
    auto* analyze = popupMenu_->addAction( tr( "Analyze selected rows in Regex Lab" ) );
    analyze->setObjectName( "analyzeInRegexLabAction" );
    connect( analyze, &QAction::triggered, this,
             [ this ] { Q_EMIT analyzeSelectionRequested(); } );
    // Shown only while an AI provider is configured (#261).
    askAiAction_ = popupMenu_->addAction( tr( "Ask AI about selected lines..." ) );
    askAiAction_->setObjectName( "askAiAction" );
    askAiAction_->setVisible( false );
    connect( askAiAction_, &QAction::triggered, this, [ this ] { Q_EMIT askAiRequested(); } );
    // Shown only while an embedding model is set (#351).
    similarLinesAction_ = popupMenu_->addAction( tr( "Find similar lines..." ) );
    similarLinesAction_->setObjectName( "similarLinesAction" );
    similarLinesAction_->setVisible( false );
    connect( similarLinesAction_, &QAction::triggered, this,
             [ this ] { Q_EMIT similarLinesRequested(); } );
    highlightersMenu_ = new HighlightersMenu( tr( "Highlighters" ), popupMenu_ );
    popupMenu_->addMenu( highlightersMenu_ );
    colorLabelsMenu_ = popupMenu_->addMenu( tr( "Color labels" ) );

    popupMenu_->addSeparator();
    popupMenu_->addAction( markAction_ );
    popupMenu_->addSeparator();
    popupMenu_->addAction( copyAction_ );
    popupMenu_->addAction( copyWithLineNumbersAction_ );
    popupMenu_->addAction( sendToScratchpadAction_ );
    popupMenu_->addAction( replaceInScratchpadAction_ );
    sendToPreviewMenu_ = popupMenu_->addMenu( tr( "Send to Preview" ) );
    connect( sendToPreviewMenu_, &QMenu::aboutToShow, this, &AbstractLogView::updatePreviewMenu );
    popupMenu_->addSeparator();
    popupMenu_->addAction( findNextAction_ );
    popupMenu_->addAction( findPreviousAction_ );
    popupMenu_->addSeparator();
    popupMenu_->addAction( replaceSearchAction_ );
    popupMenu_->addAction( addToSearchAction_ );
    popupMenu_->addAction( excludeFromSearchAction_ );
    popupMenu_->addSeparator();
    popupMenu_->addAction( setSearchStartAction_ );
    popupMenu_->addAction( setSearchEndAction_ );
    popupMenu_->addAction( clearSearchLimitAction_ );
    popupMenu_->addSeparator();
    popupMenu_->addAction( setSelectionStartAction_ );
    popupMenu_->addAction( setSelectionEndAction_ );
    popupMenu_->addSeparator();
    popupMenu_->addAction( saveDefaultSplitterSizesAction_ );
    popupMenu_->addAction( saveToFileAction_ );
    popupMenu_->addAction( saveSelectedToFileAction_ );
    popupMenu_->addSeparator();
    // Wrap text, Show line numbers and Follow file, as in the View menu (issue #292). Picking an
    // entry triggers the window's action, so its handlers, persistence and checkmarks apply.
    const auto addViewToggle = [ this ]( const QString& objectName,
                                         QPointer<QAction> AbstractLogView::*source ) {
        auto* entry = popupMenu_->addAction( QString{} );
        entry->setObjectName( objectName );
        entry->setCheckable( true );
        entry->setVisible( false );
        connect( entry, &QAction::triggered, this, [ this, source ]( bool checked ) {
            // The menu runs a nested event loop: another tab may have become the current one
            // meanwhile (a Commander request, a new COM tab), so this view's tab is made current
            // again before the window's per-tab action is triggered.
            resolveViewToggleSources();
            const QPointer<QAction> target = this->*source;
            if ( target && target->isEnabled() && target->isChecked() != checked ) {
                target->trigger();
            }
        } );
        return entry;
    };
    wrapTextEntry_ = addViewToggle( QStringLiteral( "logViewWrapTextAction" ),
                                    &AbstractLogView::wrapTextSource_ );
    lineNumbersEntry_ = addViewToggle( QStringLiteral( "logViewLineNumbersAction" ),
                                       &AbstractLogView::lineNumbersSource_ );
    followEntry_ = addViewToggle( QStringLiteral( "logViewFollowAction" ),
                                  &AbstractLogView::followSource_ );
    popupMenu_->addSeparator();
    // Split, move, close and merge panes, as in the View menu; filled when the menu opens.
    paneMenu_ = popupMenu_->addMenu( tr( "Panes" ) );
    paneMenu_->setObjectName( QStringLiteral( "logViewPaneMenu" ) );
}

PluginMenuHost::LogSelection AbstractLogView::pluginSelection( OptionalLineNumber pointer ) const
{
    static constexpr int MaxRanges = 64; // docs/plugin-sdk-advanced.md 7.2
    PluginMenuHost::LogSelection result;
    result.view = pluginViewKind();
    if ( pointer && *pointer < logData_->getNbLine() ) {
        result.line = static_cast<qint64>( displayLineNumber( *pointer ).get() );
    }
    result.portion = selection_.isPortion();
    bool full = false;
    const auto addLine = [ &result, &full ]( qint64 first, qint64 last ) {
        if ( !result.ranges.isEmpty() && result.ranges.back().second + 1 == first ) {
            result.ranges.back().second = last;
        }
        else if ( result.ranges.size() < MaxRanges ) {
            result.ranges.append( { first, last } );
        }
        else {
            full = true;
        }
    };
    // A part of one line is that line once (getLineRanges() lists it too).
    if ( result.portion ) {
        const auto lines = selection_.getLines();
        if ( !lines.empty() ) {
            const auto fileLine = static_cast<qint64>( displayLineNumber( lines.front() ).get() );
            addLine( fileLine, fileLine );
            result.count = 1;
        }
    }
    const bool everyLine = pluginViewKind() == QLatin1String( "main" );
    // A filtered view shows scattered file lines, mapped one at a time: at most this many, so a
    // right-click on a huge selection stays fast (the count stays exact).
    static constexpr LineNumber::UnderlyingType MaxMappedRows = 100000;
    LineNumber::UnderlyingType mapped = 0;
    auto ranges = selection_.getLineRanges();
    if ( result.portion ) {
        ranges.clear();
    }
    for ( const auto& [ first, size ] : ranges ) {
        result.count += static_cast<qint64>( size.get() );
        if ( everyLine ) {
            const auto firstLine = static_cast<qint64>( first.get() ) + 1;
            addLine( firstLine, firstLine + static_cast<qint64>( size.get() ) - 1 );
            continue;
        }
        for ( LineNumber::UnderlyingType offset = 0;
              offset < size.get() && !full && mapped < MaxMappedRows; ++offset, ++mapped ) {
            const auto fileLine = static_cast<qint64>(
                displayLineNumber( LineNumber( first.get() + offset ) ).get() );
            addLine( fileLine, fileLine );
        }
    }
    const QPointer<const AbstractLogView> view( this );
    result.text = [ view ]() -> QString {
        if ( !view ) {
            return {};
        }
        if ( view->selection_.isPortion() ) {
            return view->getSelectedText();
        }
        // Whole lines, read only up to a little over the 64 KiB a plugin can get.
        static constexpr int MaxChars = 64 * 1024 + 1;
        QStringList lines;
        int chars = 0;
        for ( const auto& [ first, size ] : view->selection_.getLineRanges() ) {
            for ( LineNumber::UnderlyingType offset = 0; offset < size.get() && chars < MaxChars;
                  ++offset ) {
                lines.append( view->logData_->getLineString( LineNumber( first.get() + offset ) ) );
                chars += static_cast<int>( lines.back().size() ) + 1;
            }
        }
        return lines.join( QLatin1Char( '\n' ) );
    };
    return result;
}

QString AbstractLogView::pluginLinesText( const QList<QPair<qint64, qint64>>& fileRanges,
                                          int maxChars ) const
{
    QStringList lines;
    int chars = 0;
    const auto total = static_cast<qint64>( logData_->getNbLine().get() );
    for ( const auto& range : fileRanges ) {
        for ( auto fileLine = qMax( qint64( 1 ), range.first );
              fileLine <= qMin( range.second, total ) && chars < maxChars; ++fileLine ) {
            lines.append( logData_->getLineString(
                LineNumber( static_cast<LineNumber::UnderlyingType>( fileLine - 1 ) ) ) );
            chars += static_cast<int>( lines.back().size() ) + 1;
        }
    }
    return lines.join( QLatin1Char( '\n' ) );
}

void AbstractLogView::resolveViewToggleSources()
{
    ViewMenuHost::ViewToggles sources;
    if ( auto* host = dynamic_cast<ViewMenuHost*>( window() ) ) {
        sources = host->viewToggles( this, pluginViewKind() == QLatin1String( "filtered" ) );
    }
    wrapTextSource_ = sources.textWrap;
    lineNumbersSource_ = sources.lineNumbers;
    followSource_ = sources.follow;
}

void AbstractLogView::updateViewToggleEntries()
{
    if ( wrapTextEntry_ == nullptr ) {
        return;
    }
    resolveViewToggleSources();
    const ViewMenuHost::ViewToggles sources{ wrapTextSource_, lineNumbersSource_, followSource_ };

    // The label of the entry, with the shortcut of the window's action in the shortcut column
    // (text after a tab); the entry itself has no shortcut, so the key stays the window's.
    const auto mirror = []( QAction* entry, const QAction* source, const QString& label ) {
        entry->setVisible( source != nullptr );
        if ( source == nullptr ) {
            return;
        }
        const auto shortcut = source->shortcut().toString( QKeySequence::NativeText );
        entry->setText( shortcut.isEmpty() ? label : label + QLatin1Char( '\t' ) + shortcut );
        entry->setEnabled( source->isEnabled() );
        entry->setChecked( source->isChecked() );
    };
    mirror( wrapTextEntry_, sources.textWrap, tr( "Wrap text" ) );
    mirror( lineNumbersEntry_, sources.lineNumbers, tr( "Show line numbers" ) );
    mirror( followEntry_, sources.follow, tr( "Follow file" ) );
}

void AbstractLogView::updatePaneMenu()
{
    if ( paneMenu_ == nullptr ) {
        return;
    }
    paneMenu_->clear();
    if ( auto* host = dynamic_cast<PaneMenuHost*>( window() ) ) {
        host->populatePaneMenu( *paneMenu_, this );
    }
    paneMenu_->menuAction()->setVisible( !paneMenu_->isEmpty() );
}

void AbstractLogView::updatePreviewMenu()
{
    if ( !sendToPreviewMenu_ ) {
        return;
    }

    sendToPreviewMenu_->clear();

    auto* autoAction = sendToPreviewMenu_->addAction( tr( "Auto" ) );
    connect( autoAction, &QAction::triggered, this,
             [ this ]( auto ) { Q_EMIT sendSelectionToPreview( QString() ); } );

    // The user's previews and the enabled configuration packs' previews.
    const auto previews = PreviewManager::instance().effectiveEnabled();
    for ( const auto& preview : previews ) {
        auto* action = sendToPreviewMenu_->addAction( preview.name );
        connect( action, &QAction::triggered, this,
                 [ this, name = preview.name ]( auto ) { Q_EMIT sendSelectionToPreview( name ); } );
    }
}

void AbstractLogView::considerMouseHovering( int xPos, int yPos )
{
    const auto line = convertCoordToLine( yPos );
    if ( ( xPos < leftMarginPx_ ) && ( line.has_value() ) && ( *line < logData_->getNbLine() ) ) {
        // Mouse moved in the margin, send event up
        // (possibly to highlight the overview)
        if ( line != lastHoveredLine_ ) {
            LOG_DEBUG << "Mouse moved in margin line: " << *line;
            Q_EMIT mouseHoveredOverLine( *line );
            lastHoveredLine_ = line;
        }
    }
    else {
        if ( lastHoveredLine_.has_value() ) {
            Q_EMIT mouseLeftHoveringZone();
            lastHoveredLine_ = {};
        }
    }
}

namespace {
// Blocks the signals of a scroll bar, so a new range or value does not scroll the view again,
// and tells the scroll area about a new range once unblocked. QAbstractScrollArea shows or hides
// an as-needed scroll bar when the bar emits rangeChanged, which a plain QSignalBlocker swallows
// as well: the range grew, but the bar stayed hidden until the view was resized (#243).
// Nested guards emit once, from the outermost one, as QSignalBlocker restores the outer block.
class QuietScrollRange {
  public:
    explicit QuietScrollRange( QScrollBar* bar )
        : bar_( bar )
        , minimum_( bar->minimum() )
        , maximum_( bar->maximum() )
        , blocker_( bar )
    {
    }
    ~QuietScrollRange()
    {
        blocker_.unblock();
        if ( !bar_->signalsBlocked()
             && ( bar_->minimum() != minimum_ || bar_->maximum() != maximum_ ) ) {
            Q_EMIT bar_->rangeChanged( bar_->minimum(), bar_->maximum() );
        }
    }
    QuietScrollRange( const QuietScrollRange& ) = delete;
    QuietScrollRange& operator=( const QuietScrollRange& ) = delete;

  private:
    QScrollBar* bar_;
    int minimum_;
    int maximum_;
    QSignalBlocker blocker_;
};
} // namespace

LinesCount AbstractLogView::getNbBottomWrappedVisibleLines() const
{
    const LinesCount visibleLines = getNbVisibleLines();
    if ( !useTextWrap_ || logData_ == nullptr || logData_->getNbLine() == 0_lcount ) {
        return visibleLines;
    }

    auto line = LineNumber{ logData_->getNbLine().get() - 1 };
    LinesCount rows;
    while ( rows < visibleLines ) {
        rows += visualRowsForLine( line, static_cast<size_t>( visibleLines.get() ) );
        wrappedTailStart_ = line;
        if ( line == 0_lnum ) {
            break;
        }
        line = line - 1_lcount;
    }
    return rows;
}

void AbstractLogView::updateScrollBars()
{
    const LinesCount visibleLines = getNbVisibleLines();
    const LineLength visibleColumns = getNbVisibleCols();
    if ( useTextWrap_ ) {
        // Resolve only the viewport and a bounded tail, not the entire file.
        getNbBottomWrappedVisibleLines();
        if ( firstLine_ < logData_->getNbLine() ) {
            wrappedLayoutForLine( firstLine_ );
        }
        const QuietScrollRange quietRange( verticalScrollBar() );
        wrappedScrollRows_.clear();
        for ( const auto& entry : wrappedLayouts_ ) {
            // Reserve a page at an unresolved frontier. Single/page scrolling
            // enters the continuation instead of skipping to the next record.
            wrappedScrollRows_.emplace( entry.first,
                                        entry.second.wrappedLinesCount()
                                            + ( entry.second.hasContinuation()
                                                    ? static_cast<size_t>( visibleLines.get() )
                                                    : 0 ) );
        }
        const auto total = discoveredVisualRows();
        const auto maximum = total >= visibleLines.get() ? total - visibleLines.get() + 1 : 0;
        verticalScrollBar()->setRange(
            0, static_cast<int>( std::min( maximum, static_cast<LinesCount::UnderlyingType>(
                                                        std::numeric_limits<int>::max() ) ) ) );
        verticalScrollBar()->setValue( lineNumberToVerticalScroll( firstLine_, firstWrappedRow_ ) );
        LOG_DEBUG << "Published wrapped scroll range: rows=" << total << " maximum=" << maximum
                  << " line=" << firstLine_ << " row=" << firstWrappedRow_;
    }
    else {
        const auto total = logData_->getNbLine().get();
        const auto maximum = total >= visibleLines.get() ? total - visibleLines.get() + 1 : 0;
        verticalScrollBar()->setRange(
            0, static_cast<int>( std::min( maximum, static_cast<LinesCount::UnderlyingType>(
                                                        std::numeric_limits<int>::max() ) ) ) );
    }

    int64_t hScrollMaxValue = 0;
    if ( !useTextWrap_ && logData_->getMaxLength().get() >= visibleColumns.get() ) {
        hScrollMaxValue = logData_->getMaxLength().get() - visibleColumns.get() + 1;
    }

    hScrollMaxValue
        = std::min( hScrollMaxValue, static_cast<int64_t>( std::numeric_limits<int>::max() ) );

    horizontalScrollBar()->setRange( 0, type_safe::narrow_cast<int>( hScrollMaxValue ) );
    horizontalScrollBar()->setPageStep(
        type_safe::narrow_cast<int>( visibleColumns.get() * 7 / 8 ) );
}

void AbstractLogView::drawTextArea( QPaintDevice* paintDevice )
{
    // LOG_DEBUG << "devicePixelRatio: " << viewport()->devicePixelRatio();
    // LOG_DEBUG << "viewport size: " << viewport()->size().width();
    // LOG_DEBUG << "pixmap size: " << textPixmap.width();
    // Repaint the viewport
    auto painter = pixmapPainter( paintDevice, this->font() );
    // LOG_DEBUG << "font: " << viewport()->font().family().toStdString();
    // LOG_DEBUG << "font painter: " << painter->font().family().toStdString();

    const int fontHeight = charHeight_;
    const int fontAscent = painter->fontMetrics().ascent();

    const int paintDeviceHeight
        = static_cast<int>( std::floor( paintDevice->height() / viewport()->devicePixelRatio() ) );
    const int paintDeviceWidth
        = static_cast<int>( std::floor( paintDevice->width() / viewport()->devicePixelRatio() ) );

    const QPalette& palette = viewport()->palette();
    const HighlighterSet& highlighterSet = HighlighterSetCollection::get().currentActiveSet();
    const auto& quickHighlighters = HighlighterSetCollection::get().quickHighlighters();
    QColor foreColor, backColor;

    static const QBrush normalBulletBrush = QBrush( Qt::white );
    static const QBrush matchBulletBrush = QBrush( Qt::red );
    static const QBrush markBrush = QBrush( "dodgerblue" );
    static const QBrush markedMatchBrush = QBrush( "violet" );

    static constexpr int SeparatorWidth = 1;
    static constexpr int BulletAreaWidth = 11;
    static constexpr int ContentMarginWidth = 1;
    static constexpr int LineNumberPadding = 3;

    // First check the lines to be drawn are within range (might not be the case if
    // the file has just changed)
    const auto linesInFile = logData_->getNbLine();

    if ( firstLine_ >= linesInFile )
        firstLine_ = LineNumber( linesInFile.get() ? linesInFile.get() - 1 : 0 );

    painter->fillRect( 0, 0, paintDeviceWidth, paintDeviceHeight,
                       palette.color( QPalette::Window ) );

    // First draw the bullet left margin
    painter->setPen( palette.color( QPalette::Text ) );
    painter->fillRect( 0, 0, BulletAreaWidth, paintDeviceHeight, Qt::darkGray );

    // Column at which the content should start (pixels)
    int contentStartPosX = BulletAreaWidth + SeparatorWidth;

    // This is also the bullet zone width, used for marking clicks
    bulletZoneWidthPx_ = contentStartPosX;

    // Update the length of line numbers
    const int nbDigitsInLineNumber = countDigits( maxDisplayLineNumber().get() );

    // Draw the line numbers area
    int lineNumberAreaStartX = 0;
    if ( lineNumbersVisible_ ) {
        const auto lineNumberWidth = charWidth_ * nbDigitsInLineNumber;
        const auto lineNumberAreaWidth = 2 * LineNumberPadding + lineNumberWidth;
        lineNumberAreaStartX = contentStartPosX;

        painter->setPen( palette.color( QPalette::Text ) );
        painter->fillRect( contentStartPosX - SeparatorWidth, 0,
                           lineNumberAreaWidth + SeparatorWidth, paintDeviceHeight, Qt::darkGray );

        painter->drawLine( contentStartPosX + lineNumberAreaWidth - SeparatorWidth, 0,
                           contentStartPosX + lineNumberAreaWidth - SeparatorWidth,
                           paintDeviceHeight );

        // Update for drawing the actual text
        contentStartPosX += lineNumberAreaWidth;
    }
    else {
        painter->fillRect( contentStartPosX - SeparatorWidth, 0, SeparatorWidth + 1,
                           paintDeviceHeight, palette.color( QPalette::Disabled, QPalette::Text ) );
        // contentStartPosX += SEPARATOR_WIDTH;
    }

    // This is the total width of the 'margin' (including line number if any)
    // used for mouse calculation etc... It is set before the annotation column is sized, which
    // leaves the text beside it a few characters counted from this margin.
    const auto previousLeftMarginPx = leftMarginPx_;
    leftMarginPx_ = contentStartPosX + SeparatorWidth;

    // The optional annotation column (for example, the filter that selected a line) sits at the
    // right edge; it is painted over the end of each line once the line is drawn.
    const auto annotationAreaWidth = annotationAreaWidthPx();
    const auto annotationAreaStartX = paintDeviceWidth - annotationAreaWidth;
    const auto annotationTextWidth
        = annotationAreaWidth > 0 ? annotationAreaWidth - 2 * LineNumberPadding : 0;
    const auto drawAnnotationBackground = [ & ]( int top, int height ) {
        painter->fillRect( annotationAreaStartX, top, annotationAreaWidth, height,
                           palette.color( QPalette::AlternateBase ) );
        painter->setPen( palette.color( QPalette::Mid ) );
        painter->drawLine( annotationAreaStartX, top, annotationAreaStartX, top + height - 1 );
    };
    if ( annotationAreaWidth > 0 ) {
        drawAnnotationBackground( 0, paintDeviceHeight );
    }
    const auto previousRightMarginPx = rightMarginPx_;
    rightMarginPx_ = annotationAreaWidth;
    annotationTextStartPx_ = annotationAreaStartX + LineNumberPadding;
    annotationTextWidthPx_ = annotationTextWidth;

    painter->setPen( palette.color( QPalette::Text ) );
    painter->drawLine( BulletAreaWidth, 0, BulletAreaWidth, paintDeviceHeight - 1 );

    if ( useTextWrap_ && wrappedLayoutWidth_ != std::max( 1, textAreaWidthPx() - 1 ) ) {
        invalidateWrappedLayouts();
        updateScrollBars();
    }
    else if ( !useTextWrap_
              && ( leftMarginPx_ != previousLeftMarginPx
                   || rightMarginPx_ != previousRightMarginPx ) ) {
        // The margin grew or shrank (line numbers, annotation column): fewer or more columns
        // fit, so the horizontal range must still reach the end of the longest line. It is
        // recomputed after this paint, as a scroll bar change can resize the viewport.
        LOG_DEBUG << "Text margin changed from " << previousLeftMarginPx << " to "
                  << leftMarginPx_ << " px; updating the scroll range";
        QMetaObject::invokeMethod( this, [ this ] { updateScrollBars(); }, Qt::QueuedConnection );
    }
    const LineLength nbVisibleCols = getNbVisibleCols();

    const auto visibleLayout
        = visibleLayoutFor( firstLine_, getNbVisibleLines(), firstWrappedRow_ );
    const auto nbLines = visibleLayout.logicalLines;
    LOG_DEBUG << "Drawing viewport layout: firstLine=" << firstLine_ << " logicalLines=" << nbLines
              << " visualRows=" << visibleLayout.visualLines << " width=" << viewport()->width()
              << " textMargin=" << leftMarginPx_ << " wrap=" << useTextWrap_;

    const auto searchStartIndex = lineIndex( searchStart_ );
    const auto searchEndIndex = [ this ] {
        auto index = lineIndex( searchEnd_ );
        if ( searchEnd_ + 1_lcount != displayLineNumber( index ) ) {
            // in filtered view lineIndex for "past the end" returns last line
            // it should not be marked as excluded
            index = index + 1_lcount;
        }

        return index;
    }();

    // Lines to write
    const auto logLines = logData_->getLines( firstLine_, nbLines );

    const auto highlightPatternMatches = Configuration::get().mainSearchHighlight();
    const auto variateHighlightPatternMatches = Configuration::get().variateMainSearchHighlight();

    std::optional<Highlighter> patternHighlight;
    if ( highlightPatternMatches && !searchPattern_.isBoolean && !searchPattern_.isExclude
         && !searchPattern_.pattern.isEmpty() ) {
        const auto mainSearchBackColor = Configuration::get().mainSearchBackColor();
        patternHighlight = Highlighter{};
        patternHighlight->setHighlightOnlyMatch( true );
        patternHighlight->setVariateColors( variateHighlightPatternMatches );
        patternHighlight->setPattern( searchPattern_.qtPattern() );
        patternHighlight->setIgnoreCase( !searchPattern_.isCaseSensitive );
        patternHighlight->setUseRegex( !searchPattern_.isPlainText
                                       || searchPattern_.matchMode != MatchMode::Contains );

        patternHighlight->setBackColor( mainSearchBackColor );
        patternHighlight->setForeColor( Qt::black );
    }

    klogg::vector<Highlighter> additionalHighlighters;
    for ( auto i = 0u; i < quickHighlighters_.size(); ++i ) {
        const auto quickHighlighterIndex = static_cast<int>( i );
        if ( quickHighlighterIndex >= quickHighlighters.size() ) {
            LOG_WARNING << "Not enough quickHighlighters configured";
            break;
        }

        const auto quickHighlighter = quickHighlighters.at( quickHighlighterIndex );

        std::transform( quickHighlighters_[ i ].begin(), quickHighlighters_[ i ].end(),
                        std::back_inserter( additionalHighlighters ),
                        [ quickHighlighter ]( const QString& word ) {
                            Highlighter h{ word, false, true, quickHighlighter.color.foreColor,
                                           quickHighlighter.color.backColor };
                            h.setUseRegex( false );
                            return h;
                        } );
    }

    // Position in pixel of the base line of the line to print
    int yPos = 0;
    wrappedLinesInfo_.clear();
    klogg::vector<std::pair<QColor, QColor>> highlightColors;
    for ( auto currentLine = 0_lcount; currentLine < nbLines; ++currentLine ) {
        const auto lineNumber = firstLine_ + currentLine;
        using LineTypeFlags = AbstractLogData::LineTypeFlags;
        const auto currentLineType = lineType( lineNumber );
        QString logLine = logLines[ currentLine.get() ];
        const auto annotation
            = annotationTextWidth > 0 ? lineAnnotation( lineNumber, logLine ) : QString{};

        const int xPos = contentStartPosX + ContentMarginWidth;

        HighlightedMatchRanges highlighterMatches;

        if ( selection_.isLineSelected( lineNumber ) && !selection_.isSingleLine() ) {
            // Reverse the selected line
            foreColor = palette.color( QPalette::HighlightedText );
            backColor = palette.color( QPalette::Highlight );
            painter->setPen( palette.color( QPalette::Text ) );
        }
        else {
            foreColor = palette.color( QPalette::Text );
            backColor = palette.color( QPalette::Base );

            if ( lineNumber < searchStartIndex || lineNumber >= searchEndIndex ) {
                foreColor = palette.brush( QPalette::Disabled, QPalette::Text ).color();
            }
            else {
                const auto highlightType = highlighterSet.matchLine( logLine, highlighterMatches );

                if ( highlightType == HighlighterMatchType::LineMatch ) {
                    // color applies to whole line
                    foreColor = highlighterMatches.front().foreColor();
                    backColor = highlighterMatches.front().backColor();
                }

                if ( patternHighlight && currentLineType.testFlag( LineTypeFlags::Match ) ) {
                    klogg::vector<HighlightedMatch> patternMatches;
                    patternHighlight->matchLine( logLine, patternMatches );
                    highlighterMatches.addMatches( patternMatches );
                }

                // highlighterMatches.reserve( additionalHighlighters.size() );
                for ( const auto& highlighter : additionalHighlighters ) {
                    klogg::vector<HighlightedMatch> patternMatches;
                    highlighter.matchLine( logLine, patternMatches );
                    highlighterMatches.addMatches( patternMatches );
                }
            }
        }

        const auto untabifyHighlight = [ &logLine ]( const auto& match ) {
            const auto prefix = QStringView{ logLine }.left( match.startColumn().get() );
            const auto matchPart
                = QStringView{ logLine }.mid( match.startColumn().get(), match.size().get() );
            const auto expandedPrefixLength = untabify( prefix.toString() ).size();
            const LineLength startDelta
                = LineLength{ type_safe::narrow_cast<LineLength::UnderlyingType>(
                    expandedPrefixLength - prefix.size() ) };

            const LineLength expandedMatchLength = LineLength{
                untabify( matchPart.toString(),
                          LineColumn{ type_safe::narrow_cast<LineColumn::UnderlyingType>(
                              expandedPrefixLength ) } )
                    .size()
            };

            const auto lengthDelta
                = expandedMatchLength
                  - LineLength{ type_safe::narrow_cast<LineLength::UnderlyingType>(
                      matchPart.size() ) };

            return HighlightedMatch{ match.startColumn() + startDelta, match.size() + lengthDelta,
                                     match.foreColor(), match.backColor() };
        };

        klogg::vector<HighlightedMatch> sortedHighlights = highlighterMatches.matches();
        std::transform( sortedHighlights.begin(), sortedHighlights.end(), sortedHighlights.begin(),
                        untabifyHighlight );

        HighlightedMatchRanges allHighlights{ std::move( sortedHighlights ) };

        // string to print, cut to fit the length and position of the view
        const QString& expandedLine = untabify( std::move( logLine ) );

        // Has the line got elements to be highlighted
        klogg::vector<HighlightedMatch> quickFindMatches;
        quickFindPattern_->matchLine( expandedLine, quickFindMatches );
        allHighlights.addMatches( quickFindMatches );

        // Is there something selected in the line?
        const auto selectionPortion = selection_.getPortionForLine( lineNumber );
        if ( selectionPortion.isValid() ) {
            allHighlights.addMatch( HighlightedMatch{ selectionPortion.startColumn(),
                                                      selectionPortion.size(),
                                                      palette.color( QPalette::HighlightedText ),
                                                      palette.color( QPalette::Highlight ) } );
        }

        const auto wrappedLineLength
            = useTextWrap_ ? nbVisibleCols : LineLength{ klogg::isize( expandedLine ) + 1 };
        const WrappedString wrappedLineView
            = useTextWrap_ ? wrappedLayoutForLine( lineNumber )
                                 .window( currentLine == 0_lcount ? firstWrappedRow_ : 0,
                                          static_cast<size_t>( getNbVisibleLines().get() ) )
                           : WrappedString{ expandedLine, wrappedLineLength };
        LOG_DEBUG << "Prepared line layout: line=" << lineNumber
                  << " symbols=" << expandedLine.size()
                  << " rows=" << wrappedLineView.wrappedLinesCount()
                  << " viewportRowLimit=" << getNbVisibleLines() << " wrap=" << useTextWrap_;
        const auto finalLineHeight
            = fontHeight * static_cast<int>( wrappedLineView.wrappedLinesCount() );
        // LOG_INFO << "Draw line " << lineNumber << ": " << expandedLine;

        painter->fillRect( xPos - ContentMarginWidth, yPos, viewport()->width(), finalLineHeight,
                           backColor );

        LineDrawer lineDrawer( backColor );
        const auto firstVisibleColumn
            = std::clamp( useTextWrap_ ? wrappedLineView.sourceColumn( 0 ) : firstCol_, 0_lcol,
                          LineColumn{ klogg::isize( expandedLine ) } );
        const auto lastVisibleColumn
            = useTextWrap_ ? LineColumn{ klogg::isize( expandedLine ) } : firstCol_ + nbVisibleCols;
        allHighlights.clamp( firstVisibleColumn, lastVisibleColumn );

        if ( !allHighlights.empty() && !expandedLine.isEmpty() ) {
            // first part without highlight
            if ( allHighlights.front().startColumn() > firstVisibleColumn ) {
                lineDrawer.addChunk( firstVisibleColumn,
                                     allHighlights.front().startColumn() - 1_length, foreColor,
                                     backColor );
            }

            for ( const auto& match : allHighlights.matches() ) {
                const auto matchStart = match.startColumn();

                // a part between two highlight regions
                if ( !lineDrawer.empty() && matchStart - lineDrawer.endColumn() > 1_length ) {
                    lineDrawer.addChunk( lineDrawer.endColumn() + 1_length, matchStart - 1_length,
                                         foreColor, backColor );
                }

                const auto matchEnd = match.endColumn();
                auto matchLengthInString = match.size();
                if ( matchEnd >= LineColumn{ expandedLine.size() } ) {
                    matchLengthInString
                        = LineLength{ klogg::isize( expandedLine ) - match.startColumn().get() };
                }
                if ( matchLengthInString > 0_length ) {
                    lineDrawer.addChunk( match.startColumn(), matchEnd, match.foreColor(),
                                         match.backColor() );
                }
            }

            // last part without highlight
            const auto lastHighlightColumn = allHighlights.back().endColumn();
            if ( lastHighlightColumn < lastVisibleColumn ) {
                lineDrawer.addChunk( lastHighlightColumn + 1_length, lastVisibleColumn, foreColor,
                                     backColor );
            }
        }
        else {
            if ( useTextWrap_ ) {
                lineDrawer.addChunk( firstVisibleColumn, LineColumn{ expandedLine.size() },
                                     foreColor, backColor );
            }
            else {
                lineDrawer.addChunk( firstCol_, firstCol_ + nbVisibleCols, foreColor, backColor );
            }
        }
        lineDrawer.draw( painter.get(), xPos, yPos, viewport()->width(), wrappedLineView,
                         ContentMarginWidth, firstVisibleColumn );

        if ( groupSeparatorBefore( lineNumber ) ) {
            auto separatorPen = QPen( palette.color( QPalette::Disabled, QPalette::Text ) );
            separatorPen.setStyle( Qt::DashLine );
            painter->setPen( separatorPen );
            painter->drawLine( 0, yPos, viewport()->width(), yPos );
        }

        if ( ( selection_.isLineSelected( lineNumber ) && selection_.isSingleLine() )
             || selection_.getPortionForLine( lineNumber ).isValid() ) {
            auto selectionPen = QPen( palette.color( QPalette::Highlight ) );
            selectionPen.setWidth( 1 );
            painter->setPen( selectionPen );
            painter->drawLine( xPos - ContentMarginWidth + 1, yPos, viewport()->width(), yPos );
            painter->drawLine( xPos - ContentMarginWidth + 1, yPos + finalLineHeight - 1,
                               viewport()->width(), yPos + finalLineHeight - 1 );
        }

        // Then draw the bullet
        painter->setPen( Qt::black );
        const int circleSize = 3;
        const int arrowHeight = 4;
        const int middleXLine = BulletAreaWidth / 2;
        const int middleYLine = yPos + ( fontHeight / 2 );

        if ( currentLineType.testFlag( LineTypeFlags::Mark ) ) {
            // A pretty arrow if the line is marked
            const QPointF points[ 7 ] = {
                QPointF( 1, middleYLine - 2 ),
                QPointF( middleXLine, middleYLine - 2 ),
                QPointF( middleXLine, middleYLine - arrowHeight ),
                QPointF( BulletAreaWidth - 1, middleYLine ),
                QPointF( middleXLine, middleYLine + arrowHeight ),
                QPointF( middleXLine, middleYLine + 2 ),
                QPointF( 1, middleYLine + 2 ),
            };

            painter->setBrush( currentLineType.testFlag( LineTypeFlags::Match ) ? markedMatchBrush
                                                                                : markBrush );
            painter->drawPolygon( points, 7 );
        }
        else {
            // For pretty circles
            painter->setRenderHint( QPainter::Antialiasing );

            QBrush brush = normalBulletBrush;
            if ( currentLineType.testFlag( LineTypeFlags::Match ) )
                brush = matchBulletBrush;
            painter->setBrush( brush );
            painter->drawEllipse( middleXLine - circleSize, middleYLine - circleSize,
                                  circleSize * 2, circleSize * 2 );
        }

        // Draw the line number
        if ( lineNumbersVisible_ ) {
            static const QString lineNumberFormat( "%1" );
            const QString& lineNumberStr = lineNumberFormat.arg(
                displayLineNumber( lineNumber ).get(), nbDigitsInLineNumber );
            painter->setPen( Qt::white );
            painter->drawText( lineNumberAreaStartX + LineNumberPadding, yPos + fontAscent,
                               lineNumberStr );
        }
        if ( annotationAreaWidth > 0 ) {
            // Over the end of the line just drawn; the full label is in the column's tooltip.
            drawAnnotationBackground( yPos, finalLineHeight );
            if ( !annotation.isEmpty() ) {
                painter->setPen( palette.color( QPalette::Text ) );
                painter->drawText( annotationTextStartPx_, yPos + fontAscent,
                                   painter->fontMetrics().elidedText( annotation, Qt::ElideRight,
                                                                      annotationTextWidth ) );
            }
        }
        for ( size_t i = 0u; i < wrappedLineView.wrappedLinesCount(); ++i ) {
            wrappedLinesInfo_.emplace_back(
                WrappedLineData{ lineNumber, i, wrappedLineView, {}, {} } );
        }

        yPos += finalLineHeight;
        if ( yPos > viewport()->height() ) {
            break;
        }
    } // For each line
}

LinesCount AbstractLogView::visualRowsForLine( LineNumber line, size_t maxRows ) const
{
    if ( !useTextWrap_ || logData_ == nullptr ) {
        return 1_lcount;
    }

    const auto& wrapped = wrappedLayoutForLine( line );
    return LinesCount( type_safe::narrow_cast<LinesCount::UnderlyingType>(
        std::min( wrapped.wrappedLinesCount(), maxRows ) ) );
}

LinesCount AbstractLogView::visualRowsForRange( LineNumber startLine,
                                                LinesCount logicalLines ) const
{
    if ( logData_ == nullptr || logicalLines <= 0_lcount ) {
        return 0_lcount;
    }

    const auto totalLines = logData_->getNbLine();
    auto currentLine = startLine;
    LinesCount remainingLines = logicalLines;
    LinesCount visualRows;

    while ( currentLine < totalLines && remainingLines > 0_lcount ) {
        // Preload a viewport-sized slice per tail record. Continuations are indexed
        // incrementally and published separately in the scrollbar's row map.
        visualRows
            += visualRowsForLine( currentLine, static_cast<size_t>( getNbVisibleLines().get() ) );
        currentLine += 1_lcount;
        remainingLines -= 1_lcount;
    }

    return visualRows;
}

AbstractLogView::VisibleLayoutInfo AbstractLogView::visibleLayoutFor( LineNumber startLine,
                                                                      LinesCount maxVisualLines,
                                                                      size_t firstRow ) const
{
    VisibleLayoutInfo layout;

    if ( logData_ == nullptr || maxVisualLines <= 0_lcount ) {
        return layout;
    }

    const auto totalLines = logData_->getNbLine();
    auto currentLine = startLine;
    while ( currentLine < totalLines && layout.visualLines < maxVisualLines ) {
        layout.logicalLines += 1_lcount;
        const auto budget = static_cast<size_t>( ( maxVisualLines - layout.visualLines ).get() );
        if ( useTextWrap_ ) {
            auto& wrapped = wrappedLayoutForLine( currentLine );
            const auto first = currentLine == startLine ? firstRow : 0;
            if ( wrapped.hasContinuation() && first + budget > wrapped.wrappedLinesCount() ) {
                const auto needed = first + budget - wrapped.wrappedLinesCount();
                wrapped.appendRows( std::min( needed, budget * 2 ) );
                wrappedLayoutTimer_.start( 0 );
            }
            const auto available
                = wrapped.wrappedLinesCount() - std::min( first, wrapped.wrappedLinesCount() );
            layout.visualLines += LinesCount{ type_safe::narrow_cast<LinesCount::UnderlyingType>(
                std::min( available, budget ) ) };
        }
        else {
            layout.visualLines += 1_lcount;
        }
        layout.lastVisibleLine = currentLine;
        currentLine += 1_lcount;
    }

    return layout;
}

void AbstractLogView::revealWrappedColumn( LineNumber line, LineColumn column )
{
    if ( line >= logData_->getNbLine() ) {
        return;
    }
    pendingWrapAnchor_.reset();
    pendingWrapBackRows_ = 0;
    pendingWrapBottom_ = false;
    firstLine_ = line;
    auto& wrapped = wrappedLayoutForLine( line );
    firstWrappedRow_ = wrapped.rowForColumn( column );
    if ( wrapped.hasContinuation() && wrapped.nextColumn() <= column ) {
        pendingWrapAnchor_ = column;
        wrappedLayoutTimer_.start( 1 );
    }
    updateScrollBars();
    lastLineAligned_ = false;
    forceRefresh();
    LOG_DEBUG << "Reveal wrapped source column: line=" << line << " column=" << column
              << " row=" << firstWrappedRow_ << " pending=" << pendingWrapAnchor_.has_value();
}

void AbstractLogView::advanceWrappedRows( int rows )
{
    if ( !useTextWrap_ || logData_->getNbLine() == 0_lcount || rows == 0 ) {
        return;
    }
    pendingWrapAnchor_.reset();
    pendingWrapBackRows_ = 0;
    pendingWrapBottom_ = false;
    const auto page = static_cast<size_t>( getNbVisibleLines().get() );
    auto remaining = static_cast<size_t>( std::abs( static_cast<int64_t>( rows ) ) );
    while ( remaining ) {
        auto& wrapped = wrappedLayoutForLine( firstLine_ );
        if ( rows > 0 ) {
            const auto required = firstWrappedRow_ + remaining + 1;
            if ( wrapped.hasContinuation() && required > wrapped.wrappedLinesCount() ) {
                wrapped.appendRows( std::min( required - wrapped.wrappedLinesCount(), page * 4 ) );
            }
            const auto last = wrapped.wrappedLinesCount() - 1;
            firstWrappedRow_ = std::min( firstWrappedRow_, last );
            const auto available = last - firstWrappedRow_;
            if ( remaining <= available ) {
                firstWrappedRow_ += remaining;
                break;
            }
            if ( wrapped.hasContinuation() || firstLine_ + 1_lcount >= logData_->getNbLine() ) {
                firstWrappedRow_ = last;
                break;
            }
            remaining -= available + 1;
            firstLine_ += 1_lcount;
            firstWrappedRow_ = 0;
        }
        else {
            if ( remaining <= firstWrappedRow_ ) {
                firstWrappedRow_ -= remaining;
                break;
            }
            if ( firstLine_ == 0_lnum ) {
                firstWrappedRow_ = 0;
                break;
            }
            remaining -= firstWrappedRow_ + 1;
            firstLine_ = firstLine_ - 1_lcount;
            auto& previous = wrappedLayoutForLine( firstLine_ );
            if ( previous.hasContinuation() ) {
                pendingWrapAnchor_ = LineColumn{ type_safe::narrow_cast<LineColumn::UnderlyingType>(
                    previous.unwrappedLine().size() - 1 ) };
                pendingWrapBackRows_ = remaining;
                firstWrappedRow_ = 0;
                wrappedLayoutTimer_.start( 1 );
                break;
            }
            firstWrappedRow_ = previous.wrappedLinesCount() - 1;
        }
    }
    updateScrollBars();
    // actionTriggered is delivered before Qt commits the slider position.
    // Rebasing both value and position prevents a second, logical-line jump.
    verticalScrollBar()->setSliderPosition(
        lineNumberToVerticalScroll( firstLine_, firstWrappedRow_ ) );
    lastLineAligned_ = false;
    forceRefresh();
    LOG_DEBUG << "Advanced wrapped visual rows: delta=" << rows << " line=" << firstLine_
              << " row=" << firstWrappedRow_ << " pending=" << pendingWrapAnchor_.has_value();
}

bool AbstractLogView::isWrappedLayoutPending() const
{
    return useTextWrap_
           && ( pendingWrapAnchor_.has_value()
                || std::any_of( wrappedLayouts_.begin(), wrappedLayouts_.end(),
                                [ this ]( const auto& entry ) {
                                    return entry.second.hasContinuation()
                                           && ( entry.first == firstLine_.get()
                                                || entry.first >= wrappedTailStart_.get() );
                                } ) );
}

void AbstractLogView::invalidateWrappedLayouts()
{
    const auto found = wrappedLayouts_.find( firstLine_.get() );
    if ( useTextWrap_ && !pendingWrapAnchor_ && found != wrappedLayouts_.end()
         && firstWrappedRow_ < found->second.wrappedLinesCount() ) {
        pendingWrapAnchor_ = found->second.sourceColumn( firstWrappedRow_ );
    }
    wrappedLayoutTimer_.stop();
    wrappedLayouts_.clear();
    wrappedScrollRows_.clear();
    firstWrappedRow_ = 0;
    wrappedLayoutWidth_ = std::max( 1, textAreaWidthPx() - 1 );
    LOG_DEBUG << "Invalidated wrapped layouts: line=" << firstLine_
              << " preserveColumn=" << ( pendingWrapAnchor_ ? pendingWrapAnchor_->get() : -1 )
              << " width=" << wrappedLayoutWidth_;
}

WrappedString& AbstractLogView::wrappedLayoutForLine( LineNumber line ) const
{
    const auto width = std::max( 1, textAreaWidthPx() - 1 );
    if ( width != wrappedLayoutWidth_ ) {
        // Margins and scrollbar visibility can change while preparing a paint.
        const_cast<AbstractLogView*>( this )->invalidateWrappedLayouts();
    }
    auto found = wrappedLayouts_.find( line.get() );
    if ( found == wrappedLayouts_.end() ) {
        const auto rows = static_cast<size_t>( getNbVisibleLines().get() );
        found = wrappedLayouts_
                    .emplace( line.get(), WrappedString{ logData_->getExpandedLineString( line ),
                                                         pixmapFontMetrics_, width, rows } )
                    .first;
        wrappedLayoutTimer_.start( 0 );
        LOG_DEBUG << "Created wrapped layout: line=" << line
                  << " rows=" << found->second.wrappedLinesCount()
                  << " pending=" << found->second.hasContinuation();
    }
    else if ( found->second.hasContinuation() && !wrappedLayoutTimer_.isActive() ) {
        wrappedLayoutTimer_.start( 1 );
    }
    return found->second;
}

LinesCount::UnderlyingType AbstractLogView::discoveredVisualRows() const
{
    auto rows = logData_->getNbLine().get();
    for ( const auto& entry : wrappedScrollRows_ ) {
        rows += static_cast<LinesCount::UnderlyingType>( entry.second - 1 );
    }
    return rows;
}

std::pair<LineNumber, size_t> AbstractLogView::verticalScrollToWrappedPosition( int position ) const
{
    auto logical = static_cast<LineNumber::UnderlyingType>( std::round(
        static_cast<double>( std::max( 0, position ) ) / verticalScrollMultiplicator() ) );
    for ( const auto& entry : wrappedScrollRows_ ) {
        if ( logical < entry.first ) {
            break;
        }
        const auto offset = logical - entry.first;
        if ( offset < entry.second ) {
            return { LineNumber{ entry.first }, static_cast<size_t>( offset ) };
        }
        logical -= static_cast<LineNumber::UnderlyingType>( entry.second - 1 );
    }
    const auto lines = logData_->getNbLine().get();
    return { LineNumber{ std::min( logical, lines ? lines - 1 : 0 ) }, 0 };
}

void AbstractLogView::indexWrappedLayouts()
{
    if ( !useTextWrap_ || logData_ == nullptr ) {
        LOG_DEBUG << "Ignoring obsolete wrapped layout callback";
        return;
    }

    // Bound retained decoded records as the user navigates a huge file. Keep the
    // current viewport and tail; publication below rebases the slider atomically.
    const auto visible = getNbVisibleLines().get();
    const auto total = logData_->getNbLine().get();
    const auto oldAnchor = std::make_pair( firstLine_, firstWrappedRow_ );
    uint64_t retainedBytes = 0;
    for ( const auto& entry : wrappedLayouts_ ) {
        retainedBytes += entry.second.estimatedRetainedBytes();
    }
    for ( auto it = wrappedLayouts_.begin();
          ( wrappedLayouts_.size() > 64 || retainedBytes > 16 * 1024 * 1024 )
          && it != wrappedLayouts_.end(); ) {
        const auto active = it->first == firstLine_.get()
                            || std::any_of( wrappedLinesInfo_.begin(), wrappedLinesInfo_.end(),
                                            [ & ]( const auto& row ) {
                                                return row.lineNumber.get() == it->first;
                                            } );
        const auto tail = it->first >= wrappedTailStart_.get();
        if ( !active && !tail ) {
            LOG_DEBUG << "Evicting inactive wrapped layout: line=" << it->first;
            retainedBytes -= it->second.estimatedRetainedBytes();
            it = wrappedLayouts_.erase( it );
        }
        else {
            ++it;
        }
    }

    const bool wantBottom = pendingWrapBottom_ || followMode_;
    auto next = wrappedLayouts_.end();
    if ( wantBottom && total ) {
        next = wrappedLayouts_.find( total - 1 );
    }
    if ( next == wrappedLayouts_.end() || !next->second.hasContinuation() ) {
        next = wrappedLayouts_.find( firstLine_.get() );
    }
    if ( next == wrappedLayouts_.end() || !next->second.hasContinuation() ) {
        next = std::find_if(
            wrappedLayouts_.begin(), wrappedLayouts_.end(), [ this ]( const auto& entry ) {
                return entry.second.hasContinuation() && entry.first >= wrappedTailStart_.get();
            } );
    }
    if ( next != wrappedLayouts_.end() && next->second.hasContinuation() ) {
        const auto before = next->second.processedCharacters();
        next->second.appendRows( 64 );
        LOG_DEBUG << "Indexed wrapped continuation slice: line=" << next->first
                  << " rows=" << next->second.wrappedLinesCount()
                  << " processedCharacters=" << next->second.processedCharacters() - before
                  << " more=" << next->second.hasContinuation();
    }

    // Rows a scroll up still has to go past the start of the restored record (#256).
    size_t leftoverBackRows = 0;
    if ( pendingWrapAnchor_ ) {
        const auto current = wrappedLayouts_.find( firstLine_.get() );
        if ( current != wrappedLayouts_.end() ) {
            auto& wrapped = current->second;
            if ( !wrapped.hasContinuation() || wrapped.nextColumn() > *pendingWrapAnchor_ ) {
                firstWrappedRow_ = wrapped.rowForColumn( *pendingWrapAnchor_ );
                const auto withinRecord = std::min( firstWrappedRow_, pendingWrapBackRows_ );
                firstWrappedRow_ -= withinRecord;
                leftoverBackRows = pendingWrapBackRows_ - withinRecord;
                pendingWrapBackRows_ = 0;
                LOG_DEBUG << "Restored wrapped source anchor: line=" << firstLine_
                          << " column=" << *pendingWrapAnchor_ << " row=" << firstWrappedRow_
                          << " leftoverBackRows=" << leftoverBackRows;
                pendingWrapAnchor_.reset();
            }
        }
    }
    if ( leftoverBackRows > 0 ) {
        // A step up that reached a record still being laid out waited here for its rows; the
        // rows it has left go on into the earlier lines, which may wait again the same way.
        advanceWrappedRows(
            -static_cast<int>( std::min<size_t>( leftoverBackRows, std::numeric_limits<int>::max() ) ) );
    }

    const QuietScrollRange quietRange( verticalScrollBar() );
    updateScrollBars();
    if ( wantBottom && !isWrappedLayoutPending() ) {
        auto position = verticalScrollToWrappedPosition( verticalScrollBar()->maximum() );
        const auto found = wrappedLayouts_.find( position.first.get() );
        if ( found != wrappedLayouts_.end() && found->second.hasContinuation() ) {
            const auto known = found->second.wrappedLinesCount();
            const auto page = static_cast<size_t>( visible );
            position.second = std::min( position.second, known > page ? known - page : 0 );
        }
        firstLine_ = position.first;
        firstWrappedRow_ = position.second;
        lastLineAligned_ = true;
        verticalScrollBar()->setValue( lineNumberToVerticalScroll( firstLine_, firstWrappedRow_ ) );
        pendingWrapBottom_ = false;
        LOG_DEBUG << "Advanced pending wrapped tail: line=" << firstLine_
                  << " row=" << firstWrappedRow_ << " pending=" << pendingWrapBottom_;
    }
    else if ( wantBottom ) {
        pendingWrapBottom_ = true;
    }
    if ( oldAnchor != std::make_pair( firstLine_, firstWrappedRow_ ) ) {
        forceRefresh();
    }
    if ( isWrappedLayoutPending() ) {
        wrappedLayoutTimer_.start( 1 );
    }
}

// Draw the "pull to follow" bar and return a pixmap.
// The width is passed in "logic" pixels.
QPixmap AbstractLogView::drawPullToFollowBar( int width, qreal pixelRatio )
{
    static constexpr int barWidth = 40;
    QPixmap pixmap( static_cast<int>( width * pixelRatio ), static_cast<int>( barWidth * 6.0 ) );
    pixmap.setDevicePixelRatio( pixelRatio );
    pixmap.fill( this->palette().color( this->backgroundRole() ) );
    const int nbBars = width / ( barWidth * 2 ) + 1;

    QPainter painter( &pixmap );
    painter.setPen( QPen( QColor( 0, 0, 0, 0 ) ) );
    painter.setBrush( QBrush( QColor( "lightyellow" ) ) );

    for ( int i = 0; i < nbBars; ++i ) {
        QPoint points[ 4 ] = { { ( i * 2 + 1 ) * barWidth, 0 },
                               { 0, ( i * 2 + 1 ) * barWidth },
                               { 0, ( i + 1 ) * 2 * barWidth },
                               { ( i + 1 ) * 2 * barWidth, 0 } };
        painter.drawConvexPolygon( points, 4 );
    }

    return pixmap;
}

void AbstractLogView::disableFollow()
{
    Q_EMIT followModeChanged( false );
    followElasticHook_.hook( false );
}

void AbstractLogView::setColorLabel( QAction* action )
{
    if ( action->data().isValid() ) {
        Q_EMIT addColorLabel( static_cast<size_t>( action->data().toInt() ) );
    }
    else {
        Q_EMIT clearColorLabels();
    }
}

namespace {

// Convert the length of the pull to follow bar to pixels
int mapPullToFollowLength( int length )
{
    return length / 14;
}

} // namespace
