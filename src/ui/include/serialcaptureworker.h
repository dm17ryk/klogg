#pragma once

#include <QByteArray>
#include <QFile>
#include <QObject>
#include <QSerialPort>
#include <functional>
#include <optional>
#ifdef KLOGG_SHARED_SERIAL_WRITER
#include "backendthreadretirement.h"
#include "serialwritedriver.h"
#endif
#if defined( KLOGG_SHARED_SERIAL_WRITER ) && defined( KLOGG_ENABLE_TERMINAL )
#include "serialreadbridge.h"
#include <memory>
#endif

struct SerialCaptureSettings {
    QString portName;
    qint32 baudRate = 115200;
    QSerialPort::DataBits dataBits = QSerialPort::Data8;
    QSerialPort::Parity parity = QSerialPort::NoParity;
    QSerialPort::StopBits stopBits = QSerialPort::OneStop;
    QSerialPort::FlowControl flowControl = QSerialPort::NoFlowControl;
    QString filePath;
    bool addTimestamps = false;
    QString timestampFormat = QStringLiteral( "dd/MM/yyyy HH:mm:ss.zzz" );
    bool logTransmits = false;
    bool useForActions = false;
    bool autoResponsesEnabled = true;
};

QString serializeSerialCaptureSettings( const SerialCaptureSettings& settings );
std::optional<SerialCaptureSettings> deserializeSerialCaptureSettings( const QString& serialized );

class SerialCaptureWorker : public QObject {
    Q_OBJECT

public:
    explicit SerialCaptureWorker( SerialCaptureSettings settings, QObject* parent = nullptr );
    bool switchCaptureFile( const QString& filePath, QString* errorMessage = nullptr );

    // The part of a transmission that may be logged and reported as sent: the bytes the port
    // accepted, and nothing when the write was not confirmed (failed or timed out).
    static QByteArray confirmedTransmission( const QByteArray& data, qint64 written,
                                             bool confirmed );

public Q_SLOTS:
    void start();
    void stop();
    void sendData( QByteArray data, bool sensitive = false );
    void appendToFile( QByteArray data );
    void setLoggingEnabled( bool enabled );

Q_SIGNALS:
#ifdef KLOGG_SHARED_SERIAL_WRITER
    void backendReady();
    void backendSnapshot( cilogg::communication::BackendWriteSnapshotPtr snapshot );
#endif
#if defined( KLOGG_SHARED_SERIAL_WRITER ) && defined( KLOGG_ENABLE_TERMINAL )
    // UT02a read-only terminal attachment: the start of its bytes, one bounded delivery at a
    // time, and one metadata-only notice when its bounds were exceeded.
    void terminalRxAttached( quint64 generation, const QString& attachmentId );
    void terminalRxDelivered( terminal::RxDeliveryPtr delivery );
    void terminalRxOverflowed( quint64 generation, const QString& attachmentId );
    // The connection stopped with received bytes still queued for the attachment.
    void terminalRxLost( quint64 generation, const QString& attachmentId );
    // The worker could not start the attachment (stopping, or a newer connection).
    void terminalRxRefused( quint64 generation, const QString& attachmentId );
#endif
    void errorOccurred( const QString& message );
    void finished();
    void dataReceived( const QByteArray& data );
    void dataTransmitted( const QByteArray& data );
    // Bytes were written and flushed to the capture file `filePath` (the file active when they
    // were written).
    void captureFileWritten( const QString& filePath );

private Q_SLOTS:
    void onReadyRead();
    void onError( QSerialPort::SerialPortError error );

private:
    friend struct SerialCaptureWorkerTestAccess;
    // Test-only: makes the serial port (a fake device in tests); unset in production.
    std::function<QSerialPort*( QObject* )> portFactory_;
    void reportFileWritten();
#ifndef KLOGG_SHARED_SERIAL_WRITER
    // Appends a [TX] line for `data` to the capture file when transmits are logged.
    void logTransmission( const QByteArray& data, bool sensitive );
#endif
#ifdef KLOGG_SHARED_SERIAL_WRITER
    friend class StreamSession;
    void startChecked();
    void stopChecked();
    void failChecked( const QString& message );
    bool isCurrentEpoch( quint64 generation, bool requireReady = true ) const;
    void submitWriteOffer( cilogg::communication::SerialWriteEnvelopePtr, bool sensitive );
    void acknowledgeWriteProgress( const cilogg::communication::WriteEpoch&, quint64 sequence );
    void finalizeWritePresentation( const cilogg::communication::WriteEpoch&, const QString& id );
    void captureWrittenPrefix( const QByteArray&, const QString& id );
    void finishTxSegment();
    std::optional<cilogg::communication::SerialWriteContext> writeContext_;
    std::shared_ptr<BackendThreadRetirement> threadRetirement_;
    std::unique_ptr<cilogg::communication::SerialWriteDriver> writeDriver_;
#ifdef KLOGG_ENABLE_TERMINAL
    void attachTerminalRx( const terminal::Epoch& epoch, const QString& attachmentId );
    void acknowledgeTerminalRx( const terminal::Epoch& epoch, const QString& attachmentId,
                                quint64 sequence );
    void detachTerminalRx( const terminal::Epoch& epoch, const QString& attachmentId );
    void publishTerminalRx( const QByteArray& data );
    void deliverTerminalRx();
    std::unique_ptr<cilogg::terminalrx::Admission> terminalRx_;
#endif
    QString txRequestId_;
    bool txSensitive_ = false;
    bool txPrivate_ = false;
    bool txSegmentOpen_ = false;
    bool txEndsInNewline_ = true;
    bool txRedactionLogged_ = false;
    bool readyPublished_ = false;
    bool closingStarted_ = false;
#endif
    SerialCaptureSettings settings_;
    QSerialPort* port_ = nullptr;
    QFile file_;
    int flushCounter_ = 0;
    bool stopping_ = false;
    bool atLineStart_ = true;
    bool loggingEnabled_ = true;
};
