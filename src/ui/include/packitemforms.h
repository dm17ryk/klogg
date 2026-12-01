#pragma once

#include "actionsconfig.h"
#include "pluginsandpacks.h"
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

// The stored item with the form's edit: `stored` with what changed from `before` to `after` (the
// form's item as the converters write it, before and after the edit) written over it, and what
// the edit removed taken out. Keys the form does not know, and those it did not change, stay as
// they are stored, so the pack's later versions merge with only the real edit.
QJsonObject packItemWithEdit( const QJsonObject& stored, const QVariantMap& before,
                              const QVariantMap& after );
} // namespace pluginsui
