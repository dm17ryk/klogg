// Copyright (C) 2026 CILogg contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Private: the bounded hand-off of raw received bytes from the serial worker to one read-only
// terminal attachment of its session (UT02a). Built only with KLOGG_ENABLE_TERMINAL.
#include "terminalcontroller.h"

#include <QMetaType>
#include <deque>

namespace cilogg::terminalrx {
// The worker keeps at most this much for the attachment, including the delivery in flight.
constexpr qint64 MaxRetainedBytes = 8 * 1024 * 1024;
constexpr int MaxRetainedChunks = 256;
constexpr int MaxChunkBytes = terminal::TerminalController::MaxChunkBytes;

// Worker-thread state of one attachment. Bytes are admitted before the worker's legacy
// dataReceived publication, so a stalled terminal never grows an unbounded queue: when the bounds
// are reached the attachment overflows once and stops admitting; capture is unaffected.
class Admission final {
public:
    Admission( terminal::Epoch epoch, QString attachmentId );
    const terminal::Epoch& epoch() const
    {
        return epoch_;
    }
    const QString& attachmentId() const
    {
        return attachmentId_;
    }
    bool overflowed() const
    {
        return overflowed_;
    }
    qint64 retainedBytes() const
    {
        return pendingBytes_ + inFlightBytes_;
    }
    int retainedChunks() const
    {
        return int( pending_.size() ) + ( inFlightBytes_ ? 1 : 0 );
    }
    // Queues `bytes`. False when that would exceed a bound: the attachment is then overflowed,
    // its queued bytes are dropped and nothing more is admitted.
    bool admit( const QByteArray& bytes );
    // The next delivery when none is in flight; null otherwise.
    terminal::RxDeliveryPtr next();
    // The session finished the delivery `sequence`; the credit returns.
    bool acknowledge( quint64 sequence );

private:
    terminal::Epoch epoch_;
    QString attachmentId_;
    std::deque<QByteArray> pending_;
    qint64 pendingBytes_ = 0;
    qint64 inFlightBytes_ = 0;
    quint64 inFlightSequence_ = 0;
    quint64 nextSequence_ = 1;
    quint64 offset_ = 0;
    bool overflowed_ = false;
};
} // namespace cilogg::terminalrx

Q_DECLARE_METATYPE( terminal::RxDeliveryPtr )
