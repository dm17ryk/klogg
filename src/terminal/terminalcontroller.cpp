// Copyright (C) 2026 CILogg contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "terminalcontroller.h"

#include <QLoggingCategory>
#include <algorithm>
#include <limits>

Q_LOGGING_CATEGORY( terminalControllerLog, "cilogg.terminal.controller", QtWarningMsg )

namespace terminal {
QString lifecycleName( Lifecycle lifecycle )
{
    switch ( lifecycle ) {
    case Lifecycle::Detached:
        return QStringLiteral( "detached" );
    case Lifecycle::Attaching:
        return QStringLiteral( "attaching" );
    case Lifecycle::Attached:
        return QStringLiteral( "attached" );
    case Lifecycle::Historical:
        return QStringLiteral( "historical" );
    case Lifecycle::Failed:
        return QStringLiteral( "failed" );
    }
    return QStringLiteral( "detached" );
}

TerminalController::TerminalController( Epoch epoch, QString attachmentId, Size size )
    : model_( size )
{
    state_.epoch = std::move( epoch );
    state_.attachmentId = std::move( attachmentId );
    state_.lifecycle = Lifecycle::Attaching;
    // An invalid initial size leaves the model unusable; report it instead of pretending.
    const auto probe = model_.snapshot( 0, 1, 0 );
    if ( probe.result.status != Status::Ok ) {
        // No model screen exists: report no size rather than a size the model never had.
        state_.size = { 0, 0 };
        freeze( Lifecycle::Failed, probe.result.reason );
    }
    else {
        state_.size = probe.size;
        state_.revision = probe.revision;
    }
}

int TerminalController::boundedReasonLength( const QString& reason )
{
    int length = std::min( int( reason.size() ), MaxReasonLength );
    // Never cut a surrogate pair in half.
    if ( length > 0 && length < reason.size() && reason.at( length - 1 ).isHighSurrogate() )
        --length;
    return length;
}

bool TerminalController::onOwner() const
{
    return owner_ == std::this_thread::get_id();
}

Result TerminalController::reject( Status status, const char* reason ) const
{
    qCDebug( terminalControllerLog, "decision=rejected attachment=%s generation=%llu reason=%s",
             qPrintable( state_.attachmentId ),
             static_cast<unsigned long long>( state_.epoch.generation ), reason );
    return { status, 0, QString::fromLatin1( reason ) };
}

void TerminalController::freeze( Lifecycle lifecycle, const QString& reason )
{
    state_.lifecycle = lifecycle;
    if ( lifecycle == Lifecycle::Failed ) {
        state_.complete = false;
        state_.reason = reason;
    }
    if ( inFlight_ )
        droppedSequence_ = inFlight_->sequence;
    inFlight_.reset();
    inFlightPosition_ = 0;
    state_.retainedBytes = 0;
    state_.retainedChunks = 0;
    qCDebug( terminalControllerLog,
             "decision=frozen attachment=%s generation=%llu lifecycle=%s "
             "reason=%s admitted=%llu consumed=%llu",
             qPrintable( state_.attachmentId ),
             static_cast<unsigned long long>( state_.epoch.generation ),
             qPrintable( lifecycleName( lifecycle ) ), qPrintable( reason ),
             static_cast<unsigned long long>( state_.admittedBytes ),
             static_cast<unsigned long long>( state_.consumedBytes ) );
}

Result TerminalController::markAttached( const Epoch& epoch )
{
    if ( !onOwner() )
        return reject( Status::WrongThread, "owner_thread_required" );
    if ( epoch != state_.epoch )
        return reject( Status::StaleGeneration, "stale_generation" );
    if ( state_.lifecycle == Lifecycle::Attached )
        return {};
    if ( state_.lifecycle != Lifecycle::Attaching )
        return reject( Status::InvalidRequest, "not_attaching" );
    state_.lifecycle = Lifecycle::Attached;
    return {};
}

Result TerminalController::accept( RxDeliveryPtr delivery )
{
    if ( !onOwner() )
        return reject( Status::WrongThread, "owner_thread_required" );
    if ( !delivery )
        return reject( Status::InvalidRequest, "invalid_request" );
    if ( delivery->epoch != state_.epoch || delivery->attachmentId != state_.attachmentId )
        return reject( Status::StaleGeneration, "stale_generation" );
    switch ( state_.lifecycle ) {
    case Lifecycle::Attached:
        break;
    case Lifecycle::Failed:
        return reject( Status::ResourceLimit, "resource_limit" );
    case Lifecycle::Historical:
        return reject( Status::StaleGeneration, "connection_closed" );
    default:
        return reject( Status::InvalidRequest, "not_attached" );
    }
    if ( inFlight_ )
        return reject( Status::InvalidRequest, "credit_in_use" );
    if ( delivery->bytes.isEmpty() )
        return reject( Status::InvalidRequest, "empty_chunk" );
    if ( delivery->bytes.size() > MaxChunkBytes )
        return reject( Status::InvalidRequest, "chunk_limit" );
    if ( delivery->sequence != nextSequence_ )
        return reject( Status::InvalidRequest, "sequence_gap" );
    if ( delivery->offset != state_.admittedBytes )
        return reject( Status::InvalidRequest, "offset_gap" );
    const auto size = quint64( delivery->bytes.size() );
    if ( state_.admittedBytes > std::numeric_limits<quint64>::max() - size ) {
        freeze( Lifecycle::Failed, QStringLiteral( "resource_limit" ) );
        return reject( Status::ResourceLimit, "counter_limit" );
    }
    // Retain only owned, exact-size storage (at most 64 KiB): never a producer's larger buffer,
    // and never memory borrowed through QByteArray::fromRawData that the producer may release.
    // The copy takes the controller's own identity strings, so no producer string (possibly with
    // a large reserved buffer) is kept either.
    {
        auto owned = QSharedPointer<RxDelivery>::create();
        owned->epoch = state_.epoch;
        owned->attachmentId = state_.attachmentId;
        owned->sequence = delivery->sequence;
        owned->offset = delivery->offset;
        owned->bytes = QByteArray( delivery->bytes.constData(), delivery->bytes.size() );
        delivery = owned;
    }
    inFlight_ = std::move( delivery );
    inFlightPosition_ = 0;
    ++nextSequence_;
    state_.admittedBytes += size;
    state_.retainedBytes = size;
    state_.retainedChunks = 1;
    return {};
}

Advance TerminalController::advance()
{
    Advance step;
    if ( !onOwner() ) {
        step.result = reject( Status::WrongThread, "owner_thread_required" );
        return step;
    }
    if ( !inFlight_ ) {
        // Return the credit of a delivery that close()/fail() dropped, exactly once.
        step.acknowledgedSequence = droppedSequence_;
        droppedSequence_.reset();
        return step;
    }
    const auto& bytes = inFlight_->bytes;
    const auto remaining = QByteArray::fromRawData( bytes.constData() + inFlightPosition_,
                                                    bytes.size() - inFlightPosition_ );
    const auto fed = model_.feed( remaining );
    inFlightPosition_ += fed.consumedBytes;
    state_.consumedBytes += quint64( fed.consumedBytes );
    // Inspection never answers the device: discard and count what the model would reply.
    step.discardedReplyBytes = quint64( model_.takeReplies().size() );
    state_.suppressedReplyBytes += step.discardedReplyBytes;
    step.result = fed;
    const auto page = model_.snapshot( 0, 1, 0 );
    state_.revision = page.revision;
    if ( fed.status == Status::Ok || fed.status == Status::Yielded ) {
        if ( inFlightPosition_ < bytes.size() ) {
            step.needsContinuation = true;
            return step;
        }
        step.result = {};
        step.result.consumedBytes = fed.consumedBytes;
        step.acknowledgedSequence = inFlight_->sequence;
        inFlight_.reset();
        inFlightPosition_ = 0;
        state_.retainedBytes = 0;
        state_.retainedChunks = 0;
        return step;
    }
    // The model cannot continue exactly: the projection stops here and is marked incomplete.
    step.acknowledgedSequence = inFlight_->sequence;
    step.result.status = Status::ResourceLimit;
    freeze( Lifecycle::Failed, QStringLiteral( "resource_limit" ) );
    droppedSequence_.reset(); // acknowledged right here
    return step;
}

void TerminalController::close( const Epoch& epoch )
{
    if ( !onOwner() ) {
        reject( Status::WrongThread, "owner_thread_required" );
        return;
    }
    if ( epoch != state_.epoch )
        return;
    if ( state_.lifecycle != Lifecycle::Attached && state_.lifecycle != Lifecycle::Attaching )
        return;
    // Bytes admitted but not yet on the screen are dropped with the connection: the frozen
    // screen then no longer covers everything admitted.
    const bool pending = inFlight_ && inFlightPosition_ < inFlight_->bytes.size();
    freeze( Lifecycle::Historical, {} );
    if ( pending ) {
        state_.complete = false;
        state_.reason = QStringLiteral( "closed_with_pending_bytes" );
    }
}

void TerminalController::fail( const QString& reason )
{
    if ( !onOwner() ) {
        reject( Status::WrongThread, "owner_thread_required" );
        return;
    }
    if ( state_.lifecycle == Lifecycle::Failed )
        return;
    // Pages report this reason, so it is never empty. It is kept as an owned copy of at most
    // MaxReasonLength characters, never as the caller's (possibly borrowed or oversized) string.
    const auto stated = reason.isEmpty()
                            ? QStringLiteral( "resource_limit" )
                            : QString( reason.constData(), boundedReasonLength( reason ) );
    if ( state_.lifecycle == Lifecycle::Historical ) {
        // A late notice about bytes lost before the close: the screen stays the closed
        // connection's history, but it no longer claims to cover every received byte. The first
        // recorded loss keeps its reason.
        if ( state_.complete ) {
            state_.complete = false;
            state_.reason = stated;
        }
        return;
    }
    freeze( Lifecycle::Failed, stated );
}

Result TerminalController::resize( Size size )
{
    if ( !onOwner() )
        return reject( Status::WrongThread, "owner_thread_required" );
    if ( state_.lifecycle != Lifecycle::Attached && state_.lifecycle != Lifecycle::Attaching )
        return reject( Status::InvalidRequest, "projection_frozen" );
    auto result = model_.resize( size );
    if ( result.status != Status::Ok )
        return result;
    const auto page = model_.snapshot( 0, 1, 0 );
    state_.size = page.size;
    state_.revision = page.revision;
    return result;
}

EncodedInput TerminalController::encodeKey( Key key, bool shift, bool control, bool alt )
{
    if ( !onOwner() )
        return { reject( Status::WrongThread, "wrong_thread" ), {} };
    return model_.encodeKey( key, shift, control, alt );
}

EncodedInput TerminalController::encodePaste( const QString& text )
{
    if ( !onOwner() )
        return { reject( Status::WrongThread, "wrong_thread" ), {} };
    auto encoded = model_.encodePaste( text );
    if ( encoded.result.status == Status::InvalidRequest
         && encoded.result.reason == QStringLiteral( "paste_byte_limit" ) )
        encoded.result.status = Status::ResourceLimit;
    return encoded;
}

AttachmentState TerminalController::state() const
{
    return state_;
}

Snapshot TerminalController::snapshot( int firstCell, int count, quint64 expectedRevision ) const
{
    if ( !onOwner() ) {
        Snapshot page;
        page.result = reject( Status::WrongThread, "owner_thread_required" );
        return page;
    }
    // After a model limit the page keeps its cells readable and still reports ResourceLimit
    // with the model's reason, so a page alone never passes for a complete screen.
    auto page = model_.snapshot( firstCell, count, expectedRevision );
    // An incomplete projection (failed, or a history that lost bytes) is reported on every page
    // too, with its reason; the cells stay readable.
    if ( page.result.status == Status::Ok && !state_.complete )
        page.result = { Status::ResourceLimit, 0, state_.reason };
    return page;
}
} // namespace terminal
