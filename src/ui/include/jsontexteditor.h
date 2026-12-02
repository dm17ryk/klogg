#pragma once

#include <QString>
#include <QVariantMap>
#include <QWidget>
#include <functional>
#include <optional>

// Edit as JSON (#257): the JSON text of one action or response in a built-in editor, with Open
// in External Editor and Reload From External Editor, as the pack item editor has.

// The largest text read back from an external editor.
constexpr qsizetype MaxEditedTextBytes = 1024 * 1024;

// Writes `text` (UTF-8) to `path`; false when it cannot.
bool writeEditedTextFile( const QString& path, const QString& text );
// Reads a file an external editor saved: at most 1 MiB of UTF-8 text, or nothing with the error.
std::optional<QString> readEditedTextFile( const QString& path, QString* error );

// Parses `text` as one JSON object; an empty map with `error` when it is not one.
QVariantMap parseJsonObjectText( const QString& text, QString* error );
// `map` as indented JSON text.
QString jsonObjectText( const QVariantMap& map );

// Opens a file in the external editor (the system's editor for it). Replaceable, for tests that
// play the external editor; an empty function restores the system's.
using ExternalEditorOpener = std::function<bool( const QString& path )>;
void setExternalEditorOpener( ExternalEditorOpener opener );

// Opens the JSON editor on `text`. Apply runs `check` on the edited text: an error keeps the
// editor open with the message; none closes it and returns the text. Cancel returns nothing.
std::optional<QString> editJsonText( QWidget* parent, const QString& title, const QString& text,
                                     const std::function<QString( const QString& )>& check );
