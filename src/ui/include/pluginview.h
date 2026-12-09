// Copyright (C) 2026 CILogg contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "plugintooltips.h"
#include <QHash>
#include <QJsonArray>
#include <QJsonObject>
#include <QModelIndex>
#include <QPointer>
#include <QSet>
#include <QVariantMap>
#include <QWidget>
#include <functional>
#include <memory>

class QKeyEvent;
class QKeySequence;
class QLineEdit;
class QMenu;
class QPlainTextEdit;
class QPushButton;
class QScrollArea;
class QVBoxLayout;

// Host dialogs used by view fields and buttons. Tests replace them so no modal exec() runs.
// `objectName` names the dialog; PluginView::cancelDialogs() rejects open dialogs by that name.
struct PluginViewDialogs {
    std::function<bool( QWidget* parent, const QString& objectName, const QString& title,
                        const QString& text, const QString& okLabel )>
        confirm;
    std::function<QString( QWidget* parent, const QString& objectName, const QString& title,
                           const QString& filter, const QString& suggestedName )>
        saveFile;
    std::function<QString( QWidget* parent, const QString& objectName, const QString& title,
                           const QString& filter )>
        openFile;
    std::function<QString( QWidget* parent, const QString& objectName, const QString& title )>
        directory;
    // E17c `color` fields: the chosen "#rrggbb", empty when cancelled.
    std::function<QString( QWidget* parent, const QString& objectName, const QString& title,
                           const QString& current )>
        color;
    static PluginViewDialogs native();
};

// Renders one plugin view element tree (docs/plugin-views.md section 2.3) with native widgets.
// Patches update widgets in place, so scroll position, selection, focus and typed text survive.
class PluginView final : public QWidget {
    Q_OBJECT
public:
    static constexpr int MaxElements = 512;
    static constexpr int MaxTableCells = 50000;
    static constexpr int MaxTableColumns = 64;
    static constexpr int MaxTextChars = 4096;        // labels, titles, cells, tooltips
    static constexpr int MaxFieldValueChars = 65536; // one field value
    static constexpr int MaxInputsBytes = 256 * 1024;
    static constexpr int MaxSelectedIds = 1000;
    static constexpr int MaxWarnings = 64;

    // Keeps a plain text editor at `maxChars` in the editor itself, so a value never loses a tail
    // silently: what goes over is cut from the text just inserted (a typed character, the end of
    // a paste), never from the text that was already there.
    static void limitPlainText( QPlainTextEdit* edit, int maxChars );

    PluginView( const QString& pluginId, const QString& viewId, PluginViewDialogs dialogs,
                QWidget* parent = nullptr );
    ~PluginView() override;

    // A full tree. When the ids and types match the current tree it is applied in place.
    void setRoot( const QJsonObject& root );
    // `{id, set:{...}}` entries plus table row operations.
    void applyPatch( const QJsonArray& patch );
    // All field values by element id, bounded (see MaxFieldValueChars and MaxInputsBytes).
    QJsonObject inputs( bool* truncated = nullptr ) const;
    QWidget* element( const QString& id ) const;
    int elementCount() const
    {
        return static_cast<int>( nodes_.size() );
    }
    int renderCount() const
    {
        return renders_;
    }
    bool hasRoot() const
    {
        return !root_.isNull();
    }
    void setDialogs( PluginViewDialogs dialogs );
    // Dialogs are parented to a widget that outlives the view (the CILogg window).
    void setDialogParent( QWidget* parent )
    {
        dialogParent_ = parent;
    }
    // Rejects this view's open confirmation and file dialogs.
    void cancelDialogs();
    // Sets edited cells back to their text before the edit (the plugin stopped before it confirmed them).
    void revertPendingEdits();
    // Called from an eventRaised slot when the event could not be delivered to the plugin. For an
    // `edited` event the cell then shows what it showed before that edit.
    void markEventDropped();
    void setTextDebounceMs( int milliseconds )
    {
        debounceMs_ = milliseconds;
    }
    static QString objectNameFor( const QString& pluginId, const QString& viewId,
                                  const QString& elementId = {} );
    static QString limitText( const QString& text, int maximum = MaxTextChars );

    // Advanced tooltips (docs/plugin-sdk-advanced.md section 9): the host's queries, cache
    // invalidation (`tooltip/invalidate`; every element when `elementId` is empty) and the reset
    // when the plugin stops or restarts.
    void setQueries( PluginViewQueries queries );
    void invalidateTooltips( const QString& elementId, const QStringList& rowIds = {},
                             const QStringList& nodeIds = {} );
    void resetTooltips();
    PluginTooltips* tooltips() const
    {
        return tooltips_;
    }
    // get_plugin_tooltip: the tooltip of an element or a table cell, through the same path as a
    // hover. `staticTip` is the static tooltip. False (and *error) when there is no such target.
    using TooltipResolved = std::function<void( const QString& source, const QJsonObject& tooltip,
                                                const QString& staticTip, qint64 latencyMs )>;
    bool resolveTooltip( const QString& elementId, const QString& rowId, const QString& columnId,
                         bool useCache, TooltipResolved done, QString* error = nullptr );
    // E17e: also a tree node (`nodeId`, with an optional column) or a file tree path.
    bool resolveTooltip( const QString& elementId, const QString& rowId, const QString& columnId,
                         const QString& nodeId, bool useCache, TooltipResolved done,
                         QString* error = nullptr );

    // Design principle 11: the keys and events E17 adds to existing elements (`current` in
    // `selected`, `valid` in `changed`, `activated`) go only to plugins that declare `handles`.
    void setExtendedEvents( bool extended )
    {
        extendedEvents_ = extended;
    }
    bool extendedEvents() const
    {
        return extendedEvents_;
    }
    // E17d get_plugin_menus / trigger_plugin_menu: the `context_menu` of an element and the target
    // its entries get (`rowId` is the clicked row; the selection is the table's). False (and
    // *error) when the element has no element menu.
    bool elementMenu( const QString& elementId, const QString& rowId, QString* menuId,
                      QJsonObject* target, QString* error ) const;
    // E17e: a tree's or file tree's menu; `nodeId` is the clicked node or path.
    bool elementMenu( const QString& elementId, const QString& rowId, const QString& nodeId,
                      QString* menuId, QJsonObject* target, QString* error ) const;
    // E17e: tree/children queries per view (docs/plugin-sdk-advanced.md section 28.1).
    static constexpr int MaxChildrenQueries = 4;
    static constexpr int MaxWaitingChildrenQueries = 16;
    // The plugin stopped: its tree/children queries end and loading nodes show "Could not load".
    void failTreeLoads();
    // E17d: the context menu a right-click at `position` (the table's viewport) would show;
    // the caller owns it (tests and automation). E17f: a button's drop-down menu too.
    QMenu* buildElementMenu( const QString& elementId, const QPoint& position );

    // E17f (docs/plugin-sdk-advanced.md section 29.3): the root's `modified` and `close_confirm`.
    bool modified() const
    {
        return modified_;
    }
    QString closeConfirmText() const
    {
        return closeConfirm_;
    }
    // A dialog button was pressed: `clicked` from "#buttons" with the button's name. False when it
    // did not reach the plugin.
    bool emitDialogButton( const QString& name );
    // The plugin's registered images changed: every `image` element resolves its source again.
    void refreshImages();
    // Whether Enter presses a default button now: not where the focused control uses Enter
    // itself (multi-line text, tables, trees, lists, buttons, an open drop-down).
    bool enterPressesDefault() const;
    // The element id dialog button events come from (never an element: ids starting with # are
    // reserved).
    static constexpr char DialogButtonsId[] = "#buttons";

Q_SIGNALS:
    // E17f: the root's `modified` changed (the host marks the title).
    void modifiedChanged( bool modified );
    // `element_id`, `type` (changed|clicked|selected|edited), `value`, `inputs`, and `truncated`
    // when a value or the inputs were shortened. `edited` also carries `row_id`, `column_id` and
    // `previous` (the cell's text before the edit).
    void eventRaised( const QJsonObject& event );
    // A button with `action`: arguments carry `inputs` and, after a save dialog, `save_path`.
    void actionRequested( const QString& action, const QVariantMap& arguments );

protected:
    // E17f: Enter presses the view's `default` button.
    void keyPressEvent( QKeyEvent* event ) override;

private:
    struct Node;
    // E17f layout and content (docs/plugin-sdk-advanced.md section 29), in pluginviewlayout.cpp.
    struct GridCursor {
        int row = 0;
        int column = 0;
        int columns = 2;
        QSet<quint64> taken; // row << 32 | column
    };
    QWidget* buildContainer( Node& node, const QJsonObject& element, QWidget* parent,
                             const QString& path );
    void placeChild( Node& container, Node& child, const QJsonObject& element, QWidget* widget,
                     GridCursor& cursor );
    QWidget* buildContent( Node& node, QWidget* parent );
    void applyLayout( Node& node, const QJsonObject& props, const QJsonObject& previous,
                      bool fromRoot );
    void applyContent( Node& node, const QJsonObject& props, bool fromRoot );
    void applySizeHints( Node& node, const QJsonObject& props );
    void applyPlacement( Node& node );
    // `wasBusy` and `fromRoot`: Cancel is available again only when busy is set again (section
    // 29.3), not when a same-shaped root sends the same busy.
    void applyBusy( Node& node, const QJsonObject& props, bool wasBusy, bool fromRoot );
    void applyButton( Node& node, const QJsonObject& props, const QJsonObject& previous,
                      bool fromRoot );
    void applyButtonLook( Node& node );
    void applyButtonShortcut( Node& node );
    void applyImageSource( Node& node );
    void applyContentOperation( Node& node, const QJsonObject& entry );
    void afterBuild( Node& node );
    void updateTabHeader( Node& tab );
    QString tabIdOf( const QString& tabsId, int index ) const;
    void fillButtonMenu( const QString& id, QMenu* menu );
    void clickButton( const QString& id );
    QString shortcutRefusal( const QString& id, const QKeySequence& keys ) const;
    void focusElement( Node& node );
    bool focusAllowed() const;
    QPushButton* defaultButton() const;
    void updateRowStretch( Node& row );
    void saveSplitter( const QString& id );
    QImage pictureFor( const QJsonValue& reference, const QSize& size ) const;
    QString currentParentId_;   // the container whose children build() is creating
    QString currentParentType_;
    bool modified_ = false;
    QString closeConfirm_;
    QWidget* build( const QJsonObject& element, QWidget* parent, const QString& path );
    QWidget* buildField( Node& node, const QJsonObject& element, QWidget* parent );
    QWidget* buildTable( Node& node, const QJsonObject& element, QWidget* parent );
    void apply( Node& node, const QJsonObject& props, bool fromRoot );
    void applyTableOperation( Node& node, const QJsonObject& entry );
    bool sameShape( const QJsonObject& element ) const;
    void applyInPlace( const QJsonObject& element, const QString& path );
    void clear();
    void flushKeptColumns();
    void detachTables();
    // False when nothing reached the plugin: the view is disabled, or a slot called markEventDropped().
    bool emitEvent( const QString& id, const QString& type, const QJsonValue& value,
                    const QJsonObject& extra = {} );
    void emitSelection( const QString& id );
    void pressButton( const QString& id );
    // Static: it runs after modal dialogs, when `this` may already be deleted.
    static bool stillCurrent( const QPointer<PluginView>& guard, const std::weak_ptr<Node>& node,
                              quint64 generation );
    void browse( const QString& id, const QString& kind );
    void warnOnce( const QString& key, const QString& text );
    QString nameFor( const QString& elementId ) const;
    QWidget* dialogParent();
    QJsonValue fieldValue( const Node& node ) const;
    void setFieldValue( Node& node, const QJsonValue& value );
    // E17c (docs/plugin-sdk-advanced.md section 8): checkbox, radio_group and check_group, the
    // widgets of the new field kinds and styles, completion, colors and validation.
    QWidget* buildToggle( Node& node, const QJsonObject& element, QWidget* parent );
    QWidget* buildFieldWidget( Node& node, const QJsonObject& element, QWidget* row,
                               const std::function<void()>& changedSoon,
                               const std::function<void()>& changedNow );
    void attachCompletion( Node& node, QLineEdit* edit );
    void pickColor( const QString& id );
    QIcon iconFor( const QJsonValue& reference ) const;
    // Checks every field's rules, shows the messages and sets every button's enabled state
    // (`enabled` and `requires_valid`). fieldValid and fieldsValid read its results.
    void refreshValidity();
    static bool kindValid( const Node& node ); // the kind's own form (a color is #rrggbb)
    bool fieldValid( const Node& node ) const;
    bool fieldsValid( const QJsonValue& requirement ) const;
    void focusFirstInvalid();
    void updateAccessibility( Node& node );
    void watchTooltips( Node& node );
    // `pointed`: the file tree item under the pointer, when the request comes from it (then the path
    // is not looked up again).
    PluginTooltips::Target tooltipTarget( const QString& elementId, const QString& rowId,
                                          const QString& columnId, const QString& nodeId = {},
                                          const QModelIndex& pointed = {} ) const;
    // E17e (docs/plugin-sdk-advanced.md section 28): trees and file trees, in
    // pluginviewtrees.cpp.
    QWidget* buildTree( Node& node, QWidget* parent );
    QWidget* buildFileTree( Node& node, QWidget* parent );
    void applyTree( Node& node, const QJsonObject& props, const QJsonObject& previous,
                    bool fromRoot );
    void applyFileTree( Node& node, const QJsonObject& props, const QJsonObject& previous,
                        bool fromRoot );
    void applyTreeOperation( Node& node, const QJsonObject& entry );
    void emitTreeSelection( const QString& id );
    // The element's target (`target`) narrowed to a node and column, or a file tree path.
    PluginTooltips::Target treeTooltipTarget( const Node& node, PluginTooltips::Target target,
                                              const QString& nodeId, const QString& columnId,
                                              const QModelIndex& pointed = {} ) const;
    void watchTreeTooltips( Node& node );
    bool requestChildren( const QString& elementId, const QString& nodeId );
    void cancelChildren( const QString& elementId, const QString& nodeId );
    void cancelAllChildren();
    // By token, not by reference: the host may answer, and so change the list, during the call.
    bool startChildrenQuery( quint64 token );
    void childrenFinished( quint64 token, bool answered, const QJsonArray& nodes );
    void sendChildrenQueries();
    // The host save dialog of an element's Export (tables and trees); empty when cancelled. Static:
    // the dialog's event loop may delete the view.
    static QString exportPath( const QPointer<PluginView>& guard, const QString& elementId,
                               const QString& title, const QString& filter,
                               const QString& suggested );
    struct ChildrenQuery {
        QString elementId;
        QString nodeId;
        QString queryId;   // empty while it waits
        quint64 token = 0; // the answer finds its own query by it, never a newer one
    };
    QList<ChildrenQuery> childrenQueries_;
    quint64 nextChildrenToken_ = 0;
    PluginTooltips* tooltips_ = nullptr;
    PluginViewQueries queries_;

    QString pluginId_;
    QString viewId_;
    PluginViewDialogs dialogs_;
    QPointer<QWidget> dialogParent_;
    QScrollArea* scroll_ = nullptr;
    QPointer<QWidget> root_;
    QHash<QString, std::shared_ptr<Node>> nodes_;
    QHash<QString, QString> paths_; // tree position -> element id (also for id-less elements)
    QStringList order_;
    QSet<QString> warned_;
    QSet<QString> activeDialogs_; // object names of this view's open host dialogs
    quint64 generation_ = 0;
    int renders_ = 0;
    int debounceMs_ = 300;
    bool applying_ = false;
    bool extendedEvents_ = false;
    bool eventDropped_ = false; // set by markEventDropped() during an eventRaised emission
    bool limitReached_ = false;
    bool warningsSuppressed_ = false;
};
