// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <QList>
#include <QMap>
#include <QString>
#include <QVariantMap>
#include <QVector>
#include <functional>
#include <optional>

#include "actionsconfig.h"
#include "highlighterset.h"
#include "pluginmanager.h"
#include "predefinedfilters.h"
#include "previewconfig.h"
#include "previewpackregistry.h"

// Export as Pack (E16d, docs/plugin-repositories.md 4.7): the user's own items, and items of
// installed packs as they are now (with the local edits), written as a configuration pack folder
// or zip that build_catalog.py publishes and CILogg installs. Commander, the CLI, native MCP and
// Python reach it as plugin_manage `pack_export`; the Export as Pack dialog runs that operation.
namespace PackExport {
// Where the items come from: the user's own, and a pack by its ID (as PreviewPackRegistry reads
// it now, enabled or not, with the local edits).
struct Sources {
    QVector<PreviewDefinition> previews;
    QMap<QString, PreviewFieldSpec> blocks;
    QList<PredefinedFilter> filters;
    QList<HighlighterSet> highlighterSets;
    QVector<ActionDefinition> actions;
    QVector<ResponseDefinition> responses;
    std::function<std::optional<PreviewPackRegistry::Contribution>( const QString& packId,
                                                                    QString* error )>
        pack;
};

// The user's items as they are now, and the installed packs through PreviewPackRegistry.
Sources liveSources();

// The selector lists `pack_export` takes, one per kind.
QStringList itemKinds();

// plugin_manage `pack_export`. Options:
//   id, name, version, description (optional): the new pack's identity;
//   output: an absolute path, a `.zip` file (replaced) or a folder (new or empty);
//   previews, filters, highlights, actions, responses: selectors, each the name or ID of one of
//     your items, or {"pack": "<pack-id>", "name" | "id": ...} for an item of an installed pack
//     with its current content;
//   lua, python: the absolute paths of Lua or Python files, or {"pack": "<pack-id>", "file":
//     "<path in the pack>"} for a file of an installed pack.
// A preview brings the blocks it needs, and a response the actions it runs. Responses are written
// switched off; actions and responses are numbered from 0 in the pack. Nothing from the user's
// preferences or session is written. The result names the output and what it holds.
cilogg::plugins::Result exportPack( const QVariantMap& options, const Sources& sources );
} // namespace PackExport
