// Copyright (C) 2026 CILogg contributors
// SPDX-License-Identifier: GPL-3.0-or-later
// UT02a: read-only terminal inspection of a checked serial session's received bytes.
#include "streamsession.h"

#include <QLoggingCategory>
#include <QPointer>
#include <QUuid>

Q_LOGGING_CATEGORY( sessionTerminalLog, "cilogg.terminal.session" )

using terminal::Result;
using terminal::Status;

namespace {
Result failure( Status status, const char* reason )
{
    return { status, 0, QString::fromLatin1( reason ) };
}
bool validSize( terminal::Size size )
{
    return size.columns > 0 && size.columns <= terminal::TerminalEmulator::MaxColumns
           && size.rows > 0 && size.rows <= terminal::TerminalEmulator::MaxRows;
}
} // namespace

void StreamSession::connectTerminalSignals( quint64 generation )
{
    qRegisterMetaType<terminal::RxDeliveryPtr>();
    connect( worker_, &SerialCaptureWorker::terminalRxAttached, this,
             &StreamSession::acceptTerminalAttached );
    connect( worker_, &SerialCaptureWorker::terminalRxDelivered, this,
             &StreamSession::acceptTerminalRx );
    connect( worker_, &SerialCaptureWorker::terminalRxOverflowed, this,
             &StreamSession::acceptTerminalOverflow );
    connect( worker_, &SerialCaptureWorker::terminalRxRefused, this,
             [ this ]( quint64 refusedGeneration, const QString& attachmentId ) {
                 acceptTerminalLoss( refusedGeneration, attachmentId,
                                     QStringLiteral( "attach_refused" ) );
             } );
    connect( worker_, &SerialCaptureWorker::terminalRxLost, this,
             [ this ]( quint64 lostGeneration, const QString& attachmentId ) {
                 acceptTerminalLoss( lostGeneration, attachmentId,
                                     QStringLiteral( "closed_with_pending_bytes" ) );
             } );
    qCDebug( sessionTerminalLog, "decision=worker_connected generation=%llu",
             static_cast<unsigned long long>( generation ) );
}

terminal::Epoch StreamSession::terminalEpoch() const
{
    return { writerEndpointId_, workerGeneration_ };
}

StreamSession::TerminalStatus StreamSession::terminalStatus() const
{
    TerminalStatus status;
    status.requested = terminalRequested_;
    status.automationPermitted = terminalAutomationPermitted_;
    if ( terminal_ )
        status.attachment = terminal_->state();
    return status;
}

Result StreamSession::attachTerminal()
{
    if ( !connectionOpen_ || !worker_ || stopping_ )
        return failure( Status::InvalidRequest, "not_connected" );
    terminalRequested_ = true;
    if ( terminal_ && terminal_->state().epoch == terminalEpoch() ) {
        const auto lifecycle = terminal_->state().lifecycle;
        if ( lifecycle == terminal::Lifecycle::Attaching
             || lifecycle == terminal::Lifecycle::Attached )
            return {};
    }
    startTerminalAttachment();
    return terminal_ ? Result{} : failure( Status::InvalidRequest, "not_connected" );
}

void StreamSession::startTerminalAttachment()
{
    if ( !terminalRequested_ || !connectionOpen_ || !worker_ || stopping_ )
        return;
    const auto epoch = terminalEpoch();
    if ( terminal_ && terminal_->state().epoch == epoch
         && ( terminal_->state().lifecycle == terminal::Lifecycle::Attaching
              || terminal_->state().lifecycle == terminal::Lifecycle::Attached ) )
        return; // already attached to this connection (for example by an observer)
    const auto attachmentId = QUuid::createUuid().toString( QUuid::WithoutBraces );
    terminal_
        = std::make_unique<terminal::TerminalController>( epoch, attachmentId, terminalSize_ );
    QPointer<SerialCaptureWorker> worker( worker_ );
    QMetaObject::invokeMethod(
        worker,
        [ worker, epoch, attachmentId ] {
            if ( worker )
                worker->attachTerminalRx( epoch, attachmentId );
        },
        Qt::QueuedConnection );
    qCDebug( sessionTerminalLog, "decision=attaching attachment=%s generation=%llu",
             qPrintable( attachmentId ), static_cast<unsigned long long>( epoch.generation ) );
    notifyTerminalChanged();
}

void StreamSession::detachWorkerTerminal()
{
    if ( !terminal_ || !worker_ )
        return;
    const auto epoch = terminal_->state().epoch;
    const auto attachmentId = terminal_->state().attachmentId;
    QPointer<SerialCaptureWorker> worker( worker_ );
    QMetaObject::invokeMethod(
        worker,
        [ worker, epoch, attachmentId ] {
            if ( worker )
                worker->detachTerminalRx( epoch, attachmentId );
        },
        Qt::QueuedConnection );
}

void StreamSession::detachTerminal()
{
    terminalRequested_ = false;
    terminalAutomationPermitted_ = false;
    if ( terminal_ ) {
        if ( terminal_->state().epoch == terminalEpoch() )
            detachWorkerTerminal();
        qCDebug( sessionTerminalLog, "decision=detached attachment=%s",
                 qPrintable( terminal_->state().attachmentId ) );
        terminal_.reset();
    }
    notifyTerminalChanged();
}

void StreamSession::closeTerminalAttachment()
{
    terminalAutomationPermitted_ = false;
    if ( terminal_ )
        terminal_->close( terminal_->state().epoch );
    notifyTerminalChanged();
}

void StreamSession::acceptTerminalAttached( quint64 generation, const QString& attachmentId )
{
    if ( !terminal_ || generation != workerGeneration_ || !connectionOpen_
         || terminal_->state().attachmentId != attachmentId )
        return;
    terminal_->markAttached( terminalEpoch() );
    notifyTerminalChanged();
}

void StreamSession::acceptTerminalRx( terminal::RxDeliveryPtr delivery )
{
    if ( !terminal_ || !delivery || delivery->attachmentId != terminal_->state().attachmentId
         || delivery->epoch != terminalEpoch() || !connectionOpen_ ) {
        qCDebug( sessionTerminalLog, "decision=stale_delivery_ignored" );
        return;
    }
    const auto accepted = terminal_->accept( delivery );
    if ( accepted.status != Status::Ok ) {
        qCDebug( sessionTerminalLog, "decision=delivery_rejected reason=%s",
                 qPrintable( accepted.reason ) );
        if ( terminal_->state().lifecycle == terminal::Lifecycle::Failed )
            detachWorkerTerminal();
        notifyTerminalChanged();
        return;
    }
    if ( !terminalAdvanceScheduled_ ) {
        terminalAdvanceScheduled_ = true;
        QMetaObject::invokeMethod( this, [ this ] { advanceTerminalRx(); }, Qt::QueuedConnection );
    }
}

void StreamSession::advanceTerminalRx()
{
    terminalAdvanceScheduled_ = false;
    if ( !terminal_ )
        return;
    const auto step = terminal_->advance();
    const auto state = terminal_->state();
    if ( step.acknowledgedSequence && state.epoch == terminalEpoch() && worker_ ) {
        if ( state.lifecycle == terminal::Lifecycle::Failed )
            detachWorkerTerminal();
        else {
            QPointer<SerialCaptureWorker> worker( worker_ );
            const auto epoch = state.epoch;
            const auto attachmentId = state.attachmentId;
            const auto sequence = *step.acknowledgedSequence;
            QMetaObject::invokeMethod(
                worker,
                [ worker, epoch, attachmentId, sequence ] {
                    if ( worker )
                        worker->acknowledgeTerminalRx( epoch, attachmentId, sequence );
                },
                Qt::QueuedConnection );
        }
    }
    if ( step.needsContinuation ) {
        terminalAdvanceScheduled_ = true;
        QMetaObject::invokeMethod( this, [ this ] { advanceTerminalRx(); }, Qt::QueuedConnection );
    }
    notifyTerminalChanged();
}

void StreamSession::acceptTerminalOverflow( quint64 generation, const QString& attachmentId )
{
    acceptTerminalLoss( generation, attachmentId, QStringLiteral( "resource_limit" ) );
}

void StreamSession::acceptTerminalLoss( quint64 generation, const QString& attachmentId,
                                        const QString& reason )
{
    // Matched by attachment, not by "connection open": a loss reported while stopping still
    // belongs to the (now historical) screen of that connection.
    if ( !terminal_ || generation != terminal_->state().epoch.generation
         || terminal_->state().attachmentId != attachmentId )
        return;
    terminal_->fail( reason );
    if ( generation == workerGeneration_ )
        detachWorkerTerminal();
    notifyTerminalChanged();
}

void StreamSession::notifyTerminalChanged()
{
    if ( terminalNotificationPending_ )
        return;
    terminalNotificationPending_ = true;
    QMetaObject::invokeMethod(
        this,
        [ this ] {
            terminalNotificationPending_ = false;
            Q_EMIT terminalChanged();
        },
        Qt::QueuedConnection );
}

terminal::Snapshot StreamSession::terminalScreen( int firstCell, int count,
                                                  quint64 expectedRevision,
                                                  const QString& expectedAttachmentId ) const
{
    terminal::Snapshot page;
    if ( !terminal_ ) {
        page.result = failure( Status::InvalidRequest, "not_attached" );
        return page;
    }
    if ( expectedRevision != 0 && expectedAttachmentId.isEmpty() ) {
        page.result = failure( Status::InvalidRequest, "attachment_required" );
        return page;
    }
    if ( !expectedAttachmentId.isEmpty()
         && expectedAttachmentId != terminal_->state().attachmentId ) {
        page.result = failure( Status::StaleGeneration, "stale_generation" );
        return page;
    }
    return terminal_->snapshot( firstCell, count, expectedRevision );
}

Result StreamSession::resizeTerminal( const terminal::Epoch& epoch, terminal::Size size,
                                      bool automated )
{
    if ( !connectionOpen_ || epoch != terminalEpoch() )
        return failure( Status::StaleGeneration, "stale_generation" );
    if ( automated && !terminalAutomationPermitted_ )
        return failure( Status::InvalidRequest, "permission_denied" );
    if ( !validSize( size ) )
        return failure( Status::InvalidRequest, "size_limit" );
    if ( terminal_ ) {
        const auto resized = terminal_->resize( size );
        if ( resized.status != Status::Ok )
            return resized;
    }
    terminalSize_ = size;
    notifyTerminalChanged();
    return {};
}

Result StreamSession::setTerminalAutomationPermission( const terminal::Epoch& epoch, bool enabled )
{
    if ( !connectionOpen_ || epoch != terminalEpoch() )
        return failure( Status::StaleGeneration, "stale_generation" );
    terminalAutomationPermitted_ = enabled;
    qCDebug( sessionTerminalLog, "decision=automation_permission generation=%llu enabled=%d",
             static_cast<unsigned long long>( epoch.generation ), enabled );
    notifyTerminalChanged();
    return {};
}
