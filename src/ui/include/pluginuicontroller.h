#pragma once
#include "commander.h"
#include "pluginmanager.h"
#include <QDialog>
#include <QDockWidget>
#include <QMenu>
#include <QPointer>
#include <QSet>
#include <QStyle>
#include <functional>

class AnalysisSourcePicker;
class QLabel;
class MainWindow;
class PluginMenus;
class PluginWindowItems;
struct PluginMenuContext;
class PluginViewHost;
class PluginUiController final : public QObject {
    Q_OBJECT
public:
    using Executor = std::function<CommanderResult( const CommanderRequest& )>;
    PluginUiController( MainWindow* window, cilogg::plugins::PluginManager* manager,
                        Executor executor );
    ~PluginUiController() override;
    void closeFile( const QString& path );
    PluginViewHost* viewHost() const
    {
        return viewHost_;
    }
    // The source the Plugins menu's actions run on (U15b): focused, all, tab:<id> or file:<path>.
    QString actionSource() const;
    // The text editor of one item of a configuration pack (design 4.6).
    void editPackItem( QWidget* parent, const QString& packId, const QString& path );
    // A pack's highlighter set in the set editor (#257), with Edit as Text for the text editor.
    void editPackHighlighterSet( QWidget* parent, const QString& packId, const QString& path );
    // Packs... in a window of pack items (E16c): the Plugins and Packs window at its Installed
    // tab, over `parent` (a modal dialog would otherwise keep it from taking input).
    void openPacks( QWidget* parent );
    // Export as Pack... (E16d, design 4.7) over `parent`, with the group of `kind` (one of
    // PackExport::itemKinds()) open first.
    void exportAsPack( QWidget* parent, const QString& kind = {} );
    // E17b: this window's plugin menus, context menu sections and shortcuts.
    PluginMenus* menus() const
    {
        return menus_;
    }
    cilogg::plugins::PluginManager* manager() const
    {
        return manager_;
    }
    // E17g: this window's plugin toolbars and status-bar items.
    PluginWindowItems* windowItems() const
    {
        return windowItems_;
    }

private:
    // Runs an action from a menu entry or a shortcut on the context's tab, with its form when
    // `interactive` and the action has fields (docs/plugin-sdk-advanced.md 7.5).
    CommanderResult runMenuAction( const QString& pluginId, const QJsonObject& action,
                                   const PluginMenuContext& context, const QVariantMap& menu,
                                   const QJsonObject& arguments, bool interactive );
    // Adds a plugin's own menus: its submenus under Plugins, or (`menubar`) its menu after
    // Plugins in the menu bar. Returns whether it added any.
    bool addOwnMenus( const QVariantMap& plugin, bool menubar );
    // The tabs of the Plugins and Packs window (docs/plugin-repositories.md 3.3).
    enum class PluginsTab { Installed = 0, Available = 1, Repositories = 2 };
    void refreshActions();
    // Plugins > Updates (n): the updates not skipped (design 3.7).
    int pendingUpdateCount() const;
    // Asks before a configuration pack with Lua is enabled; true for anything else.
    bool confirmPackLua( QWidget* parent, const QString& id ) const;
    void refreshUpdates();
    QIcon iconFor( const QVariantMap& plugin, const QJsonObject& item,
                   QStyle::StandardPixmap fallback );
    // Opens (or raises) the one Plugins and Packs window at `tab`, a window of `parent` (the main
    // window when null; an open window of another parent is closed and made again).
    void openPluginsWindow( PluginsTab tab, QWidget* parent = nullptr );
    QWidget* createInstalledTab( QWidget* parent );
    void openGuide();
    void invoke( const QString& pluginId, const QJsonObject& action );
    void panel( const QString& pluginId, const QJsonObject& panel, const QVariantMap& context );
    void queuePanel( const QString& pluginId, const QJsonObject& panel,
                     const QVariantMap& context );
    void report( const CommanderResult& result );
    // The folder or ZIP a plugin installed without a repository is reinstalled from (set_source).
    CommanderResult setPluginSource( const QString& pluginId, const QString& path );
    // Installs the plugin again from `path` (the recorded source when empty) and reports the
    // outcome in `status`.
    void reinstallFrom( QWidget* parent, QLabel* status, const QString& pluginId,
                        const QString& name, const QString& path );
    QPointer<MainWindow> window_;
    QPointer<cilogg::plugins::PluginManager> manager_;
    Executor executor_;
    QMenu* menu_ = nullptr;
    QAction* updatesAction_ = nullptr;
    QList<QAction*> actions_;
    QMap<QString, QPointer<QDockWidget>> panels_;
    QMap<QString, QPair<QJsonObject, QVariantMap>> pendingPanels_;
    QTimer* panelTimer_ = nullptr;
    QJsonArray actionDescriptions_;
    QSet<QString> iconWarnings_;
    PluginViewHost* viewHost_ = nullptr;
    AnalysisSourcePicker* sourcePicker_ = nullptr;
    QPointer<QDialog> pluginsWindow_;
    PluginMenus* menus_ = nullptr;
    PluginWindowItems* windowItems_ = nullptr;
    QList<QPointer<QMenu>> ownMenus_; // plugin submenus of Plugins and menu bar menus
};
