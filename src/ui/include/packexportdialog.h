// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <QDialog>
#include <QPointer>
#include <QVariantMap>
#include <functional>

#include "pluginsandpacks.h"

class QLineEdit;
class QTreeWidget;
class QTreeWidgetItem;

// Export as Pack (E16d, docs/plugin-repositories.md 4.7): the user's own items and the installed
// packs' items as they are now (with the local edits), by kind, with the new pack's ID, name,
// version, description and output (a folder or a zip). Export runs plugin_manage `pack_export`
// through Commander with exactly the options the dialog shows (options()), as the CLI, native MCP
// and Python do.
class PackExportDialog : public QDialog {
    Q_OBJECT
public:
    // `kind` (one of PackExport::itemKinds()) is the group opened first: the window it was opened
    // from.
    PackExportDialog( pluginsui::Executor executor, QWidget* parent = nullptr,
                      const QString& kind = {} );

    // The pack_export options of the checked items and the fields.
    QVariantMap options() const;
    // Adds a Lua or Python file of the user's, checked (Add File... does it with a file dialog).
    void addFile( const QString& path );
    // Runs pack_export; on success the dialog closes. Returns the error shown, or "".
    QString exportPack();

private:
    void populate( const QString& kind );
    QTreeWidgetItem* group( const QString& kind ) const;
    void chooseOutput( bool zip );

    pluginsui::Executor executor_;
    QTreeWidget* items_ = nullptr;
    QLineEdit* id_ = nullptr;
    QLineEdit* name_ = nullptr;
    QLineEdit* version_ = nullptr;
    QLineEdit* description_ = nullptr;
    QLineEdit* output_ = nullptr;
};

namespace pluginsui {
// Opens Export as Pack (modal).
void openPackExport( QWidget* parent, Executor executor, const QString& kind = {} );
// View Changes (design 4.8): a pack's changed items against the installed version, each as a diff
// of its fields or lines, and the whole patch; Export Changes... from there (pack_changes).
void openPackChanges( QWidget* parent, Executor executor, const QString& packId,
                      const QString& packName );
// Export Changes: a patch for `git apply` in the pack's source folder, or the pack with the edits
// and a raised version (pack_export_changes). Returns the status text, or "" when cancelled.
QString exportPackChanges( QWidget* parent, Executor executor, const QString& packId,
                           const QString& packName, const QString& version );
// Propose Changes... (E16e1, design 4.8): previews the proposal (pack_propose preview), signs in to
// GitHub when needed, asks for confirmation with the target repository, the branches and the
// changed items (title and description editable), then proposes and shows the pull request.
// Without write access it offers Export Changes. When the source changed the same items, it opens
// the update's merge window and previews the proposal again with its choices (E16e2). `status`
// gets the outcome text.
void proposePackChanges( QWidget* parent, QPointer<cilogg::plugins::PluginManager> manager,
                         Executor executor, const QString& packId, const QString& packName,
                         const QString& version, std::function<void( const QString& )> status );
} // namespace pluginsui
