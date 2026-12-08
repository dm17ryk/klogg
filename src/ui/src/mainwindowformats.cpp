// Copyright (C) 2026 CILogg contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Format profiles (F02b): the application's profile registry, stored next to the settings file,
// and the list_formats / get_format / validate_format / put_format commands. The CLI, the native
// MCP, the Python client and (later) the profile dock all run the same operations through here.
#include "formatoperations.h"
#include "formatprofilestore.h"
#include "log.h"
#include "mainwindow.h"
#include "persistentinfo.h"

#include <QDir>
#include <QFileInfo>
#include <QMutex>
#include <QMutexLocker>

using namespace cilogg::logformat;

namespace {
QString formatProfilesPath()
{
    const auto settingsFile = PersistentInfo::getSettings( app_settings{} ).fileName();
    return QFileInfo( settingsFile ).absoluteDir().filePath( QStringLiteral( "format_profiles.json" ) );
}

// The registry is loaded once, the first time a format command needs it. A store that cannot be
// read is reported and left untouched; the next successful put writes a new one.
LogFormatRegistry& applicationFormatRegistry()
{
    static LogFormatRegistry registry;
    static QMutex loading;
    static bool loaded = false;
    QMutexLocker lock( &loading );
    if ( !loaded ) {
        loaded = true;
        const auto stored = loadFormatProfiles( formatProfilesPath() );
        auto warnings = stored.warnings;
        warnings += restoreFormatProfiles( registry, stored );
        for ( const auto& warning : warnings )
            LOG_WARNING << "Format profile store: " << warning;
        LOG_INFO << "Format profiles loaded: " << stored.profiles.size();
    }
    return registry;
}
} // namespace

CommanderResult MainWindow::commanderFormats( const CommanderRequest& request )
{
    auto& registry = applicationFormatRegistry();
    const auto operation = commanderActionToString( request.action );
    const auto result = executeFormatOperation( registry, operation, request.analysisArguments, [ &registry ] {
        return saveFormatProfiles( formatProfilesPath(), registry );
    } );
    // Braces: the log macros expand to an if statement of their own.
    if ( !result.ok ) {
        LOG_DEBUG << "Format operation rejected operation=" << operation
                  << " reason=" << result.payload.value( QStringLiteral( "reason" ) ).toString();
    }
    else if ( result.payload.contains( QStringLiteral( "persistError" ) ) ) {
        LOG_WARNING << "Format profile store not written: "
                    << result.payload.value( QStringLiteral( "persistError" ) ).toString();
    }
    return { result.ok ? CommanderResultCode::Success : CommanderResultCode::InvalidRequest,
             result.ok ? QString{} : result.payload.value( QStringLiteral( "reason" ) ).toString(),
             result.payload };
}
