// Copyright (C) 2026 CILogg contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "terminalemulator.h"

#include <QSharedPointer>
#include <QString>
#include <optional>
#include <thread>

namespace terminal {

// Identity of one connection of an endpoint. The session converts its write epoch to this so the
// model library stays free of transport types; the fields mean the same thing.
struct Epoch {
    QString endpointId;
    quint64 generation = 0;
};
inline bool operator==( const Epoch& left, const Epoch& right )
{
    return left.generation == right.generation && left.endpointId == right.endpointId;
}
inline bool operator!=( const Epoch& left, const Epoch& right )
{
    return !( left == right );
}

enum class Lifecycle { Detached, Attaching, Attached, Historical, Failed };
QString lifecycleName( Lifecycle lifecycle );

// One chunk of raw received bytes for one attachment. Offsets count bytes since the attachment
// started; they are not positions in the capture file or canonical event references.
struct RxDelivery {
    Epoch epoch;
    QString attachmentId;
    quint64 sequence = 0;
    quint64 offset = 0;
    QByteArray bytes;
};
using RxDeliveryPtr = QSharedPointer<const RxDelivery>;

struct AttachmentState {
    Epoch epoch;
    QString attachmentId;
    quint64 revision = 0;
    Size size;
    Lifecycle lifecycle = Lifecycle::Detached;
    // True while every byte admitted since the attachment started is on the screen model and no
    // loss was reported. False after a resource limit, a reported reader loss, or a close that
    // dropped admitted bytes not yet consumed.
    bool complete = true;
    QString reason;
    quint64 admittedBytes = 0;
    quint64 consumedBytes = 0;
    quint64 retainedBytes = 0;
    int retainedChunks = 0;
    quint64 suppressedReplyBytes = 0;
};

struct Advance {
    Result result;
    // Set once a delivery is fully consumed (or the projection failed while consuming it);
    // the owner then returns the delivery credit to the reader.
    std::optional<quint64> acknowledgedSequence;
    bool needsContinuation = false;
    quint64 discardedReplyBytes = 0;
};

// Owns the screen model of one read-only attachment. It does no I/O: it never opens a device,
// sends bytes, or touches a capture file. Every mutation must happen on the creating thread.
// Replies that the model generates (for example cursor position reports) are discarded and
// counted; inspection never answers a device.
class TerminalController final {
public:
    static constexpr int MaxChunkBytes = 65536;
    static constexpr int MaxReasonLength = 64;

    TerminalController( Epoch epoch, QString attachmentId, Size size = {} );
    TerminalController( const TerminalController& ) = delete;
    TerminalController& operator=( const TerminalController& ) = delete;

    // The reader acknowledged the attachment: bytes from now on are delivered.
    Result markAttached( const Epoch& epoch );
    // Takes one delivery. At most one delivery is held at a time; a rejected delivery is not
    // retained and consumes nothing.
    Result accept( RxDeliveryPtr delivery );
    // Feeds at most one model quantum of the held delivery.
    Advance advance();
    // The connection of `epoch` ended: the screen freezes as history.
    void close( const Epoch& epoch );
    // Marks the projection incomplete (for example when the reader dropped bytes) and freezes it.
    void fail( const QString& reason );
    Result resize( Size size );
    // UT03a: input encoding through the screen's model (it knows the device's keypad and
    // bracketed-paste modes). Encoding sends nothing.
    EncodedInput encodeKey( Key key, bool shift, bool control, bool alt );
    EncodedInput encodePaste( const QString& text );

    AttachmentState state() const;
    Snapshot snapshot( int firstCell, int count, quint64 expectedRevision ) const;

private:
    bool onOwner() const;
    static int boundedReasonLength( const QString& reason );
    Result reject( Status status, const char* reason ) const;
    void freeze( Lifecycle lifecycle, const QString& reason );

    const std::thread::id owner_ = std::this_thread::get_id();
    TerminalEmulator model_;
    AttachmentState state_;
    RxDeliveryPtr inFlight_;
    int inFlightPosition_ = 0;
    quint64 nextSequence_ = 1;
    // A delivery dropped by close()/fail() still owes its credit; advance() returns it once.
    std::optional<quint64> droppedSequence_;
};
} // namespace terminal
