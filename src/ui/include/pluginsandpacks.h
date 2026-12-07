#pragma once

#include "actionsconfig.h"
#include "commander.h"
#include "pluginmanager.h"
#include <QJsonObject>
#include <QPointer>
#include <QWidget>
#include <functional>

// The Available and Repositories tabs of the Plugins and Packs window
// (docs/plugin-repositories.md 3.3). Every change goes through Commander, as from the CLI, native
// MCP and Python; the tabs read the plugin manager for display only.
namespace pluginsui {
using Executor = std::function<CommanderResult( const CommanderRequest& )>;

enum class KindFilter { All, Plugins, Previewers, Decoders, Actions, Highlighters, Filters };

// The kind a package is listed as: "Plugins" for process plugins, the content type of a
// configuration pack that carries one type, "Configuration pack" otherwise.
QString kindLabel( const QVariantMap& entry );
bool matchesKind( const QVariantMap& entry, KindFilter filter );
// "Shipped with CILogg", "Local file" or the repository name of an installed plugin.
QString sourceLabel( const QVariantMap& plugin );
// The repository's state for its group header and the Repositories table.
QString repositoryStateText( const QVariantMap& repository );

// Configuration pack Lua and Python decoders are unrestricted local code
// (docs/plugin-repositories.md 4.3, 4.4). Every GUI path asks before they can run: when a pack
// with Lua or Python decoders is enabled, and when an install or update replaces an enabled pack
// with a version that has them. `contents` lists the content types of the package being enabled
// or installed (catalog `contents`, or those of its manifest). True when there is nothing to ask
// or the user agrees.
// A pack whose responses start programs (#259b) is asked about the same way: `programs` lists them
// ("<response>: <program>", from packProgramLines), and they are named in the question.
bool confirmPackLua( QWidget* parent, cilogg::plugins::PluginManager* manager, const QString& id,
                     const QString& name, const QStringList& contents, bool enabling,
                     const QStringList& programs = {} );
// Whether a pack with these content types and these programs is asked about before it is enabled
// or installed over an enabled one: when it has Lua, Python decoders or programs to start.
bool packNeedsTrust( const QStringList& contents, const QStringList& programs );
// The responses (pack-local ids) of the installed pack `id` that start programs the user has not
// approved (#259b): a trusted pack's programs count as approved, as long as they stay the same.
QVector<ResponseDefinition> unapprovedPackPrograms( cilogg::plugins::PluginManager* manager,
                                                    const QString& id );
// "<response name>: <command>; <command>" for each response, each command its program, arguments
// and working directory (responseProcessCommands). The name is escaped as the commands are
// (responseProcessShownPath, #259b review round 4).
QStringList packProgramLines( const QVector<ResponseDefinition>& responses );
// The pack as the trust and program questions name it: its name (its id when it has none),
// escaped as packProgramLines escapes a response's name.
QString packPromptLabel( const QString& id, const QString& name );
// After an install or update of the enabled pack `id`: asks about the programs its responses start
// that are not approved yet. Yes approves them; No leaves those responses unable to run until the
// pack is trusted again (disable and enable). A response in `trusted` (the user approved exactly
// those programs in the question before the install, confirmLocalPackInstall) is approved without
// asking again.
void confirmInstalledPackPrograms( QWidget* parent, cilogg::plugins::PluginManager* manager,
                                   const QString& id, const QString& name,
                                   const QVector<ResponseDefinition>& trusted = {} );
// The responses (pack-local ids) of the local package `path` (a folder or a ZIP, its manifest
// `manifest`) that start programs, read from the package before it is installed. Never trusted:
// only for the question.
QVector<ResponseDefinition> packagePackPrograms( const QString& path, const QJsonObject& manifest );
// Before a local package (Install Folder / Install ZIP / Reinstall from a path) replaces an enabled
// pack: asks as confirmPackLua does, naming the programs of its responses that are not approved
// yet. False when the user refuses. When the question was asked and named programs, `trusted`
// gets those responses, for confirmInstalledPackPrograms after the install (independent review
// of #259b).
bool confirmLocalPackInstall( QWidget* parent, cilogg::plugins::PluginManager* manager,
                              const QString& path, QVector<ResponseDefinition>* trusted );
// After the user changed the pack item `path` of pack `packId` (a form, the text editor, History or
// Reset) from `before` to `after` (the item as stored; `before` empty when unknown): when it is a
// response whose edit changed the programs it starts (program, arguments, working directory) and
// they are not approved as they now stand, asks to allow them, as for a trusted pack; Yes approves
// them (independent review of #259b). An edit of anything else asks nothing.
void confirmEditedPackResponsePrograms( QWidget* parent, const QString& packId,
                                        const QString& packName, const QString& path,
                                        const QJsonObject& before, const QJsonObject& after );
// The Installed tab's text for a pack's Python decoders (get_plugins `pythonDecoders` and
// `pythonDecodersActive`), following the host's `python_decoders` feature in `hostFeatures`
// (MD03b): "requires a newer CILogg" without it, the decoders' IDs from the manifest's
// `content.python_decoders` (the first four of a longer list, E16b) or else their count,
// "(inactive)" while they do not run; empty for a pack without Python decoders.
QString pythonDecodersState( const QVariantMap& plugin, const QVariantMap& hostFeatures );
// The content types of the catalog entry `entryId`; empty when unknown or not a pack.
QStringList catalogContents( cilogg::plugins::PluginManager* manager, const QString& entryId );

// Calls `done` with the job payload once job `jobId` has finished.
void followJob( QObject* owner, QPointer<cilogg::plugins::PluginManager> manager,
                const QString& jobId, std::function<void( const QVariantMap& )> done );

QWidget* createAvailableTab( QWidget* parent, cilogg::plugins::PluginManager* manager,
                             Executor executor, std::function<void()> openGuide );
QWidget* createRepositoriesTab( QWidget* parent, cilogg::plugins::PluginManager* manager,
                                Executor executor, std::function<void()> openGuide );
} // namespace pluginsui
