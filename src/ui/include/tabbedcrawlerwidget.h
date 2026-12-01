/*
 * Copyright (C) 2014 Nicolas Bonnefon and other contributors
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

#ifndef TABBEDCRAWLERWIDGET_H
#define TABBEDCRAWLERWIDGET_H

#include <QTabBar>
#include <QTabWidget>
#include <QColor>
#include <QIcon>
#include <QPointer>
#include <QVariant>
#include <functional>
#include <map>
#include <memory>
#include <qobjectdefs.h>
#include <qtabbar.h>
#include <qwidget.h>

#include "loadingstatus.h"

class QMenu;
class QMimeData;
class StreamSession;
struct SerialCaptureSettings;

// A tab taken out of one TabbedCrawlerWidget to be attached to another one without
// closing it: the page widget, the complete tab-bar data (tab id, path, data status,
// COM / Actions-port / script metadata) and the tab's stream session.
struct DetachedTab {
    QPointer<QWidget> widget;
    QVariantMap tabData;
    std::shared_ptr<StreamSession> streamSession;

    bool isValid() const
    {
        return !widget.isNull();
    }
};

// This class represents glogg's main widget, a tabbed
// group of CrawlerWidgets.
// This is a very slightly customised QTabWidget, with
// a particular style.

// U16c: a tab dragged out of its tab bar onto another pane of the same window. The drag carries
// the tab id and the window it came from; a pane of another window refuses it.
inline constexpr auto TabDragMimeType = "application/x-cilogg-tab";
QMimeData* tabDragMimeData( const QString& tabId, const QWidget* window );
// The id of the tab `mimeData` drags out of `window`, or empty (not a tab drag, or one from
// another window or process).
QString draggedTabId( const QMimeData* mimeData, const QWidget* window );

class CrawlerTabBar : public QTabBar {
  Q_OBJECT

  Q_SIGNALS:
    void showTabContextMenu(int tab, QPoint point);

  protected:
    void mousePressEvent( QMouseEvent* event ) override;
    // Dragging a tab along the bar reorders it; dragging it out of the bar (up or down past the
    // drag distance) starts a drag to another pane (U16c).
    void mouseMoveEvent( QMouseEvent* event ) override;
    void mouseReleaseEvent( QMouseEvent* ) override;

  private:
    QPoint pressPosition_;
    // The pressed tab's id: the bar may reorder tabs before the drag starts, so its index can
    // change (Codex review of #254).
    QString pressedTabId_;
};

class TabbedCrawlerWidget : public QTabWidget {
    Q_OBJECT
  public:
    TabbedCrawlerWidget();

    template <typename T>
    int addCrawler( T* crawler, const QString& fileName )
    {
        const auto index = QTabWidget::addTab( crawler, QString{} );

        connectCrawlerSignals( crawler, fileName );

        addTabBarItem( index, fileName );

        return index;
    }

    void removeCrawler( int index );
    void setStreamSessionForPath( const QString& fileName,
                                  const std::shared_ptr<StreamSession>& session );
    void clearStreamSessionForPath( const QString& fileName );
    void remapStreamSessionPath( const QString& oldFileName, const QString& newFileName );
    StreamSession* streamSessionForPath( const QString& fileName ) const;
    StreamSession* streamSessionForTab( int tab ) const;
    bool hasOpenStreamSession() const;
    StreamSession* firstOpenStreamSession() const;
    QString tabPathAt( int index ) const;
    QString tabIdAt( int index ) const;
    QString tabDisplayNameAt( int index ) const;
    int findTabById( const QString& tabId ) const;
    void setTabActionsPort( const QString& fileName, bool isActionsPort );
    void setTabScriptActive( const QString& tabId, bool isActive );
    // The tab-bar data of a tab (tab id, path, status and COM / Actions / script metadata).
    QVariantMap tabData( int index ) const;
    // Removes the stream session registered for a path and returns it (nullptr if none).
    std::shared_ptr<StreamSession> takeStreamSessionForPath( const QString& fileName );

    // Moving a tab to another pane keeps everything it owns. detachTab removes the tab without
    // closing it and disconnects its signals from this widget; attachTab inserts it with the same
    // tab id, metadata and stream session and connects its signals here. addCrawler and
    // removeCrawler open and close tabs and must not be used to move one.
    DetachedTab detachTab( int index );
    int attachTab( DetachedTab tab, int index = -1 );

    // Extra entries for the tab context menu (for example the pane commands).
    using ContextMenuExtension = std::function<void( QMenu& menu, int tab )>;
    void setContextMenuExtension( ContextMenuExtension extension );

  protected:
    void keyPressEvent( QKeyEvent* event ) override;
    void mouseReleaseEvent( QMouseEvent* event ) override;
    void changeEvent( QEvent* event ) override;
    void tabInserted( int index ) override;
    void tabRemoved( int index ) override;

  private:
    void updateTabBarVisibility();
    void setTabConnectionState( const QString& fileName, bool connected,
                                const SerialCaptureSettings* settings = nullptr );

  public:
    void setAlwaysShowTabBar( bool alwaysShow );
    bool alwaysShowTabBar() const
    {
        return alwaysShowTabBar_;
    }

  Q_SIGNALS:
    void startNewStreamFileRequested( int tab );
    void closeStreamConnectionRequested( int tab );
    void pauseStreamConnectionRequested( int tab );
    void resumeStreamConnectionRequested( int tab );
    void actionsEnabledChangeRequested( const QString& tabId, bool enabled );
    void autoResponsesEnabledChangeRequested( const QString& tabId, bool enabled );
    // Emitted after a tab was inserted or removed (including a transfer).
    void tabCountChanged();

private:
    void addTabBarItem( int index, const QString& fileName );
    void connectCrawlerSignals( QWidget* crawler, const QString& fileName );
    void setTabMetadataValue( int index, const QString& key, const QVariant& value );
    QVariant tabMetadataValue( int index, const QString& key ) const;
    void updateTabPresentation( int index );

    // Set the data status (icon) for the tab number 'index'
    void setTabDataStatus( int index, DataStatus status );

    void loadIcons();
    void updateIcon( int index );

  private Q_SLOTS:
    void showContextMenu( int tab, QPoint globalPoint );

  private:
    QIcon olddata_icon_;
    QIcon newdata_icon_;
    QIcon newfiltered_icon_;

    CrawlerTabBar myTabBar_;
    ContextMenuExtension contextMenuExtension_;
    std::map<QString, std::shared_ptr<StreamSession>> streamSessions_;
    bool alwaysShowTabBar_ = false;
    QColor defaultTabTextColor_;
    const QColor openStreamTabColor_{ 0, 160, 0 };
    QIcon connectionIcon_{ ":/images/icons8-lock-16.png" };
};

#endif
