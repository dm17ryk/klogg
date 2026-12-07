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
    status.inputState = terminalInputState();
    status.inputPermitted = terminalInputPermitted_;
    status.lastInputRefusal = lastInputRefusal_;
    status.discardedInputBytes = discardedInputBytes_;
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
    // Input belongs to the attachment: leaving it (also by switching to the log) disarms. Last:
    // it drives the writer, whose error observers may delete this session.
    revokeTerminalInput( "detached" );
}

void StreamSession::closeTerminalAttachment()
{
    terminalAutomationPermitted_ = false;
    // The writer of this connection closes too and returns to Automatic.
    terminalInputWanted_ = false;
    terminalInputPermitted_ = false;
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
        const bool failed = terminal_->state().lifecycle == terminal::Lifecycle::Failed;
        if ( failed )
            detachWorkerTerminal();
        notifyTerminalChanged();
        if ( failed )
            revokeTerminalInput( "attachment_failed" );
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
    if ( state.lifecycle == terminal::Lifecycle::Failed )
        revokeTerminalInput( "attachment_failed" );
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
    // Input ends with the attachment it was armed on (last: may delete this session).
    revokeTerminalInput( "attachment_failed" );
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

// --- UT03a armed input ---
QString StreamSession::terminalInputStateName( TerminalInputState state )
{
    switch ( state ) {
    case TerminalInputState::Arming:
        return QStringLiteral( "arming" );
    case TerminalInputState::Armed:
        return QStringLiteral( "armed" );
    case TerminalInputState::Disarming:
        return QStringLiteral( "disarming" );
    case TerminalInputState::Disarmed:
        break;
    }
    return QStringLiteral( "disarmed" );
}

StreamSession::TerminalInputState StreamSession::terminalInputState() const
{
    if ( !writer_ || !connectionOpen_ )
        return TerminalInputState::Disarmed;
    const auto state = writer_->state();
    const auto mode = state.pendingMode ? *state.pendingMode : state.mode;
    const bool manual = mode == cilogg::communication::WriteMode::ManualArmed;
    if ( state.pendingMode )
        return manual ? TerminalInputState::Arming : TerminalInputState::Disarming;
    if ( manual )
        return terminalInputWanted_ ? TerminalInputState::Armed : TerminalInputState::Disarming;
    return terminalInputWanted_ ? TerminalInputState::Arming : TerminalInputState::Disarmed;
}

void StreamSession::revokeTerminalInput( const char* reason )
{
    if ( !terminalInputWanted_ && !terminalInputPermitted_
         && terminalInputState() == TerminalInputState::Disarmed )
        return;
    terminalInputWanted_ = false;
    terminalInputPermitted_ = false;
    qCDebug( sessionTerminalLog, "decision=input_revoked reason=%s", reason );
    notifyTerminalChanged();
    // Last: the writer's error observers may delete this session.
    if ( writer_ && connectionOpen_ && !stopping_ )
        driveWrites();
}

Result StreamSession::refuseTerminalInput( Status status, const char* reason )
{
    lastInputRefusal_ = QString::fromLatin1( reason );
    qCDebug( sessionTerminalLog, "decision=input_refused reason=%s", reason );
    notifyTerminalChanged();
    return failure( status, reason );
}

Result StreamSession::checkTerminalInput( const terminal::Epoch& epoch, bool automated,
                                          bool requireArmed )
{
    if ( !connectionOpen_ || stopping_ || !writer_ || epoch != terminalEpoch() )
        return refuseTerminalInput( Status::StaleGeneration, "stale_generation" );
    if ( automated && !terminalInputPermitted_ )
        return refuseTerminalInput( Status::InvalidRequest, "permission_denied" );
    if ( !terminal_ || terminal_->state().epoch != epoch
         || ( terminal_->state().lifecycle != terminal::Lifecycle::Attaching
              && terminal_->state().lifecycle != terminal::Lifecycle::Attached ) )
        return refuseTerminalInput( Status::InvalidRequest, "not_attached" );
    if ( requireArmed && terminalInputState() != TerminalInputState::Armed )
        return refuseTerminalInput( Status::InvalidRequest, "not_armed" );
    return {};
}

Result StreamSession::setTerminalInput( const terminal::Epoch& epoch, bool enabled, bool automated )
{
    if ( enabled ) {
        const auto checked = checkTerminalInput( epoch, automated, false );
        if ( checked.status != Status::Ok )
            return checked;
    }
    else if ( !connectionOpen_ || epoch != terminalEpoch() )
        return refuseTerminalInput( Status::StaleGeneration, "stale_generation" );
    else if ( automated && !terminalInputPermitted_ )
        return refuseTerminalInput( Status::InvalidRequest, "permission_denied" );
    if ( enabled && !terminalInputWanted_ )
        discardedInputBytes_ = 0;
    terminalInputWanted_ = enabled;
    qCDebug( sessionTerminalLog, "decision=input_%s generation=%llu automated=%d",
             enabled ? "arm" : "disarm", static_cast<unsigned long long>( epoch.generation ),
             automated );
    notifyTerminalChanged();
    // Last: the writer's error observers may delete this session.
    driveWrites();
    return {};
}

Result StreamSession::setTerminalInputPermission( const terminal::Epoch& epoch, bool enabled )
{
    if ( !connectionOpen_ || epoch != terminalEpoch() )
        return refuseTerminalInput( Status::StaleGeneration, "stale_generation" );
    if ( !enabled ) {
        // Revoking the permission also disarms.
        revokeTerminalInput( "permission_revoked" );
        return {};
    }
    terminalInputPermitted_ = true;
    qCDebug( sessionTerminalLog, "decision=input_permission generation=%llu enabled=1",
             static_cast<unsigned long long>( epoch.generation ) );
    notifyTerminalChanged();
    return {};
}

Result StreamSession::sendTerminalText( const terminal::Epoch& epoch, const QString& text,
                                        bool automated )
{
    const auto checked = checkTerminalInput( epoch, automated, true );
    if ( checked.status != Status::Ok )
        return checked;
    const auto bytes = text.toUtf8();
    if ( bytes.size() > terminal::TerminalEmulator::MaxReplyBytes - 32 )
        return refuseTerminalInput( Status::ResourceLimit, "paste_limit" );
    return submitTerminalInput( bytes );
}

Result StreamSession::sendTerminalKey( const terminal::Epoch& epoch, terminal::Key key, bool shift,
                                       bool control, bool alt, bool automated )
{
    const auto checked = checkTerminalInput( epoch, automated, true );
    if ( checked.status != Status::Ok )
        return checked;
    const auto encoded = terminal_->encodeKey( key, shift, control, alt );
    if ( encoded.result.status != Status::Ok || encoded.bytes.isEmpty() )
        return refuseTerminalInput( Status::InvalidRequest, "invalid_request" );
    return submitTerminalInput( encoded.bytes );
}

Result StreamSession::pasteTerminalText( const terminal::Epoch& epoch, const QString& text,
                                         bool confirmMultiline, bool automated )
{
    const auto checked = checkTerminalInput( epoch, automated, true );
    if ( checked.status != Status::Ok )
        return checked;
    QString normalized = text;
    normalized.replace( QStringLiteral( "\r\n" ), QStringLiteral( "\r" ) );
    normalized.replace( QLatin1Char( '\n' ), QLatin1Char( '\r' ) );
    // A paste is text: ESC and the other C0 controls (TAB and CR excepted) are dropped, so a
    // pasted ESC[201~ cannot end a bracketed paste early and run the rest as keystrokes.
    QString printable;
    printable.reserve( normalized.size() );
    for ( const auto character : normalized ) {
        const auto code = character.unicode();
        if ( ( code >= 0x20 && code != 0x7f ) || code == '\t' || code == '\r' )
            printable.append( character );
    }
    normalized = printable;
    const auto lineEnd = normalized.indexOf( QLatin1Char( '\r' ) );
    if ( lineEnd >= 0 && lineEnd < normalized.size() - 1 && !confirmMultiline )
        return refuseTerminalInput( Status::InvalidRequest, "multiline_confirmation_required" );
    if ( normalized.toUtf8().size() > terminal::TerminalEmulator::MaxReplyBytes - 32 )
        return refuseTerminalInput( Status::ResourceLimit, "paste_limit" );
    const auto encoded = terminal_->encodePaste( normalized );
    if ( encoded.result.status == Status::ResourceLimit )
        return refuseTerminalInput( Status::ResourceLimit, "paste_limit" );
    if ( encoded.result.status != Status::Ok || encoded.bytes.isEmpty() )
        return refuseTerminalInput( Status::InvalidRequest, "invalid_request" );
    return submitTerminalInput( encoded.bytes );
}
