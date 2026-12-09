// Copyright (C) 2026 CILogg contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "pluginwindowitems.h"

#include "log.h"
#include "pluginfeatures.h"
#include "pluginicons.h"
#include "pluginmenus.h"
#include "pluginmenuspec.h"
#include "plugintablemodel.h"
#include "plugintooltips.h"
#include "pluginwindowspec.h"
#include <QAction>
#include <QMainWindow>
#include <QMenu>
#include <QSet>
#include <QStatusBar>
#include <QToolBar>
#include <QToolButton>

namespace cp = cilogg::plugins;

namespace {
// Ids may contain any character: the plugin id is length-prefixed.
QString itemKey( const QString& pluginId, const QString& id )
{
    return QString::number( pluginId.size() ) + QLatin1Char( ':' ) + pluginId + id;
}

std::optional<cp::PluginManager::MenuSource> findSource( cp::PluginManager* manager,
                                                        const QString& pluginId )
{
    if ( manager == nullptr ) {
        return std::nullopt;
    }
    for ( const auto& plugin : manager->menuSources() ) {
        if ( plugin.id == pluginId ) {
            return plugin;
        }
    }
    return std::nullopt;
}

// Event entries need `ui/command` in `handles` (design 7.5), as in menus.
bool usable( const cp::PluginManager::MenuSource& plugin, const QJsonObject& entry )
{
    return cp::menuEntryKind( entry ) != QLatin1String( "event" )
           || cp::handledMethods( plugin.manifest.value( "handles" ) )
                  .contains( QStringLiteral( "ui/command" ) );
}

Qt::ToolBarArea keptArea( const QJsonObject& kept )
{
    const auto area = kept.value( "area" ).toInt( Qt::TopToolBarArea );
    for ( const auto allowed : { Qt::LeftToolBarArea, Qt::RightToolBarArea, Qt::TopToolBarArea,
                                 Qt::BottomToolBarArea } ) {
        if ( area == allowed ) {
            return allowed;
        }
    }
    return Qt::TopToolBarArea;
}

// Text beside the icon when there are both, else whichever there is.
void setButtonStyle( QToolButton* button, bool text, bool icon )
{
    if ( button != nullptr ) {
        button->setToolButtonStyle( text && icon ? Qt::ToolButtonTextBesideIcon
                                    : icon      ? Qt::ToolButtonIconOnly
                                                : Qt::ToolButtonTextOnly );
    }
}
} // namespace

PluginWindowItems::PluginWindowItems( QMainWindow* window, cp::PluginManager* manager,
                                      PluginMenus* menus, const QString& windowId )
    : QObject( window )
    , window_( window )
    , manager_( manager )
    , menus_( menus )
    , windowId_( windowId )
{
    PluginMenuRegistry::instance().attach( manager );
    connect( &PluginMenuRegistry::instance(), &PluginMenuRegistry::changed, this,
             [ this ]( const QString& pluginId ) {
                 // A status/update may change what a status tooltip says.
                 if ( const auto it = tooltips_.find( pluginId ); it != tooltips_.end() && it->second ) {
                     it->second->clear();
                 }
                 applyState( pluginId );
             } );
    if ( manager != nullptr ) {
        connect( manager, &cp::PluginManager::pluginStopped, this, [ this ]( const QString& pluginId ) {
            if ( const auto it = tooltips_.find( pluginId ); it != tooltips_.end() && it->second ) {
                it->second->cancelPending();
                it->second->clear();
            }
        } );
    }
}

PluginWindowItems::~PluginWindowItems() = default;

QString PluginWindowItems::toolbarObjectName( const QString& pluginId, const QString& toolbarId )
{
    return QStringLiteral( "pluginToolbar_%1_%2" ).arg( pluginId, toolbarId );
}

QString PluginWindowItems::toolbarItemObjectName( const QString& pluginId, const QString& toolbarId,
                                                  const QString& itemId )
{
    return QStringLiteral( "pluginToolbarItem_%1_%2_%3" ).arg( pluginId, toolbarId, itemId );
}

QString PluginWindowItems::statusObjectName( const QString& pluginId, const QString& itemId )
{
    return QStringLiteral( "pluginStatusItem_%1_%2" ).arg( pluginId, itemId );
}

void PluginWindowItems::refresh()
{
    if ( !manager_ || !window_ ) {
        return;
    }
    QSet<QString> toolbars;
    QSet<QString> items;
    QStringList plugins;
    for ( const auto& plugin : manager_->menuSources() ) {
        plugins.append( plugin.id );
        for ( const auto& value : cp::windowMenus( plugin.manifest ) ) {
            const auto definition = value.toObject();
            const auto location = definition.value( "location" ).toString();
            if ( plugin.hidden.contains( location ) ) {
                continue;
            }
            if ( location == QLatin1String( "toolbar" ) ) {
                const auto key = itemKey( plugin.id, definition.value( "toolbar_id" ).toString() );
                toolbars.insert( key );
                const auto it = toolbars_.find( key );
                if ( it != toolbars_.end() && it->second.bar && it->second.definition == definition ) {
                    continue;
                }
                removeToolbar( key );
                buildToolbar( plugin, definition );
                continue;
            }
            for ( const auto& item : definition.value( "items" ).toArray() ) {
                const auto declared = item.toObject();
                const auto key = itemKey( plugin.id, declared.value( "id" ).toString() );
                items.insert( key );
                const auto it = status_.find( key );
                if ( it != status_.end() && it->second.button && it->second.declared == declared ) {
                    continue;
                }
                removeStatus( key );
                buildStatus( plugin, definition, declared );
            }
        }
    }
    QStringList gone;
    for ( const auto& [ key, toolbar ] : toolbars_ ) {
        if ( !toolbars.contains( key ) ) {
            gone.append( key );
        }
    }
    for ( const auto& key : std::as_const( gone ) ) {
        removeToolbar( key );
    }
    gone.clear();
    for ( const auto& [ key, status ] : status_ ) {
        if ( !items.contains( key ) ) {
            gone.append( key );
        }
    }
    for ( const auto& key : std::as_const( gone ) ) {
        removeStatus( key );
    }
    for ( auto it = tooltips_.begin(); it != tooltips_.end(); ) {
        if ( plugins.contains( it->first ) ) {
            ++it;
            continue;
        }
        if ( it->second ) {
            it->second->cancelPending();
            it->second->deleteLater();
        }
        it = tooltips_.erase( it );
    }
    // Registered images may have changed an icon: every plugin takes its state again.
    for ( const auto& pluginId : std::as_const( plugins ) ) {
        applyState( pluginId );
    }
    LOG_DEBUG << "Plugin window items toolbars=" << toolbars_.size()
              << " status=" << status_.size();
}

void PluginWindowItems::buildToolbar( const cp::PluginManager::MenuSource& plugin,
                                      const QJsonObject& definition )
{
    const auto toolbarId = definition.value( "toolbar_id" ).toString();
    const auto menuId = definition.value( "id" ).toString();
    const auto declaredTitle = definition.value( "title" ).toString();
    auto* bar = new QToolBar(
        PluginMenus::menuText( declaredTitle.isEmpty() ? plugin.name : declaredTitle ), window_ );
    bar->setObjectName( toolbarObjectName( plugin.id, toolbarId ) );
    bar->setMovable( true );
    bar->toggleViewAction()->setObjectName( bar->objectName() + QStringLiteral( "_toggle" ) );
    // The window's saveState() ran before plugin toolbars existed: the host keeps their place.
    const auto kept = manager_->keptViewState( plugin.id, menuId );
    window_->addToolBar( keptArea( kept ), bar );
    if ( kept.value( "visible" ) == QJsonValue( false ) ) {
        bar->hide();
    }
    Toolbar toolbar{ plugin.id, bar, definition, {} };
    for ( const auto& value : definition.value( "items" ).toArray() ) {
        const auto item = value.toObject();
        if ( item.value( "type" ).toString( QStringLiteral( "item" ) ) != QLatin1String( "item" ) ) {
            bar->addSeparator();
            continue;
        }
        const auto itemId = item.value( "id" ).toString();
        const auto name = toolbarItemObjectName( plugin.id, toolbarId, itemId );
        auto* action = new QAction( bar );
        action->setObjectName( name );
        if ( item.contains( "menu" ) ) {
            action->setMenu( dropDown( bar, plugin.id, item.value( "menu" ).toString(),
                                       name + QStringLiteral( "_menu" ) ) );
        }
        else {
            action->setCheckable( item.value( "checkable" ).toBool() );
            connect( action, &QAction::triggered, this, [ this, pluginId = plugin.id, menuId, itemId ] {
                if ( menus_ ) {
                    menus_->click( pluginId, menuId, itemId, QStringLiteral( "toolbar" ) );
                }
                // A check mark changes only when the click did its work (the registry says so).
                applyState( pluginId );
            } );
        }
        bar->addAction( action );
        if ( auto* button = qobject_cast<QToolButton*>( bar->widgetForAction( action ) ) ) {
            button->setObjectName( name );
            if ( item.contains( "menu" ) ) {
                button->setPopupMode( QToolButton::InstantPopup );
            }
        }
        toolbar.actions[ itemId ] = action;
    }
    toolbars_[ itemKey( plugin.id, toolbarId ) ] = toolbar;
    LOG_DEBUG << "Plugin toolbar added plugin=" << plugin.id.toStdString()
              << " toolbar=" << toolbarId.toStdString()
              << " items=" << toolbar.actions.size();
}

void PluginWindowItems::buildStatus( const cp::PluginManager::MenuSource& plugin,
                                     const QJsonObject& definition, const QJsonObject& item )
{
    const auto itemId = item.value( "id" ).toString();
    const auto menuId = definition.value( "id" ).toString();
    auto* button = new QToolButton( window_->statusBar() );
    button->setObjectName( statusObjectName( plugin.id, itemId ) );
    button->setAutoRaise( true );
    button->setFocusPolicy( Qt::NoFocus );
    const auto kind = cp::menuEntryKind( item );
    if ( item.contains( "menu" ) ) {
        button->setMenu( dropDown( button, plugin.id, item.value( "menu" ).toString(),
                                   button->objectName() + QStringLiteral( "_menu" ) ) );
        button->setPopupMode( QToolButton::InstantPopup );
    }
    else if ( kind != QLatin1String( "label" ) ) {
        connect( button, &QToolButton::clicked, this, [ this, pluginId = plugin.id, menuId, itemId ] {
            if ( menus_ ) {
                menus_->click( pluginId, menuId, itemId, QStringLiteral( "status" ) );
            }
        } );
    }
    const bool right = item.value( "align" ).toString() == QLatin1String( "right" );
    if ( right ) {
        window_->statusBar()->addPermanentWidget( button );
    }
    else {
        window_->statusBar()->addWidget( button );
    }
    if ( item.value( "tooltip_provider" ).toBool() ) {
        // The static tooltip shows while the plugin answers, and when it does not.
        tooltips( plugin.id )
            ->watch( button, [ this, pluginId = plugin.id, menuId, item,
                               guarded = QPointer<QToolButton>( button ) ]( const QPoint& ) {
                PluginTooltips::Target target;
                if ( !guarded ) {
                    return target;
                }
                const auto state = PluginMenuRegistry::instance().entryState( pluginId, menuId, item );
                target.elementId = item.value( "id" ).toString();
                target.key = target.elementId;
                target.staticTip = state.value( "tooltip" ).toString();
                target.rect = guarded->rect();
                target.provider = true;
                return target;
            } );
    }
    status_[ itemKey( plugin.id, itemId ) ] = Status{ plugin.id, button, definition, item, right };
}

void PluginWindowItems::applyState( const QString& pluginId )
{
    const auto plugin = findSource( manager_, pluginId );
    if ( !plugin ) {
        return;
    }
    const auto& registry = PluginMenuRegistry::instance();
    const auto icon = [ &plugin ]( const QJsonObject& state ) {
        return state.contains( "icon" )
                   ? PluginIconRegistry::instance().icon( plugin->id, plugin->directory,
                                                          state.value( "icon" ) )
                   : QIcon{};
    };
    for ( auto& [ key, toolbar ] : toolbars_ ) {
        if ( toolbar.pluginId != pluginId || !toolbar.bar ) {
            continue;
        }
        const auto menuId = toolbar.definition.value( "id" ).toString();
        for ( const auto& value : toolbar.definition.value( "items" ).toArray() ) {
            const auto declared = value.toObject();
            const auto found = toolbar.actions.find( declared.value( "id" ).toString() );
            if ( found == toolbar.actions.end() || !found->second ) {
                continue;
            }
            auto* action = found->second.data();
            const auto state = registry.entryState( pluginId, menuId, declared );
            const auto text = state.value( "text" ).toString();
            const auto title = state.value( "title" ).toString();
            const auto image = icon( state );
            action->setText( PluginMenus::menuText( text.isEmpty() ? title : text ) );
            action->setIcon( image );
            // Plugin text is never rich text (as in menus and views).
            action->setToolTip( usable( *plugin, state )
                                    ? pluginview::plainToolTip(
                                          state.value( "tooltip" ).toString( title ) )
                                    : tr( "This plugin needs a newer SDK" ) );
            action->setEnabled( state.value( "enabled" ).toBool( true ) && usable( *plugin, state ) );
            action->setVisible( state.value( "visible" ).toBool( true ) );
            if ( action->isCheckable() ) {
                action->setChecked( state.value( "checked" ).toBool() );
            }
            setButtonStyle( qobject_cast<QToolButton*>( toolbar.bar->widgetForAction( action ) ),
                            !text.isEmpty(), !image.isNull() );
        }
    }
    for ( auto& [ key, status ] : status_ ) {
        if ( status.pluginId != pluginId || !status.button ) {
            continue;
        }
        const auto state = registry.entryState( pluginId, status.definition.value( "id" ).toString(),
                                                status.declared );
        const auto image = icon( state );
        auto text = state.value( "text" ).toString();
        if ( text.isEmpty() && image.isNull() ) {
            // Never a blank button: an empty text whose icon cannot be shown shows the title.
            text = state.value( "title" ).toString();
        }
        status.button->setText( PluginMenus::menuText( text ) );
        status.button->setIcon( image );
        status.button->setToolTip( pluginview::plainToolTip( state.value( "tooltip" ).toString() ) );
        status.button->setAccessibleName( text.isEmpty() ? state.value( "title" ).toString() : text );
        // Status items have no `enabled` (design 30); only a missing ui/command disables one.
        status.button->setEnabled( usable( *plugin, state ) );
        status.button->setVisible( state.value( "visible" ).toBool( true ) );
        const auto tone = state.value( "tone" ).toString();
        // Restyle only when the tone changes: a style sheet re-polishes the status bar.
        if ( status.button->property( "ciloggTone" ).toString() != tone
             || !status.button->property( "ciloggTone" ).isValid() ) {
            const auto color = pluginview::toneColor( tone );
            status.button->setStyleSheet(
                color.isValid() ? QStringLiteral( "QToolButton { color: %1; }" ).arg( color.name() )
                                : QString{} );
            status.button->setProperty( "ciloggTone", tone );
        }
        setButtonStyle( status.button, !text.isEmpty(), !image.isNull() );
    }
}

QMenu* PluginWindowItems::dropDown( QWidget* parent, const QString& pluginId, const QString& menuId,
                                    const QString& objectName )
{
    auto* menu = new QMenu( parent );
    menu->setObjectName( objectName );
    menu->setToolTipsVisible( true );
    connect( menu, &QMenu::aboutToShow, this, [ this, guarded = QPointer<QMenu>( menu ), pluginId,
                                                menuId ] {
        const auto plugin = findSource( manager_, pluginId );
        if ( !guarded || !menus_ || !plugin ) {
            return;
        }
        const auto definition = cp::findMenu( plugin->manifest, menuId );
        if ( definition.value( "location" ) != QLatin1String( "toolbar" ) ) {
            return;
        }
        menus_->fillOwnMenu( guarded, *plugin, definition,
                             menus_->currentContext( QStringLiteral( "toolbar" ) ) );
    } );
    return menu;
}

void PluginWindowItems::removeToolbar( const QString& key )
{
    const auto it = toolbars_.find( key );
    if ( it == toolbars_.end() ) {
        return;
    }
    if ( it->second.bar ) {
        // Keep the user's placement for when the toolbar is built again (a plugin update,
        // a restart, a hidden location shown again), not only when the window closes.
        saveToolbar( it->second );
        if ( window_ ) {
            window_->removeToolBar( it->second.bar );
        }
        it->second.bar->deleteLater();
    }
    toolbars_.erase( it );
}

void PluginWindowItems::removeStatus( const QString& key )
{
    const auto it = status_.find( key );
    if ( it == status_.end() ) {
        return;
    }
    if ( it->second.button ) {
        if ( window_ ) {
            window_->statusBar()->removeWidget( it->second.button );
        }
        it->second.button->deleteLater();
    }
    status_.erase( it );
}

void PluginWindowItems::saveToolbars()
{
    if ( !manager_ || !window_ ) {
        return;
    }
    for ( const auto& [ key, toolbar ] : toolbars_ ) {
        saveToolbar( toolbar );
    }
}

void PluginWindowItems::saveToolbar( const Toolbar& toolbar )
{
    if ( !manager_ || !window_ || !toolbar.bar ) {
        return;
    }
    // Hidden only when hidden explicitly (by the user or a kept state), not because the window
    // was never shown or is closing.
    const bool hidden = toolbar.bar->isHidden()
                        && toolbar.bar->testAttribute( Qt::WA_WState_ExplicitShowHide );
    manager_->setKeptViewState( toolbar.pluginId, toolbar.definition.value( "id" ).toString(),
                                { { "area", static_cast<int>( window_->toolBarArea( toolbar.bar ) ) },
                                  { "visible", !hidden } } );
}

void PluginWindowItems::resolveStatusTooltip( const QString& pluginId, const QString& itemId,
                                              PluginTooltips::Resolved done )
{
    const auto it = status_.find( itemKey( pluginId, itemId ) );
    if ( it == status_.end() || !it->second.button
         || !it->second.declared.value( "tooltip_provider" ).toBool() ) {
        done( QStringLiteral( "static" ), {}, 0 );
        return;
    }
    const auto state = PluginMenuRegistry::instance().entryState(
        pluginId, it->second.definition.value( "id" ).toString(), it->second.declared );
    PluginTooltips::Target target;
    target.elementId = itemId;
    target.key = itemId;
    target.staticTip = state.value( "tooltip" ).toString();
    target.provider = true;
    tooltips( pluginId )->resolve( target, true, std::move( done ) );
}

PluginTooltips* PluginWindowItems::tooltips( const QString& pluginId )
{
    auto& slot = tooltips_[ pluginId ];
    if ( slot ) {
        return slot;
    }
    const auto plugin = findSource( manager_, pluginId );
    const auto directory = plugin ? plugin->directory : QString{};
    PluginViewQueries queries;
    queries.resolveTooltip = [ owner = QPointer<PluginWindowItems>( this ), pluginId ](
                                 const QJsonObject& params, int timeoutMs, bool hover,
                                 std::function<void( bool, const QJsonObject& )> done ) {
        if ( !owner || !owner->manager_ ) {
            return QString{};
        }
        // A status item's tooltip (design 13.2): the item, the window and its focused tab. One
        // hover query per window at a time (design 18); get_plugin_tooltip-style reads have their
        // own key, so a hover never cancels them (design 5.2).
        QJsonObject full{ { "status_item_id", params.value( "element_id" ).toString() },
                          { "window_id", owner->windowId_ } };
        if ( owner->menus_ ) {
            full.insert( "context",
                         owner->menus_->currentContext( QStringLiteral( "status" ) ).toJson( false ) );
        }
        return owner->manager_->query(
            pluginId, QStringLiteral( "tooltip/resolve" ), full, timeoutMs,
            ( hover ? QStringLiteral( "status-tooltip:" ) : QStringLiteral( "status-tooltip-read:" ) )
                + owner->windowId_,
            QStringLiteral( "status:" ) + owner->windowId_,
            [ answered = std::move( done ) ]( const cp::PluginQueries::Outcome& outcome ) {
                using QueryStatus = cp::PluginQueries::Status;
                answered( outcome.status == QueryStatus::Answered
                              || outcome.status == QueryStatus::Nothing,
                          outcome.result.toObject() );
            } );
    };
    queries.cancel = [ manager = manager_ ]( const QString& id ) {
        if ( manager ) {
            manager->cancelQuery( id );
        }
    };
    queries.iconHtml = [ pluginId, directory ]( const QJsonValue& reference ) {
        return PluginIconRegistry::instance().iconHtml( pluginId, directory, reference );
    };
    slot = new PluginTooltips( this );
    slot->setQueries( std::move( queries ) );
    return slot;
}
