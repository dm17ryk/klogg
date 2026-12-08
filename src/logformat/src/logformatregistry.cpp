// Copyright (C) 2026 CILogg contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "logformatregistry.h"

#include "formatprofilecodec.h"
#include <QMutexLocker>
#include <algorithm>

namespace cilogg::logformat {
namespace {
DataResult<ProfileRevision> failure( const char* code, const QString& path, const QString& message )
{
    return { std::nullopt, DataError{ QString::fromLatin1( code ), message, path, std::nullopt } };
}
// Equal content regardless of the revision number the definitions carry.
bool sameContent( const LogFormatDefinition& left, const LogFormatDefinition& right )
{
    auto a = left;
    auto b = right;
    a.revision = 0;
    b.revision = 0;
    return encodeFormatProfileJson( a ) == encodeFormatProfileJson( b );
}
} // namespace

DataResult<ProfileRevision> LogFormatRegistry::put( const LogFormatDefinition& definition,
                                                    std::optional<quint64> expectedRevision )
{
    const auto checked = validateFormatDefinition( definition );
    if ( !checked.ok )
        return { std::nullopt, checked.error };

    QMutexLocker lock( &mutex_ );
    const auto existing = profiles_.find( definition.id );
    if ( existing == profiles_.end() ) {
        if ( expectedRevision )
            return failure( "revision_conflict", QStringLiteral( "revision" ),
                            QStringLiteral( "profile %1 does not exist" ).arg( definition.id ) );
        if ( profiles_.size() >= static_cast<std::size_t>( MaxProfiles ) )
            return failure( "profile_limit", QStringLiteral( "id" ),
                            QStringLiteral( "at most %1 profiles" ).arg( MaxProfiles ) );
        auto published = std::make_shared<LogFormatDefinition>( definition );
        published->revision = 1;
        profiles_[ definition.id ].emplace( 1, std::move( published ) );
        return { ProfileRevision{ definition.id, 1 }, {} };
    }

    auto& revisions = existing->second;
    const auto current = revisions.rbegin()->first;
    if ( !expectedRevision || *expectedRevision != current )
        return failure( "revision_conflict", QStringLiteral( "revision" ),
                        QStringLiteral( "profile %1 is at revision %2" )
                            .arg( definition.id )
                            .arg( current ) );
    if ( sameContent( *revisions.rbegin()->second, definition ) )
        return { ProfileRevision{ definition.id, current }, {} };

    auto published = std::make_shared<LogFormatDefinition>( definition );
    published->revision = current + 1;
    revisions.emplace( current + 1, std::move( published ) );
    while ( revisions.size() > static_cast<std::size_t>( MaxRetainedRevisions ) )
        revisions.erase( revisions.begin() );
    return { ProfileRevision{ definition.id, current + 1 }, {} };
}

std::shared_ptr<const LogFormatDefinition> LogFormatRegistry::find( const QString& id,
                                                                    quint64 revision ) const
{
    QMutexLocker lock( &mutex_ );
    const auto profile = profiles_.find( id );
    if ( profile == profiles_.end() )
        return {};
    const auto found = profile->second.find( revision );
    return found == profile->second.end() ? nullptr : found->second;
}

std::shared_ptr<const LogFormatDefinition> LogFormatRegistry::latest( const QString& id ) const
{
    QMutexLocker lock( &mutex_ );
    const auto profile = profiles_.find( id );
    return profile == profiles_.end() ? nullptr : profile->second.rbegin()->second;
}

std::vector<std::shared_ptr<const LogFormatDefinition>> LogFormatRegistry::list() const
{
    std::vector<std::shared_ptr<const LogFormatDefinition>> result;
    {
        QMutexLocker lock( &mutex_ );
        result.reserve( profiles_.size() );
        for ( const auto& [ id, revisions ] : profiles_ )
            result.push_back( revisions.rbegin()->second );
    }
    std::stable_sort( result.begin(), result.end(), []( const auto& left, const auto& right ) {
        if ( left->name != right->name )
            return left->name < right->name;
        return left->id < right->id;
    } );
    return result;
}

} // namespace cilogg::logformat
