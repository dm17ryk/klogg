// Copyright (C) 2026 CILogg contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "logformatregistry.h"

#include "formatprofilecodec.h"
#include <QMutexLocker>
#include <algorithm>
#include <limits>

namespace cilogg::logformat {
namespace {
DataResult<ProfileRevision> failure( const char* code, const QString& path, const QString& message )
{
    return { std::nullopt, DataError{ QString::fromLatin1( code ), message, path, std::nullopt } };
}
// The canonical JSON of a definition's content, regardless of the revision it carries. Every
// stored value is validated, so its encoding is exact and two equal encodings mean equal content.
QByteArray contentOf( const LogFormatDefinition& definition )
{
    auto unpublished = definition;
    unpublished.revision = 0;
    return encodeFormatProfileJson( unpublished );
}
} // namespace

DataResult<ProfileRevision> LogFormatRegistry::put( const LogFormatDefinition& definition,
                                                    std::optional<quint64> expectedRevision )
{
    const auto checked = validateFormatDefinition( definition );
    if ( !checked.ok )
        return { std::nullopt, checked.error };
    // Encoded before the lock: find, latest and list never wait for it.
    auto content = contentOf( definition );
    const auto bytes = static_cast<qint64>( content.size() );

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
        auto& profile = profiles_[ definition.id ];
        profile.revisions.emplace( 1, Revision{ std::move( published ), bytes } );
        profile.latestContent = std::move( content );
        return { ProfileRevision{ definition.id, 1 }, {} };
    }

    auto& profile = existing->second;
    const auto current = profile.revisions.rbegin()->first;
    if ( !expectedRevision || *expectedRevision != current )
        return failure( "revision_conflict", QStringLiteral( "revision" ),
                        QStringLiteral( "profile %1 is at revision %2" )
                            .arg( definition.id )
                            .arg( current ) );
    if ( profile.latestContent == content )
        return { ProfileRevision{ definition.id, current }, {} };
    if ( current == std::numeric_limits<quint64>::max() )
        return failure( "revision_limit", QStringLiteral( "revision" ),
                        QStringLiteral( "profile %1 has no further revision" ).arg( definition.id ) );

    // The previous latest revision becomes history.
    history_.emplace_back( definition.id, current );
    historyBytes_ += profile.revisions.rbegin()->second.bytes;
    auto published = std::make_shared<LogFormatDefinition>( definition );
    published->revision = current + 1;
    profile.revisions.emplace( current + 1, Revision{ std::move( published ), bytes } );
    profile.latestContent = std::move( content );
    while ( profile.revisions.size() > static_cast<std::size_t>( MaxRetainedRevisions ) ) {
        historyBytes_ -= profile.revisions.begin()->second.bytes;
        profile.revisions.erase( profile.revisions.begin() );
    }
    // Every put adds one history entry, so the compaction below also runs here.
    dropOldHistory();
    return { ProfileRevision{ definition.id, current + 1 }, {} };
}

void LogFormatRegistry::dropOldHistory()
{
    // Entries already dropped by the per-profile bound are skipped as they come up.
    while ( historyBytes_ > MaxHistoryBytes && !history_.empty() ) {
        const auto [ id, revision ] = history_.front();
        history_.pop_front();
        const auto profile = profiles_.find( id );
        if ( profile == profiles_.end() )
            continue;
        auto& revisions = profile->second.revisions;
        const auto found = revisions.find( revision );
        if ( found == revisions.end() || found->first == revisions.rbegin()->first )
            continue;
        historyBytes_ -= found->second.bytes;
        revisions.erase( found );
    }
    // Entries of revisions the per-profile bound dropped are only skipped above; compact them away
    // so the list stays bounded by the revisions that can exist.
    constexpr auto MaxHistoryEntries = static_cast<std::size_t>( MaxProfiles ) * MaxRetainedRevisions;
    if ( history_.size() > 2 * MaxHistoryEntries ) {
        std::deque<std::pair<QString, quint64>> kept;
        for ( const auto& entry : history_ ) {
            const auto profile = profiles_.find( entry.first );
            if ( profile != profiles_.end() && profile->second.revisions.count( entry.second ) )
                kept.push_back( entry );
        }
        history_.swap( kept );
    }
}

DataResult<ProfileRevision> LogFormatRegistry::restore( const LogFormatDefinition& definition )
{
    if ( definition.revision == 0 )
        return failure( "invalid_member", QStringLiteral( "revision" ),
                        QStringLiteral( "a stored profile carries its revision" ) );
    const auto checked = validateFormatDefinition( definition );
    if ( !checked.ok )
        return { std::nullopt, checked.error };
    auto content = contentOf( definition );
    const auto bytes = static_cast<qint64>( content.size() );

    QMutexLocker lock( &mutex_ );
    if ( profiles_.count( definition.id ) )
        return failure( "profile_exists", QStringLiteral( "id" ),
                        QStringLiteral( "profile %1 is already registered" ).arg( definition.id ) );
    if ( profiles_.size() >= static_cast<std::size_t>( MaxProfiles ) )
        return failure( "profile_limit", QStringLiteral( "id" ),
                        QStringLiteral( "at most %1 profiles" ).arg( MaxProfiles ) );
    auto& profile = profiles_[ definition.id ];
    profile.revisions.emplace( definition.revision,
                               Revision{ std::make_shared<LogFormatDefinition>( definition ), bytes } );
    profile.latestContent = std::move( content );
    return { ProfileRevision{ definition.id, definition.revision }, {} };
}

std::shared_ptr<const LogFormatDefinition> LogFormatRegistry::find( const QString& id,
                                                                    quint64 revision ) const
{
    QMutexLocker lock( &mutex_ );
    const auto profile = profiles_.find( id );
    if ( profile == profiles_.end() )
        return {};
    const auto found = profile->second.revisions.find( revision );
    return found == profile->second.revisions.end() ? nullptr : found->second.definition;
}

std::shared_ptr<const LogFormatDefinition> LogFormatRegistry::latest( const QString& id ) const
{
    QMutexLocker lock( &mutex_ );
    const auto profile = profiles_.find( id );
    return profile == profiles_.end() ? nullptr
                                      : profile->second.revisions.rbegin()->second.definition;
}

std::vector<std::shared_ptr<const LogFormatDefinition>> LogFormatRegistry::list() const
{
    std::vector<std::shared_ptr<const LogFormatDefinition>> result;
    {
        QMutexLocker lock( &mutex_ );
        result.reserve( profiles_.size() );
        for ( const auto& entry : profiles_ )
            result.push_back( entry.second.revisions.rbegin()->second.definition );
    }
    std::stable_sort( result.begin(), result.end(), []( const auto& left, const auto& right ) {
        if ( left->name != right->name )
            return left->name < right->name;
        return left->id < right->id;
    } );
    return result;
}

} // namespace cilogg::logformat
