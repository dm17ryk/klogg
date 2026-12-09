// Copyright (C) 2026 CILogg contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "terminalscreenview.h"

#include "uiautomation.h"

#include <QAction>
#include <QClipboard>
#include <QCoreApplication>
#include <QFontDatabase>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QInputMethodEvent>
#include <QKeyEvent>
#include <QLabel>
#include <QMessageBox>
#include <QPainter>
#include <QPointer>
#include <QScrollArea>
#include <QTimer>
#include <QToolButton>
#include <QVBoxLayout>

namespace {
// The modifiers as the keyboard means them. On macOS Qt reports Command as Control and the
// physical Control key as Meta (unless the application asked it not to swap them); the device
// wants the physical Control key, and Command chords stay with the application.
Qt::KeyboardModifiers physicalModifiers( Qt::KeyboardModifiers modifiers )
{
    modifiers &= ~Qt::KeypadModifier;
#ifdef Q_OS_MACOS
    if ( !QCoreApplication::testAttribute( Qt::AA_MacDontSwapCtrlAndMeta ) ) {
        const bool command = modifiers.testFlag( Qt::ControlModifier );
        const bool control = modifiers.testFlag( Qt::MetaModifier );
        modifiers.setFlag( Qt::ControlModifier, control );
        modifiers.setFlag( Qt::MetaModifier, command );
    }
#endif
    return modifiers;
}

// Text a key may send as typed: no C0 controls and no DEL (those come from the key map).
bool printable( const QString& text )
{
    if ( text.isEmpty() )
        return false;
    for ( const auto character : text ) {
        const auto code = character.unicode();
        if ( code < 0x20 || code == 0x7f )
            return false;
    }
    return true;
}

std::optional<terminal::Key> namedKey( int key )
{
    switch ( key ) {
    case Qt::Key_Return:
    case Qt::Key_Enter:
        return terminal::Key::Enter;
    case Qt::Key_Backspace:
        return terminal::Key::Backspace;
    case Qt::Key_Tab:
    case Qt::Key_Backtab:
        return terminal::Key::Tab;
    case Qt::Key_Escape:
        return terminal::Key::Escape;
    case Qt::Key_Up:
        return terminal::Key::Up;
    case Qt::Key_Down:
        return terminal::Key::Down;
    case Qt::Key_Left:
        return terminal::Key::Left;
    case Qt::Key_Right:
        return terminal::Key::Right;
    case Qt::Key_Home:
        return terminal::Key::Home;
    case Qt::Key_End:
        return terminal::Key::End;
    case Qt::Key_Delete:
        return terminal::Key::Delete;
    default:
        return std::nullopt;
    }
}

// A paste counts its lines the way the session does: line ends become CR, a final one is no line.
int pastedLines( const QString& text )
{
    QString normalized = text;
    normalized.replace( QStringLiteral( "\r\n" ), QStringLiteral( "\r" ) );
    normalized.replace( QLatin1Char( '\n' ), QLatin1Char( '\r' ) );
    auto lines = normalized.split( QLatin1Char( '\r' ) );
    if ( lines.size() > 1 && lines.last().isEmpty() )
        lines.removeLast();
    return static_cast<int>( lines.size() );
}
} // namespace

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
    QRect cellRect( int row, int column ) const
    {
        const auto cell = cellSize();
        return { std::max( 0, column ) * cell.width(), std::max( 0, row ) * cell.height(),
                 cell.width(), cell.height() };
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
    // Keys and clicks synthesized by generic UI automation would arrive here as the user's own
    // typing; automation types only through the terminal input operations.
    setProperty( kUiUserOnlyProperty, true );
    setAccessibleName( tr( "Terminal screen" ) );
    setToolTip( tr( "Terminal view of the bytes this serial session receives. Typing sends "
                    "nothing until you choose Type into device; replies to the device are "
                    "suppressed." ) );
    // Unarmed, keys never reach the device from this view: it does not even take focus.
    setFocusPolicy( Qt::NoFocus );
    setProperty( "inputArmed", false );
    auto* layout = new QVBoxLayout( this );
    layout->setContentsMargins( 0, 0, 0, 0 );
    layout->setSpacing( 2 );
    statusRow_ = new QHBoxLayout();
    statusRow_->setContentsMargins( 0, 0, 0, 0 );
    status_ = new QLabel( this );
    status_->setObjectName( QStringLiteral( "terminalInspectionStatus" ) );
    status_->setAccessibleName( tr( "Terminal inspection status" ) );
    status_->setTextFormat( Qt::PlainText );
    statusRow_->addWidget( status_, 1 );
    layout->addLayout( statusRow_ );
    canvas_ = new TerminalScreenCanvas( this );
    scroll_ = new QScrollArea( this );
    scroll_->setObjectName( QStringLiteral( "terminalScreenScroll" ) );
    scroll_->setAccessibleName( tr( "Terminal screen area" ) );
    scroll_->setFocusPolicy( Qt::NoFocus );
    scroll_->setFrameShape( QFrame::NoFrame );
    scroll_->setWidgetResizable( true );
    scroll_->setWidget( canvas_ );
    layout->addWidget( scroll_, 1 );
    refresh();
}

void TerminalScreenView::setInputSender( InputSender sender )
{
    inputSender_ = std::move( sender );
    refresh();
}

void TerminalScreenView::setInputAction( QAction* action )
{
    auto* button = new QToolButton( this );
    button->setObjectName( QStringLiteral( "terminalInputArmedButton" ) );
    button->setDefaultAction( action );
    button->setAccessibleName( tr( "Type into device" ) );
    button->setToolButtonStyle( Qt::ToolButtonTextBesideIcon );
    button->setAutoRaise( true );
    // Clicking the control must not take the keys away from the viewport.
    button->setFocusPolicy( Qt::NoFocus );
    statusRow_->addWidget( button );
}

void TerminalScreenView::setEndpointName( const QString& name )
{
    endpointName_ = name;
}

void TerminalScreenView::setPasteConfirmer( PasteConfirmer confirmer )
{
    pasteConfirmer_ = std::move( confirmer );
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
    applyInputState( state );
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
    const auto inputState = state.value( QStringLiteral( "inputState" ) ).toString();
    const auto device = endpointName_.isEmpty() ? tr( "the device" ) : endpointName_;
    QStringList parts;
    if ( inputArmed_ )
        parts << tr( "Input armed: typing goes to %1 (%2)" ).arg( device, lifecycle );
    else if ( inputActive_ )
        parts << tr( "Arming input for %1 (%2)" ).arg( device, lifecycle );
    else if ( inputState == QStringLiteral( "disarming" ) )
        parts << tr( "Disarming input (%1)" ).arg( lifecycle );
    else
        parts << tr( "Read-only terminal (%1)" ).arg( lifecycle );
    parts << tr( "replies suppressed: %1 bytes" )
                 .arg( attachment.value( QStringLiteral( "suppressedReplyBytes" ) ).toString() );
    const auto discarded
        = state.value( QStringLiteral( "discardedInputBytes" ) ).toString().toULongLong();
    if ( discarded > 0 )
        parts << tr( "%1 typed bytes were not sent" ).arg( discarded );
    if ( state.value( QStringLiteral( "inputPermitted" ) ).toBool() )
        parts << tr( "automation may type" );
    if ( !inputNotice_.isEmpty() )
        parts << inputNotice_;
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

// --- UT03a: typing into the viewport ---
void TerminalScreenView::applyInputState( const QVariantMap& state )
{
    const auto inputState = state.value( QStringLiteral( "inputState" ) ).toString();
    const bool attached = !state.value( QStringLiteral( "attachment" ) ).toMap().isEmpty();
    const bool active = inputSender_ && attached
                        && ( inputState == QStringLiteral( "armed" )
                             || inputState == QStringLiteral( "arming" ) );
    inputArmed_ = active && inputState == QStringLiteral( "armed" );
    inputEndpointId_ = state.value( QStringLiteral( "endpointId" ) ).toString();
    inputGeneration_
        = state.value( QStringLiteral( "connectionGeneration" ) ).toString().toULongLong();
    if ( active == inputActive_ )
        return;
    // Only on the change: a screen update never takes the keys back from another widget.
    inputActive_ = active;
    setFocusPolicy( active ? Qt::StrongFocus : Qt::NoFocus );
    setAttribute( Qt::WA_InputMethodEnabled, active );
    setProperty( "inputArmed", active );
    // The frame says where the keys go.
    scroll_->setFrameShape( active ? QFrame::Box : QFrame::NoFrame );
    scroll_->setFrameShadow( QFrame::Plain );
    scroll_->setLineWidth( active ? 2 : 1 );
    auto framePalette = scroll_->palette();
    framePalette.setColor( QPalette::WindowText, palette().color( QPalette::Highlight ) );
    scroll_->setPalette( framePalette );
    if ( active )
        setFocus( Qt::OtherFocusReason );
    else if ( hasFocus() )
        clearFocus();
    if ( auto* method = QGuiApplication::inputMethod() )
        method->update( Qt::ImEnabled );
}

bool TerminalScreenView::isPasteChord( const QKeyEvent& key )
{
    const auto modifiers = key.modifiers() & ~Qt::KeypadModifier;
    return ( key.key() == Qt::Key_V && modifiers == ( Qt::ControlModifier | Qt::ShiftModifier ) )
           || ( key.key() == Qt::Key_Insert && modifiers == Qt::ShiftModifier );
}

std::optional<TerminalScreenView::Input> TerminalScreenView::inputForKey( const QKeyEvent& key ) const
{
    // Meta here is the Windows/Super key, or Command on macOS: application chords.
    const auto modifiers = physicalModifiers( key.modifiers() );
    if ( modifiers.testFlag( Qt::MetaModifier ) )
        return std::nullopt;
    const bool shift = modifiers.testFlag( Qt::ShiftModifier );
    const bool control = modifiers.testFlag( Qt::ControlModifier );
    const bool alt = modifiers.testFlag( Qt::AltModifier );
    const int code = key.key();
    const auto text = key.text();
    Input input;
    if ( const auto named = namedKey( code ) ) {
        // Ctrl+Tab and Ctrl+Shift+Tab keep switching the application's tabs.
        if ( *named == terminal::Key::Tab && control )
            return std::nullopt;
        input.kind = Input::Kind::Key;
        input.key = *named;
        input.shift = shift || code == Qt::Key_Backtab;
        input.control = control;
        input.alt = alt;
        return input;
    }
    // AltGr arrives as Ctrl+Alt with the character it composed.
    if ( control && alt ) {
        if ( !printable( text ) )
            return std::nullopt;
        input.text = text;
        return input;
    }
    if ( control ) {
        // Ctrl+Shift chords stay with the application (Ctrl+Shift+V pastes, see isPasteChord).
        if ( shift || code < Qt::Key_At || code > Qt::Key_Underscore )
            return std::nullopt;
        // The C0 control: Ctrl+C is 0x03, the device's interrupt.
        input.text = QString( QChar( static_cast<char16_t>( code & 0x1f ) ) );
        return input;
    }
    if ( alt ) {
        QString typed = text;
        if ( !printable( typed ) ) {
            if ( code >= Qt::Key_A && code <= Qt::Key_Z )
                typed = QChar( static_cast<char16_t>( shift ? code : code + ( 'a' - 'A' ) ) );
            else if ( code >= Qt::Key_0 && code <= Qt::Key_9 )
                typed = QChar( static_cast<char16_t>( code ) );
            else
                return std::nullopt;
        }
        input.text = QStringLiteral( "\x1b" ) + typed;
        return input;
    }
    if ( !printable( text ) )
        return std::nullopt;
    input.text = text;
    return input;
}

void TerminalScreenView::sendInput( Input input )
{
    if ( !inputSender_ )
        return;
    input.endpointId = inputEndpointId_;
    input.connectionGeneration = inputGeneration_;
    QPointer<TerminalScreenView> self( this );
    const auto result = inputSender_( input );
    // Sending may close the session and with it this view.
    if ( !self )
        return;
    const auto notice
        = result.ok() ? QString()
                      : tr( "Not sent: %1" )
                            .arg( result.payload.value( QStringLiteral( "reason" ) ).toString() );
    if ( notice != inputNotice_ ) {
        inputNotice_ = notice;
        refresh();
    }
}

void TerminalScreenView::pasteClipboard()
{
    const auto* clipboard = QGuiApplication::clipboard();
    const auto text = clipboard != nullptr ? clipboard->text() : QString();
    if ( text.isEmpty() )
        return;
    const int lines = pastedLines( text );
    const bool multiline = lines > 1;
    if ( multiline ) {
        // The question runs an event loop: automation may switch the session back to its log
        // meanwhile, which deletes this view. Neither the view nor its confirmer may be used
        // after that.
        const QPointer<TerminalScreenView> self( this );
        const auto confirm = pasteConfirmer_;
        const bool approved
            = confirm ? confirm( lines )
                      : QMessageBox::question(
                            this, tr( "Paste several lines" ),
                            tr( "Send these %1 lines to %2 as one paste? Each line end is sent as "
                                "a carriage return, which the device may run as a command." )
                                .arg( lines )
                                .arg( endpointName_.isEmpty() ? tr( "the device" )
                                                              : endpointName_ ) )
                            == QMessageBox::Yes;
        if ( self.isNull() ) {
            return;
        }
        if ( !approved ) {
            inputNotice_ = tr( "Paste not sent" );
            refresh();
            return;
        }
    }
    Input input;
    input.kind = Input::Kind::Paste;
    input.text = text;
    input.confirmMultiline = multiline;
    sendInput( std::move( input ) );
}

bool TerminalScreenView::event( QEvent* event )
{
    if ( inputActive_
         && ( event->type() == QEvent::ShortcutOverride || event->type() == QEvent::KeyPress ) ) {
        const auto* key = static_cast<QKeyEvent*>( event );
        const bool paste = isPasteChord( *key );
        auto input = paste ? std::nullopt : inputForKey( *key );
        if ( paste || input ) {
            // ShortcutOverride: the key is the device's, not an application shortcut.
            event->accept();
            if ( event->type() == QEvent::KeyPress ) {
                if ( paste )
                    pasteClipboard();
                else
                    sendInput( std::move( *input ) );
            }
            return true;
        }
    }
    return QWidget::event( event );
}

void TerminalScreenView::inputMethodEvent( QInputMethodEvent* event )
{
    if ( !inputActive_ ) {
        event->ignore();
        return;
    }
    // Only committed text is sent; a composition in progress stays with the input method.
    if ( !event->commitString().isEmpty() ) {
        Input input;
        input.text = event->commitString();
        sendInput( std::move( input ) );
    }
    event->accept();
}

QVariant TerminalScreenView::inputMethodQuery( Qt::InputMethodQuery query ) const
{
    switch ( query ) {
    case Qt::ImEnabled:
        return inputActive_;
    case Qt::ImCursorRectangle: {
        const auto cell = canvas_->cellRect( cursorRow_, cursorColumn_ );
        return QRect( canvas_->mapTo( this, cell.topLeft() ), cell.size() );
    }
    case Qt::ImHints:
        return static_cast<int>( Qt::ImhNoAutoUppercase | Qt::ImhNoPredictiveText );
    default:
        return QWidget::inputMethodQuery( query );
    }
}
