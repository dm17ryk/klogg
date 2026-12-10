// Copyright (C) 2026 CILogg contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "pluginwindownotices.h"

#include "log.h"
#include "pluginicons.h"
#include "pluginmanager.h"
#include "plugintablemodel.h"
#include <QApplication>
#include <QClipboard>
#include <QCursor>
#include <QEvent>
#include <QFileDialog>
#include <QFrame>
#include <QHBoxLayout>
#include <QJsonArray>
#include <QLabel>
#include <QMainWindow>
#include <QPushButton>
#include <QRegularExpression>
#include <QStatusBar>
#include <QSystemTrayIcon>
#include <QTimer>
#include <QToolButton>
#include <QVBoxLayout>
#include <algorithm>
#include <cmath>

namespace {
constexpr int NoticeWidth = 360;
constexpr int NoticeMargin = 12;
constexpr int NoticeSpacing = 8;
constexpr int NoticeIconSize = 24;
constexpr int TrayMessageMs = 8000;

QString keyOf( const QString& pluginId, const QString& id )
{
    return pluginId + QLatin1Char( '\n' ) + id;
}

QString safeName( QString text )
{
    static const QRegularExpression unsafe( "[^A-Za-z0-9._-]" );
    return text.replace( unsafe, "_" );
}

QSystemTrayIcon::MessageIcon trayIcon( const QString& tone )
{
    return tone == "error"  ? QSystemTrayIcon::Critical
           : tone == "warn" ? QSystemTrayIcon::Warning
                            : QSystemTrayIcon::Information;
}
} // namespace

struct PluginWindowNotices::Notification {
    QString pluginId;
    QString id;
    QPointer<QFrame> frame;
    // A child of the frame, so it is deleted later with it, never inside its own timeout.
    QPointer<QTimer> timer;
    int pausedMs = 0; // the countdown left while the pointer is over the notification
};

struct PluginWindowNotices::Dialog {
    QString pluginId;
    QString id;
    QPointer<QFileDialog> dialog;
};

PluginWindowNotices::PluginWindowNotices( QMainWindow* window,
                                          cilogg::plugins::PluginManager* manager )
    : QObject( window )
    , window_( window )
    , manager_( manager )
{
    if ( window_ ) {
        window_->installEventFilter( this );
    }
}

PluginWindowNotices::~PluginWindowNotices() = default;

void PluginWindowNotices::handle( const QString& pluginId, const QString& method,
                                  const QJsonObject& params )
{
    if ( !window_ ) {
        return;
    }
    if ( method == "ui/clipboard" ) {
        if ( auto* clipboard = QGuiApplication::clipboard() ) {
            clipboard->setText( params.value( "text" ).toString() );
        }
        LOG_DEBUG << "Plugin clipboard set plugin=" << pluginId.toStdString();
    }
    else if ( method == "ui/notify" ) {
        showNotification( pluginId, params );
    }
    else if ( method == "ui/close_notification" ) {
        finishNotification( keyOf( pluginId, params.value( "notification_id" ).toString() ),
                            "closed", !params.value( "silent" ).toBool() );
    }
    else if ( method == "ui/file_dialog" ) {
        openFileDialog( pluginId, params );
    }
}

void PluginWindowNotices::showNotification( const QString& pluginId, const QJsonObject& params )
{
    const auto id = params.value( "notification_id" ).toString();
    const auto key = keyOf( pluginId, id );
    // The same id replaces the shown notification; the new one goes to the bottom.
    finishNotification( key, {}, false );

    const auto name
        = QStringLiteral( "pluginNotification_" ) + safeName( pluginId ) + "_" + safeName( id );
    const auto title = params.value( "title" ).toString();
    const auto text = params.value( "text" ).toString();
    const auto tone = params.value( "tone" ).toString();
    auto* frame = new QFrame( window_ );
    frame->setObjectName( name );
    frame->setAttribute( Qt::WA_StyledBackground );
    const auto color = pluginview::toneColor( tone );
    frame->setStyleSheet(
        QStringLiteral( "QFrame#%1 { background: palette(window); border: 1px solid palette(mid);"
                        " border-left: 4px solid %2; border-radius: 4px; }" )
            .arg( name, color.isValid() ? color.name() : QStringLiteral( "palette(highlight)" ) ) );
    frame->setAccessibleName( title.isEmpty() ? text : title );
    frame->setAccessibleDescription( text );

    auto* row = new QHBoxLayout( frame );
    row->setContentsMargins( 10, 8, 6, 8 );
    if ( params.contains( "icon" ) && manager_ ) {
        auto* icon = new QLabel( frame );
        icon->setObjectName( name + "_icon" );
        icon->setPixmap( PluginIconRegistry::instance()
                             .icon( pluginId, manager_->pluginDirectory( pluginId ),
                                    params.value( "icon" ) )
                             .pixmap( NoticeIconSize, NoticeIconSize ) );
        row->addWidget( icon, 0, Qt::AlignTop );
    }
    auto* column = new QVBoxLayout;
    if ( !title.isEmpty() ) {
        auto* label = new QLabel( title, frame );
        label->setObjectName( name + "_title" );
        label->setTextFormat( Qt::PlainText );
        label->setWordWrap( true );
        auto font = label->font();
        font.setBold( true );
        label->setFont( font );
        column->addWidget( label );
    }
    if ( !text.isEmpty() ) {
        auto* label = new QLabel( text, frame );
        label->setObjectName( name + "_text" );
        label->setTextFormat( Qt::PlainText );
        label->setWordWrap( true );
        label->setTextInteractionFlags( Qt::TextSelectableByMouse );
        column->addWidget( label );
    }
    const auto actions = params.value( "actions" ).toArray();
    if ( !actions.isEmpty() ) {
        auto* buttons = new QHBoxLayout;
        buttons->addStretch();
        for ( const auto& value : actions ) {
            const auto action = value.toObject();
            const auto actionId = action.value( "id" ).toString();
            auto* button = new QPushButton( action.value( "label" ).toString(), frame );
            button->setObjectName( name + "_" + safeName( actionId ) );
            connect( button, &QPushButton::clicked, this,
                     [ this, key, actionId ] { finishNotification( key, actionId, true ); } );
            buttons->addWidget( button );
        }
        column->addLayout( buttons );
    }
    row->addLayout( column, 1 );
    auto* close = new QToolButton( frame );
    close->setObjectName( name + "_close" );
    close->setText( QStringLiteral( "×" ) );
    close->setAutoRaise( true );
    close->setToolTip( tr( "Close" ) );
    close->setAccessibleName( tr( "Close notification" ) );
    connect( close, &QToolButton::clicked, this,
             [ this, key ] { finishNotification( key, "closed", true ); } );
    row->addWidget( close, 0, Qt::AlignTop );

    auto notification = std::make_unique<Notification>();
    notification->pluginId = pluginId;
    notification->id = id;
    notification->frame = frame;
    auto* timer = new QTimer( frame );
    timer->setSingleShot( true );
    notification->timer = timer;
    // Finishing stops this timer and deletes it later with the frame, so the timeout finishes at
    // once: a replacement under the same key has its own timer and can never be hit by this one.
    connect( timer, &QTimer::timeout, this,
             [ this, key ] { finishNotification( key, "timed_out", true ); } );
    const auto timeoutMs = params.value( "timeout_ms" ).toVariant().toLongLong();
    if ( timeoutMs > 0 ) {
        // timeScale_ multiplies like the message box countdowns: 0.01 in tests makes 1 s 10 ms.
        timer->start( std::max(
            1, static_cast<int>( std::lround( static_cast<double>( timeoutMs ) * timeScale_ ) ) ) );
    }
    frame->installEventFilter( this );
    notifications_.push_back( std::move( notification ) );
    LOG_DEBUG << "Plugin notification shown plugin=" << pluginId.toStdString()
              << " notification=" << id.toStdString();
    restack();
    attention( params );
}

void PluginWindowNotices::attention( const QJsonObject& params )
{
    if ( !window_ || window_->isActiveWindow() ) {
        return;
    }
    if ( window_->isMinimized() || !window_->isVisible() ) {
        // A minimized window also tells the system tray, when CILogg shows its icon there.
        auto* tray = window_->findChild<QSystemTrayIcon*>();
        if ( tray && tray->isVisible() && QSystemTrayIcon::supportsMessages() ) {
            const auto title = params.value( "title" ).toString();
            const auto text = params.value( "text" ).toString();
            tray->showMessage( title.isEmpty() ? text : title, title.isEmpty() ? QString{} : text,
                               trayIcon( params.value( "tone" ).toString() ), TrayMessageMs );
        }
    }
    QApplication::alert( window_ );
}

void PluginWindowNotices::finishNotification( const QString& key, const QString& action,
                                              bool answer )
{
    const auto it = std::find_if( notifications_.begin(), notifications_.end(),
                                  [ & ]( const std::unique_ptr<Notification>& notification ) {
                                      return keyOf( notification->pluginId, notification->id )
                                             == key;
                                  } );
    if ( it == notifications_.end() ) {
        return;
    }
    auto notification = std::move( *it );
    notifications_.erase( it );
    if ( notification->timer ) {
        notification->timer->stop();
    }
    if ( answer && manager_ ) {
        manager_->finishNotification( notification->pluginId, notification->id, action );
    }
    if ( notification->frame ) {
        notification->frame->removeEventFilter( this );
        notification->frame->hide();
        notification->frame->deleteLater();
    }
    restack();
}

void PluginWindowNotices::restack()
{
    if ( !window_ ) {
        return;
    }
    const auto width = std::min( NoticeWidth, window_->width() - 2 * NoticeMargin );
    auto bottom = window_->height() - NoticeMargin;
    if ( auto* status = window_->statusBar(); status && status->isVisible() ) {
        bottom -= status->height();
    }
    restackCursor_ = QCursor::pos();
    // The newest at the bottom; older ones above it.
    for ( auto it = notifications_.rbegin(); it != notifications_.rend(); ++it ) {
        auto* frame = ( *it )->frame.data();
        if ( !frame ) {
            continue;
        }
        frame->setFixedWidth( std::max( 1, width ) );
        const auto height = frame->heightForWidth( width ) > 0 ? frame->heightForWidth( width )
                                                               : frame->sizeHint().height();
        frame->setFixedHeight( height );
        frame->move( window_->width() - NoticeMargin - width, bottom - height );
        frame->show();
        frame->raise();
        bottom -= height + NoticeSpacing;
    }
}

void PluginWindowNotices::openFileDialog( const QString& pluginId, const QJsonObject& params )
{
    const auto id = params.value( "request_id" ).toString();
    const auto key = keyOf( pluginId, id );
    if ( dialogs_.count( key ) ) {
        return;
    }
    auto* dialog = new QFileDialog( window_, params.value( "title" ).toString() );
    dialog->setObjectName( QStringLiteral( "pluginFileDialog_" ) + safeName( pluginId ) + "_"
                           + safeName( id ) );
    if ( !nativeDialogs_ ) {
        dialog->setOption( QFileDialog::DontUseNativeDialog );
    }
    const auto mode = params.value( "mode" ).toString();
    if ( mode == "open_many" ) {
        dialog->setFileMode( QFileDialog::ExistingFiles );
    }
    else if ( mode == "save" ) {
        dialog->setFileMode( QFileDialog::AnyFile );
        dialog->setAcceptMode( QFileDialog::AcceptSave );
    }
    else if ( mode == "directory" ) {
        dialog->setFileMode( QFileDialog::Directory );
        dialog->setOption( QFileDialog::ShowDirsOnly );
    }
    else {
        dialog->setFileMode( QFileDialog::ExistingFile );
    }
    const auto filter = params.value( "filter" ).toString();
    if ( !filter.isEmpty() && mode != "directory" ) {
        dialog->setNameFilters( filter.split( QStringLiteral( ";;" ), Qt::SkipEmptyParts ) );
    }
    const auto directory = params.value( "directory" ).toString();
    if ( !directory.isEmpty() ) {
        dialog->setDirectory( directory );
    }
    const auto suggested = params.value( "suggested_name" ).toString();
    if ( !suggested.isEmpty() ) {
        dialog->selectFile( suggested );
    }
    auto entry = std::make_unique<Dialog>();
    entry->pluginId = pluginId;
    entry->id = id;
    entry->dialog = dialog;
    dialogs_.emplace( key, std::move( entry ) );
    connect( dialog, &QDialog::finished, this, [ this, key ]( int result ) {
        const auto it = dialogs_.find( key );
        if ( it == dialogs_.end() || !it->second->dialog ) {
            return;
        }
        const auto accepted = result == QDialog::Accepted;
        finishFileDialog( key, accepted ? it->second->dialog->selectedFiles() : QStringList{},
                          !accepted, true );
    } );
    LOG_DEBUG << "Plugin file dialog opened plugin=" << pluginId.toStdString()
              << " request=" << id.toStdString() << " mode=" << mode.toStdString();
    dialog->open();
}

void PluginWindowNotices::finishFileDialog( const QString& key, const QStringList& paths,
                                            bool cancelled, bool answer )
{
    const auto it = dialogs_.find( key );
    if ( it == dialogs_.end() ) {
        return;
    }
    auto entry = std::move( it->second );
    dialogs_.erase( it );
    if ( answer && manager_ ) {
        manager_->finishFileDialog( entry->pluginId, entry->id, paths, cancelled );
    }
    if ( entry->dialog ) {
        disconnect( entry->dialog, nullptr, this, nullptr );
        entry->dialog->hide();
        entry->dialog->deleteLater();
    }
}

void PluginWindowNotices::drop( const QString& pluginId )
{
    QStringList keys;
    for ( const auto& notification : notifications_ ) {
        if ( notification->pluginId == pluginId ) {
            keys.append( keyOf( pluginId, notification->id ) );
        }
    }
    for ( const auto& key : keys ) {
        finishNotification( key, {}, false );
    }
    keys.clear();
    for ( const auto& [ key, dialog ] : dialogs_ ) {
        if ( dialog->pluginId == pluginId ) {
            keys.append( key );
        }
    }
    for ( const auto& key : keys ) {
        finishFileDialog( key, {}, true, false );
    }
}

void PluginWindowNotices::windowClosing()
{
    QStringList keys;
    for ( const auto& notification : notifications_ ) {
        keys.append( keyOf( notification->pluginId, notification->id ) );
    }
    for ( const auto& key : keys ) {
        finishNotification( key, "closed", true );
    }
    keys.clear();
    for ( const auto& entry : dialogs_ ) {
        keys.append( entry.first );
    }
    for ( const auto& key : keys ) {
        finishFileDialog( key, {}, true, true );
    }
    if ( window_ ) {
        window_->removeEventFilter( this );
    }
}

QFrame* PluginWindowNotices::notification( const QString& pluginId,
                                           const QString& notificationId ) const
{
    for ( const auto& notification : notifications_ ) {
        if ( notification->pluginId == pluginId && notification->id == notificationId ) {
            return notification->frame.data();
        }
    }
    return nullptr;
}

QFileDialog* PluginWindowNotices::fileDialog( const QString& pluginId,
                                              const QString& requestId ) const
{
    const auto it = dialogs_.find( keyOf( pluginId, requestId ) );
    return it == dialogs_.end() ? nullptr : it->second->dialog.data();
}

QStringList PluginWindowNotices::notificationKeys() const
{
    QStringList keys;
    for ( const auto& notification : notifications_ ) {
        keys.append( keyOf( notification->pluginId, notification->id ) );
    }
    return keys;
}

bool PluginWindowNotices::eventFilter( QObject* watched, QEvent* event )
{
    if ( watched == window_
         && ( event->type() == QEvent::Resize || event->type() == QEvent::Show ) ) {
        restack();
    }
    else if ( event->type() == QEvent::Enter || event->type() == QEvent::Leave ) {
        // The pointer moved onto a notification holds its countdown, so an action can be
        // clicked. A notification that appears (or moves) under a resting pointer also gets an
        // Enter; that one holds nothing, or it would never time out.
        const auto moved = QCursor::pos() != restackCursor_;
        for ( auto& notification : notifications_ ) {
            if ( notification->frame != watched ) {
                continue;
            }
            if ( !notification->timer ) {
                continue;
            }
            if ( event->type() == QEvent::Enter && moved && notification->timer->isActive() ) {
                notification->pausedMs = std::max( 1, notification->timer->remainingTime() );
                notification->timer->stop();
            }
            else if ( event->type() == QEvent::Leave && notification->pausedMs > 0 ) {
                notification->timer->start( notification->pausedMs );
                notification->pausedMs = 0;
            }
        }
    }
    return QObject::eventFilter( watched, event );
}
