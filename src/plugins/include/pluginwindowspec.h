// Copyright (C) 2026 CILogg contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <QJsonArray>
#include <QJsonObject>
#include <QString>
#include <QStringList>

// Plugin toolbars and status-bar items (E17g, docs/plugin-sdk-advanced.md 13.1 and 13.2).
//
// The host shows both through the E17b menu machinery: every toolbar becomes a "window menu"
// `toolbar/<toolbar>` at location `toolbar`, and the status items become one window menu
// `status/items` at location `status`. Declared menu ids cannot contain `/`, so these ids never
// meet a declared menu. Check marks, run-time changes, shortcuts, `ui/command`, get_plugin_menus
// and trigger_plugin_menu then work as they do for menus.
namespace cilogg::plugins {
constexpr int MaxPluginToolbars = 2;
constexpr int MaxToolbarItems = 16;
constexpr int MaxStatusItems = 4;
constexpr int MaxStatusTextChars = 64;
constexpr int MaxToolbarTextChars = 128;

// The window menu id of a toolbar, and the one of the status items.
QString toolbarMenuId( const QString& toolbarId );
QString statusMenuId();
// The toolbar id of a window menu id (empty when it is not a toolbar's).
QString toolbarIdOf( const QString& menuId );

// Manifest `toolbars` and `status_items`. `actions` and `views` are the declared ids; `menus` the
// manifest `menus`, whose `toolbar` menus a `menu` key (a drop-down) may name. Empty means valid.
QString validateToolbars( const QJsonValue& toolbars, const QStringList& actions,
                          const QStringList& views, const QJsonValue& menus );
QString validateStatusItems( const QJsonValue& items, const QStringList& actions,
                             const QStringList& views, const QJsonValue& menus );

// The window menus of a manifest: one per toolbar, then the status items (when there are any).
// Each entry keeps its own keys and gains a `title` (its text, else its tooltip, else its id); a
// drop-down (`menu`) gains empty `items`, so it is a submenu that a click does not run.
QJsonArray windowMenus( const QJsonObject& manifest );
// True for a declared menu at `status`: that location belongs to the status items, so the host
// never shows, triggers or binds shortcuts for such a menu (an older host ignored it too).
bool isHostOwnedMenu( const QJsonObject& declared );
// Every menu the host shows for a manifest: the declared ones (without host-owned ones), then
// the window menus.
QJsonArray allMenus( const QJsonObject& manifest );

// `toolbar/update` `{toolbar_id, items: [{id, set: {text, icon, tooltip, enabled, visible,
// checked}}]}` and `status/update` `{id, set: {text, icon, tone, tooltip, visible}}`. Return the
// changes this host applies, as menu/update changes of the window menu (a new `text` also sets
// `title`); `error` is set when nothing is usable.
QJsonArray sanitizeToolbarUpdate( const QJsonObject& manifest, const QJsonObject& params,
                                  QString* error );
QJsonArray sanitizeStatusUpdate( const QJsonObject& manifest, const QJsonObject& params,
                                 QString* error );
} // namespace cilogg::plugins
