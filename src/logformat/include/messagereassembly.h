// Copyright (C) 2026 CILogg contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// MD02a: bounded per-flow message assembly with an exact source map (issue #61).
//
// Fragments (logrecordextractor.h) are routed to flows by source generation, endpoint, direction
// and profile revision; fragments of different flows never mix. A framer decides where messages
// end. It answers like a Wireshark dissector's desegmentation: a complete frame of N bytes, N more
// bytes needed, or not a frame. The protocol knowledge stays with the framer; this code owns the
// flow state, the limits and the provenance, and never invents a byte, a flow or completeness.

#include "logrecordextractor.h"

#include <QByteArray>
#include <QString>
#include <QUuid>

#include <deque>
#include <map>
#include <memory>
#include <vector>

namespace cilogg::logformat {

// Bytes and the origin of each one.
class MappedBytes {
  public:
    const QByteArray& bytes() const
    {
        return bytes_;
    }
    const std::vector<ByteOrigin>& origins() const
    {
        return origins_;
    }
    int size() const
    {
        return static_cast<int>( bytes_.size() );
    }
    bool isEmpty() const
    {
        return bytes_.isEmpty();
    }

    // `origins` has one entry per byte of `bytes`; a mismatched pair is refused (false).
    bool append( const QByteArray& bytes, const std::vector<ByteOrigin>& origins );
    void append( const MappedBytes& other );
    // A copy of `count` bytes from `position`, both clamped to the bytes there are.
    MappedBytes mid( int position, int count ) const;
    // Removes the first `count` bytes (at most size()).
    void removeFront( int count );
    // Removes the first `count` bytes (at most size()) and returns them.
    MappedBytes takeFront( int count );
    void clear();

    // The distinct physical lines the bytes came from, in the order of their first byte.
    std::vector<quint64> lines() const;

  private:
    QByteArray bytes_;
    std::vector<ByteOrigin> origins_;
};

struct FlowKey {
    QUuid sourceId;
    quint64 generation = 0;
    // The device or channel identity the caller gives. Empty when the device is unidentified: such
    // fragments share one flow per source and direction, and their messages say so.
    QString endpoint;
    FragmentDirection direction = FragmentDirection::Unknown;
    quint64 profileRevision = 0;

    bool operator<( const FlowKey& other ) const;
    bool operator==( const FlowKey& other ) const;
};

struct FrameVerdict {
    enum class Kind {
        Complete, // the first `bytes` bytes are one frame
        NeedMore, // the frame needs at least `bytes` more bytes (0: an unknown number)
        NotFrame, // the bytes do not start a frame
    };
    Kind kind = Kind::NotFrame;
    qint64 bytes = 0;

    static FrameVerdict complete( qint64 length )
    {
        return { Kind::Complete, length };
    }
    static FrameVerdict needMore( qint64 missing )
    {
        return { Kind::NeedMore, missing };
    }
    static FrameVerdict notFrame()
    {
        return { Kind::NotFrame, 0 };
    }
};

class MessageFramer {
  public:
    virtual ~MessageFramer() = default;
    // Judges the start of a flow's pending bytes (never empty).
    virtual FrameVerdict frame( const QByteArray& pending ) const = 0;
};

struct ReassemblyLimits {
    static constexpr int MaxFlowsCeiling = 4096;
    static constexpr int MaxBytesCeiling = 64 * 1024 * 1024;

    int maxFlows = 64;
    int maxMessageBytes = 256 * 1024;
    int maxPendingBytesPerFlow = 1024 * 1024;
    int maxPendingBytesTotal = 8 * 1024 * 1024;
    int maxMessagesPerFeed = 1024;
};
// Empty when valid; otherwise the first invalid limit's name.
QString invalidReassemblyLimit( const ReassemblyLimits& limits );

enum class MessageStatus {
    Complete,   // the framer accepted it as one whole frame
    Incomplete, // the flow ended (a gap, an unreadable record, a rewrite, the end) before the frame
    Unframed,   // the framer said the bytes do not start a frame, or answered impossibly
    Limited,    // a limit cut the frame off; its bytes are not all there
};
QString messageStatusName( MessageStatus status );

struct AssembledMessage {
    FlowKey flow;
    MessageStatus status = MessageStatus::Incomplete;
    // Complete: empty. Incomplete: the interruption's reason. Unframed: not_a_frame or
    // framer_error. Limited: message_limit, pending_limit or total_pending_limit.
    QString reason;
    MappedBytes content;
    // Incomplete: the bytes the framer last said were missing (0: an unknown number); -1 when it
    // never said.
    qint64 missingBytes = -1;
};

struct FeedResult {
    // Whether the fragment was taken into its flow (an excluded fragment is accepted and changes
    // nothing). A refused fragment's bytes are in no message.
    bool accepted = false;
    // Why it was refused (provisional_record, not_in_stream, unreadable_record, stale_generation,
    // unmapped_bytes: a payload whose origins do not match its bytes one to one, flow_limit, or
    // message_count_limit: the budget was spent and the fragment could push a pending limit over,
    // so it must be fed again), or, when accepted, excluded or message_count_limit (more frames
    // wait for a later feed). Provisional, stale and unmapped fragments change nothing and publish
    // nothing.
    QString reason;
    // Whether the per-feed message budget ran out with frames still to publish, accepted or not.
    // An ended flow's frames come out first on any later feed(); an open flow's on its next
    // fragment; interrupt() and finish() publish them all. The order of messages never changes.
    bool deferred = false;
    std::vector<AssembledMessage> messages;
};

class MessageReassembler {
  public:
    // The limits must be valid (invalidReassemblyLimit()); the framer must not be null.
    MessageReassembler( std::shared_ptr<const MessageFramer> framer, ReassemblyLimits limits );

    // Feeds one fragment for the device or channel `endpoint` (empty when unidentified). It
    // publishes at most maxMessagesPerFeed messages in all: the frames and incomplete rests of
    // flows it ends, its own flow's frames, and a pending-limit cut; the rest is deferred
    // (FeedResult::deferred), oldest flow first.
    // A provisional record is refused: feed it again once it is complete. An unreadable record
    // (malformed, too long) is refused and interrupts its flow, which is now missing its bytes.
    // A fragment of a newer source generation, whatever its status, ends the flows of every older
    // generation of the same source (source_rewritten); one older than the newest generation seen
    // for its source is refused (stale_generation), even after that generation's flows are gone.
    FeedResult feed( const ExtractedFragment& fragment, const QString& endpoint = {} );

    // A gap in `flow` (missing records, a cancelled range): its whole frames are emitted, the rest
    // ends incomplete with `reason`. Deferred frames of flows already ended come out first. These
    // explicit calls drain without the per-feed budget.
    std::vector<AssembledMessage> interrupt( const FlowKey& flow, const QString& reason );
    // Ends every flow, as interrupt() does.
    std::vector<AssembledMessage> finish( const QString& reason = QStringLiteral( "end_of_input" ) );

    // Open flows, including ended flows whose frames are deferred.
    int flowCount() const
    {
        return static_cast<int>( flows_.size() + closing_.size() );
    }
    qint64 pendingBytes() const
    {
        return pendingBytes_;
    }

  private:
    struct Flow {
        MappedBytes pending;
        qint64 missingBytes = -1;
    };
    using Flows = std::map<FlowKey, Flow>;
    // A flow that can never continue, whose frames the budget has not let out yet.
    struct Closing {
        FlowKey key;
        Flow flow;
        QString reason;
    };

    // Frames the flow's pending bytes into at most `budget` messages (negative: no limit) and
    // returns how many it published.
    int frame( const FlowKey& key, Flow& flow, int budget, std::vector<AssembledMessage>& out );
    // Publishes the closing flows' frames, oldest flow first, and each one's rest as incomplete,
    // spending `budget` (negative: no limit). False when the budget ran out first.
    bool drainClosing( int& budget, std::vector<AssembledMessage>& out );
    // Ends `flow` with `reason`: it joins the closing flows, which drain within `budget`.
    bool end( Flows::iterator flow, const QString& reason, int& budget,
              std::vector<AssembledMessage>& out );
    // Whether the fragment is older than the newest generation seen for its source.
    bool isStale( const ExtractedFragment& fragment ) const;
    // Records a newer generation and ends its source's older flows within `budget`.
    void admitGeneration( const ExtractedFragment& fragment, int& budget, FeedResult& result );
    static void publish( const FlowKey& key, MessageStatus status, const QString& reason,
                         MappedBytes content, qint64 missing, std::vector<AssembledMessage>& out );
    Flows::iterator erase( Flows::iterator flow );

    std::shared_ptr<const MessageFramer> framer_;
    ReassemblyLimits limits_;
    Flows flows_;
    std::deque<Closing> closing_;
    // The newest generation seen per source; one entry per source the caller feeds.
    std::map<QUuid, quint64> latestGeneration_;
    qint64 pendingBytes_ = 0;
};

} // namespace cilogg::logformat
