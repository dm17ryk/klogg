// Copyright (C) 2026 CILogg contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "terminalscreenview.h"

#include <QFontDatabase>
#include <QLabel>
#include <QPainter>
#include <QPointer>
#include <QScrollArea>
#include <QTimer>
#include <QVBoxLayout>

// Paints the shown cells; all state lives in the view.
class TerminalScreenCanvas : public QWidget {
public:
    explicit TerminalScreenCanvas( TerminalScreenView* view )
        : QWidget( view )
        , view_( view )
    {
        setObjectName( QStringLiteral( "terminalScreenCanvas" ) );
        setFont( QFontDatabase::systemFont( QFontDatabase::FixedFont ) );
        setAutoFillBackground( false );
        setSizePolicy( QSizePolicy::Expanding, QSizePolicy::Expanding );
    }
    QSize cellSize() const
    {
        const QFontMetrics metrics( font() );
        return { std::max( 1, metrics.horizontalAdvance( QLatin1Char( 'M' ) ) ),
                 std::max( 1, metrics.height() ) };
    }
    // The whole grid stays reachable: the canvas is at least as large as the screen it shows,
    // and the scroll area around it scrolls when the pane is smaller.
    void fitGrid( int columns, int rows )
    {
        const auto cell = cellSize();
        setMinimumSize( std::max( 0, columns ) * cell.width(), std::max( 0, rows ) * cell.height() );
    }

protected:
    void paintEvent( QPaintEvent* ) override
    {
        QPainter painter( this );
        painter.fillRect( rect(), Qt::black );
        const auto& cells = view_->cells_;
        if ( view_->columns_ <= 0 || cells.isEmpty() )
            return;
        const auto cellBox = cellSize();
        const int cellWidth = cellBox.width();
        const int cellHeight = cellBox.height();
        for ( int at = 0; at < cells.size(); ++at ) {
            const auto& cell = cells.at( at );
            if ( cell.width == 0 )
                continue; // the right half of a wide character
            const int row = at / view_->columns_;
            const int column = at % view_->columns_;
            const QRect box( column * cellWidth, row * cellHeight,
                             cellWidth * std::max( 1, cell.width ), cellHeight );
            auto foreground = cell.foreground;
            auto background = cell.background;
            if ( cell.reverse )
                std::swap( foreground, background );
            painter.fillRect( box, background );
            if ( cell.text.trimmed().isEmpty() )
                continue;
            auto cellFont = font();
            cellFont.setBold( cell.bold );
            cellFont.setItalic( cell.italic );
            cellFont.setUnderline( cell.underline );
            painter.setFont( cellFont );
            painter.setPen( foreground );
            // Plain cell text only: device output is never interpreted as rich text or links.
            painter.drawText( box, Qt::AlignLeft | Qt::AlignVCenter | Qt::TextDontClip,
                              cell.text );
        }
        if ( view_->cursorVisible_ && view_->cursorRow_ >= 0 && view_->cursorColumn_ >= 0 ) {
            painter.setPen( Qt::lightGray );
            painter.drawRect( view_->cursorColumn_ * cellWidth, view_->cursorRow_ * cellHeight,
                              cellWidth - 1, cellHeight - 1 );
        }
    }

private:
    TerminalScreenView* view_;
};

TerminalScreenView::TerminalScreenView( Executor executor, QWidget* parent )
    : QWidget( parent )
    , executor_( std::move( executor ) )
{
    setObjectName( QStringLiteral( "terminalScreenView" ) );
    setAccessibleName( tr( "Terminal screen" ) );
    setToolTip( tr( "Read-only terminal view of the bytes this serial session receives. Typing "
                    "here sends nothing; replies to the device are suppressed." ) );
    // Keys never reach the device from this view.
    setFocusPolicy( Qt::NoFocus );
    auto* layout = new QVBoxLayout( this );
    layout->setContentsMargins( 0, 0, 0, 0 );
    layout->setSpacing( 2 );
    status_ = new QLabel( this );
    status_->setObjectName( QStringLiteral( "terminalInspectionStatus" ) );
    status_->setAccessibleName( tr( "Terminal inspection status" ) );
    status_->setTextFormat( Qt::PlainText );
    layout->addWidget( status_ );
    canvas_ = new TerminalScreenCanvas( this );
    auto* scroll = new QScrollArea( this );
    scroll->setObjectName( QStringLiteral( "terminalScreenScroll" ) );
    scroll->setAccessibleName( tr( "Terminal screen area" ) );
    scroll->setFocusPolicy( Qt::NoFocus );
    scroll->setFrameShape( QFrame::NoFrame );
    scroll->setWidgetResizable( true );
    scroll->setWidget( canvas_ );
    layout->addWidget( scroll, 1 );
    refresh();
}

void TerminalScreenView::refresh()
{
    if ( refreshPending_ )
        return;
    refreshPending_ = true;
    QTimer::singleShot( 0, this, [ this ] {
        refreshPending_ = false;
        reload();
    } );
}

QString TerminalScreenView::statusText() const
{
    return status_->text();
}

QString TerminalScreenView::rowText( int row ) const
{
    QString text;
    for ( int column = 0; column < columns_; ++column ) {
        const int at = row * columns_ + column;
        if ( at >= 0 && at < cells_.size() )
            text += cells_.at( at ).text;
    }
    return text;
}

void TerminalScreenView::reload()
{
    CommanderRequest request;
    request.action = CommanderAction::GetTerminalState;
    const auto stateResult = executor_( request );
    if ( !stateResult.ok() ) {
        status_->setText( tr( "Terminal inspection unavailable: %1" )
                              .arg( stateResult.payload.value( QStringLiteral( "reason" ) )
                                        .toString() ) );
        return;
    }
    const auto state = stateResult.payload;
    const auto attachment = state.value( QStringLiteral( "attachment" ) ).toMap();
    if ( attachment.isEmpty() ) {
        status_->setText( tr( "Read-only terminal: not attached." ) );
        cells_.clear();
        canvas_->fitGrid( 0, 0 );
        canvas_->update();
        return;
    }
    // A screen that changes while it is paged is read again from the start (a few times).
    bool loaded = false;
    for ( int attempt = 0; attempt < 3 && !loaded; ++attempt )
        loaded = loadScreen( attachment );
    const auto lifecycle = attachment.value( QStringLiteral( "lifecycle" ) ).toString();
    QStringList parts{ tr( "Read-only terminal (%1)" ).arg( lifecycle ),
                       tr( "replies suppressed: %1 bytes" )
                           .arg( attachment.value( QStringLiteral( "suppressedReplyBytes" ) )
                                     .toString() ) };
    if ( !attachment.value( QStringLiteral( "complete" ) ).toBool() )
        parts << tr( "incomplete: %1" )
                     .arg( attachment.value( QStringLiteral( "reason" ) ).toString() );
    if ( state.value( QStringLiteral( "automationPermitted" ) ).toBool() )
        parts << tr( "automation may change this display" );
    if ( !loaded )
        parts << tr( "screen is changing" );
    status_->setText( parts.join( QStringLiteral( " | " ) ) );
    canvas_->fitGrid( columns_, rows_ );
    canvas_->update();
}

bool TerminalScreenView::loadScreen( const QVariantMap& attachment )
{
    QVector<ShownCell> cells;
    int first = 0;
    QString revision;
    int columns = 0;
    int rows = 0;
    QVariantMap last;
    do {
        CommanderRequest request;
        request.action = CommanderAction::GetTerminalScreen;
        request.terminal.firstCell = first;
        request.terminal.cellCount = 4096;
        if ( first > 0 ) {
            request.terminal.attachmentId
                = attachment.value( QStringLiteral( "attachmentId" ) ).toString();
            request.terminal.connectionGeneration
                = attachment.value( QStringLiteral( "connectionGeneration" ) ).toString().toULongLong();
            request.terminal.revision = revision.toULongLong();
        }
        const auto page = executor_( request );
        if ( !page.ok() )
            return false;
        last = page.payload;
        revision = last.value( QStringLiteral( "revision" ) ).toString();
        columns = last.value( QStringLiteral( "columns" ) ).toInt();
        rows = last.value( QStringLiteral( "rows" ) ).toInt();
        for ( const auto& value : last.value( QStringLiteral( "cells" ) ).toList() ) {
            const auto map = value.toMap();
            ShownCell cell;
            cell.text = map.value( QStringLiteral( "text" ) ).toString();
            cell.width = map.value( QStringLiteral( "width" ) ).toInt();
            cell.foreground = QColor( map.value( QStringLiteral( "fg" ) ).toString() );
            cell.background = QColor( map.value( QStringLiteral( "bg" ) ).toString() );
            cell.bold = map.value( QStringLiteral( "bold" ) ).toBool();
            cell.italic = map.value( QStringLiteral( "italic" ) ).toBool();
            cell.underline = map.value( QStringLiteral( "underline" ) ).toInt() != 0;
            cell.reverse = map.value( QStringLiteral( "reverse" ) ).toBool();
            cells.append( cell );
        }
        first = last.value( QStringLiteral( "nextCell" ) ).toInt();
    } while ( first > 0 );
    columns_ = columns;
    rows_ = rows;
    cells_ = std::move( cells );
    cursorRow_ = last.value( QStringLiteral( "cursorRow" ) ).toInt();
    cursorColumn_ = last.value( QStringLiteral( "cursorColumn" ) ).toInt();
    cursorVisible_ = last.value( QStringLiteral( "cursorVisible" ) ).toBool();
    return true;
}
