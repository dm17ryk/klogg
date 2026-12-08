// Copyright (C) 2026 CILogg contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "formatprofilestore.h"

#include "formatprofilecodec.h"
#include <QFile>
#include <QFileInfo>
#include <QDir>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSaveFile>

namespace cilogg::logformat {
namespace {
QString describe( const DataError& error )
{
    auto text = error.code;
    if ( !error.fieldId.isEmpty() )
        text += QStringLiteral( " at " ) + error.fieldId;
    if ( !error.message.isEmpty() )
        text += QStringLiteral( " (" ) + error.message + QLatin1Char( ')' );
    return text;
}
cilogg::DataStatus failure( const QString& message )
{
    return { false, DataError{ QStringLiteral( "store_write_failed" ), message, {}, std::nullopt } };
}
} // namespace

LoadedFormats loadFormatProfiles( const QString& path )
{
    LoadedFormats loaded;
    if ( path.isEmpty() || !QFileInfo::exists( path ) )
        return loaded;
    QFile file( path );
    if ( !file.open( QIODevice::ReadOnly ) ) {
        loaded.warnings << QStringLiteral( "%1: %2" ).arg( QDir::toNativeSeparators( path ), file.errorString() );
        return loaded;
    }
    if ( file.size() > MaxFormatStoreBytes ) {
        loaded.warnings << QStringLiteral( "%1: larger than the format store bound" )
                               .arg( QDir::toNativeSeparators( path ) );
        return loaded;
    }
    QJsonParseError error;
    const auto document = QJsonDocument::fromJson( file.read( MaxFormatStoreBytes + 1 ), &error );
    if ( error.error != QJsonParseError::NoError || !document.isObject() ) {
        loaded.warnings << QStringLiteral( "%1: not a format store (%2)" )
                               .arg( QDir::toNativeSeparators( path ), error.errorString() );
        return loaded;
    }
    const auto root = document.object();
    const auto version = root.value( QStringLiteral( "schemaVersion" ) );
    if ( !version.isDouble() || version.toDouble() != FormatStoreSchemaVersion ) {
        loaded.warnings << QStringLiteral( "%1: unsupported format store version (this build reads %2)" )
                               .arg( QDir::toNativeSeparators( path ) )
                               .arg( FormatStoreSchemaVersion );
        return loaded;
    }
    const auto profiles = root.value( QStringLiteral( "profiles" ) ).toArray();
    for ( int i = 0; i < profiles.size(); ++i ) {
        if ( loaded.profiles.size() >= static_cast<std::size_t>( LogFormatRegistry::MaxProfiles ) ) {
            loaded.warnings << QStringLiteral( "profiles[%1] and later: more than %2 profiles" )
                                   .arg( i )
                                   .arg( LogFormatRegistry::MaxProfiles );
            break;
        }
        const auto entry = profiles.at( i );
        auto decoded = entry.isObject() ? decodeFormatProfile( entry.toObject() )
                                        : DataResult<LogFormatDefinition>{
                                              std::nullopt,
                                              DataError{ QStringLiteral( "invalid_format_profile" ), {}, {}, std::nullopt } };
        if ( !decoded.value ) {
            loaded.warnings << QStringLiteral( "profiles[%1]: %2" ).arg( i ).arg( describe( decoded.error ) );
            continue;
        }
        if ( decoded.value->revision == 0 ) {
            loaded.warnings << QStringLiteral( "profiles[%1]: no revision" ).arg( i );
            continue;
        }
        loaded.profiles.push_back( std::move( *decoded.value ) );
    }
    return loaded;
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

cilogg::DataStatus saveFormatProfiles( const QString& path, const LogFormatRegistry& registry )
{
    QJsonArray profiles;
    for ( const auto& definition : registry.list() ) {
        const auto source = definition->provenance.source;
        if ( source == ProfileSource::User || source == ProfileSource::Imported )
            profiles.append( encodeFormatProfile( *definition ) );
    }
    const auto bytes = QJsonDocument( QJsonObject{ { QStringLiteral( "schemaVersion" ), FormatStoreSchemaVersion },
                                                   { QStringLiteral( "profiles" ), profiles } } )
                           .toJson( QJsonDocument::Indented );
    if ( !QDir().mkpath( QFileInfo( path ).absolutePath() ) )
        return failure( QStringLiteral( "cannot create the directory of %1" ).arg( QDir::toNativeSeparators( path ) ) );
    QSaveFile file( path );
    if ( !file.open( QIODevice::WriteOnly ) || file.write( bytes ) != bytes.size() || !file.commit() )
        return failure( QStringLiteral( "%1: %2" ).arg( QDir::toNativeSeparators( path ), file.errorString() ) );
    return { true, {} };
}

} // namespace cilogg::logformat
