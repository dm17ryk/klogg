#pragma once

#include <QByteArray>
#include <QJsonObject>
#include <QMap>
#include <QString>
#include <QStringList>

// The canonical form of a configuration pack in its local store (docs/plugin-repositories.md
// 4.6): one item per file, JSON with sorted keys and one member per line, so unrelated edits
// never touch the same lines. It converts to and from the pack's file formats without loss.
//
//   previews/order.txt         preview names in evaluation order, one per line
//   previews/<name>.json       one preview
//   previews/meta.json         other top-level keys of previews.json (version, $schema, ...)
//   blocks/<name>.json         one block
//   filters/order.txt          predefined filter ids in list order, one per line
//   filters/<id>.json          one predefined filter: filter, id, name, regex
//   highlights/order.txt       highlighter set ids in list order, one per line
//   highlights/<id>.set        one highlighter set as text: `id "<id>"`, `name "<name>"`, then one
//                              `rule {...}` line per rule (compact JSON, sorted keys), merged as
//                              text so edits of different rules never touch the same line
//   actions/order.txt          action ids in list order, one per line
//   actions/<id>.json          one action (without its "order")
//   responses/order.txt        response ids in list order, one per line
//   responses/<id>.json        one automatic response (without its "order")
//   files/<path>               Lua and Python files, as they are, at their pack-relative path
//
// <name> and <id> are percent-encoded: every character outside [a-z0-9._-] (upper case included,
// so names that differ only in case never share a file on case-insensitive file systems). The id
// of an action or a response is a whole number from 0, written in decimal without leading zeros.
namespace cilogg::plugins {
using PackFiles = QMap<QString, QByteArray>; // store-relative path -> bytes

namespace packcanonical {
// The preview limits (docs/plugin-repositories.md 4.2) that a pack must fit to be enabled at all.
constexpr qsizetype MaxPackPreviewItems = 128;
constexpr qsizetype MaxPackBlockItems = 4096;
// The filters a pack can have: as many as a configuration import takes.
constexpr qsizetype MaxPackFilterItems = 4096;
// The highlighter sets a pack can have, and the rules of one set: as many as an import takes.
constexpr qsizetype MaxPackHighlightSets = 4096;
constexpr qsizetype MaxPackHighlightRules = 4096;
// The actions and the automatic responses a pack can have: as many as an import takes.
constexpr qsizetype MaxPackActionItems = 4096;
constexpr qsizetype MaxPackResponseItems = 4096;

QString encodeName( const QString& name );
QString decodeName( const QString& encoded );
// Canonical JSON text of one item (sorted keys, indented, LF line ends).
QByteArray itemBytes( const QJsonObject& item );

// previews.json -> canonical files; `error` is set when the document is not a previews document.
PackFiles fromPreviews( const QByteArray& previewsJson, QString* error = nullptr );
// Canonical files -> previews.json (previews in the order of order.txt; previews missing from it
// follow in name order; blocks in name order).
QByteArray toPreviews( const PackFiles& files );

// A predefined filters file as CILogg exports it (INI, group PredefinedFiltersCollection, version
// 1 to 3) -> canonical files; `error` is set when it is not exactly such a file. A filter's
// identity is its id, so every filter needs a unique one, and the file holds nothing else.
PackFiles fromFilters( const QByteArray& filtersConf, QString* error = nullptr );
// Canonical files -> the filters file (version 3; filters in the order of filters/order.txt,
// filters missing from it follow in id order). Empty, with `error` set, if it cannot be written.
QByteArray toFilters( const PackFiles& files, QString* error = nullptr );

// A highlighters file as CILogg exports it (INI, group HighlighterSetCollection, version 1 or 2,
// sets of version 1 to 3) -> canonical files; `error` is set when it is not exactly such a file. A
// set's identity is its id, so every set needs a unique one. The active sets and the color labels
// of the file are the user's state and preferences, not content: they are not carried.
PackFiles fromHighlights( const QByteArray& highlightsConf, QString* error = nullptr );
// Canonical files -> the highlighters file (version 2; sets in the order of highlights/order.txt,
// sets missing from it follow in id order). Empty, with `error` set, if a set cannot be read.
QByteArray toHighlights( const PackFiles& files, QString* error = nullptr );
// Why a set's text (highlights/<id>.set) is not one of the set `id`, or an empty string.
QString highlightSetError( const QByteArray& setText, const QString& id );
// The set's text as CILogg writes it (canonical lines), or empty when it is not a set's text.
QByteArray canonicalHighlightSet( const QByteArray& setText );

// An actions file as CILogg exports it (JSON, version 1, 3, 4 or 5, or none; an "actions" and a
// "responses" list, nothing else) -> canonical files; `error` is set when it is not exactly such a
// file. An item's identity is its id, so every action and every response needs a unique one, and a
// response runs only actions of its own file. Comments are not kept, so a file with them is
// refused.
PackFiles fromActions( const QByteArray& actionsJson, QString* error = nullptr );
// Canonical files -> the actions file (version 4, or 5 when a response has an inline step; each
// list in the order of its order file, items
// missing from it follow in id order; "order" from the list order). Empty, with `error` set, if an
// item cannot be read.
QByteArray toActions( const PackFiles& files, QString* error = nullptr );
// The decimal text of an action's or a response's id ("7"), or an empty string when `id` is not
// one (a whole number from 0 that fits an int).
QString itemIdText( const QJsonValue& id );

// Stores written before E16c (E16a2 to E16c2) keep a pack's filters, highlighters and actions files
// as they are, under files/<path>. Such a file becomes its items (the form above), with any edit
// made to it; where the items are already there they win and the file goes. A file that is not
// exactly what Export writes stays as it is (the content folder gets it back unchanged). Other
// files are left as they are.
PackFiles fromLegacyDocuments( PackFiles files, const QJsonObject& manifest );

// A whole pack: its previews, filters, highlighters and actions documents and the Lua and Python
// files the manifest lists, read from the installed folder.
PackFiles fromPackFolder( const QJsonObject& manifest, const QString& directory,
                          QString* error = nullptr );
// The store-relative path of a pack file such as "lua/common.lua".
QString filePath( const QString& packRelative );
// The store paths of the Lua and Python files a (valid) manifest lists: exactly the files of the
// pack, so the files of a merge result follow the new version's manifest.
QStringList listedFiles( const QJsonObject& manifest );
// True for a store path in its one canonical spelling: a known kind, an item name encoded as
// encodeName() writes it, a file path that is relative, clean and stays inside the pack.
bool isCanonical( const QString& storePath );
// The kind of a store path: "preview", "block", "order", "meta", "filter", "filter-order",
// "highlight", "highlight-order", "action", "action-order", "response", "response-order", "file"
// or "" (not content).
QString kindOf( const QString& storePath );
// The item name or pack-relative file path a store path stands for.
QString itemOf( const QString& storePath );
} // namespace packcanonical
} // namespace cilogg::plugins
