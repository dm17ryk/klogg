// Copyright (C) 2026 CILogg contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// F02b: the user's profiles on disk, so a profile and its revision number survive a restart. One
// JSON file {"schemaVersion": 1, "profiles": [profile...]} holds the latest revision of every user
// or imported profile; it is replaced atomically on every save.

#include "logformatregistry.h"
#include <QByteArray>
#include <QStringList>

namespace cilogg::logformat {

constexpr int FormatStoreSchemaVersion = 1;
// Well below what Qt's JSON parser reads in one document, so every store written can be read.
constexpr qint64 MaxFormatStoreBytes = 64LL * 1024 * 1024;

struct LoadedFormats {
    std::vector<LogFormatDefinition> profiles;
    // One line per file or entry problem; entries that fail are skipped, the others still load.
    QStringList warnings;
    // False when anything in the file was not understood (a file problem or a skipped entry).
    bool complete = true;
};

// Reads a store file's content; `origin` names it in the warnings. Builtin and plugin profiles are
// not stored, so such entries are skipped.
LoadedFormats parseFormatStore( const QByteArray& bytes, const QString& origin );
// A missing file is an empty, complete store.
LoadedFormats loadFormatProfiles( const QString& path );
// Restores every loaded profile into `registry` at its stored revision; one warning per refusal.
QStringList restoreFormatProfiles( LogFormatRegistry& registry, const LoadedFormats& loaded );
// The latest revision of every user or imported profile, as compact store JSON.
QByteArray encodeFormatStore( const LogFormatRegistry& registry );
// Writes encodeFormatStore atomically, without merging or backup (tests and tools).
cilogg::DataStatus saveFormatProfiles( const QString& path, const LogFormatRegistry& registry );

// The application's store. It never loses what it did not write:
// - a file that was not fully understood when loaded is copied to a timestamped .bak next to it
//   before the first save replaces it;
// - saving holds a lock file and first checks whether the file changed since this process read or
//   wrote it. Profiles another process added are merged into the registry; a profile whose stored
//   revision this registry does not hold with the same content was changed elsewhere, and the
//   save fails with store_conflict without writing.
class FormatProfileStore {
public:
    explicit FormatProfileStore( QString path );

    // Loads the file into `registry` and returns the warnings.
    QStringList load( LogFormatRegistry& registry );
    cilogg::DataStatus save( LogFormatRegistry& registry );

    const QString& path() const
    {
        return path_;
    }
    // The backup the last save made, if any.
    const QString& lastBackup() const
    {
        return lastBackup_;
    }

private:
    QString path_;
    QByteArray lastDigest_; // of the file as this process last read or wrote it; empty: no file
    bool keepOriginal_ = false;
    QString lastBackup_;
};

} // namespace cilogg::logformat
