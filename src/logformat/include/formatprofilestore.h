// Copyright (C) 2026 CILogg contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// F02b: the user's profiles on disk, so a profile and its revision number survive a restart. One
// JSON file {"schemaVersion": 1, "profiles": [profile...]} holds the latest revision of every
// stored profile; it is replaced atomically on every save.

#include "logformatregistry.h"
#include <QStringList>

namespace cilogg::logformat {

constexpr int FormatStoreSchemaVersion = 1;
// Every profile is at most 1 MiB, and there are at most 256 of them.
constexpr qint64 MaxFormatStoreBytes
    = qint64{ LogFormatRegistry::MaxProfiles + 1 } * ProfileLimits::MaxProfileBytes;

struct LoadedFormats {
    std::vector<LogFormatDefinition> profiles;
    // One line per entry or file problem; entries that fail are skipped, the others still load.
    QStringList warnings;
};

// A missing file is an empty store. A file that cannot be read or parsed gives no profiles and a
// warning; it is never overwritten until the next successful save.
LoadedFormats loadFormatProfiles( const QString& path );

// Restores every loaded profile into `registry` (restore keeps the stored revision numbers);
// returns a warning per profile the registry refused.
QStringList restoreFormatProfiles( LogFormatRegistry& registry, const LoadedFormats& loaded );

// Writes the latest revision of every profile whose source is user or imported (builtin and
// plugin profiles come from elsewhere). The file is replaced only after a complete write.
cilogg::DataStatus saveFormatProfiles( const QString& path, const LogFormatRegistry& registry );

} // namespace cilogg::logformat
