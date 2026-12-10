// Copyright (C) 2026 CILogg contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "pluginwindowspec.h"

#include "pluginfeatures.h"
#include "pluginmenuspec.h"
#include <QSet>

namespace cilogg::plugins {
namespace {
const QString ToolbarPrefix = QStringLiteral( "toolbar/" );

// The id rules of menu entries (pluginmenuspec): they name shortcuts, so no `/`.
bool validId( const QJsonValue& value )
{
    return value.isString() && !value.toString().isEmpty()
           && value.toString().size() <= MaxMenuIdChars
           && !value.toString().contains( QLatin1Char( '/' ) );
}

bool optionalBool( const QJsonObject& object, const char* key )
{
    const auto value = object.value( QLatin1String( key ) );
    return value.isUndefined() || value.isBool();
}

bool optionalText( const QJsonObject& object, const char* key, int maximum )
{
    const auto value = object.value( QLatin1String( key ) );
    return value.isUndefined() || ( value.isString() && value.toString().size() <= maximum );
}

// The ids of the declared `toolbar` menus: the menus a drop-down may name.
QStringList toolbarMenus( const QJsonValue& menus )
{
    QStringList ids;
    for ( const auto& value : menus.toArray() ) {
        const auto menu = value.toObject();
        if ( menu.value( "location" ).toString() == QLatin1String( "toolbar" ) ) {
            ids.append( menu.value( "id" ).toString() );
        }
    }
    return ids;
}

struct ItemRules {
    QString what; // "toolbar item" or "status item"
    QStringList actions;
    QStringList views;
    QStringList dropDowns;
    int maxText = MaxToolbarTextChars;
    bool status = false; // a status item: no shortcut or check mark; a target is optional
};

// The keys toolbar and status items share: id, text, tooltip, icon, flags and one target.
QString validateItem( const QJsonObject& item, const ItemRules& rules, QSet<QString>* ids )
{
    const auto id = item.value( "id" ).toString();
    if ( !validId( item.value( "id" ) ) || ids->contains( id ) ) {
        return QStringLiteral( "Invalid or duplicate %1 id: %2" ).arg( rules.what, id.left( 128 ) );
    }
    ids->insert( id );
    if ( !optionalText( item, "text", rules.maxText )
         || !optionalText( item, "tooltip", MaxMenuTooltipChars )
         || !optionalText( item, "group", MaxMenuIdChars ) ) {
        return QStringLiteral( "Invalid %1 text, tooltip or group: %2" ).arg( rules.what, id );
    }
    if ( item.value( "text" ).toString().isEmpty() && !item.contains( "icon" ) ) {
        return QStringLiteral( "A %1 needs a text or an icon: %2" ).arg( rules.what, id );
    }
    if ( item.contains( "icon" ) ) {
        const auto error = validateIconReference( item.value( "icon" ) );
        if ( !error.isEmpty() ) {
            return QStringLiteral( "Invalid %1 icon: %2 (%3)" ).arg( rules.what, id, error );
        }
    }
    for ( const auto* key : { "enabled", "visible", "checkable", "checked", "event" } ) {
        if ( !optionalBool( item, key ) ) {
            return QStringLiteral( "Invalid %1 flag %2: %3" ).arg( rules.what, QLatin1String( key ), id );
        }
    }
    const bool checkable = item.value( "checkable" ).toBool();
    if ( ( item.contains( "group" ) || item.value( "checked" ).toBool() ) && !checkable ) {
        return QStringLiteral( "A checked or grouped %1 must be checkable: %2" ).arg( rules.what, id );
    }
    const bool dropDown = item.contains( "menu" );
    const int targets = ( item.contains( "action" ) ? 1 : 0 ) + ( item.contains( "view" ) ? 1 : 0 )
                        + ( item.value( "event" ).toBool() ? 1 : 0 ) + ( dropDown ? 1 : 0 );
    if ( targets > 1 || ( targets == 0 && !rules.status ) ) {
        return QStringLiteral( "A %1 needs %2 action, view, event and menu: %3" )
            .arg( rules.what,
                  rules.status ? QStringLiteral( "at most one of" ) : QStringLiteral( "exactly one of" ),
                  id );
    }
    if ( item.contains( "action" ) && !rules.actions.contains( item.value( "action" ).toString() ) ) {
        return QStringLiteral( "The %1 %2 names an undeclared action." ).arg( rules.what, id );
    }
    if ( item.contains( "view" ) && !rules.views.contains( item.value( "view" ).toString() ) ) {
        return QStringLiteral( "The %1 %2 names an undeclared view." ).arg( rules.what, id );
    }
    if ( dropDown && !rules.dropDowns.contains( item.value( "menu" ).toString() ) ) {
        return QStringLiteral( "The %1 %2 names no declared toolbar menu." ).arg( rules.what, id );
    }
    if ( item.contains( "arguments" )
         && ( !item.value( "arguments" ).isObject() || !item.contains( "action" ) ) ) {
        return QStringLiteral( "%1 arguments need an action: %2" ).arg( rules.what, id );
    }
    if ( ( dropDown || rules.status ) && checkable ) {
        return QStringLiteral( "A drop-down or status item has no check mark: %1" ).arg( id );
    }
    if ( item.contains( "shortcut" ) ) {
        if ( dropDown || rules.status ) {
            return QStringLiteral( "A drop-down or status item has no shortcut: %1" ).arg( id );
        }
        const auto error = validateShortcut( item.value( "shortcut" ) );
        if ( !error.isEmpty() ) {
            return QStringLiteral( "%1 (%2)" ).arg( error, id );
        }
    }
    return {};
}

// A toolbar or status item as a menu entry: its own keys and a title; a drop-down is a submenu.
QJsonObject asEntry( const QJsonObject& item )
{
    if ( item.value( "type" ).toString( QStringLiteral( "item" ) ) != QLatin1String( "item" ) ) {
        return item;
    }
    auto entry = item;
    const auto text = item.value( "text" ).toString();
    const auto tooltip = item.value( "tooltip" ).toString();
    entry.insert( "title", ( !text.isEmpty()      ? text
                             : !tooltip.isEmpty() ? tooltip
                                                  : item.value( "id" ).toString() )
                               .left( MaxMenuTitleChars ) );
    if ( item.contains( "menu" ) ) {
        entry.insert( "items", QJsonArray{} );
    }
    return entry;
}

QJsonObject findItem( const QJsonArray& items, const QString& id )
{
    for ( const auto& value : items ) {
        const auto item = value.toObject();
        if ( !id.isEmpty() && item.value( "id" ).toString() == id
             && item.value( "type" ).toString( QStringLiteral( "item" ) ) == QLatin1String( "item" ) ) {
            return item;
        }
    }
    return {};
}

// The keys toolbar/update and status/update share: icon, tooltip and visible.
void applyCommon( const QJsonObject& set, QJsonObject* applied )
{
    if ( set.value( "tooltip" ).isString() ) {
        applied->insert( "tooltip", set.value( "tooltip" ).toString().left( MaxMenuTooltipChars ) );
    }
    if ( set.contains( "icon" ) && validateIconReference( set.value( "icon" ) ).isEmpty() ) {
        applied->insert( "icon", set.value( "icon" ) );
    }
    if ( set.value( "visible" ).isBool() ) {
        applied->insert( "visible", set.value( "visible" ) );
    }
}
} // namespace

QString toolbarMenuId( const QString& toolbarId )
{
    return ToolbarPrefix + toolbarId;
}

QString statusMenuId()
{
    return QStringLiteral( "status/items" );
}

QString toolbarIdOf( const QString& menuId )
{
    return menuId.startsWith( ToolbarPrefix ) ? menuId.mid( ToolbarPrefix.size() ) : QString{};
}

QString validateToolbars( const QJsonValue& toolbars, const QStringList& actions,
                          const QStringList& views, const QJsonValue& menus )
{
    if ( toolbars.isUndefined() ) {
        return {};
    }
    if ( !toolbars.isArray() || toolbars.toArray().size() > MaxPluginToolbars ) {
        return QStringLiteral( "Invalid toolbars (at most %1)." ).arg( MaxPluginToolbars );
    }
    ItemRules rules;
    rules.what = QStringLiteral( "toolbar item" );
    rules.actions = actions;
    rules.views = views;
    rules.dropDowns = toolbarMenus( menus );
    QSet<QString> toolbarIds;
    for ( const auto& value : toolbars.toArray() ) {
        const auto toolbar = value.toObject();
        const auto id = toolbar.value( "id" ).toString();
        if ( !value.isObject() || !validId( toolbar.value( "id" ) ) || toolbarIds.contains( id ) ) {
            return QStringLiteral( "Invalid or duplicate toolbar id: %1" ).arg( id.left( 128 ) );
        }
        toolbarIds.insert( id );
        if ( !optionalText( toolbar, "title", MaxMenuTitleChars ) || !toolbar.value( "items" ).isArray()
             || toolbar.value( "items" ).toArray().size() > MaxToolbarItems ) {
            return QStringLiteral( "Invalid toolbar title or items (at most %1): %2" )
                .arg( MaxToolbarItems )
                .arg( id );
        }
        QSet<QString> ids;
        for ( const auto& itemValue : toolbar.value( "items" ).toArray() ) {
            const auto item = itemValue.toObject();
            if ( !itemValue.isObject()
                 || ( item.contains( "type" ) && !item.value( "type" ).isString() ) ) {
                return QStringLiteral( "Invalid toolbar item: %1" ).arg( id );
            }
            const auto type = item.value( "type" ).toString( QStringLiteral( "item" ) );
            if ( type == QLatin1String( "separator" ) ) {
                continue;
            }
            if ( type != QLatin1String( "item" ) ) {
                return QStringLiteral( "Unknown toolbar item type: %1" ).arg( type.left( 32 ) );
            }
            const auto error = validateItem( item, rules, &ids );
            if ( !error.isEmpty() ) {
                return error;
            }
        }
    }
    return {};
}

QString validateStatusItems( const QJsonValue& items, const QStringList& actions,
                             const QStringList& views, const QJsonValue& menus )
{
    if ( items.isUndefined() ) {
        return {};
    }
    if ( !items.isArray() || items.toArray().size() > MaxStatusItems ) {
        return QStringLiteral( "Invalid status_items (at most %1)." ).arg( MaxStatusItems );
    }
    ItemRules rules;
    rules.what = QStringLiteral( "status item" );
    rules.actions = actions;
    rules.views = views;
    rules.dropDowns = toolbarMenus( menus );
    rules.maxText = MaxStatusTextChars;
    rules.status = true;
    QSet<QString> ids;
    for ( const auto& value : items.toArray() ) {
        const auto item = value.toObject();
        if ( !value.isObject() || item.contains( "type" ) ) {
            return QStringLiteral( "Invalid status item." );
        }
        const auto error = validateItem( item, rules, &ids );
        if ( !error.isEmpty() ) {
            return error;
        }
        const auto id = item.value( "id" ).toString();
        const auto align = item.value( "align" );
        if ( !align.isUndefined() && align != QLatin1String( "left" ) && align != QLatin1String( "right" ) ) {
            return QStringLiteral( "A status item aligns left or right: %1" ).arg( id );
        }
        const auto tone = item.value( "tone" );
        if ( !tone.isUndefined() && !toneNames().contains( tone.toString() ) ) {
            return QStringLiteral( "Unknown status item tone: %1" ).arg( id );
        }
        if ( !optionalBool( item, "tooltip_provider" ) ) {
            return QStringLiteral( "Invalid status item flag tooltip_provider: %1" ).arg( id );
        }
    }
    return {};
}

QJsonArray windowMenus( const QJsonObject& manifest )
{
    QJsonArray menus;
    for ( const auto& value : manifest.value( "toolbars" ).toArray() ) {
        const auto toolbar = value.toObject();
        const auto id = toolbar.value( "id" ).toString();
        QJsonArray items;
        for ( const auto& item : toolbar.value( "items" ).toArray() ) {
            items.append( asEntry( item.toObject() ) );
        }
        QJsonObject menu{ { "id", toolbarMenuId( id ) },
                          { "location", "toolbar" },
                          { "toolbar_id", id },
                          { "items", items } };
        if ( toolbar.contains( "title" ) ) {
            menu.insert( "title", toolbar.value( "title" ) );
        }
        menus.append( menu );
    }
    const auto status = manifest.value( "status_items" ).toArray();
    if ( !status.isEmpty() ) {
        QJsonArray items;
        for ( const auto& item : status ) {
            // A status item has no `enabled` (docs/plugin-sdk-advanced.md 30): a declared one is
            // dropped here so the button, dispatch and trigger_plugin_menu all ignore it.
            auto entry = asEntry( item.toObject() );
            entry.remove( "enabled" );
            items.append( entry );
        }
        menus.append( QJsonObject{
            { "id", statusMenuId() }, { "location", "status" }, { "items", items } } );
    }
    return menus;
}

bool isHostOwnedMenu( const QJsonObject& declared )
{
    return declared.value( "location" ).toString() == QLatin1String( "status" );
}

QJsonArray allMenus( const QJsonObject& manifest )
{
    QJsonArray menus;
    for ( const auto& value : manifest.value( "menus" ).toArray() ) {
        if ( !isHostOwnedMenu( value.toObject() ) ) {
            menus.append( value );
        }
    }
    for ( const auto& value : windowMenus( manifest ) ) {
        menus.append( value );
    }
    return menus;
}

QJsonArray sanitizeToolbarUpdate( const QJsonObject& manifest, const QJsonObject& params,
                                  QString* error )
{
    const auto toolbarId = params.value( "toolbar_id" ).toString();
    QJsonArray declared;
    bool found = false;
    for ( const auto& value : manifest.value( "toolbars" ).toArray() ) {
        if ( !toolbarId.isEmpty() && value.toObject().value( "id" ).toString() == toolbarId ) {
            declared = value.toObject().value( "items" ).toArray();
            found = true;
        }
    }
    if ( !found ) {
        *error = QStringLiteral( "toolbar/update names an undeclared toolbar." );
        return {};
    }
    const auto items = params.value( "items" );
    if ( !items.isArray() || items.toArray().size() > MaxMenuEntries ) {
        *error = QStringLiteral( "toolbar/update needs items (at most %1)." ).arg( MaxMenuEntries );
        return {};
    }
    QJsonArray changes;
    int ignored = 0;
    for ( const auto& value : items.toArray() ) {
        const auto change = value.toObject();
        const auto id = change.value( "id" ).toString();
        const auto item = findItem( declared, id );
        if ( item.isEmpty() || !change.value( "set" ).isObject() ) {
            ++ignored;
            continue;
        }
        const auto set = change.value( "set" ).toObject();
        QJsonObject applied;
        if ( set.value( "text" ).isString() && !set.value( "text" ).toString().isEmpty() ) {
            const auto text = set.value( "text" ).toString().left( MaxToolbarTextChars );
            applied.insert( "text", text );
            applied.insert( "title", text );
        }
        applyCommon( set, &applied );
        if ( set.value( "enabled" ).isBool() ) {
            applied.insert( "enabled", set.value( "enabled" ) );
        }
        if ( set.value( "checked" ).isBool() && item.value( "checkable" ).toBool() ) {
            applied.insert( "checked", set.value( "checked" ) );
        }
        if ( applied.isEmpty() ) {
            ++ignored;
            continue;
        }
        changes.append( QJsonObject{ { "id", id }, { "set", applied } } );
    }
    if ( changes.isEmpty() ) {
        *error = QStringLiteral( "toolbar/update changes nothing this host knows (%1 ignored)." )
                     .arg( ignored );
    }
    return changes;
}

QJsonArray sanitizeStatusUpdate( const QJsonObject& manifest, const QJsonObject& params,
                                 QString* error )
{
    const auto id = params.value( "id" ).toString();
    const auto item = findItem( manifest.value( "status_items" ).toArray(), id );
    if ( item.isEmpty() ) {
        *error = QStringLiteral( "status/update names an undeclared status item." );
        return {};
    }
    const auto set = params.value( "set" ).toObject();
    QJsonObject applied;
    if ( set.value( "text" ).isString() ) {
        // An empty text leaves the icon; the title (get_plugin_menus) falls back to the id.
        const auto text = set.value( "text" ).toString().left( MaxStatusTextChars );
        applied.insert( "text", text );
        applied.insert( "title", text.isEmpty() ? id : text );
    }
    applyCommon( set, &applied );
    if ( set.value( "tone" ).isString() && toneNames().contains( set.value( "tone" ).toString() ) ) {
        applied.insert( "tone", set.value( "tone" ) );
    }
    if ( applied.isEmpty() ) {
        *error = QStringLiteral( "status/update changes nothing this host knows." );
        return {};
    }
    return QJsonArray{ QJsonObject{ { "id", id }, { "set", applied } } };
}
} // namespace cilogg::plugins
