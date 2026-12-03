#include "serialcaptureworker.h"

#include <QDateTime>
#include <QIODevice>
#include <QJsonDocument>
#include <QJsonObject>
#include <QStringView>

#include "configuration.h"
#include "log.h"

namespace {
#ifndef KLOGG_SHARED_SERIAL_WRITER
QString previewHex( const QByteArray& data, int maxBytes = 128 )
{
    const auto slice = data.left( maxBytes );
    auto hex = QString::fromLatin1( slice.toHex( ' ' ) );
    if ( data.size() > maxBytes ) {
        hex.append( QStringLiteral( " ... (%1 bytes total)" ).arg( data.size() ) );
    }
    return hex;
}
#endif

QByteArray timestampPrefix( const SerialCaptureSettings& settings, QStringView direction )
{
    const auto ts = QDateTime::currentDateTime().toString( settings.timestampFormat );
    QString prefix = ts;
    prefix.append( ' ' );
    prefix.append( direction );
    prefix.append( QStringLiteral( " - " ) );
    return prefix.toUtf8();
}

} // namespace

QString serializeSerialCaptureSettings( const SerialCaptureSettings& settings )
{
    QJsonObject object;
    object.insert( QStringLiteral( "portName" ), settings.portName );
    object.insert( QStringLiteral( "baudRate" ), settings.baudRate );
    object.insert( QStringLiteral( "dataBits" ), static_cast<int>( settings.dataBits ) );
    object.insert( QStringLiteral( "parity" ), static_cast<int>( settings.parity ) );
    object.insert( QStringLiteral( "stopBits" ), static_cast<int>( settings.stopBits ) );
    object.insert( QStringLiteral( "flowControl" ), static_cast<int>( settings.flowControl ) );
    object.insert( QStringLiteral( "filePath" ), settings.filePath );
    object.insert( QStringLiteral( "addTimestamps" ), settings.addTimestamps );
    object.insert( QStringLiteral( "timestampFormat" ), settings.timestampFormat );
    object.insert( QStringLiteral( "logTransmits" ), settings.logTransmits );
    object.insert( QStringLiteral( "useForActions" ), settings.useForActions );
    const bool responsesEnabled = settings.useForActions && settings.autoResponsesEnabled;
    LOG_DEBUG << "Saving stream Actions state: port=" << settings.portName
              << " actions=" << settings.useForActions << " automatic=" << responsesEnabled
              << " normalized=" << ( responsesEnabled != settings.autoResponsesEnabled );
    object.insert( QStringLiteral( "autoResponsesEnabled" ), responsesEnabled );

    return QString::fromUtf8( QJsonDocument( object ).toJson( QJsonDocument::Compact ) );
}

std::optional<SerialCaptureSettings> deserializeSerialCaptureSettings( const QString& serialized )
{
    if ( serialized.trimmed().isEmpty() ) {
        return std::nullopt;
    }

    QJsonParseError parseError{};
    const auto document = QJsonDocument::fromJson( serialized.toUtf8(), &parseError );
    if ( parseError.error != QJsonParseError::NoError || !document.isObject() ) {
        return std::nullopt;
    }

    const auto object = document.object();
    SerialCaptureSettings settings;
    const auto& config = Configuration::get();

    settings.baudRate = static_cast<qint32>( config.defaultComBaudRate() );
    settings.dataBits = config.defaultComDataBits();
    settings.parity = config.defaultComParity();
    settings.stopBits = config.defaultComStopBits();
    settings.flowControl = config.defaultComFlowControl();
    settings.filePath = config.defaultComLogPath();
    settings.addTimestamps = config.defaultComTimestampEnabled();
    settings.timestampFormat = config.defaultComTimestampFormat();
    settings.logTransmits = config.defaultComLogTransmits();
    settings.useForActions = false;

    settings.portName = object.value( QStringLiteral( "portName" ) ).toString();
    if ( settings.portName.trimmed().isEmpty() ) {
        return std::nullopt;
    }

    settings.baudRate = object.value( QStringLiteral( "baudRate" ) ).toInt( settings.baudRate );
    settings.dataBits
        = static_cast<QSerialPort::DataBits>( object.value( QStringLiteral( "dataBits" ) )
                                                  .toInt( static_cast<int>( settings.dataBits ) ) );
    settings.parity = static_cast<QSerialPort::Parity>(
        object.value( QStringLiteral( "parity" ) ).toInt( static_cast<int>( settings.parity ) ) );
    settings.stopBits
        = static_cast<QSerialPort::StopBits>( object.value( QStringLiteral( "stopBits" ) )
                                                  .toInt( static_cast<int>( settings.stopBits ) ) );
    settings.flowControl = static_cast<QSerialPort::FlowControl>(
        object.value( QStringLiteral( "flowControl" ) )
            .toInt( static_cast<int>( settings.flowControl ) ) );
    settings.filePath = object.value( QStringLiteral( "filePath" ) ).toString( settings.filePath );
    settings.addTimestamps
        = object.value( QStringLiteral( "addTimestamps" ) ).toBool( settings.addTimestamps );
    settings.timestampFormat
        = object.value( QStringLiteral( "timestampFormat" ) ).toString( settings.timestampFormat );
    settings.logTransmits
        = object.value( QStringLiteral( "logTransmits" ) ).toBool( settings.logTransmits );
    settings.useForActions
        = object.value( QStringLiteral( "useForActions" ) ).toBool( settings.useForActions );
    const bool requestedResponses
        = object.value( QStringLiteral( "autoResponsesEnabled" ) ).toBool( settings.useForActions );
    settings.autoResponsesEnabled = settings.useForActions && requestedResponses;
    LOG_DEBUG << "Restored stream Actions state: port=" << settings.portName
              << " actions=" << settings.useForActions
              << " automatic=" << settings.autoResponsesEnabled
              << " normalized=" << ( requestedResponses != settings.autoResponsesEnabled );

    return settings;
}

SerialCaptureWorker::SerialCaptureWorker( SerialCaptureSettings settings, QObject* parent )
    : QObject( parent )
    , settings_( std::move( settings ) )
    , file_( settings_.filePath )
{
#ifdef KLOGG_SHARED_SERIAL_WRITER
    file_.setParent( this );
#endif
}

bool SerialCaptureWorker::switchCaptureFile( const QString& filePath, QString* errorMessage )
{
#ifdef KLOGG_SHARED_SERIAL_WRITER
    if ( stopping_ || ( writeContext_ && !isCurrentEpoch( writeContext_->epoch.generation ) )
         || !txRequestId_.isEmpty() ) {
        if ( errorMessage )
            *errorMessage = tr( "Serial capture is closing or has an unfinished TX record." );
        LOG_DEBUG << "Capture switch rejected: stale epoch or unfinished TX record";
        return false;
    }
#endif
    if ( filePath.trimmed().isEmpty() ) {
        if ( errorMessage != nullptr ) {
            *errorMessage = tr( "No capture file path selected." );
        }
        return false;
    }

    QFile nextFile( filePath );
    if ( !nextFile.open( QIODevice::WriteOnly | QIODevice::Append ) ) {
        if ( errorMessage != nullptr ) {
            *errorMessage = nextFile.errorString();
        }
        return false;
    }
    nextFile.close();

    if ( file_.isOpen() ) {
        file_.flush();
        file_.close();
    }

    file_.setFileName( filePath );
    if ( !file_.open( QIODevice::WriteOnly | QIODevice::Append ) ) {
        if ( errorMessage != nullptr ) {
            *errorMessage = file_.errorString();
        }
        return false;
    }

    settings_.filePath = filePath;
    atLineStart_ = true;
    flushCounter_ = 0;
    return true;
}

void SerialCaptureWorker::start()
{
#ifdef KLOGG_SHARED_SERIAL_WRITER
    startChecked();
#else
    LOG_DEBUG << "Starting serial capture for " << settings_.portName.toStdString();
    if ( stopping_ ) {
        LOG_DEBUG << "Serial capture start ignored: worker is already stopped";
        return;
    }

    if ( settings_.portName.isEmpty() ) {
        stopping_ = true;
        Q_EMIT errorOccurred( tr( "No COM port selected." ) );
        Q_EMIT finished();
        return;
    }

    if ( settings_.filePath.isEmpty() ) {
        stopping_ = true;
        Q_EMIT errorOccurred( tr( "No capture file path selected." ) );
        Q_EMIT finished();
        return;
    }

    if ( !file_.open( QIODevice::WriteOnly | QIODevice::Append ) ) {
        stopping_ = true;
        Q_EMIT errorOccurred( tr( "Failed to open capture file: %1" ).arg( file_.errorString() ) );
        Q_EMIT finished();
        return;
    }

    port_ = portFactory_ ? portFactory_( this ) : new QSerialPort( this );
    port_->setPortName( settings_.portName );
    port_->setBaudRate( settings_.baudRate );
    port_->setDataBits( settings_.dataBits );
    port_->setParity( settings_.parity );
    port_->setStopBits( settings_.stopBits );
    port_->setFlowControl( settings_.flowControl );
    atLineStart_ = true;
    flushCounter_ = 0;

    connect( port_, &QSerialPort::readyRead, this, &SerialCaptureWorker::onReadyRead );

    // open() emits errors synchronously. Handle its result once, after Qt finishes opening.
    if ( !port_->open( QIODevice::ReadWrite ) ) {
        const auto message
            = tr( "Failed to open %1: %2" ).arg( settings_.portName, port_->errorString() );
        LOG_WARNING << "Serial open failed for " << settings_.portName.toStdString()
                    << ", error=" << static_cast<int>( port_->error() ) << ": "
                    << message.toStdString();
        Q_EMIT errorOccurred( message );
        stop();
        return;
    }

    // Defer runtime-error cleanup until Qt has returned from the failing I/O operation.
    connect( port_, &QSerialPort::errorOccurred, this, &SerialCaptureWorker::onError,
             Qt::QueuedConnection );
    LOG_DEBUG << "Serial capture opened " << settings_.portName.toStdString();
#endif
}

void SerialCaptureWorker::stop()
{
#ifdef KLOGG_SHARED_SERIAL_WRITER
    stopChecked();
#else
    if ( stopping_ ) {
        LOG_DEBUG << "Serial capture stop ignored: worker is already stopped";
        return;
    }

    stopping_ = true;
    LOG_DEBUG << "Stopping serial capture for " << settings_.portName.toStdString();

    if ( port_ && port_->isOpen() ) {
        port_->close();
    }

    if ( file_.isOpen() ) {
        file_.flush();
        file_.close();
    }

    Q_EMIT finished();
    LOG_DEBUG << "Serial capture resources closed for " << settings_.portName.toStdString();
#endif
}

void SerialCaptureWorker::sendData( QByteArray data, bool sensitive )
{
#ifdef KLOGG_SHARED_SERIAL_WRITER
    Q_UNUSED( sensitive )
    LOG_DEBUG << "Unchecked serial write rejected, bytes=" << data.size();
#else
    if ( stopping_ || data.isEmpty() || !port_ || !port_->isOpen() ) {
        LOG_DEBUG << "Skipping COM write because the worker is stopping, payload is empty, or port "
                     "is closed";
        return;
    }

    if ( sensitive ) {
        LOG_INFO << "COM write to " << settings_.portName.toStdString()
                 << ", bytes: " << data.size() << ", payload: [REDACTED]";
    }
    else {
        LOG_INFO << "COM write to " << settings_.portName.toStdString()
                 << ", bytes: " << data.size() << ", hex: " << previewHex( data ).toStdString();
    }

    const auto written = port_->write( data );
    if ( written < 0 ) {
        Q_EMIT errorOccurred(
            tr( "Failed to write to %1: %2" ).arg( settings_.portName, port_->errorString() ) );
        return;
    }
    if ( written != data.size() ) {
        Q_EMIT errorOccurred( tr( "Partial write to %1: %2/%3 bytes." )
                                  .arg( settings_.portName )
                                  .arg( written )
                                  .arg( data.size() ) );
    }

    const bool confirmed = port_->waitForBytesWritten( 1000 );
    if ( !confirmed ) {
        Q_EMIT errorOccurred(
            tr( "Timed out writing to %1: %2" ).arg( settings_.portName, port_->errorString() ) );
    }

    // Only bytes the port confirmed are a transmission: a timed-out request is not logged.
    const auto sent = confirmedTransmission( data, written, confirmed );
    if ( sent.isEmpty() ) {
        LOG_WARNING << "COM write to " << settings_.portName.toStdString()
                    << " not confirmed; nothing logged as transmitted";
        return;
    }

    // Log the transmission before reporting it: the log view reloads on the file notice and
    // must find the [TX] line already in the file.
    logTransmission( sent, sensitive );
    Q_EMIT dataTransmitted( sensitive ? QByteArrayLiteral( "<redacted>" ) : sent );
#endif
}

QByteArray SerialCaptureWorker::confirmedTransmission( const QByteArray& data, qint64 written,
                                                       bool confirmed )
{
    if ( !confirmed || written <= 0 ) {
        return {};
    }
    return data.left( written );
}

void SerialCaptureWorker::reportFileWritten()
{
    Q_EMIT captureFileWritten( settings_.filePath );
}

#ifndef KLOGG_SHARED_SERIAL_WRITER
void SerialCaptureWorker::logTransmission( const QByteArray& data, bool sensitive )
{
    if ( loggingEnabled_ && settings_.logTransmits && file_.isOpen() ) {
        QByteArray toWrite;
        const auto observableData = sensitive ? QByteArrayLiteral( "<redacted>" ) : data;
        toWrite.reserve( observableData.size() + 64 );
        if ( settings_.addTimestamps ) {
            toWrite.append( timestampPrefix( settings_, QStringView( QStringLiteral( "[TX]" ) ) ) );
        }
        else {
            toWrite.append( "[TX] - " );
        }
        toWrite.append( observableData );
        if ( !observableData.endsWith( '\n' ) ) {
            toWrite.append( '\n' );
        }
        const auto logged = file_.write( toWrite );
        if ( logged != toWrite.size() ) {
            Q_EMIT errorOccurred( tr( "Failed to log TX to file." ) );
        }
        else {
            file_.flush();
            reportFileWritten();
        }
    }
}
#endif

void SerialCaptureWorker::appendToFile( QByteArray data )
{
#ifdef KLOGG_SHARED_SERIAL_WRITER
    if ( writeContext_ && !isCurrentEpoch( writeContext_->epoch.generation ) )
        return;
    QPointer<SerialCaptureWorker> guard( this );
    finishTxSegment();
    if ( !guard )
        return;
#endif
    if ( stopping_ || data.isEmpty() || !file_.isOpen() ) {
        return;
    }

    const auto written = file_.write( data );
    if ( written != data.size() ) {
        Q_EMIT errorOccurred( tr( "Failed to write capture file: %1" ).arg( file_.errorString() ) );
#ifdef KLOGG_SHARED_SERIAL_WRITER
        if ( !guard )
            return;
#endif
        stop();
        return;
    }
    file_.flush();
    reportFileWritten();
}

void SerialCaptureWorker::setLoggingEnabled( bool enabled )
{
#ifdef KLOGG_SHARED_SERIAL_WRITER
    if ( writeContext_ && !isCurrentEpoch( writeContext_->epoch.generation, false ) )
        return;
    QPointer<SerialCaptureWorker> guard( this );
    if ( !enabled )
        finishTxSegment();
    if ( !guard )
        return;
#endif
    loggingEnabled_ = enabled;
    if ( file_.isOpen() ) {
        file_.flush();
    }
}

void SerialCaptureWorker::onReadyRead()
{
#ifdef KLOGG_SHARED_SERIAL_WRITER
    if ( !readyPublished_ || !writeContext_
         || !isCurrentEpoch( writeContext_->epoch.generation, false ) )
        return;
    QPointer<SerialCaptureWorker> guard( this );
    finishTxSegment();
    if ( !guard )
        return;
#endif
    if ( stopping_ || !port_ ) {
        return;
    }

    const auto data = port_->readAll();
    if ( data.isEmpty() ) {
        return;
    }
#if defined( KLOGG_SHARED_SERIAL_WRITER ) && defined( KLOGG_ENABLE_TERMINAL )
    // Admit raw bytes for a terminal attachment as soon as they are read: before the capture
    // write (which may fail and stop the worker) and before the legacy publication (whose
    // observers may close or restart the session). Only queued signals are emitted here.
    publishTerminalRx( data );
#endif

    QByteArray toWrite;
    toWrite.reserve( data.size() + 64 );

    if ( settings_.addTimestamps ) {
        for ( const auto byte : data ) {
            if ( atLineStart_ ) {
                toWrite.append(
                    timestampPrefix( settings_, QStringView( QStringLiteral( "[RX]" ) ) ) );
                atLineStart_ = false;
            }
            toWrite.append( byte );
            if ( byte == '\n' ) {
                atLineStart_ = true;
            }
        }
    }
    else {
        toWrite.append( data );
#ifdef KLOGG_SHARED_SERIAL_WRITER
        atLineStart_ = data.endsWith( '\n' );
#endif
    }

    const bool hasNewline = data.contains( '\n' );
    if ( loggingEnabled_ ) {
        const auto written = file_.write( toWrite );
        if ( written != toWrite.size() ) {
            Q_EMIT errorOccurred(
                tr( "Failed to write capture file: %1" ).arg( file_.errorString() ) );
#ifdef KLOGG_SHARED_SERIAL_WRITER
            if ( !guard )
                return;
#endif
            stop();
            return;
        }
        if ( hasNewline || ++flushCounter_ >= 8 ) {
            file_.flush();
            flushCounter_ = 0;
            reportFileWritten();
        }
    }

    Q_EMIT dataReceived( data );
}

void SerialCaptureWorker::onError( QSerialPort::SerialPortError error )
{
#ifdef KLOGG_SHARED_SERIAL_WRITER
    if ( stopping_ || error == QSerialPort::NoError )
        return;
    LOG_WARNING << "Serial I/O error generation="
                << ( writeContext_ ? writeContext_->epoch.generation : 0 )
                << " error=" << static_cast<int>( error );
    failChecked( tr( "Serial I/O error (%1)." ).arg( static_cast<int>( error ) ) );
#else
    if ( stopping_ || error == QSerialPort::NoError ) {
        LOG_DEBUG << "Serial error ignored for " << settings_.portName.toStdString()
                  << ", error=" << static_cast<int>( error ) << ", stopping=" << stopping_;
        return;
    }

    const auto message = port_ ? port_->errorString() : tr( "Serial port error." );
    LOG_WARNING << "Serial I/O failed for " << settings_.portName.toStdString()
                << ", error=" << static_cast<int>( error ) << ": " << message.toStdString();
    Q_EMIT errorOccurred( message );
    stop();
#endif
}
