// Copyright (C) 2026 CILogg contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <QJsonObject>
#include <QPoint>
#include <QPointer>
#include <QStringList>
#include <map>
#include <memory>
#include <vector>

class QFileDialog;
class QFrame;
class QMainWindow;
namespace cilogg::plugins {
class PluginManager;
}

// E17g2 (docs/plugin-sdk-advanced.md sections 13.3, 13.4 and 13.9): the notifications, clipboard
// text and file dialogs plugins send to one CILogg window. PluginViewHost owns it and passes it
// the requests the manager addressed to this window; the manager owns the checks and the limits.
class PluginWindowNotices final : public QObject {
    Q_OBJECT
public:
    PluginWindowNotices( QMainWindow* window, cilogg::plugins::PluginManager* manager );
    ~PluginWindowNotices() override;

    // ui/notify, ui/close_notification, ui/clipboard or ui/file_dialog for this window.
    void handle( const QString& pluginId, const QString& method, const QJsonObject& params );
    // A stopped or removed plugin: its notifications and dialogs close without answers.
    void drop( const QString& pluginId );
    // The window closes: open notifications are answered "closed", dialogs cancelled.
    void windowClosing();

    QFrame* notification( const QString& pluginId, const QString& notificationId ) const;
    QFileDialog* fileDialog( const QString& pluginId, const QString& requestId ) const;
    // "<plugin>\n<id>" of the shown notifications, oldest first (the top of the stack).
    QStringList notificationKeys() const;
    // Notification timeouts are multiplied by `scale` (tests pass 0.01; 1.0 = real time).
    void setTimeScale( double scale )
    {
        timeScale_ = scale;
    }
    // Tests use Qt's own file dialog, which they can drive; CILogg uses the system's.
    void setNativeFileDialogs( bool native )
    {
        nativeDialogs_ = native;
    }

private:
    struct Notification;
    struct Dialog;
    void showNotification( const QString& pluginId, const QJsonObject& params );
    void finishNotification( const QString& key, const QString& action, bool answer );
    void openFileDialog( const QString& pluginId, const QJsonObject& params );
    void finishFileDialog( const QString& key, const QStringList& paths, bool cancelled,
                           bool answer );
    void restack();
    void attention( const QJsonObject& params );
    bool eventFilter( QObject* watched, QEvent* event ) override;

    QPointer<QMainWindow> window_;
    QPointer<cilogg::plugins::PluginManager> manager_;
    std::vector<std::unique_ptr<Notification>> notifications_; // oldest first
    std::map<QString, std::unique_ptr<Dialog>> dialogs_;
    double timeScale_ = 1.0;
    bool nativeDialogs_ = true;
    // The pointer when the stack last moved: an Enter with the pointer still there comes from a
    // notification appearing under it, not from the user, and holds no countdown.
    QPoint restackCursor_;
};
