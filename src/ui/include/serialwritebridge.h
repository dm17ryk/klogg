// Copyright (C) 2026 CILogg contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "sharedwriter.h"
#include <QMetaType>
#include <QSharedPointer>
#include <atomic>
#include <chrono>

namespace cilogg::communication {
struct ActionWriteStamp {
    bool automaticResponse = false;
    quint64 actionsGeneration = 0;
    quint64 autoResponsesGeneration = 0;
};
struct StreamWritePolicySnapshot {
    quint64 connectionGeneration = 0;
    quint64 actionsGeneration = 0;
    quint64 autoResponsesGeneration = 0;
    bool connectionReady = false;
    bool actionsEnabled = false;
    bool autoResponsesEnabled = false;
    bool globalAutoResponsesEnabled = false;
};

// The session alone publishes. Readers see all revisions and flags together.
class StreamWritePolicyPublication final {
public:
    void publish( StreamWritePolicySnapshot snapshot )
    {
        std::atomic_store( &snapshot_,
                           std::make_shared<const StreamWritePolicySnapshot>( snapshot ) );
    }
    std::shared_ptr<const StreamWritePolicySnapshot> load() const
    {
        return std::atomic_load( &snapshot_ );
    }

private:
    std::shared_ptr<const StreamWritePolicySnapshot> snapshot_;
};

// The time base of write deadlines, in ns since the clock was made. The session computes a
// deadline from it on its thread and the driver checks the deadline against it on the worker
// thread, so both always read the same clock (#305). Production reads the steady clock; a test can
// substitute a fake time that both threads read.
class WriterClock final {
public:
    qint64 nowNs() const
    {
        if ( fake_ )
            return fake_->load( std::memory_order_acquire );
        return std::chrono::duration_cast<std::chrono::nanoseconds>(
                   std::chrono::steady_clock::now() - origin_ )
            .count();
    }
    // Tests only, before the session starts a worker: from then on the time is what `fake` holds.
    void useFake( std::shared_ptr<const std::atomic<qint64>> fake )
    {
        fake_ = std::move( fake );
    }

private:
    const std::chrono::steady_clock::time_point origin_ = std::chrono::steady_clock::now();
    std::shared_ptr<const std::atomic<qint64>> fake_;
};
struct SerialWriteContext {
    WriteEpoch epoch;
    std::shared_ptr<const WriterClock> clock;
    std::shared_ptr<StreamWritePolicyPublication> policy;
};
// Private, bounded transport data. Never expose/serialize an envelope in public automation.
struct SerialWriteEnvelope {
    WriteOffer offer;
    ActionWriteStamp stamp;
    qint64 deadlineNs;
    // UT03a typed terminal input: no Actions stamp applies and nothing is captured or published.
    bool manual = false;
};
enum class UnsubmittedReason { None, PolicyChanged, DeadlineExceeded, Closing };
struct BackendWriteSnapshot {
    WriteTicket ticket;
    quint64 deliverySequence = 0;
    std::optional<qint64> acceptance;
    quint64 written = 0;
    UnsubmittedReason unsubmitted = UnsubmittedReason::None;
    bool fault = false;
    bool retired = false;
};
using SerialWriteEnvelopePtr = QSharedPointer<const SerialWriteEnvelope>;
using BackendWriteSnapshotPtr = QSharedPointer<const BackendWriteSnapshot>;
} // namespace cilogg::communication

Q_DECLARE_METATYPE( cilogg::communication::SerialWriteEnvelopePtr )
Q_DECLARE_METATYPE( cilogg::communication::BackendWriteSnapshotPtr )
