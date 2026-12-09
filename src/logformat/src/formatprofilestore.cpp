// Copyright (C) 2026 CILogg contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "formatprofilestore.h"

#include "formatprofilecodec.h"
#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLockFile>
#include <QSaveFile>

namespace cilogg::logformat {
namespace {
constexpr int LockTimeoutMs = 5000;
constexpr int StaleLockMs = 30000;

QString describe( const DataError& error )
{
    auto text = error.code;
    if ( !error.fieldId.isEmpty() )
        text += QStringLiteral( " at " ) + error.fieldId;
    if ( !error.message.isEmpty() )
        text += QStringLiteral( " (" ) + error.message + QLatin1Char( ')' );
    return text;
}
cilogg::DataStatus failure( const char* code, const QString& message )
{
    return { false, DataError{ QString::fromLatin1( code ), message, {}, std::nullopt } };
}
QByteArray digestOf( const QByteArray& bytes )
{
    return QCryptographicHash::hash( bytes, QCryptographicHash::Sha256 );
}
bool storedSource( ProfileSource source )
{
    return source == ProfileSource::User || source == ProfileSource::Imported;
}

// The file's bytes, or a warning. A missing file reads as empty with no warning.
struct FileRead {
    bool exists = false;
    QByteArray bytes;
    QString warning;
};
FileRead readStore( const QString& path )
{
    FileRead read;
    if ( path.isEmpty() || !QFileInfo::exists( path ) )
        return read;
    read.exists = true;
    QFile file( path );
    if ( !file.open( QIODevice::ReadOnly ) ) {
        read.warning = QStringLiteral( "%1: %2" ).arg( QDir::toNativeSeparators( path ), file.errorString() );
        return read;
    }
    if ( file.size() > MaxFormatStoreBytes ) {
        read.warning = QStringLiteral( "%1: larger than the format store bound (64 MiB)" )
                           .arg( QDir::toNativeSeparators( path ) );
        return read;
    }
    read.bytes = file.read( MaxFormatStoreBytes + 1 );
    return read;
}

cilogg::DataStatus writeAtomically( const QString& path, const QByteArray& bytes )
{
    if ( !QDir().mkpath( QFileInfo( path ).absolutePath() ) )
        return failure( "store_write_failed",
                        QStringLiteral( "cannot create the directory of %1" ).arg( QDir::toNativeSeparators( path ) ) );
    QSaveFile file( path );
    if ( !file.open( QIODevice::WriteOnly ) || file.write( bytes ) != bytes.size() || !file.commit() )
        return failure( "store_write_failed",
                        QStringLiteral( "%1: %2" ).arg( QDir::toNativeSeparators( path ), file.errorString() ) );
    return { true, {} };
}
} // namespace

LoadedFormats parseFormatStore( const QByteArray& bytes, const QString& origin )
{
    LoadedFormats loaded;
    const auto fileProblem = [ & ]( const QString& problem ) {
        loaded.complete = false;
        loaded.warnings << QStringLiteral( "%1: %2" ).arg( origin, problem );
        return loaded;
    };
    QJsonParseError error;
    const auto document = QJsonDocument::fromJson( bytes, &error );
    if ( error.error != QJsonParseError::NoError || !document.isObject() )
        return fileProblem( QStringLiteral( "not a format store (%1)" ).arg( error.errorString() ) );
    const auto root = document.object();
    const auto version = root.value( QStringLiteral( "schemaVersion" ) );
    if ( !version.isDouble() || version.toDouble() != FormatStoreSchemaVersion )
        return fileProblem( QStringLiteral( "unsupported format store version (this build reads %1)" )
                                .arg( FormatStoreSchemaVersion ) );
    if ( !root.value( QStringLiteral( "profiles" ) ).isArray() )
        return fileProblem( QStringLiteral( "profiles is not a list" ) );
    // Members this version does not know are not read, so the file is not fully understood: it is
    // kept as a backup before a save replaces it. The profiles still load.
    for ( auto it = root.begin(); it != root.end(); ++it )
        if ( it.key() != QLatin1String( "schemaVersion" ) && it.key() != QLatin1String( "profiles" ) ) {
            loaded.complete = false;
            loaded.warnings << QStringLiteral( "%1: unknown member %2 is not read" ).arg( origin, it.key() );
        }
    const auto profiles = root.value( QStringLiteral( "profiles" ) ).toArray();
    for ( int i = 0; i < profiles.size(); ++i ) {
        const auto entryProblem = [ &, i ]( const QString& problem ) {
            loaded.complete = false;
            loaded.warnings << QStringLiteral( "profiles[%1]: %2" ).arg( i ).arg( problem );
        };
        if ( loaded.profiles.size() >= static_cast<std::size_t>( LogFormatRegistry::MaxProfiles ) ) {
            entryProblem( QStringLiteral( "more than %1 profiles; this and later entries are skipped" )
                              .arg( LogFormatRegistry::MaxProfiles ) );
            break;
        }
        const auto entry = profiles.at( i );
        if ( !entry.isObject() ) {
            entryProblem( QStringLiteral( "invalid_format_profile" ) );
            continue;
        }
        auto decoded = decodeFormatProfile( entry.toObject() );
        if ( !decoded.value ) {
            entryProblem( describe( decoded.error ) );
            continue;
        }
        if ( decoded.value->revision == 0 ) {
            entryProblem( QStringLiteral( "no revision" ) );
            continue;
        }
        if ( !storedSource( decoded.value->provenance.source ) ) {
            entryProblem( QStringLiteral( "a %1 profile is not stored here" )
                              .arg( profileSourceName( decoded.value->provenance.source ) ) );
            continue;
        }
        loaded.profiles.push_back( std::move( *decoded.value ) );
    }
    return loaded;
}

LoadedFormats loadFormatProfiles( const QString& path )
{
    const auto read = readStore( path );
    if ( !read.warning.isEmpty() ) {
        LoadedFormats loaded;
        loaded.complete = false;
        loaded.warnings << read.warning;
        return loaded;
    }
    if ( !read.exists )
        return {};
    return parseFormatStore( read.bytes, QDir::toNativeSeparators( path ) );
}

QStringList restoreFormatProfiles( LogFormatRegistry& registry, const LoadedFormats& loaded )
{
    QStringList warnings;
    for ( const auto& profile : loaded.profiles ) {
        const auto restored = registry.restore( profile );
        if ( !restored.value )
            warnings << QStringLiteral( "%1: %2" ).arg( profile.id, describe( restored.error ) );
    }
    return warnings;
}

QByteArray encodeFormatStore( const LogFormatRegistry& registry )
{
    QJsonArray profiles;
    for ( const auto& definition : registry.list() )
        if ( storedSource( definition->provenance.source ) )
            profiles.append( encodeFormatProfile( *definition ) );
    return QJsonDocument( QJsonObject{ { QStringLiteral( "schemaVersion" ), FormatStoreSchemaVersion },
                                       { QStringLiteral( "profiles" ), profiles } } )
        .toJson( QJsonDocument::Compact );
}

cilogg::DataStatus saveFormatProfiles( const QString& path, const LogFormatRegistry& registry )
{
    return writeAtomically( path, encodeFormatStore( registry ) );
}

FormatProfileStore::FormatProfileStore( QString path )
    : path_( std::move( path ) )
{
}

QStringList FormatProfileStore::load( LogFormatRegistry& registry )
{
    const auto read = readStore( path_ );
    lastDigest_ = read.exists && read.warning.isEmpty() ? digestOf( read.bytes ) : QByteArray{};
    if ( !read.warning.isEmpty() ) {
        keepOriginal_ = true;
        return { read.warning };
    }
    if ( !read.exists )
        return {};
    const auto loaded = parseFormatStore( read.bytes, QDir::toNativeSeparators( path_ ) );
    auto warnings = loaded.warnings;
    const auto refused = restoreFormatProfiles( registry, loaded );
    warnings += refused;
    keepOriginal_ = !loaded.complete || !refused.isEmpty();
    return warnings;
}

cilogg::DataStatus FormatProfileStore::save( LogFormatRegistry& registry )
{
    lastBackup_.clear();
    // The lock file lives next to the store, so its directory must exist first.
    if ( !QDir().mkpath( QFileInfo( path_ ).absolutePath() ) )
        return failure( "store_write_failed",
                        QStringLiteral( "cannot create the directory of %1" ).arg( QDir::toNativeSeparators( path_ ) ) );
    QLockFile lock( path_ + QStringLiteral( ".lock" ) );
    lock.setStaleLockTime( StaleLockMs );
    if ( !lock.tryLock( LockTimeoutMs ) )
        return failure( "store_locked",
                        QStringLiteral( "%1 is being written by another process" ).arg( QDir::toNativeSeparators( path_ ) ) );

    const auto read = readStore( path_ );
    const auto currentDigest = read.exists && read.warning.isEmpty() ? digestOf( read.bytes ) : QByteArray{};
    if ( !read.warning.isEmpty() )
        keepOriginal_ = true;
    else if ( read.exists && currentDigest != lastDigest_ ) {
        // Written by another process since this one read or wrote it: take its new profiles, and
        // stop if it changed one this registry also holds.
        const auto disk = parseFormatStore( read.bytes, QDir::toNativeSeparators( path_ ) );
        keepOriginal_ = keepOriginal_ || !disk.complete;
        for ( const auto& stored : disk.profiles ) {
            if ( !registry.latest( stored.id ) ) {
                // A profile the other process stored must survive this save; when it cannot be
                // taken in (the registry is full, for example), nothing is written.
                const auto restored = registry.restore( stored );
                if ( !restored.value )
                    return failure( "store_conflict",
                                    QStringLiteral( "profile %1 stored by another CILogg cannot be taken in (%2); "
                                                    "nothing was written to %3" )
                                        .arg( stored.id, describe( restored.error ),
                                              QDir::toNativeSeparators( path_ ) ) );
                continue;
            }
            const auto known = registry.find( stored.id, stored.revision );
            if ( !known || encodeFormatProfileJson( *known ) != encodeFormatProfileJson( stored ) )
                return failure( "store_conflict",
                                QStringLiteral( "profile %1 was changed by another CILogg (revision %2 in %3); "
                                                "reopen to load it" )
                                    .arg( stored.id )
                                    .arg( stored.revision )
                                    .arg( QDir::toNativeSeparators( path_ ) ) );
        }
    }

    const auto bytes = encodeFormatStore( registry );
    if ( bytes.size() > MaxFormatStoreBytes )
        return failure( "store_too_large", QStringLiteral( "the profiles exceed the 64 MiB store" ) );
    if ( keepOriginal_ && read.exists ) {
        lastBackup_ = path_ + QLatin1Char( '.' )
                      + QDateTime::currentDateTimeUtc().toString( QStringLiteral( "yyyyMMddTHHmmsszzz" ) )
                      + QStringLiteral( ".bak" );
        if ( !QFile::copy( path_, lastBackup_ ) )
            return failure( "store_write_failed",
                            QStringLiteral( "cannot keep the unread store as %1" ).arg( QDir::toNativeSeparators( lastBackup_ ) ) );
    }
    const auto written = writeAtomically( path_, bytes );
    if ( !written.ok )
        return written;
    lastDigest_ = digestOf( bytes );
    keepOriginal_ = false;
    return { true, {} };
}

} // namespace cilogg::logformat
