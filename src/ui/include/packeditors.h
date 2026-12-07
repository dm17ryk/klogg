#pragma once

#include "pluginsandpacks.h"
#include <QStringList>
#include <QVariantList>
#include <QVariantMap>
#include <QWidget>
#include <functional>

// Editing configuration packs in place (docs/plugin-repositories.md 4.6). Every change goes
// through Commander (plugin_manage pack_* operations), as from the CLI, native MCP and Python.
namespace pluginsui {
// The built-in text editor of one pack item (a preview or block as JSON, a Lua or Python file),
// with Open in External Editor, History and Reset to Pack Version.
void openPackItemEditor( QWidget* parent, Executor executor, const QString& packId,
                         const QString& packName, const QString& path );
// The pack's response item `path` as stored, or an empty object (not a response, or none).
QJsonObject storedPackItem( const Executor& executor, const QString& packId, const QString& path );
// After the pack item `path` changed from `before` (storedPackItem before the change: an edit,
// History, Reset): reads it as stored and, when it is a response whose programs the change made
// other and that are not approved, asks to allow them (confirmEditedPackResponsePrograms, #259b
// review). Returns the item as it now is.
QJsonObject confirmStoredPackItemPrograms( QWidget* parent, const Executor& executor,
                                           const QString& packId, const QString& packName,
                                           const QString& path, const QJsonObject& before );
// The items of a pack with their state (pack, edited, added, deleted): Edit, History, Reset.
void openPackFiles( QWidget* parent, Executor executor, const QString& packId,
                    const QString& packName );
// A plugin_manage pack_* request from the GUI (pack_read, pack_edit, pack_history, ...).
CommanderRequest packRequest( const QString& operation, const QString& packId,
                              const QVariantMap& options = {} );
// The versions of one pack item with Revert to This Version; `changed` runs after a revert.
void showPackItemHistory( QWidget* parent, Executor executor, const QString& packId,
                          const QString& path, const QString& title,
                          const std::function<void()>& changed );
// Reset to Pack Version of one item, after asking; true when it was reset.
bool resetPackItem( QWidget* parent, Executor executor, const QString& packId, const QString& path,
                    const QString& title );

// Run once the update with a merge's resolutions is installed: Keep Both's copies of the user's
// previews. Returns the error, or "".
using AfterPackMerge = std::function<QString()>;
// The merge window for an update that failed with `needsMerge`: the conflicts of the failed
// job's result, Keep Mine / Take Theirs / Edit / Keep Both per row, for all rows, and a
// three-pane text merge for Lua and Python. On Apply `apply` gets the resolutions for the update
// option `resolutions` and what to run once that update is installed: Keep Both copies the
// user's version of a preview, taken now, into their own previews as "<name> (mine)" then, so a
// failed update leaves no copy behind. Returns true when applied.
// For Propose Changes (E16e2) the window speaks of the pack's source instead of a new version and
// offers no Keep Both: a proposal never changes the local pack, so there is nothing to keep both
// of (Take Theirs proposes the source's version).
enum class PackMergeMode { Update, Proposal };
bool openPackMerge( QWidget* parent, const QString& packName, const QVariantMap& job,
                    const std::function<void( const QVariantList&, const AfterPackMerge& )>& apply,
                    PackMergeMode mode = PackMergeMode::Update );

// The external merge tool, configured like git mergetool: a command with $BASE, $LOCAL, $REMOTE
// and $MERGED.
QString mergeToolCommand();
void setMergeToolCommand( const QString& command );
QStringList mergeToolPresets();
// Runs the tool on three texts; returns the merged text, or nothing (with `error`) when the tool
// failed or left an unusable result (not UTF-8, larger than 1 MiB, conflict markers).
std::optional<QString> runMergeTool( QWidget* parent, const QString& base, const QString& mine,
                                     const QString& theirs, const QString& suffix,
                                     QString* error );
// True when a failed plugin_manage update or install needs the merge window.
bool needsPackMerge( const QVariantMap& job );
// " <warning>" of a finished job (for example edits a new version dropped), or nothing: every
// install and update path appends it to its status text.
QString jobWarningSuffix( const QVariantMap& job );
// Runs an install or update request from the GUI and follows its job. When the job needs a pack
// merge, opens the merge window and, on Apply, runs the request again with the resolutions (and,
// once that is installed, the merge's Keep Both copies; one that fails adds a warning). `done`
// gets the final job (the failed one when the merge was cancelled). Once installed, an enabled
// pack's unapproved programs are asked about (confirmInstalledPackPrograms; `trusted` are those
// the user already allowed before the install).
void runPackAwareInstall( QWidget* parent, QPointer<cilogg::plugins::PluginManager> manager,
                          Executor executor, const CommanderRequest& request, const QString& name,
                          const std::function<void( const QVariantMap& )>& done,
                          const QVector<ResponseDefinition>& trusted = {} );
} // namespace pluginsui
