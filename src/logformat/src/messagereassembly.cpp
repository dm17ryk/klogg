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

int MessageReassembler::frame( const FlowKey& key, Flow& flow, int budget,
                               std::vector<AssembledMessage>& out )
{
    auto& pending = flow.pending;
    // Frames are copied out from a consumed offset and the pending bytes are compacted once at the
    // end, so a record holding many frames costs linear, not quadratic, work.
    int consumed = 0;
    const auto left = [ & ] { return pending.size() - consumed; };
    const auto take = [ & ]( int count ) {
        auto part = pending.mid( consumed, count );
        consumed += part.size();
        pendingBytes_ -= part.size();
        flow.missingBytes = -1;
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
            flow.missingBytes = verdict.bytes;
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

bool MessageReassembler::drainClosing( int& budget, std::vector<AssembledMessage>& out )
{
    while ( !closing_.empty() ) {
        auto& closing = closing_.front();
        const int framed = frame( closing.key, closing.flow, budget, out );
        if ( budget >= 0 ) {
            budget -= framed;
            // Out of budget with bytes left: the framer was not asked about them yet.
            if ( budget == 0 && !closing.flow.pending.isEmpty() )
                return false;
        }
        if ( !closing.flow.pending.isEmpty() ) {
            // The framer stopped inside the budget (it needs more bytes), so one message is left
            // for the incomplete rest; it counts against the budget like any other.
            pendingBytes_ -= closing.flow.pending.size();
            publish( closing.key, MessageStatus::Incomplete, closing.reason,
                     std::move( closing.flow.pending ), closing.flow.missingBytes, out );
            if ( budget > 0 )
                --budget;
        }
        closing_.pop_front();
    }
    return true;
}

bool MessageReassembler::end( Flows::iterator flow, const QString& reason, int& budget,
                              std::vector<AssembledMessage>& out )
{
    // The flow can never continue; its whole frames still come out, oldest closing flow first and
    // within the caller's budget, before the rest ends incomplete.
    closing_.push_back( Closing{ flow->first, std::move( flow->second ), reason } );
    flows_.erase( flow );
    return drainClosing( budget, out );
}

bool MessageReassembler::admitGeneration( const ExtractedFragment& fragment, int& budget,
                                          FeedResult& result )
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
        end( flow, QStringLiteral( "source_rewritten" ), budget, result.messages );
        flow = next;
    }
    return true;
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
    // One budget covers all framing this call does: frames left over from flows that ended in
    // earlier calls, flows this fragment ends, and the fragment's own flow.
    int budget = limits_.maxMessagesPerFeed;
    const auto finishResult = [ & ]() -> FeedResult {
        result.deferred = !closing_.empty() || result.deferred;
        if ( result.accepted && result.reason.isEmpty() && result.deferred )
            result.reason = QStringLiteral( "message_count_limit" );
        return std::move( result );
    };
    drainClosing( budget, result.messages );
    if ( !admitGeneration( fragment, budget, result ) )
        return finishResult();
    switch ( fragment.status ) {
    case FragmentStatus::Excluded:
        result.accepted = true;
        result.reason = QStringLiteral( "excluded" );
        return finishResult();
    case FragmentStatus::NoEnvelope:
        result.reason = QStringLiteral( "not_in_stream" );
        return finishResult();
    case FragmentStatus::Malformed:
    case FragmentStatus::TooLong: {
        result.reason = QStringLiteral( "unreadable_record" );
        const auto flow = flows_.find( key );
        if ( flow != flows_.end() )
            end( flow, result.reason, budget, result.messages );
        return finishResult();
    }
    case FragmentStatus::Payload:
        break;
    }
    if ( fragment.bytes.isEmpty() ) {
        result.accepted = true;
        return finishResult();
    }
    auto flow = flows_.find( key );
    if ( flow == flows_.end() ) {
        if ( flowCount() >= limits_.maxFlows ) {
            result.reason = QStringLiteral( "flow_limit" );
            return finishResult();
        }
        flow = flows_.emplace( key, Flow{} ).first;
    }
    flow->second.pending.append( fragment.bytes, fragment.origins );
    pendingBytes_ += fragment.bytes.size();
    result.accepted = true;

    // While older flows still have frames to close, this flow waits: its frames come after theirs.
    const int framed = closing_.empty() ? frame( key, flow->second, budget, result.messages ) : 0;
    auto& pending = flow->second.pending;
    if ( pending.size() > limits_.maxPendingBytesPerFlow
         || pendingBytes_ > limits_.maxPendingBytesTotal ) {
        const auto reason = pending.size() > limits_.maxPendingBytesPerFlow
                                ? QStringLiteral( "pending_limit" )
                                : QStringLiteral( "total_pending_limit" );
        auto cut = pending;
        publish( key, MessageStatus::Limited, reason, std::move( cut ), -1, result.messages );
        erase( flow );
        return finishResult();
    }
    if ( pending.isEmpty() )
        erase( flow );
    else if ( !closing_.empty() || framed >= budget )
        result.deferred = true;
    return finishResult();
}

std::vector<AssembledMessage> MessageReassembler::interrupt( const FlowKey& flow,
                                                             const QString& reason )
{
    std::vector<AssembledMessage> messages;
    int unlimited = -1;
    // Older closing flows come out first, so the messages keep their order.
    drainClosing( unlimited, messages );
    const auto found = flows_.find( flow );
    if ( found != flows_.end() )
        end( found, reason, unlimited, messages );
    return messages;
}

std::vector<AssembledMessage> MessageReassembler::finish( const QString& reason )
{
    std::vector<AssembledMessage> messages;
    int unlimited = -1;
    drainClosing( unlimited, messages );
    while ( !flows_.empty() )
        end( flows_.begin(), reason, unlimited, messages );
    return messages;
}

} // namespace cilogg::logformat
