#pragma once

#include "streamsession.h"
#include <QPointer>

// Simulate the session's logical connection state without opening a device or
// starting a worker. Tests observe scheduling signals, never physical transport.
struct StreamSessionTestAccess {
#ifdef KLOGG_SHARED_SERIAL_WRITER
    static void rejectResume( StreamSession& s )
    {
        s.capturePreflight_ = []( QString* error ) {
            if ( error )
                *error = QStringLiteral( "Test endpoint unavailable" );
            return false;
        };
    }
    static void
    setOwnerFixture( StreamSession& s, StreamSourceRegistry& registry,
                     std::function<SerialCaptureWorker*( SerialCaptureSettings )> factory )
    {
        s.registry_ = &registry;
        s.workerFactory_ = std::move( factory );
        s.capturePreflight_ = []( QString* ) { return true; };
    }
    static bool stopped( const StreamSession& s )
    {
        return !s.started_ && !s.thread_.isRunning() && !s.worker_;
    }
    static quint64 epoch( const StreamSession& s )
    {
        return s.workerGeneration_;
    }
    static QString endpoint( const StreamSession& s )
    {
        return s.writerEndpointId_;
    }
    static void ready( StreamSession& s, quint64 epoch )
    {
        s.acceptBackendReady( epoch );
    }
    static void data( StreamSession& s, quint64 epoch, const QByteArray& bytes, bool tx = false )
    {
        s.acceptBackendData( epoch, bytes, tx );
    }
    static void snapshot( StreamSession& s, cilogg::communication::BackendWriteSnapshotPtr p )
    {
        s.acceptWriteSnapshot( p );
    }
    static std::optional<cilogg::communication::WriteObservation> write( StreamSession& s,
                                                                         const QString& id )
    {
        return s.writer_ ? s.writer_->getWrite( id ).value
                         : std::optional<cilogg::communication::WriteObservation>{};
    }
    // Request bytes the writer still holds for retired records.
    static quint64 retainedWriterBytes( const StreamSession& s )
    {
        return s.writer_ ? s.writer_->state().retainedBytes : 0;
    }
    // Before start(): the writer's time becomes the returned value, which the test advances. The
    // session and the worker's driver both read it, so a deadline is never checked against real
    // time (#305). A fake clock means the test drives the write deadline itself: it gets the
    // production 1 s budget back (OwnerFixture raises it for the real-clock tests, #283).
    static std::shared_ptr<std::atomic<qint64>> clock( StreamSession& s, qint64 start = 0 )
    {
        auto now = std::make_shared<std::atomic<qint64>>( start );
        s.writerClock_->useFake( now );
        s.writeBudgetNs_ = StreamSession::DefaultWriteBudgetNs;
        return now;
    }
    // Before start(): how long an admitted write may wait before it is dropped (#283).
    static void writeBudget( StreamSession& s, std::chrono::nanoseconds budget )
    {
        s.writeBudgetNs_ = budget.count();
    }
    static void tick( StreamSession& s )
    {
        s.driveWrites( true );
    }
#ifdef KLOGG_ENABLE_TERMINAL
    // Delivers what a (possibly stale) serial worker would send to the session's terminal.
    static void terminalDelivery( StreamSession& s, terminal::RxDeliveryPtr delivery )
    {
        s.acceptTerminalRx( std::move( delivery ) );
    }
    static void terminalOverflow( StreamSession& s, quint64 generation, const QString& id )
    {
        s.acceptTerminalOverflow( generation, id );
    }
#endif
    static void postWorker( StreamSession& s,
                            std::function<void( SerialCaptureWorker& )> operation )
    {
        QPointer<SerialCaptureWorker> worker( s.worker_ );
        if ( worker )
            QMetaObject::invokeMethod(
                worker,
                [ worker, operation ] {
                    if ( worker )
                        operation( *worker );
                },
                Qt::QueuedConnection );
    }
#endif
    // Makes the session's serial worker, for example one whose port is a fake device.
    static void
    setWorkerFactory( StreamSession& session,
                      std::function<SerialCaptureWorker*( SerialCaptureSettings )> factory )
    {
        session.workerFactory_ = std::move( factory );
    }
    // Receives the bytes the session hands to its serial transport: the worker's sendData, or a
    // write the checked writer admitted.
    static void setTransportSink( StreamSession& session,
                                  std::function<void( const QByteArray&, bool )> sink )
    {
        session.transportSinkForTests_ = std::move( sink );
    }
    // Receives what appendToFile is asked to add to the capture file (a comment, a marker).
    static void setAppendSink( StreamSession& session,
                               std::function<void( const QByteArray& )> sink )
    {
        session.appendSinkForTests_ = std::move( sink );
    }
    static void openConnection( StreamSession& session )
    {
#ifdef KLOGG_SHARED_SERIAL_WRITER
        session.workerGeneration_ = 1;
        session.initializeWriter( 1 );
        session.backendRetired_ = false;
        session.closePublished_ = false;
#endif
        session.connectionOpen_ = true;
#ifdef KLOGG_SHARED_SERIAL_WRITER
        session.publishWritePolicy();
#endif
    }

    static void feedData( StreamSession& session, const QByteArray& data )
    {
        session.handleDataReceived( data );
    }
};
