// Copyright (C) 2026 CILogg contributors
// SPDX-License-Identifier: GPL-3.0-or-later
// UT02a: raw RX for a read-only terminal attachment, admitted on the serial worker thread.
#include "serialcaptureworker.h"
#include "serialreadbridge.h"

#include <QLoggingCategory>
#include <QPointer>

Q_LOGGING_CATEGORY( serialTerminalRxLog, "cilogg.terminal.rx" )

namespace cilogg::terminalrx {
Admission::Admission( terminal::Epoch epoch, QString attachmentId )
    : epoch_( std::move( epoch ) )
    , attachmentId_( std::move( attachmentId ) )
{
}

bool Admission::admit( const QByteArray& bytes )
{
    if ( overflowed_ || bytes.isEmpty() )
        return !overflowed_;
    if ( bytes.size() > MaxRetainedBytes - retainedBytes() ) {
        overflowed_ = true;
    }
    else {
        // Top up the newest queued chunk first so tiny reads do not each hold an allocation.
        int at = 0;
        if ( !pending_.empty() ) {
            auto& back = pending_.back();
            const int room = std::min( MaxChunkBytes - int( back.size() ), int( bytes.size() ) );
            if ( room > 0 ) {
                back.append( bytes.constData(), room );
                // Appending may grow the buffer past the chunk bound; keep it exact.
                if ( back.capacity() > MaxChunkBytes )
                    back.squeeze();
                at = room;
            }
        }
        while ( at < bytes.size() && !overflowed_ ) {
            if ( retainedChunks() >= MaxRetainedChunks ) {
                overflowed_ = true;
                break;
            }
            const int size = std::min( MaxChunkBytes, int( bytes.size() ) - at );
            pending_.push_back( bytes.mid( at, size ) );
            at += size;
        }
        pendingBytes_ += at;
    }
    if ( overflowed_ ) {
        pending_.clear();
        pendingBytes_ = 0;
        qCDebug( serialTerminalRxLog,
                 "decision=overflow attachment=%s generation=%llu incoming=%lld offset=%llu",
                 qPrintable( attachmentId_ ), static_cast<unsigned long long>( epoch_.generation ),
                 static_cast<long long>( bytes.size() ),
                 static_cast<unsigned long long>( offset_ ) );
    }
    return !overflowed_;
}

terminal::RxDeliveryPtr Admission::next()
{
    if ( overflowed_ || inFlightBytes_ || pending_.empty() )
        return {};
    auto delivery = QSharedPointer<terminal::RxDelivery>::create();
    delivery->epoch = epoch_;
    delivery->attachmentId = attachmentId_;
    delivery->sequence = nextSequence_++;
    delivery->offset = offset_;
    delivery->bytes = std::move( pending_.front() );
    pending_.pop_front();
    // Topped-up chunks may have grown a larger buffer; hand over exact-size storage.
    delivery->bytes.squeeze();
    const auto size = delivery->bytes.size();
    pendingBytes_ -= size;
    inFlightBytes_ = size;
    inFlightSequence_ = delivery->sequence;
    offset_ += quint64( size );
    return delivery;
}

bool Admission::acknowledge( quint64 sequence )
{
    if ( !inFlightBytes_ || sequence != inFlightSequence_ )
        return false;
    inFlightBytes_ = 0;
    return true;
}
} // namespace cilogg::terminalrx

using cilogg::terminalrx::Admission;

namespace {
bool sameEpoch( const cilogg::communication::WriteEpoch& left, const terminal::Epoch& right )
{
    return left.generation == right.generation && left.endpointId == right.endpointId;
}
} // namespace

void SerialCaptureWorker::attachTerminalRx( const terminal::Epoch& epoch,
                                            const QString& attachmentId )
{
    if ( !writeContext_ || !sameEpoch( writeContext_->epoch, epoch )
         || !isCurrentEpoch( epoch.generation, false ) ) {
        qCDebug( serialTerminalRxLog, "decision=attach_rejected generation=%llu",
                 static_cast<unsigned long long>( epoch.generation ) );
        Q_EMIT terminalRxRefused( epoch.generation, attachmentId );
        return;
    }
    terminalRx_ = std::make_unique<Admission>( epoch, attachmentId );
    qCDebug( serialTerminalRxLog, "decision=attached attachment=%s generation=%llu",
             qPrintable( attachmentId ), static_cast<unsigned long long>( epoch.generation ) );
    // Bytes read after this point belong to the attachment: this is its start.
    Q_EMIT terminalRxAttached( epoch.generation, attachmentId );
}

void SerialCaptureWorker::acknowledgeTerminalRx( const terminal::Epoch& epoch,
                                                 const QString& attachmentId, quint64 sequence )
{
    if ( !terminalRx_ || terminalRx_->epoch() != epoch
         || terminalRx_->attachmentId() != attachmentId || !terminalRx_->acknowledge( sequence ) )
        return;
    deliverTerminalRx();
}

void SerialCaptureWorker::detachTerminalRx( const terminal::Epoch& epoch,
                                            const QString& attachmentId )
{
    if ( !terminalRx_ || terminalRx_->epoch() != epoch
         || terminalRx_->attachmentId() != attachmentId )
        return;
    terminalRx_.reset();
    qCDebug( serialTerminalRxLog, "decision=detached attachment=%s generation=%llu",
             qPrintable( attachmentId ), static_cast<unsigned long long>( epoch.generation ) );
}

void SerialCaptureWorker::publishTerminalRx( const QByteArray& data )
{
    if ( !terminalRx_ || terminalRx_->overflowed() )
        return;
    if ( !terminalRx_->admit( data ) ) {
        const auto generation = terminalRx_->epoch().generation;
        const auto attachmentId = terminalRx_->attachmentId();
        // One metadata-only notice; the overflowed admission stays until detached.
        Q_EMIT terminalRxOverflowed( generation, attachmentId );
        return;
    }
    deliverTerminalRx();
}

void SerialCaptureWorker::deliverTerminalRx()
{
    if ( !terminalRx_ )
        return;
    if ( auto delivery = terminalRx_->next() )
        Q_EMIT terminalRxDelivered( delivery );
}
