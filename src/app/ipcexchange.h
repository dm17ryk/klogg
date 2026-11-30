#pragma once

#include <QtCore/QDir>
#include <QtCore/QFileInfo>
#include <QtCore/QStandardPaths>
#include <QtCore/QString>
#include <QtCore/QTemporaryFile>
#include <QtCore/QUuid>

#include <initializer_list>

// Files a starting instance (a second GUI start, a Commander CLI, the MCP server's CLI) creates
// for the primary instance to answer through: the activation ack, the command receipt and the
// command result. The primary only writes to files in this folder (see MessageReceiver).
namespace cilogg::ipc {

// dm17ryk/klogg#229: both sides must agree on the folder whatever their environment. An
// instance relaunched by the updater keeps the TEMP of the instance it replaced, which can
// differ from the TEMP of later starts. On Windows the folder therefore comes from the Local
// AppData known folder, resolved without environment variables, like the single-instance lock.
// Elsewhere the single-instance socket itself lives in QDir::tempPath(), so this folder does too.
inline QString exchangeDirectory()
{
#ifdef Q_OS_WIN
    // The same candidates, in the same order, as the single-instance lock folder
    // (cmake/patch_kdsingleapplication_lock_dir.cmake), so processes that agree on the
    // primary also agree on where it answers.
    for ( const auto location :
          { QStandardPaths::GenericCacheLocation, QStandardPaths::GenericDataLocation } ) {
        const auto base = QStandardPaths::writableLocation( location );
        if ( base.isEmpty() ) {
            continue;
        }
        const auto directory = QDir::cleanPath( base + QStringLiteral( "/cilogg/ipc" ) );
        if ( !QDir().mkpath( directory ) ) {
            continue;
        }
        // Only a folder files can really be created in (an ACL can allow traversal only).
        QTemporaryFile probe( directory + QStringLiteral( "/probe-XXXXXX" ) );
        if ( probe.open() ) {
            return directory;
        }
    }
#endif
    return QDir::cleanPath( QDir::tempPath() );
}

// A path in exchangeDirectory() that does not exist yet, or an empty string.
inline QString createExchangePath( const QString& prefix, const QString& suffix )
{
    const QDir directory{ exchangeDirectory() };
    for ( auto attempt = 0; attempt < 16; ++attempt ) {
        const auto candidate = directory.filePath(
            prefix + QUuid::createUuid().toString( QUuid::WithoutBraces ) + suffix );
        if ( !QFileInfo::exists( candidate ) ) {
            return candidate;
        }
    }
    return {};
}

} // namespace cilogg::ipc
