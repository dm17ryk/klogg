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

// The registry and its store, loaded once, the first time a format command needs them. A store
// that is not fully understood is kept: the first save copies it to a .bak before replacing it.
struct ApplicationFormats {
    LogFormatRegistry registry;
    FormatProfileStore store{ formatProfilesPath() };
};
ApplicationFormats& applicationFormats()
{
    static ApplicationFormats formats;
    static QMutex loading;
    static bool loaded = false;
    QMutexLocker lock( &loading );
    if ( !loaded ) {
        loaded = true;
        for ( const auto& warning : formats.store.load( formats.registry ) )
            LOG_WARNING << "Format profile store: " << warning;
        LOG_INFO << "Format profiles loaded: " << formats.registry.list().size();
    }
    return formats;
}
} // namespace

CommanderResult MainWindow::commanderFormats( const CommanderRequest& request )
{
    auto& formats = applicationFormats();
    const auto operation = commanderActionToString( request.action );
    const auto result = executeFormatOperation( formats.registry, operation, request.analysisArguments, [ &formats ] {
        const auto saved = formats.store.save( formats.registry );
        if ( saved.ok && !formats.store.lastBackup().isEmpty() ) {
            LOG_WARNING << "Format profile store: kept the previous file as " << formats.store.lastBackup();
        }
        return saved;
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
