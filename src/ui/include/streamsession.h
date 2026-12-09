#pragma once

#include <QByteArray>
#include <QMap>
#include <QObject>
#include <QThread>
#include <QVariantList>

#include <deque>
#include <functional>
#include <optional>

#include "serialcaptureworker.h"
#ifdef KLOGG_SHARED_SERIAL_WRITER
#include "backendthreadretirement.h"
#include "streamsourceregistry.h"
#include <QTimer>
#include <functional>
#endif
#ifdef KLOGG_ENABLE_TERMINAL
#include "terminalcontroller.h"
#include <memory>
#endif

class StreamSession : public QObject {
    Q_OBJECT

public:
    explicit StreamSession( SerialCaptureSettings settings );
    ~StreamSession() override;

    void start();
    void stop( bool waitForCompletion = true );
    bool pauseConnection( QString* errorMessage = nullptr );
    bool resumeConnection( QString* errorMessage = nullptr );
    bool isConnectionOpen() const;
    bool hasActiveWorker() const
    {
        return started_;
    }
    bool isPaused() const;
    bool canResume() const;
    // True when no worker owns the serial port (it was never opened or has fully closed).
    bool isPortReleased() const;
    // Processes events until the port is released; false after `timeoutMs`.
    bool waitForPortRelease( int timeoutMs );
    static bool waitForCondition( const std::function<bool()>& condition, int timeoutMs );
    QString sourceDisplayName() const;
    QString filePath() const;
    const SerialCaptureSettings& captureSettings() const;
    bool actionsEnabled() const;
    void setActionsEnabled( bool enabled );
    quint64 actionsGeneration() const;
    bool autoResponsesEnabled() const;
    void setAutoResponsesEnabled( bool enabled );
    quint64 autoResponsesGeneration() const;
    bool startNewCaptureFile( const QString& filePath, QString* errorMessage = nullptr );
    void sendBytes( const QByteArray& data, bool sensitive = false );
#ifdef KLOGG_SHARED_SERIAL_WRITER
    // `dispatch` false admits the write but keeps it queued until dispatchActionWrites() or
    // cancelActionWrite(): an Action tells its observers of a send only once the writer admitted it
    // (UT03a), and an observer may still cancel that send (#277) before any byte leaves.
    DataResult<cilogg::communication::WriteObservation>
    submitActionWrite( const QByteArray&, bool, const cilogg::communication::ActionWriteStamp&,
                       bool dispatch = true );
    void dispatchActionWrites();
    // Withdraws an admitted Action write that was not dispatched yet; false when it was already
    // offered to the device (an observer's own send can dispatch the queue) or is unknown.
    bool cancelActionWrite( const QString& requestId );
    // False once the writer cancelled or failed the write (for example when arming input).
    bool actionWriteLive( const QString& requestId ) const;
#endif
    void notifyActionSend( int actionId, const QString& actionName, int stepIndex,
                           const QByteArray& data );
    void appendToFile( const QByteArray& data );
    bool isLoggingEnabled() const;
    void setLoggingEnabled( bool enabled );
    int responseCounter( int responseId ) const;
    QVariantList responseCounters() const;
    void resetResponseCounter( int responseId );
    void resetAllResponseCounters();
#ifdef KLOGG_ENABLE_TERMINAL
    // UT02a read-only terminal inspection of the received bytes. Presentation only: none of
    // these send bytes, change capture settings or open/close the connection.
    // UT03a armed input. Arming waits for the writer's mode change: in-flight work resolves first.
    enum class TerminalInputState { Disarmed, Arming, Armed, Disarming };
    static QString terminalInputStateName( TerminalInputState state );
    struct TerminalStatus {
        bool requested = false;
        bool automationPermitted = false;
        std::optional<terminal::AttachmentState> attachment;
        TerminalInputState inputState = TerminalInputState::Disarmed;
        bool inputPermitted = false;
        QString lastInputRefusal;
        // Typed bytes still queued when input was disarmed; they were not sent.
        quint64 discardedInputBytes = 0;
    };
    // Attach to the open connection from now on (no earlier history). Idempotent for the current
    // connection; reattaches with a fresh screen after a reconnect until detached.
    terminal::Result attachTerminal();
    // Stops inspection; the connection stays as it is.
    void detachTerminal();
    TerminalStatus terminalStatus() const;
    // The current connection's identity: endpoint id and generation (0 when never opened).
    terminal::Epoch terminalEpoch() const;
    // A continuation page (expectedRevision != 0) must name the attachment it continues:
    // revisions restart with every attachment, so a revision alone could match a new screen.
    terminal::Snapshot terminalScreen( int firstCell, int count, quint64 expectedRevision,
                                       const QString& expectedAttachmentId = {} ) const;
    // `automated` requests need the runtime automation permission of the current connection.
    terminal::Result resizeTerminal( const terminal::Epoch& epoch, terminal::Size size,
                                     bool automated );
    // The permission is never saved and ends with the connection or the attachment.
    terminal::Result setTerminalAutomationPermission( const terminal::Epoch& epoch, bool enabled );
    // Input operations of the attached terminal. `automated` requests need the runtime input
    // permission, which only the GUI grants; it is never saved and ends with the connection, the
    // attachment, or the permission's revocation (which also disarms). Typed bytes are private:
    // no capture line, no dataTransmitted, and the writer drops them once their write retired.
    terminal::Result setTerminalInput( const terminal::Epoch& epoch, bool enabled, bool automated );
    terminal::Result setTerminalInputPermission( const terminal::Epoch& epoch, bool enabled );
    // UTF-8 text as typed (control characters included). Needs the armed state.
    terminal::Result sendTerminalText( const terminal::Epoch& epoch, const QString& text,
                                       bool automated );
    terminal::Result sendTerminalKey( const terminal::Epoch& epoch, terminal::Key key, bool shift,
                                      bool control, bool alt, bool automated );
    // One write: line ends become CR, then the model adds bracketed-paste markers when the device
    // enabled them. More than one line needs `confirmMultiline`; too long a paste is refused.
    terminal::Result pasteTerminalText( const terminal::Epoch& epoch, const QString& text,
                                        bool confirmMultiline, bool automated );
#endif

public Q_SLOTS:
    void closeConnection();

Q_SIGNALS:
    void errorOccurred( const QString& message );
    void connectionClosed();
    void connectionOpened();
    void actionsEnabledChanged( bool enabled );
    void autoResponsesEnabledChanged( bool enabled );
    void dataObserved( const QByteArray& dataBytes );
    void dataTransmitted( const QByteArray& dataBytes );
    // The capture file `filePath` grew (received or transmitted bytes were written to it). The
    // view of that file reloads on this instead of waiting for the file system to report the
    // change, which on Windows can take seconds for a file that stays open for writing. The path
    // is the file the bytes went to, even when the capture has moved to a new file since.
    void captureFileUpdated( const QString& filePath );
    void lineObserved( const QByteArray& lineBytes );
    void actionSent( int actionId, const QString& actionName, int stepIndex,
                     const QByteArray& dataBytes );
    void responseMatched( int responseId, const QString& responseName, int counter,
                          const QByteArray& lineBytes, const QString& lineText );
    void captureFileChanged( const QString& oldFilePath, const QString& newFilePath );
#ifdef KLOGG_ENABLE_TERMINAL
    // Coalesced: at most one is pending. Read the state/screen again when it arrives.
    void terminalChanged();
#endif

private:
    void updateActionState( bool actionsEnabled, bool autoResponsesEnabled, const char* operation );
    void startInternal( bool resetResponseCounters );
    void setupWorker();
    void connectCaptureFileWritten();
    void setConnectionClosed();
    bool canOpenConfiguredCapture( QString* errorMessage ) const;
    void handleIncomingLine( const QByteArray& lineBytes, std::optional<quint64> generation );

private Q_SLOTS:
    void handleDataReceived( const QByteArray& data );

private:
    friend struct StreamSessionTestAccess;
#ifdef KLOGG_SHARED_SERIAL_WRITER
    void startChecked( bool resetResponseCounters );
    void stopChecked( bool waitForCompletion );
    void setupCheckedWorker();
    void completeThreadRetirement( quint64 generation );
    void finalizeResolvedWrite( const QString&, const cilogg::communication::WriteObservation& );
    bool publishWriteFailures();
    void closeCheckedConnection();
    void acceptBackendReady( quint64 generation );
    void acceptBackendData( quint64 generation, const QByteArray&, bool transmitted );
    void acceptWriteSnapshot( cilogg::communication::BackendWriteSnapshotPtr );
    qint64 writerNow() const;
    void driveWrites( bool retry = false );
    void publishWritePolicy();
    void finishWriterBackend();
    bool initializeWriter( quint64 generation );
#ifdef KLOGG_ENABLE_TERMINAL
    void connectTerminalSignals( quint64 generation );
    void startTerminalAttachment();
    void detachWorkerTerminal();
    void closeTerminalAttachment();
    void acceptTerminalAttached( quint64 generation, const QString& attachmentId );
    void acceptTerminalRx( terminal::RxDeliveryPtr delivery );
    void acceptTerminalOverflow( quint64 generation, const QString& attachmentId );
    void acceptTerminalLoss( quint64 generation, const QString& attachmentId,
                             const QString& reason );
    void advanceTerminalRx();
    void notifyTerminalChanged();
    terminal::Result checkTerminalInput( const terminal::Epoch& epoch, bool automated,
                                         bool requireArmed );
    terminal::Result refuseTerminalInput( terminal::Status status, const char* reason );
    terminal::Result submitTerminalInput( const QByteArray& bytes );
    // Moves the writer's mode towards the wanted input state; called whenever writes advance.
    void reconcileTerminalInput();
    void revokeTerminalInput( const char* reason );
    TerminalInputState terminalInputState() const;
    std::unique_ptr<terminal::TerminalController> terminal_;
    terminal::Size terminalSize_;
    bool terminalRequested_ = false;
    bool terminalAutomationPermitted_ = false;
    bool terminalInputWanted_ = false;
    bool terminalInputPermitted_ = false;
    QString lastInputRefusal_;
    quint64 discardedInputBytes_ = 0;
    TerminalInputState notifiedInputState_ = TerminalInputState::Disarmed;
    bool terminalAdvanceScheduled_ = false;
    bool terminalNotificationPending_ = false;
#endif
    std::function<bool( QString* )> capturePreflight_;
    // Write deadlines: computed here, checked by the worker's driver against the same clock.
    const std::shared_ptr<cilogg::communication::WriterClock> writerClock_
        = std::make_shared<cilogg::communication::WriterClock>();
    // How long an admitted write may wait before it is dropped. Tests that are not about the
    // deadline raise it, so a stalled CI runner cannot drop their writes (#283).
    static constexpr qint64 DefaultWriteBudgetNs = 1000000000; // 1 s
    qint64 writeBudgetNs_ = DefaultWriteBudgetNs;
    StreamSourceRegistry* registry_ = &StreamSourceRegistry::get();
    const StreamLimits writeLimits_ = *StreamLimits::fromDefinition( {} ).value;
    const QString writerEndpointId_ = QUuid::createUuid().toString( QUuid::WithoutBraces );
    std::shared_ptr<cilogg::communication::StreamWritePolicyPublication> writePolicy_
        = std::make_shared<cilogg::communication::StreamWritePolicyPublication>();
    std::unique_ptr<cilogg::communication::SharedWriter> writer_;
    std::optional<SerialEndpointLease> serialLease_;
    std::shared_ptr<BackendThreadRetirement> threadRetirement_;
    struct WriteMetadata {
        cilogg::communication::ActionWriteStamp stamp;
        qint64 deadlineNs = 0;
        bool sensitive = false;
        bool redactionPublished = false;
        bool offered = false;
        bool finalizationQueued = false;
        bool failurePublished = false;
        // UT03a: typed terminal input. No Actions stamp applies, and its bytes are private.
        bool manual = false;
        // An automated write that arming the terminal input cancelled; reported once.
        bool cancelledByInput = false;
    };
    QHash<QString, WriteMetadata> writeMetadata_;
    cilogg::communication::SerialWriteEnvelopePtr currentOffer_;
    QTimer writeTimer_;
    quint64 writeRequestSequence_ = 0;
    quint64 lastWriteDelivery_ = 0;
    quint64 acceptedTicket_ = 0;
    quint64 appliedWritten_ = 0;
    qint64 retryAtNs_ = 0;
    int retryDelayMs_ = 10;
    bool backendRetired_ = true;
    bool closePublished_ = true;
    bool destroying_ = false;
    bool writePolicyExhausted_ = false;
#endif
    // Test-only: makes the serial worker (one with a fake port in tests); unset in production.
    std::function<SerialCaptureWorker*( SerialCaptureSettings )> workerFactory_;
    // Test-only, for tests without a serial device; never set in production. In the default
    // build it REPLACES the hand-off to the worker's sendData; with KLOGG_SHARED_SERIAL_WRITER it
    // OBSERVES each write the checked writer admitted (the real path continues).
    std::function<void( const QByteArray&, bool )> transportSinkForTests_;
    // Test-only, never set in production: OBSERVES what appendToFile is asked to add to the
    // capture file (a response's comment or marker), worker or not; the real path continues.
    std::function<void( const QByteArray& )> appendSinkForTests_;

    SerialCaptureSettings settings_;
    quint64 actionsGeneration_ = 0;
    quint64 autoResponsesGeneration_ = 0;
    QThread thread_;
    SerialCaptureWorker* worker_ = nullptr;
    quint64 workerGeneration_ = 0;
    QMetaObject::Connection threadFinishedConnection_;
    bool started_ = false;
    bool stopping_ = false;
    bool connectionOpen_ = false;
    bool paused_ = false;
    bool loggingEnabled_ = true;
    QByteArray lineBuffer_;
    struct BufferedActionsSegment {
        qsizetype byteCount;
        std::optional<quint64> generation;
    };
    // Coalesce adjacent chunks with identical eligibility. A line spanning any
    // ineligible or different generation segment is observation-only.
    std::deque<BufferedActionsSegment> lineBufferActionsSegments_;
    QMap<int, int> responseCounters_;
};
