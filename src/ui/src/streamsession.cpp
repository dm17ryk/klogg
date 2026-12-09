#include "streamsession.h"
#include <QDateTime>
#include <algorithm>
#include <limits>

#include <QDir>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFileInfo>
#include <QMetaObject>
#include <QPointer>
#include <QSerialPortInfo>
#include <QTimer>
#include <QVariantMap>

#include "actionruntime.h"
#include "actionsmanager.h"
#include "diagnostics.h"
#include "previewdecodeutils.h"
#include "streamsourceregistry.h"

#include "log.h"

StreamSession::StreamSession( SerialCaptureSettings settings )
    : QObject( nullptr )
    , settings_( std::move( settings ) )
{
    const bool requestedResponses = settings_.autoResponsesEnabled;
    settings_.autoResponsesEnabled = settings_.useForActions && requestedResponses;
    LOG_DEBUG << "Created stream Actions state: port=" << settings_.portName
              << " actions=" << settings_.useForActions
              << " automatic=" << settings_.autoResponsesEnabled
              << " normalized=" << ( requestedResponses != settings_.autoResponsesEnabled );

    // Connection state changes go to the activity journal of diagnostic reports (task R06).
    const auto journal = [ this ]( const QString& text ) {
        cilogg::diagnostics::ActivityJournal::record(
            QStringLiteral( "com" ), QStringLiteral( "%1: %2" ).arg( sourceDisplayName(), text ) );
    };
    connect( this, &StreamSession::connectionOpened, this,
             [ journal ] { journal( QStringLiteral( "connection opened" ) ); } );
    connect( this, &StreamSession::connectionClosed, this,
             [ journal ] { journal( QStringLiteral( "connection closed" ) ); } );
    connect( this, &StreamSession::errorOccurred, this, [ journal ]( const QString& message ) {
        journal( QStringLiteral( "error: " ) + message );
    } );
#ifdef KLOGG_SHARED_SERIAL_WRITER
    qRegisterMetaType<cilogg::communication::BackendWriteSnapshotPtr>();
    qRegisterMetaType<cilogg::communication::SerialWriteEnvelopePtr>();
    writeTimer_.setParent( this );
    writeTimer_.setSingleShot( true );
    connect( &writeTimer_, &QTimer::timeout, this, [ this ] { driveWrites( true ); } );
    connect( &ActionsManager::instance(), &ActionsManager::autoResponsesEnabledChanged, this,
             [ this ]( bool ) {
                 if ( autoResponsesGeneration_ == std::numeric_limits<quint64>::max() ) {
                     writePolicyExhausted_ = true;
                     stop( false );
                     return;
                 }
                 else
                     ++autoResponsesGeneration_;
                 publishWritePolicy();
                 driveWrites();
             } );
#endif
}

StreamSession::~StreamSession()
{
#ifdef KLOGG_SHARED_SERIAL_WRITER
    destroying_ = true;
#endif
    stop();
}

void StreamSession::start()
{
    startInternal( true );
}

void StreamSession::startInternal( bool resetResponseCounters )
{
#ifdef KLOGG_SHARED_SERIAL_WRITER
    startChecked( resetResponseCounters );
#else
    if ( started_ ) {
        LOG_DEBUG << "Serial session start ignored for " << settings_.portName.toStdString()
                  << ": previous worker has not finished";
        return;
    }

    setupWorker();
    LOG_DEBUG << "Starting serial session for " << settings_.portName.toStdString()
              << ", worker generation=" << workerGeneration_;

    stopping_ = false;
    started_ = true;
    connectionOpen_ = true;
    paused_ = false;
    lineBuffer_.clear();
    if ( resetResponseCounters ) {
        responseCounters_.clear();
    }
    StreamSourceRegistry::get().registerSerialPort( settings_.portName );
    thread_.start();
    if ( worker_ ) {
        const auto invoked = QMetaObject::invokeMethod(
            worker_, "setLoggingEnabled", Qt::QueuedConnection, Q_ARG( bool, loggingEnabled_ ) );
        if ( !invoked ) {
            LOG_ERROR << "Failed to apply logging state for " << settings_.portName.toStdString();
        }
    }
    Q_EMIT connectionOpened();
#endif
}

void StreamSession::stop( bool waitForCompletion )
{
#ifdef KLOGG_SHARED_SERIAL_WRITER
    stopChecked( waitForCompletion );
#else
    if ( !started_ ) {
        LOG_DEBUG << "Serial session stop ignored for " << settings_.portName.toStdString()
                  << ": no active worker";
        return;
    }

    if ( stopping_ && !waitForCompletion ) {
        return;
    }

    stopping_ = true;
    LOG_DEBUG << "Stopping serial session for " << settings_.portName.toStdString()
              << ", wait=" << waitForCompletion << ", worker=" << ( worker_ != nullptr );

    if ( thread_.isRunning() ) {
        if ( worker_ ) {
            const auto connectionType
                = waitForCompletion ? Qt::BlockingQueuedConnection : Qt::QueuedConnection;
            const auto invoked = QMetaObject::invokeMethod( worker_, "stop", connectionType );
            if ( !invoked ) {
                LOG_ERROR << "Failed to invoke serial capture stop for "
                          << settings_.portName.toStdString();
            }
        }
        if ( !waitForCompletion ) {
            return;
        }
        thread_.quit();
        if ( !thread_.wait( 5000 ) ) {
            LOG_ERROR << "Timeout stopping serial capture for " << settings_.portName.toStdString()
                      << ", waiting for thread to exit.";
            thread_.wait();
        }
    }
    started_ = false;
    stopping_ = false;
    worker_ = nullptr;
    setConnectionClosed();
#endif
}

void StreamSession::closeConnection()
{
    paused_ = false;
#ifdef KLOGG_SHARED_SERIAL_WRITER
    stop( false );
#else
    stop( false );
    setConnectionClosed();
#endif
}

bool StreamSession::pauseConnection( QString* errorMessage )
{
    if ( !started_ || !connectionOpen_ ) {
        if ( errorMessage != nullptr ) {
            *errorMessage = tr( "No active stream connection." );
        }
        return false;
    }

    paused_ = true;
    lineBuffer_.clear();
    cilogg::diagnostics::ActivityJournal::record(
        QStringLiteral( "com" ), QStringLiteral( "%1: paused" ).arg( sourceDisplayName() ) );
    QPointer<StreamSession> guard( this );
    stop( false );
    if ( !guard )
        return true;
    setConnectionClosed();
    return true;
}

bool StreamSession::resumeConnection( QString* errorMessage )
{
    if ( !paused_ ) {
        if ( errorMessage != nullptr ) {
            *errorMessage = tr( "Stream connection is not paused." );
        }
        return false;
    }

    if ( !canResume() ) {
        if ( errorMessage != nullptr ) {
            *errorMessage
                = tr( "The paused stream is still closing. Please try again in a moment." );
        }
        return false;
    }

    if ( !canOpenConfiguredCapture( errorMessage ) ) {
        return false;
    }

    cilogg::diagnostics::ActivityJournal::record(
        QStringLiteral( "com" ), QStringLiteral( "%1: resumed" ).arg( sourceDisplayName() ) );
    startInternal( false );
    return true;
}

bool StreamSession::isConnectionOpen() const
{
    return connectionOpen_;
}

bool StreamSession::isPaused() const
{
    return paused_;
}

bool StreamSession::canResume() const
{
    return paused_ && !started_ && !stopping_ && !thread_.isRunning() && worker_ == nullptr;
}

bool StreamSession::isPortReleased() const
{
#ifdef KLOGG_SHARED_SERIAL_WRITER
    if ( serialLease_ ) {
        return false;
    }
#endif
    return !started_ && !stopping_ && !thread_.isRunning() && worker_ == nullptr;
}

bool StreamSession::waitForPortRelease( int timeoutMs )
{
    QPointer<StreamSession> guard( this );
    const auto released
        = waitForCondition( [ guard ] { return !guard || guard->isPortReleased(); }, timeoutMs );
    if ( guard ) {
        LOG_DEBUG << "Serial port release wait for " << settings_.portName.toStdString()
                  << ": released=" << released;
    }
    return released;
}

bool StreamSession::waitForCondition( const std::function<bool()>& condition, int timeoutMs )
{
    // pause_comm --wait: the worker closes the port on its own thread and reports through
    // queued signals, so the GUI thread must keep processing events while it waits.
    QElapsedTimer elapsed;
    elapsed.start();
    while ( !condition() ) {
        if ( elapsed.elapsed() >= timeoutMs ) {
            return condition();
        }
        QEventLoop loop;
        QTimer::singleShot( 10, &loop, &QEventLoop::quit );
        loop.exec( QEventLoop::ExcludeUserInputEvents );
    }
    return true;
}

QString StreamSession::sourceDisplayName() const
{
    return settings_.portName;
}

QString StreamSession::filePath() const
{
    return settings_.filePath;
}

const SerialCaptureSettings& StreamSession::captureSettings() const
{
    return settings_;
}

bool StreamSession::actionsEnabled() const
{
    return settings_.useForActions;
}

void StreamSession::setActionsEnabled( bool enabled )
{
    updateActionState( enabled, enabled && settings_.autoResponsesEnabled, "set_actions_enabled" );
}

quint64 StreamSession::actionsGeneration() const
{
    return actionsGeneration_;
}

bool StreamSession::autoResponsesEnabled() const
{
    return settings_.autoResponsesEnabled;
}

void StreamSession::setAutoResponsesEnabled( bool enabled )
{
    updateActionState( enabled || settings_.useForActions, enabled, "set_auto_responses_enabled" );
}

void StreamSession::updateActionState( bool actionsEnabled, bool autoResponsesEnabled,
                                       const char* operation )
{
    Q_ASSERT( !autoResponsesEnabled || actionsEnabled );
    const bool actionsChanged = settings_.useForActions != actionsEnabled;
    const bool responsesChanged = settings_.autoResponsesEnabled != autoResponsesEnabled;
    if ( !actionsChanged && !responsesChanged ) {
        LOG_DEBUG << "Actions state unchanged: operation=" << operation
                  << " port=" << settings_.portName << " actions=" << actionsEnabled
                  << " automatic=" << autoResponsesEnabled
                  << " manual_generation=" << actionsGeneration_
                  << " automatic_generation=" << autoResponsesGeneration_;
        return;
    }

    // Publish both flags before callbacks can observe the dependent state.
#ifdef KLOGG_SHARED_SERIAL_WRITER
    if ( ( actionsChanged && actionsGeneration_ == std::numeric_limits<quint64>::max() )
         || autoResponsesGeneration_ == std::numeric_limits<quint64>::max() ) {
        writePolicyExhausted_ = true;
        stop( false );
        return;
    }
#endif
    settings_.useForActions = actionsEnabled;
    settings_.autoResponsesEnabled = autoResponsesEnabled;
    if ( actionsChanged )
        ++actionsGeneration_;
    ++autoResponsesGeneration_;
    const auto notificationGeneration = autoResponsesGeneration_;
#ifdef KLOGG_SHARED_SERIAL_WRITER
    QPointer<StreamSession> policyGuard( this );
    publishWritePolicy();
    driveWrites();
    if ( !policyGuard || autoResponsesGeneration_ != notificationGeneration )
        return;
#endif
    LOG_DEBUG << "Actions state changed: operation=" << operation << " port=" << settings_.portName
              << " actions=" << actionsEnabled << " automatic=" << autoResponsesEnabled
              << " actions_changed=" << actionsChanged << " automatic_changed=" << responsesChanged
              << " manual_generation=" << actionsGeneration_
              << " automatic_generation=" << autoResponsesGeneration_
              << "; previous automatic work invalidated; manual work invalidated="
              << actionsChanged;
    QPointer<StreamSession> guard( this );
    if ( actionsChanged ) {
        Q_EMIT actionsEnabledChanged( actionsEnabled );
        if ( !guard )
            return;
    }
    if ( responsesChanged ) {
        if ( autoResponsesGeneration_ != notificationGeneration ) {
            LOG_DEBUG << "Automatic responses notification superseded by callback: port="
                      << settings_.portName << " requested=" << autoResponsesEnabled
                      << " current=" << settings_.autoResponsesEnabled;
            return;
        }
        Q_EMIT autoResponsesEnabledChanged( autoResponsesEnabled );
    }
}

quint64 StreamSession::autoResponsesGeneration() const
{
    return autoResponsesGeneration_;
}

bool StreamSession::startNewCaptureFile( const QString& filePath, QString* errorMessage )
{
    if ( !started_ || !connectionOpen_ || worker_ == nullptr ) {
        if ( errorMessage != nullptr ) {
            *errorMessage = tr( "No active stream connection." );
        }
        return false;
    }

    const auto oldFilePath = settings_.filePath;
    QString switchError;
    bool switched = false;
    const auto invoked = QMetaObject::invokeMethod(
        worker_,
        [ worker = QPointer<SerialCaptureWorker>( worker_ ), filePath, &switchError, &switched ] {
            if ( worker )
                switched = worker->switchCaptureFile( filePath, &switchError );
        },
        Qt::BlockingQueuedConnection );
    if ( !invoked || !switched ) {
        if ( errorMessage != nullptr ) {
            *errorMessage = invoked ? switchError : tr( "Failed to invoke capture file switch." );
        }
        return false;
    }

    settings_.filePath = filePath;
    lineBuffer_.clear();
    Q_EMIT captureFileChanged( oldFilePath, filePath );
    return true;
}

void StreamSession::sendBytes( const QByteArray& data, bool sensitive )
{
#ifdef KLOGG_SHARED_SERIAL_WRITER
    const auto result = submitActionWrite(
        data, sensitive, { false, actionsGeneration_, autoResponsesGeneration_ } );
    if ( !result.value ) {
        LOG_DEBUG << "Serial compatibility write rejected reason=" << result.error.code;
    }
#else
    if ( transportSinkForTests_ && !data.isEmpty() ) {
        transportSinkForTests_( data, sensitive );
        return;
    }
    if ( !worker_ || data.isEmpty() ) {
        LOG_DEBUG << "Skipping COM send because worker or payload is unavailable";
        return;
    }
    LOG_DEBUG << "Queueing COM send for " << settings_.portName.toStdString()
              << ", bytes: " << data.size() << ( sensitive ? ", sensitive payload" : "" );
    const auto invoked
        = QMetaObject::invokeMethod( worker_, "sendData", Qt::QueuedConnection,
                                     Q_ARG( QByteArray, data ), Q_ARG( bool, sensitive ) );
    if ( !invoked ) {
        LOG_ERROR << "Failed to invoke serial send for " << settings_.portName.toStdString();
    }
#endif
}

void StreamSession::notifyActionSend( int actionId, const QString& actionName, int stepIndex,
                                      const QByteArray& data )
{
    if ( actionId < 0 || data.isEmpty() ) {
        return;
    }

    Q_EMIT actionSent( actionId, actionName, stepIndex, data );
}

void StreamSession::setupWorker()
{
#ifdef KLOGG_SHARED_SERIAL_WRITER
    setupCheckedWorker();
#else
    if ( worker_ ) {
        return;
    }

    worker_ = workerFactory_ ? workerFactory_( settings_ ) : new SerialCaptureWorker( settings_ );
    worker_->moveToThread( &thread_ );
    const auto generation = ++workerGeneration_;

    connect( &thread_, &QThread::started, worker_, &SerialCaptureWorker::start );
    // Keep the worker alive while the GUI handles its queued error. Clear the pointer
    // before allowing the thread to exit and delete it, so stop/send cannot use freed memory.
    connect( worker_, &SerialCaptureWorker::finished, this, [ this, generation ] {
        if ( generation != workerGeneration_ ) {
            LOG_DEBUG << "Ignoring completion from an earlier serial worker";
            return;
        }
        LOG_DEBUG << "Serial worker finished for " << settings_.portName.toStdString()
                  << ", generation=" << generation;
        worker_ = nullptr;
        thread_.quit();
    } );
    connect( &thread_, &QThread::finished, worker_, &QObject::deleteLater );
    disconnect( threadFinishedConnection_ );
    threadFinishedConnection_ = connect( &thread_, &QThread::finished, this, [ this, generation ] {
        if ( generation != workerGeneration_ ) {
            return;
        }
        LOG_DEBUG << "Serial thread finished for " << settings_.portName.toStdString()
                  << ", paused=" << paused_;
        started_ = false;
        stopping_ = false;
        setConnectionClosed();
    } );
    connect( worker_, &SerialCaptureWorker::errorOccurred, this,
             [ this, generation ]( const QString& message ) {
                 if ( generation != workerGeneration_ || !connectionOpen_ ) {
                     LOG_DEBUG << "Ignoring serial error after connection close or restart";
                     return;
                 }
                 LOG_WARNING << "Serial connection unavailable for "
                             << settings_.portName.toStdString() << ": " << message.toStdString();
                 paused_ = true;
                 // Some transmit/file errors report failure without stopping the worker.
                 // Always release the port, while preserving the session for Play to retry.
                 stop( false );
                 setConnectionClosed();
                 Q_EMIT errorOccurred( message );
             } );
    connect( worker_, &SerialCaptureWorker::dataReceived, this,
             &StreamSession::handleDataReceived );
    connect( worker_, &SerialCaptureWorker::dataTransmitted, this,
             [ this ]( const QByteArray& data ) { Q_EMIT dataTransmitted( data ); } );
    connectCaptureFileWritten();
#endif
}

void StreamSession::connectCaptureFileWritten()
{
    // The worker names the file it wrote: a notice queued before a capture file switch still
    // names the old file, whose tab must reload, not the new one.
    connect( worker_, &SerialCaptureWorker::captureFileWritten, this,
             &StreamSession::captureFileUpdated );
}

void StreamSession::setConnectionClosed()
{
#ifdef KLOGG_SHARED_SERIAL_WRITER
    closeCheckedConnection();
#else
    if ( !connectionOpen_ ) {
        return;
    }

    connectionOpen_ = false;
    ++actionsGeneration_;
    ++autoResponsesGeneration_;
    LOG_DEBUG << "Connection close invalidated scheduled actions for "
              << settings_.portName.toStdString() << ", generation=" << actionsGeneration_;
    stopping_ = false;
    lineBuffer_.clear();
    StreamSourceRegistry::get().unregisterSerialPort( settings_.portName );
    Q_EMIT connectionClosed();
#endif
}

bool StreamSession::canOpenConfiguredCapture( QString* errorMessage ) const
{
#ifdef KLOGG_SHARED_SERIAL_WRITER
    if ( capturePreflight_ )
        return capturePreflight_( errorMessage );
#endif
    if ( settings_.portName.trimmed().isEmpty() ) {
        if ( errorMessage != nullptr ) {
            *errorMessage = tr( "No COM port selected." );
        }
        return false;
    }

    if ( settings_.filePath.trimmed().isEmpty() ) {
        if ( errorMessage != nullptr ) {
            *errorMessage = tr( "No capture file path selected." );
        }
        return false;
    }

    const QFileInfo info( settings_.filePath );
    if ( info.absoluteFilePath().isEmpty() || !QDir( info.absolutePath() ).exists() ) {
        if ( errorMessage != nullptr ) {
            *errorMessage = tr( "Capture directory does not exist." );
        }
        return false;
    }

    const auto availablePorts = QSerialPortInfo::availablePorts();
    const bool portExists = std::any_of(
        availablePorts.cbegin(), availablePorts.cend(),
        [ this ]( const QSerialPortInfo& portInfo ) {
            return portInfo.portName().compare( settings_.portName, Qt::CaseInsensitive ) == 0
                   || portInfo.systemLocation().compare( settings_.portName, Qt::CaseInsensitive )
                          == 0;
        } );
    if ( !portExists ) {
        if ( errorMessage != nullptr ) {
            *errorMessage = tr( "COM port %1 was not found." ).arg( settings_.portName );
        }
        return false;
    }

    QFile captureFile( settings_.filePath );
    if ( !captureFile.open( QIODevice::WriteOnly | QIODevice::Append ) ) {
        if ( errorMessage != nullptr ) {
            *errorMessage
                = tr( "Failed to open capture file: %1" ).arg( captureFile.errorString() );
        }
        return false;
    }

    return true;
}

void StreamSession::handleDataReceived( const QByteArray& data )
{
    if ( stopping_ || data.isEmpty() ) {
        return;
    }

    const QPointer<StreamSession> safeSession = this;
    const auto generation = connectionOpen_ && settings_.useForActions
                                    && settings_.autoResponsesEnabled
                                    && ActionsManager::instance().autoResponsesEnabled()
                                ? std::optional<quint64>{ autoResponsesGeneration_ }
                                : std::nullopt;
    Q_EMIT dataObserved( data );
    if ( !safeSession ) {
        return;
    }

    if ( lineBuffer_.isEmpty() ) {
        // Connection/file changes can clear the text during a direct callback.
        lineBufferActionsSegments_.clear();
    }
    lineBuffer_.append( data );
    if ( !lineBufferActionsSegments_.empty()
         && lineBufferActionsSegments_.back().generation == generation ) {
        lineBufferActionsSegments_.back().byteCount += data.size();
    }
    else {
        lineBufferActionsSegments_.push_back( { data.size(), generation } );
        LOG_DEBUG << "Buffered Actions lineage segment: eligible=" << generation.has_value()
                  << ", generation=" << generation.value_or( 0 ) << ", bytes=" << data.size();
    }
    qsizetype newlineIndex = lineBuffer_.indexOf( '\n' );
    while ( newlineIndex >= 0 ) {
        QByteArray lineBytes = lineBuffer_.left( newlineIndex );
        lineBuffer_.remove( 0, newlineIndex + 1 );
        auto remaining = newlineIndex + 1;
        std::optional<quint64> lineGeneration;
        bool firstSegment = true;
        while ( remaining > 0 && !lineBufferActionsSegments_.empty() ) {
            auto& segment = lineBufferActionsSegments_.front();
            const auto consumed = std::min( remaining, segment.byteCount );
            if ( firstSegment ) {
                lineGeneration = segment.generation;
                firstSegment = false;
            }
            else if ( lineGeneration != segment.generation ) {
                lineGeneration.reset();
            }
            remaining -= consumed;
            segment.byteCount -= consumed;
            if ( segment.byteCount == 0 ) {
                lineBufferActionsSegments_.pop_front();
            }
        }
        if ( remaining > 0 ) {
            LOG_ERROR << "Missing buffered Actions lineage for " << remaining << " bytes";
            lineGeneration.reset();
        }
        if ( lineBytes.endsWith( '\r' ) ) {
            lineBytes.chop( 1 );
        }
        // Consume metadata before signals: nested input must see the exact
        // lineage of the remaining bytes, including already-complete lines.
        handleIncomingLine( lineBytes, lineGeneration );
        if ( !safeSession ) {
            return;
        }
        newlineIndex = lineBuffer_.indexOf( '\n' );
    }
}

void StreamSession::appendToFile( const QByteArray& data )
{
    if ( appendSinkForTests_ && !data.isEmpty() ) {
        appendSinkForTests_( data );
    }
    if ( !worker_ || data.isEmpty() ) {
        return;
    }
#ifdef KLOGG_SHARED_SERIAL_WRITER
    const auto epoch = workerGeneration_;
    QPointer<SerialCaptureWorker> worker( worker_ );
    const auto invoked = QMetaObject::invokeMethod(
        worker,
        [ worker, epoch, data ] {
            if ( worker && worker->isCurrentEpoch( epoch ) )
                worker->appendToFile( data );
        },
        Qt::QueuedConnection );
#else
    const auto invoked = QMetaObject::invokeMethod( worker_, "appendToFile", Qt::QueuedConnection,
                                                    Q_ARG( QByteArray, data ) );
#endif
    if ( !invoked ) {
        LOG_ERROR << "Failed to append to capture file for " << settings_.portName.toStdString();
    }
}

bool StreamSession::isLoggingEnabled() const
{
    return loggingEnabled_;
}

void StreamSession::setLoggingEnabled( bool enabled )
{
    loggingEnabled_ = enabled;
    if ( worker_ ) {
#ifdef KLOGG_SHARED_SERIAL_WRITER
        const auto epoch = workerGeneration_;
        QPointer<SerialCaptureWorker> worker( worker_ );
        const auto invoked = QMetaObject::invokeMethod(
            worker,
            [ worker, epoch, enabled ] {
                if ( worker && worker->isCurrentEpoch( epoch, false ) )
                    worker->setLoggingEnabled( enabled );
            },
            Qt::QueuedConnection );
#else
        const auto invoked = QMetaObject::invokeMethod(
            worker_, "setLoggingEnabled", Qt::QueuedConnection, Q_ARG( bool, enabled ) );
#endif
        if ( !invoked ) {
            LOG_ERROR << "Failed to toggle logging state for " << settings_.portName.toStdString();
        }
    }
}

int StreamSession::responseCounter( int responseId ) const
{
    return responseCounters_.value( responseId, 0 );
}

QVariantList StreamSession::responseCounters() const
{
    QVariantList counters;
    const auto responses = ActionsManager::instance().effectiveResponses();
    for ( const auto& response : responses ) {
        QVariantMap counter;
        counter.insert( QStringLiteral( "responseId" ), response.id );
        counter.insert( QStringLiteral( "responseName" ), response.name );
        counter.insert( QStringLiteral( "count" ), responseCounter( response.id ) );
        counters.push_back( counter );
    }
    return counters;
}

void StreamSession::resetResponseCounter( int responseId )
{
    responseCounters_[ responseId ] = 0;
}

void StreamSession::resetAllResponseCounters()
{
    responseCounters_.clear();
}

void StreamSession::handleIncomingLine( const QByteArray& lineBytes,
                                        std::optional<quint64> generation )
{
    if ( lineBytes.isEmpty() ) {
        return;
    }

    const QPointer<StreamSession> safeSession = this;
    Q_EMIT lineObserved( lineBytes );
    if ( !safeSession ) {
        return;
    }

    if ( !generation || *generation != autoResponsesGeneration_ || !connectionOpen_
         || !settings_.useForActions || !settings_.autoResponsesEnabled
         || !ActionsManager::instance().autoResponsesEnabled() ) {
        LOG_DEBUG << "Automatic response matching skipped for " << settings_.portName.toStdString()
                  << ": tabEnabled=" << settings_.useForActions
                  << ", autoResponsesEnabled=" << settings_.autoResponsesEnabled
                  << ", globalEnabled=" << ActionsManager::instance().autoResponsesEnabled()
                  << ", observedEligible=" << generation.has_value()
                  << ", observedGeneration=" << generation.value_or( 0 )
                  << ", currentGeneration=" << autoResponsesGeneration_;
        return;
    }

    // Signal consumers may edit the repository while a match is being reported.
    const auto responses = ActionsManager::instance().effectiveResponses();
    if ( responses.isEmpty() ) {
        return;
    }

    const QString lineText = QString::fromLatin1( lineBytes );
    for ( const auto& response : responses ) {
        if ( *generation != autoResponsesGeneration_ || !connectionOpen_ || !settings_.useForActions
             || !settings_.autoResponsesEnabled
             || !ActionsManager::instance().autoResponsesEnabled() ) {
            LOG_DEBUG << "Automatic response matching cancelled after eligibility changed";
            break;
        }
        if ( !response.enabled ) {
            continue;
        }

        const auto match = matchResponseDefinition( response, lineBytes, lineText );
        if ( !match.matched ) {
            continue;
        }

        responseCounters_[ response.id ] = responseCounters_.value( response.id, 0 ) + 1;
        Q_EMIT responseMatched( response.id, response.name, responseCounters_.value( response.id ),
                                lineBytes, lineText );
        if ( !safeSession ) {
            return;
        }
        if ( *generation != autoResponsesGeneration_ || !connectionOpen_ || !settings_.useForActions
             || !settings_.autoResponsesEnabled
             || !ActionsManager::instance().autoResponsesEnabled() ) {
            LOG_DEBUG << "Response id=" << response.id
                      << " cancelled by its match observer; generation="
                      << autoResponsesGeneration_;
            return;
        }

        QString errorMessage;
        // A response that reports why it did not run (once per response: a refused process
        // step, programs not approved) is not logged again here on every line it matches.
        bool reported = false;
        if ( !executeResponseDefinition( this, response, match.captures, &errorMessage,
                                         match.lineText, &reported )
             && !reported ) {
            LOG_WARNING << "Failed to execute response action for " << response.name.toStdString()
                        << ": " << errorMessage.toStdString();
        }
        if ( !safeSession ) {
            return;
        }

        if ( response.response.snapshot ) {
            LOG_INFO << "Snapshot requested by response " << response.name.toStdString();
        }

        if ( response.response.stopCommunication ) {
            break;
        }
    }
}
