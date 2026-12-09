// Copyright (C) 2026 CILogg contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "pluginmanager.h"
#include "plugintooltips.h"
#include <QJsonObject>
#include <QPointer>
#include <map>

class QAction;
class QMainWindow;
class QMenu;
class QToolBar;
class QToolButton;
class PluginMenus;

// The plugin toolbars and status-bar items of one window (E17g, docs/plugin-sdk-advanced.md 13.1
// and 13.2). They show the window menus of pluginwindowspec.h: state, check marks and run-time
// changes come from PluginMenuRegistry, clicks go through PluginMenus::click, drop-downs are
// filled by PluginMenus::fillOwnMenu. Status items with `tooltip_provider` ask the plugin with
// `tooltip/resolve` (one query per window).
class PluginWindowItems final : public QObject {
    Q_OBJECT
public:
    PluginWindowItems( QMainWindow* window, cilogg::plugins::PluginManager* manager,
                       PluginMenus* menus, const QString& windowId );
    ~PluginWindowItems() override;

    // Builds the toolbars and status items of the enabled plugins again where their declaration
    // or hidden locations changed; the rest keep their widgets and only take the current state.
    void refresh();
    // Keeps where each toolbar is and whether the user hid it (the window closes).
    void saveToolbars();
    // A status item's advanced tooltip, as a hover gets it: cached, else asked, else static.
    void resolveStatusTooltip( const QString& pluginId, const QString& itemId,
                               PluginTooltips::Resolved done );

    static QString toolbarObjectName( const QString& pluginId, const QString& toolbarId );
    static QString toolbarItemObjectName( const QString& pluginId, const QString& toolbarId,
                                          const QString& itemId );
    static QString statusObjectName( const QString& pluginId, const QString& itemId );

private:
    struct Toolbar {
        QString pluginId;
        QPointer<QToolBar> bar;
        QJsonObject definition; // the window menu it was built from
        std::map<QString, QPointer<QAction>> actions;
    };
    struct Status {
        QString pluginId;
        QPointer<QToolButton> button;
        QJsonObject definition; // the status window menu it was built from
        QJsonObject declared;   // the item
        bool right = false;
    };
    void buildToolbar( const cilogg::plugins::PluginManager::MenuSource& plugin,
                       const QJsonObject& definition );
    void buildStatus( const cilogg::plugins::PluginManager::MenuSource& plugin,
                      const QJsonObject& definition, const QJsonObject& item );
    void applyState( const QString& pluginId );
    // A drop-down's menu: the plugin's `toolbar` menu `menuId`, filled each time it opens.
    QMenu* dropDown( QWidget* parent, const QString& pluginId, const QString& menuId,
                     const QString& objectName );
    void removeToolbar( const QString& key );
    // Keeps one toolbar's area and visibility (manager_->setKeptViewState).
    void saveToolbar( const Toolbar& toolbar );
    void removeStatus( const QString& key );
    PluginTooltips* tooltips( const QString& pluginId );

    QPointer<QMainWindow> window_;
    QPointer<cilogg::plugins::PluginManager> manager_;
    QPointer<PluginMenus> menus_;
    QString windowId_;
    std::map<QString, Toolbar> toolbars_; // by plugin and toolbar
    std::map<QString, Status> status_;    // by plugin and item
    std::map<QString, QPointer<PluginTooltips>> tooltips_; // by plugin
};
