#pragma once

#include "actionsconfig.h"
#include "highlighterset.h"
#include "pluginsandpacks.h"
#include <optional>
#include <QJsonObject>
#include <QVariantMap>
#include <QVector>
#include <QWidget>

// A configuration pack's action or response opens in the same form as the user's own (#257):
// read with pack_read, saved with pack_edit (the edit stays when the pack is updated), with
// History... and Reset to Pack Version in the form. Every change goes through Commander, as from
// the CLI, native MCP and Python.
namespace pluginsui {
// `path` is the item in the pack's store: actions/<id>.json.
void editPackAction( QWidget* parent, Executor executor, const QString& packId,
                     const QString& packName, const QString& path );
// `path` is responses/<id>.json. `actions` are the pack's own actions with their ids in the pack:
// the only ones a pack's response may run.
void editPackResponse( QWidget* parent, Executor executor, const QString& packId,
                       const QString& packName, const QString& path,
                       const QVector<ActionDefinition>& actions );

// `path` is highlights/<id>.set: the set in the highlighter set editor, with History...,
// Reset to Pack Version and Edit as Text... (the item's stored text in the pack item editor).
void editPackHighlighterSet( QWidget* parent, Executor executor, const QString& packId,
                             const QString& packName, const QString& path );
// A highlighter set as a pack stores it (highlights/<id>.set), and back; empty or nothing, with
// `error`, when it cannot be converted. Both go through the highlighters file Export writes.
QByteArray highlighterSetText( const HighlighterSet& set, QString* error );
std::optional<HighlighterSet> highlighterSetFromText( const QByteArray& text, const QString& path,
                                                      QString* error );

// The stored item with the form's edit: `stored` with what changed from `before` to `after` (the
// form's item as the converters write it, before and after the edit) written over it, and what
// the edit removed taken out. Keys the form does not know, and those it did not change, stay as
// they are stored, so the pack's later versions merge with only the real edit.
QJsonObject packItemWithEdit( const QJsonObject& stored, const QVariantMap& before,
                              const QVariantMap& after );
} // namespace pluginsui
