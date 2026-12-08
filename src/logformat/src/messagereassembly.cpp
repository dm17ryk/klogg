// Copyright (C) 2026 CILogg contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "messagereassembly.h"

#include "log.h"

#include <algorithm>
#include <tuple>
#include <unordered_set>
#include <utility>

namespace cilogg::logformat {

bool MappedBytes::append( const QByteArray& bytes, const std::vector<ByteOrigin>& origins )
{
    if ( static_cast<size_t>( bytes.size() ) != origins.size() )
        return false;
    bytes_.append( bytes );
    origins_.insert( origins_.end(), origins.begin(), origins.end() );
    return true;
}

void MappedBytes::append( const MappedBytes& other )
{
    bytes_.append( other.bytes_ );
    origins_.insert( origins_.end(), other.origins_.begin(), other.origins_.end() );
}

MappedBytes MappedBytes::mid( int position, int count ) const
{
    position = std::max( 0, std::min( position, size() ) );
    count = std::max( 0, std::min( count, size() - position ) );
    MappedBytes part;
    part.bytes_ = bytes_.mid( position, count );
    part.origins_.assign( origins_.begin() + position, origins_.begin() + position + count );
    return part;
}

void MappedBytes::removeFront( int count )
{
    count = std::max( 0, std::min( count, size() ) );
    bytes_.remove( 0, count );
    origins_.erase( origins_.begin(), origins_.begin() + count );
}

MappedBytes MappedBytes::takeFront( int count )
{
    auto front = mid( 0, count );
    removeFront( front.size() );
    return front;
}

void MappedBytes::clear()
{
    bytes_.clear();
    origins_.clear();
}

std::vector<quint64> MappedBytes::lines() const
{
    std::vector<quint64> lines;
    std::unordered_set<quint64> seen;
    for ( const auto& origin : origins_ ) {
        if ( seen.insert( origin.line ).second )
            lines.push_back( origin.line );
    }
    return lines;
}

bool FlowKey::operator<( const FlowKey& other ) const
{
    const auto mine = static_cast<int>( direction );
    const auto theirs = static_cast<int>( other.direction );
    return std::tie( sourceId, generation, endpoint, mine, profileRevision )
           < std::tie( other.sourceId, other.generation, other.endpoint, theirs,
                       other.profileRevision );
}

bool FlowKey::operator==( const FlowKey& other ) const
{
    return sourceId == other.sourceId && generation == other.generation
           && endpoint == other.endpoint && direction == other.direction
           && profileRevision == other.profileRevision;
}

QString invalidReassemblyLimit( const ReassemblyLimits& limits )
{
    if ( limits.maxFlows < 1 || limits.maxFlows > ReassemblyLimits::MaxFlowsCeiling )
        return QStringLiteral( "maxFlows" );
    if ( limits.maxMessageBytes < 1 || limits.maxMessageBytes > ReassemblyLimits::MaxBytesCeiling )
        return QStringLiteral( "maxMessageBytes" );
    // A flow holds at least one whole message before framing it.
    if ( limits.maxPendingBytesPerFlow < limits.maxMessageBytes
         || limits.maxPendingBytesPerFlow > ReassemblyLimits::MaxBytesCeiling )
        return QStringLiteral( "maxPendingBytesPerFlow" );
    if ( limits.maxPendingBytesTotal < limits.maxPendingBytesPerFlow
         || limits.maxPendingBytesTotal > ReassemblyLimits::MaxBytesCeiling )
        return QStringLiteral( "maxPendingBytesTotal" );
    if ( limits.maxMessagesPerFeed < 1 )
        return QStringLiteral( "maxMessagesPerFeed" );
    return {};
}

QString messageStatusName( MessageStatus status )
{
    switch ( status ) {
    case MessageStatus::Complete:
        return QStringLiteral( "complete" );
    case MessageStatus::Incomplete:
        return QStringLiteral( "incomplete" );
    case MessageStatus::Unframed:
        return QStringLiteral( "unframed" );
    case MessageStatus::Limited:
        return QStringLiteral( "limited" );
    }
    return {};
}

MessageReassembler::MessageReassembler( std::shared_ptr<const MessageFramer> framer,
                                        ReassemblyLimits limits )
    : framer_( std::move( framer ) )
    , limits_( limits )
{
    Q_ASSERT( framer_ );
    Q_ASSERT( invalidReassemblyLimit( limits_ ).isEmpty() );
}

void MessageReassembler::publish( const FlowKey& key, MessageStatus status, const QString& reason,
                                  MappedBytes content, qint64 missing,
                                  std::vector<AssembledMessage>& out )
{
    LOG_DEBUG << "Message assembly flow=" << key.endpoint << " direction="
              << fragmentDirectionName( key.direction ) << " status="
              << messageStatusName( status ) << " reason=" << reason
              << " bytes=" << content.size();
    AssembledMessage message;
    message.flow = key;
    message.status = status;
    message.reason = reason;
    message.content = std::move( content );
    message.missingBytes = status == MessageStatus::Incomplete ? missing : -1;
    out.push_back( std::move( message ) );
}

MessageReassembler::Flows::iterator MessageReassembler::erase( Flows::iterator flow )
{
    pendingBytes_ -= flow->second.pending.size();
    return flows_.erase( flow );
}

int MessageReassembler::frame( Flows::iterator flow, int budget,
                               std::vector<AssembledMessage>& out )
{
    auto& pending = flow->second.pending;
    const auto& key = flow->first;
    // Frames are copied out from a consumed offset and the pending bytes are compacted once at the
    // end, so a record holding many frames costs linear, not quadratic, work.
    int consumed = 0;
    const auto left = [ & ] { return pending.size() - consumed; };
    const auto take = [ & ]( int count ) {
        auto part = pending.mid( consumed, count );
        consumed += part.size();
        pendingBytes_ -= part.size();
        flow->second.missingBytes = -1;
        return part;
    };
    int emitted = 0;
    while ( left() > 0 && ( budget < 0 || emitted < budget ) ) {
        const auto view
            = QByteArray::fromRawData( pending.bytes().constData() + consumed, left() );
        const auto verdict = framer_->frame( view );
        switch ( verdict.kind ) {
        case FrameVerdict::Kind::Complete:
            if ( verdict.bytes < 1 || verdict.bytes > left() ) {
                publish( key, MessageStatus::Unframed, QStringLiteral( "framer_error" ),
                         take( left() ), -1, out );
            }
            else if ( verdict.bytes > limits_.maxMessageBytes ) {
                publish( key, MessageStatus::Limited, QStringLiteral( "message_limit" ),
                         take( static_cast<int>( verdict.bytes ) ), -1, out );
            }
            else {
                publish( key, MessageStatus::Complete, {}, take( static_cast<int>( verdict.bytes ) ),
                         -1, out );
            }
            ++emitted;
            break;
        case FrameVerdict::Kind::NeedMore:
            if ( verdict.bytes < 0 ) {
                publish( key, MessageStatus::Unframed, QStringLiteral( "framer_error" ),
                         take( left() ), -1, out );
                ++emitted;
                break;
            }
            if ( left() + verdict.bytes > limits_.maxMessageBytes ) {
                publish( key, MessageStatus::Limited, QStringLiteral( "message_limit" ),
                         take( left() ), -1, out );
                ++emitted;
                break;
            }
            flow->second.missingBytes = verdict.bytes;
            pending.removeFront( consumed );
            return emitted;
        case FrameVerdict::Kind::NotFrame:
            publish( key, MessageStatus::Unframed, QStringLiteral( "not_a_frame" ),
                     take( left() ), -1, out );
            ++emitted;
            break;
        }
    }
    pending.removeFront( consumed );
    return emitted;
}

bool MessageReassembler::admitGeneration( const ExtractedFragment& fragment, FeedResult& result )
{
    auto latest = latestGeneration_.find( fragment.sourceId );
    if ( latest != latestGeneration_.end() && fragment.generation < latest->second ) {
        result.reason = QStringLiteral( "stale_generation" );
        return false;
    }
    if ( latest != latestGeneration_.end() && fragment.generation == latest->second )
        return true;
    latestGeneration_[ fragment.sourceId ] = fragment.generation;
    // A rewritten source starts over: its older generations' flows can never continue.
    for ( auto flow = flows_.begin(); flow != flows_.end(); ) {
        if ( flow->first.sourceId != fragment.sourceId
             || flow->first.generation >= fragment.generation ) {
            ++flow;
            continue;
        }
        auto next = std::next( flow );
        end( flow, QStringLiteral( "source_rewritten" ), result.messages );
        flow = next;
    }
    return true;
}

void MessageReassembler::end( Flows::iterator flow, const QString& reason,
                              std::vector<AssembledMessage>& out )
{
    frame( flow, -1, out );
    if ( !flow->second.pending.isEmpty() ) {
        const auto missing = flow->second.missingBytes;
        auto rest = flow->second.pending;
        publish( flow->first, MessageStatus::Incomplete, reason, std::move( rest ), missing, out );
    }
    erase( flow );
}

FeedResult MessageReassembler::feed( const ExtractedFragment& fragment, const QString& endpoint )
{
    FeedResult result;
    const FlowKey key{ fragment.sourceId, fragment.generation, endpoint, fragment.direction,
                       fragment.profileRevision };
    // A provisional record can still change, so nothing it says (not even that it is unreadable)
    // may touch a flow.
    if ( fragment.provisional ) {
        result.reason = QStringLiteral( "provisional_record" );
        return result;
    }
    if ( !admitGeneration( fragment, result ) )
        return result;
    switch ( fragment.status ) {
    case FragmentStatus::Excluded:
        result.accepted = true;
        result.reason = QStringLiteral( "excluded" );
        return result;
    case FragmentStatus::NoEnvelope:
        result.reason = QStringLiteral( "not_in_stream" );
        return result;
    case FragmentStatus::Malformed:
    case FragmentStatus::TooLong: {
        result.reason = QStringLiteral( "unreadable_record" );
        const auto flow = flows_.find( key );
        if ( flow != flows_.end() )
            end( flow, result.reason, result.messages );
        return result;
    }
    case FragmentStatus::Payload:
        break;
    }
    if ( fragment.bytes.isEmpty() ) {
        result.accepted = true;
        return result;
    }
    auto flow = flows_.find( key );
    if ( flow == flows_.end() ) {
        if ( static_cast<int>( flows_.size() ) >= limits_.maxFlows ) {
            result.reason = QStringLiteral( "flow_limit" );
            return result;
        }
        flow = flows_.emplace( key, Flow{} ).first;
    }
    flow->second.pending.append( fragment.bytes, fragment.origins );
    pendingBytes_ += fragment.bytes.size();
    result.accepted = true;

    const int framed = frame( flow, limits_.maxMessagesPerFeed, result.messages );
    auto& pending = flow->second.pending;
    if ( pending.size() > limits_.maxPendingBytesPerFlow
         || pendingBytes_ > limits_.maxPendingBytesTotal ) {
        const auto reason = pending.size() > limits_.maxPendingBytesPerFlow
                                ? QStringLiteral( "pending_limit" )
                                : QStringLiteral( "total_pending_limit" );
        auto cut = pending;
        publish( key, MessageStatus::Limited, reason, std::move( cut ), -1, result.messages );
        erase( flow );
        return result;
    }
    if ( pending.isEmpty() )
        erase( flow );
    else if ( framed >= limits_.maxMessagesPerFeed )
        result.reason = QStringLiteral( "message_count_limit" );
    return result;
}

std::vector<AssembledMessage> MessageReassembler::interrupt( const FlowKey& flow,
                                                             const QString& reason )
{
    std::vector<AssembledMessage> messages;
    const auto found = flows_.find( flow );
    if ( found != flows_.end() )
        end( found, reason, messages );
    return messages;
}

std::vector<AssembledMessage> MessageReassembler::finish( const QString& reason )
{
    std::vector<AssembledMessage> messages;
    while ( !flows_.empty() )
        end( flows_.begin(), reason, messages );
    return messages;
}

} // namespace cilogg::logformat
