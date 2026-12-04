// SPDX-License-Identifier: GPL-3.0-or-later
#include "previewworkerclient.h"
#include "log.h"
#include "previewdecodersettings.h"
#include "pythonruntime.h"
#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QPointer>
#include <QProcess>
#include <QTemporaryDir>
#include <QTimer>
#include <QtEndian>
#include <algorithm>
#include <utility>
#ifdef Q_OS_WIN
#include <windows.h>
#else
#include <signal.h>
#include <unistd.h>
#endif

// Q_INIT_RESOURCE must resolve the generated global symbol for static-library linkage.
static void initializePreviewDecoderResources()
{
    Q_INIT_RESOURCE( preview_decoder );
}

namespace cilogg::preview::detail {
QString findPythonOnPath()
{
    // The python.exe rules of the plugins (#141): native interpreters before launcher scripts
    // such as a pyenv-win shim, Microsoft Store aliases last.
    for ( const auto& candidate : cilogg::pythonruntime::pathInterpreterCandidates() ) {
        const QFileInfo info( candidate );
        if ( info.isAbsolute() && info.isFile() && info.isExecutable() ) {
            LOG_DEBUG << "Preview Python runtime selected source=path launcher_script="
                      << cilogg::pythonruntime::isLauncherScript( candidate );
            return info.absoluteFilePath();
        }
    }
    LOG_WARNING << "Preview Python PATH discovery found no executable runtime";
    return {};
}

QString previewPython()
{
    QStringList candidates;
    // An explicit native-host environment override matches PluginManager's runtime selection.
    candidates << qEnvironmentVariable( "CILOGG_SCRIPT_PYTHON" );
    candidates << cilogg::pythonruntime::bundledInterpreterCandidates(
        QCoreApplication::applicationDirPath() );
    int candidateIndex = 0;
    for ( const auto& candidate : candidates ) {
        const QFileInfo info( candidate );
        const char* origin = candidateIndex == 0 ? "override" : "bundled";
        const bool absolute = info.isAbsolute();
        const bool file = info.isFile();
        const bool executable = info.isExecutable();
        if ( absolute && file && executable ) {
            LOG_DEBUG << "Preview Python runtime selected source=" << origin
                      << " candidate=" << candidateIndex;
            return info.absoluteFilePath();
        }
        LOG_DEBUG << "Preview Python candidate rejected source=" << origin
                  << " candidate=" << candidateIndex << " empty=" << candidate.isEmpty()
                  << " absolute=" << absolute << " file=" << file << " executable=" << executable;
        ++candidateIndex;
    }
    LOG_DEBUG << "Preview Python explicit/bundled candidates unavailable; resolving PATH";
    return findPythonOnPath();
}
} // namespace cilogg::preview::detail

namespace {
constexpr int RequestLimit = 256 * 1024;
constexpr int DiagnosticLimit = 64 * 1024;
// Review of #285: beyond the budget the worker gives a request it received late, how long the host
// waits for that answer before it takes the worker as hung.
constexpr int DrainGraceMs = 5000;

class OwnedPreviewProcess : public QProcess {
public:
    explicit OwnedPreviewProcess( QObject* parent )
        : QProcess( parent )
    {
#if !defined( Q_OS_WIN ) && QT_VERSION >= QT_VERSION_CHECK( 6, 0, 0 )
        setChildProcessModifier( [] {
            if ( ::setsid() == -1 )
                ::_exit( 127 );
        } );
#endif
    }
    ~OwnedPreviewProcess() override
    {
        terminateOwned();
        if ( state() != NotRunning )
            waitForFinished( 1000 ); // Bounded shutdown fallback only.
#ifdef Q_OS_WIN
        if ( job_ )
            CloseHandle( job_ );
#endif
    }
    bool establishOwnership()
    {
#ifdef Q_OS_WIN
        job_ = CreateJobObjectW( nullptr, nullptr );
        if ( !job_ )
            return false;
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
        limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        const auto child = OpenProcess( PROCESS_SET_QUOTA | PROCESS_TERMINATE, FALSE,
                                        static_cast<DWORD>( processId() ) );
        const bool ok = child
                        && SetInformationJobObject( job_, JobObjectExtendedLimitInformation,
                                                    &limits, sizeof( limits ) )
                        && AssignProcessToJobObject( job_, child );
        if ( child )
            CloseHandle( child );
        return ok;
#else
        const auto pid = static_cast<pid_t>( processId() );
        if ( pid <= 0 || ::getpgid( pid ) != pid )
            return false;
        group_ = pid;
        return true;
#endif
    }
    void terminateOwned()
    {
#ifdef Q_OS_WIN
        if ( job_ )
            TerminateJobObject( job_, 1 );
#else
        if ( group_ > 0 ) {
            ::kill( -group_, SIGKILL );
            group_ = 0;
        }
#endif
        if ( state() != NotRunning )
            kill();
    }
    bool descendantsStopped() const
    {
#ifdef Q_OS_WIN
        if ( !job_ )
            return true;
        JOBOBJECT_BASIC_ACCOUNTING_INFORMATION info{};
        return QueryInformationJobObject( job_, JobObjectBasicAccountingInformation, &info,
                                          sizeof( info ), nullptr )
               && info.ActiveProcesses == 0;
#else
        return true; // SIGKILL was sent to the verified owned group before parent reaping.
#endif
    }
#if !defined( Q_OS_WIN ) && QT_VERSION < QT_VERSION_CHECK( 6, 0, 0 )
protected:
    void setupChildProcess() override
    {
        if ( ::setsid() == -1 )
            ::_exit( 127 );
    }
#endif
private:
#ifdef Q_OS_WIN
    HANDLE job_ = nullptr;
#else
    pid_t group_ = 0;
#endif
};
} // namespace

class PreviewWorkerClient::Session : public QObject {
public:
    Session( PreviewWorkerClient* pool, QObject* channel )
        : QObject( pool )
        , pool_( pool )
        , owner( channel )
        , process( new OwnedPreviewProcess( this ) )
    {
        connect( channel, &QObject::destroyed, this, [ this ] { retire( "cancelled" ); } );
        timeout.setSingleShot( true );
        connect( &timeout, &QTimer::timeout, this, [ this ] { end( "timeout" ); } );
        // #268: a worker that has not answered within its start budget is not starting, it hangs.
        starting.setSingleShot( true );
        connect( &starting, &QTimer::timeout, this, [ this ] {
            if ( !warm )
                retire( "start_timeout" );
        } );
        // Review of #285: a warm worker whose answer to a request sent late never comes hangs.
        draining.setSingleShot( true );
        connect( &draining, &QTimer::timeout, this, [ this ] {
            if ( detached && warm )
                retire( "worker_failure" );
        } );
        connect( process, &QProcess::started, this, [ this ] {
            if ( retired ) {
                // Cancellation can race an asynchronous start; never leave the late child idle.
                process->terminateOwned();
                return;
            }
            if ( !process->establishOwnership() ) {
                LOG_WARNING << "Preview worker ownership rejected";
                retire( "process_ownership_failed" );
                return;
            }
            owned = true;
            LOG_DEBUG << "Preview worker owned backend=" << pool_->backend_.name
                      << " pid=" << process->processId();
            send();
        } );
        connect( process, &QProcess::readyReadStandardOutput, this, [ this ] { read(); } );
        connect( process, &QProcess::readyReadStandardError, this,
                 [ this ] { drainDiagnostics(); } );
        connect( process, &QProcess::errorOccurred, this, [ this ]( QProcess::ProcessError error ) {
            if ( error == QProcess::FailedToStart )
                retire( "worker_start_failed" );
        } );
        connect( process, QOverload<int, QProcess::ExitStatus>::of( &QProcess::finished ), this,
                 [ this ]( int, QProcess::ExitStatus ) {
                     if ( !retired ) {
                         read();
                         retire( "worker_failure" );
                     }
                     cleanup();
                 } );
    }
    ~Session() override
    {
        // Destroy process/tree ownership before removing materialized resources.
        retired = true;
        completion = {};
        QObject::disconnect( process, nullptr, this, nullptr );
        delete process;
    }
    void drainDiagnostics()
    {
        if ( retired )
            return;
        process->setReadChannel( QProcess::StandardError );
        const bool overflow = process->bytesAvailable() > DiagnosticLimit - diagnostics;
        diagnostics
            += process->read( qMax<qint64>( 0, DiagnosticLimit + 1 - diagnostics ) ).size();
        process->setReadChannel( QProcess::StandardOutput );
        if ( overflow || diagnostics > DiagnosticLimit )
            retire( "diagnostic_limit" );
    }
    bool submit( const QVariantMap& fields, const QByteArray& payload, int timeoutMs,
                 const QString& identity, Completion callback )
    {
        id = identity;
        completion = std::move( callback );
        diagnostics = 0;
        requestTimeoutMs = timeoutMs;
        timeout.start( timeoutMs );
        auto request = fields;
        request.insert( QVariantMap{ { "version", 1 },
                                     { "id", id },
                                     { "op", pool_->backend_.operation },
                                     { "payloadBase64", QString::fromLatin1( payload.toBase64() ) },
                                     { "timeoutMs", timeoutMs } } );
        // #268: a worker not warm yet may take its start budget for the request that starts it.
        const int startBudget = pool_->startTimeoutMs();
        if ( !warm && startBudget > timeoutMs )
            request.insert( "startTimeoutMs", startBudget );
        const auto body
            = QJsonDocument( QJsonObject::fromVariantMap( request ) ).toJson( QJsonDocument::Compact );
        if ( body.size() > RequestLimit ) {
            retire( "request_limit" );
            return false;
        }
        char header[ 4 ];
        qToBigEndian<quint32>( static_cast<quint32>( body.size() ), header );
        pending = QByteArray( header, 4 ) + body;
        // A worker launched already, also one still starting (review of #285: a request that
        // came before `started`, after the one that launched it ended at its deadline): the frame
        // waits for send(), which `started` and the late answer call.
        if ( process->state() != QProcess::NotRunning ) {
            send();
            return true;
        }
        if ( !workspace.isValid() ) {
            retire( "workspace_unavailable" );
            return false;
        }
        for ( const auto& name : pool_->backend_.resources ) {
            if ( !QFile::copy( QStringLiteral( ":/preview_decoder/" ) + name,
                               workspace.filePath( name ) ) ) {
                retire( "resource_unavailable" );
                return false;
            }
        }
        const auto python = cilogg::preview::detail::previewPython();
        if ( python.isEmpty() ) {
            retire( "python_unavailable" );
            return false;
        }
        LOG_DEBUG << "Preview worker starting backend=" << pool_->backend_.name
                  << " request=" << id << " request_bytes=" << body.size()
                  << " start_budget_ms=" << startBudget;
        // The start is counted from the launch: on Windows start() itself takes its time.
        startedAt.start();
        process->start( python, { "-I", "-S", "-u", workspace.filePath( pool_->backend_.script ),
                                  "--workspace", workspace.path() } );
        if ( startBudget > timeoutMs )
            starting.start( startBudget );
        return true;
    }
    // Ends the current request with `reason` (#268). A worker still starting within its start
    // budget is not retired at the request's deadline: the request fails with `engine_starting`,
    // and the worker's late answer is dropped (read()), so the next request finds it warm.
    // A request's own end (its deadline or the user's cancellation, review of #285) never retires
    // a worker that is starting, a worker whose answer to a request sent late is being drained, or
    // one that never received the request: only the request ends. Any other reason (a settings
    // change, a protocol error) retires the worker.
    QString end( const QString& reason )
    {
        if ( retired )
            return reason;
        const bool timedOut = reason == QLatin1String( "timeout" );
        const bool requestEnd = timedOut || reason == QLatin1String( "cancelled" );
        const auto finishRequest = [ this, &reason ]( const char* why ) {
            timeout.stop();
            LOG_INFO << "Preview worker request ended backend=" << pool_->backend_.name
                     << " request=" << id << " reason=" << reason << " (" << why
                     << "); worker kept";
            auto done = std::move( completion );
            completion = {};
            done( pool_->failure( reason ) );
            return reason;
        };
        if ( requestEnd && !completion && ( id == warmedBy || id == keptLate ) ) {
            // Its answer, the first of the worker or one to a request sent late, came just after
            // its deadline: the request ends, but the worker is warm and stays.
            LOG_INFO << "Preview worker answered request late backend=" << pool_->backend_.name
                     << " request=" << id << "; kept warm";
            return reason;
        }
        if ( requestEnd && completion && id == drainable ) {
            // A request that waited behind the start, sent only when the worker was warm: its
            // answer is dropped when it comes (within its own budget and a grace period).
            drainable.clear();
            staleId = id;
            detached = true;
            draining.start( requestTimeoutMs + DrainGraceMs );
            return finishRequest( "its answer is drained" );
        }
        if ( requestEnd && completion && detached && ( warm || !timedOut ) ) {
            // A request queued behind the start or a drained answer: it was never sent.
            pending.clear();
            return finishRequest( "never sent" );
        }
        if ( requestEnd && !warm && starting.isActive() ) {
            if ( !completion )
                return timedOut ? QStringLiteral( "engine_starting" ) : reason; // Still starting.
            if ( !timedOut ) {
                // The user moved on while the worker starts: it goes on starting for the next
                // request, and the answer to this one is dropped.
                staleId = id;
                stalePending = std::exchange( pending, {} );
                detached = true;
                return finishRequest( "the worker goes on starting" );
            }
            timeout.stop();
            if ( detached )
                pending.clear(); // A request that waited for the worker: never sent now.
            else {
                staleId = id;
                // Its deadline came before the worker process started (review of #285): its
                // frame is still unsent, and the worker needs it to start (it answers it late).
                stalePending = std::exchange( pending, {} );
            }
            detached = true;
            LOG_INFO << "Preview worker still starting at the request's deadline backend="
                     << pool_->backend_.name << " request=" << id
                     << " start_budget_left_ms=" << starting.remainingTime();
            auto done = std::move( completion );
            completion = {};
            auto failed = pool_->failure( QStringLiteral( "engine_starting" ) );
            failed.insert( "stage", "session_start" );
            // How long it has been starting so far (#285 review): the worker reports nothing yet.
            failed.insert( "timings", QVariantMap{ { "coldStart", true },
                                                   { "startMs", startedAt.elapsed() } } );
            done( std::move( failed ) );
            return QStringLiteral( "engine_starting" );
        }
        retire( reason );
        return reason;
    }
    void send()
    {
        if ( retired || !owned )
            return;
        // A request submitted while the worker is still answering the one that started it waits
        // for that answer (read()): the worker reads its requests one by one. The request that
        // starts it is sent even after its deadline (#268).
        auto& frame = detached ? stalePending : pending;
        if ( frame.isEmpty() )
            return;
        if ( process->bytesAvailable() || !output.isEmpty() ) {
            retire( "worker_protocol_error" );
            return;
        }
        if ( process->write( frame ) != frame.size() ) {
            retire( "worker_io_error" );
            return;
        }
        LOG_DEBUG << "Preview worker request sent id=" << ( detached ? staleId : id )
                  << " bytes=" << frame.size();
        frame.clear();
    }
    void read()
    {
        if ( retired ) {
            return;
        }
        // Only an answer to a pending request, or the late one to the request that started the
        // worker (#268).
        if ( !completion && !detached ) {
            retire( "worker_protocol_error" );
            return;
        }
        const qint64 limit = pool_->backend_.responseLimit;
        if ( process->bytesAvailable() > limit + 4 - output.size() ) {
            retire( "result_limit" );
            return;
        }
        output += process->read( limit + 5 - output.size() );
        if ( output.size() < 4 )
            return;
        const auto size = qFromBigEndian<quint32>( output.constData() );
        if ( !size || size > limit ) {
            retire( "result_limit" );
            return;
        }
        if ( output.size() < static_cast<qint64>( size ) + 4 )
            return;
        if ( output.size() != static_cast<qint64>( size ) + 4 ) {
            retire( "worker_protocol_error" );
            return;
        }
        QJsonParseError error;
        const auto document = QJsonDocument::fromJson( output.mid( 4 ), &error );
        if ( error.error != QJsonParseError::NoError || !document.isObject()
             || !pool_->backend_.validResponse( document.object(), detached ? staleId : id ) ) {
            retire( "worker_protocol_error" );
            return;
        }
        drainDiagnostics();
        if ( retired )
            return;
        auto response = document.object().toVariantMap();
        output.clear();
        const bool survived
            = response.value( "state" ) == "completed"
              || pool_->backend_.survivedFailures.contains( response.value( "reason" ).toString() );
        if ( detached ) {
            // The late answer to the request that started the worker: its request ended at its
            // deadline, so it is dropped; the worker is warm now (#268).
            detached = false;
            draining.stop();
            LOG_INFO << "Preview worker answered after starting backend=" << pool_->backend_.name
                     << " request=" << staleId << " state=" << response.value( "state" ).toString()
                     << " reason=" << response.value( "reason" ).toString()
                     << " timings="
                     << QJsonDocument( QJsonObject::fromVariantMap(
                                           response.value( "timings" ).toMap() ) )
                            .toJson( QJsonDocument::Compact );
            // Only a failure of a cold start is the session's (a warm worker's session_start
            // failure is a settings change, review of #285).
            // The worker's own end of the start budget is not the session's failure either: the
            // host's start_timeout retires it, and the next request starts again.
            const bool startFailure
                = response.value( "stage" ) == QLatin1String( "session_start" )
                  && response.value( "timings" ).toMap().value( "coldStart" ).toBool()
                  && response.value( "reason" ) != QLatin1String( "execution_timeout" );
            if ( !survived && !startFailure ) {
                // A failure of that request's own message (no dissector for it, text2pcap, a
                // decode error): it says nothing about the next request's (review of #285).
                retire( "worker_failure" );
                return;
            }
            if ( !survived ) {
                // The engine failed while it started (a Lua error, review of #285). Its failure,
                // with its stage, times and diagnostics, goes to the request that waited for it,
                // or else to the owner's next request, so that the user sees why, instead of a
                // new cold start that ends the same way.
                auto failed = pool_->failure( response.value( "reason" ).toString() );
                for ( const auto* key : { "stage", "timings", "diagnostics" } ) {
                    if ( response.contains( key ) )
                        failed.insert( key, response.value( key ) );
                }
                auto done = std::move( completion );
                completion = {};
                if ( !done && owner )
                    pool_->lateFailures_.append( { owner, failed } );
                retire( "worker_failure" );
                if ( done )
                    done( std::move( failed ) );
                return;
            }
            warm = true;
            starting.stop();
            // A request that waited for it is sent now, late in its budget: its deadline drains
            // its answer instead of retiring the worker just warmed (review of #285).
            const bool waited = !pending.isEmpty();
            send();
            if ( waited && !retired )
                drainable = id;
            return;
        }
        timeout.stop();
        if ( id == drainable ) {
            // Answered within its deadline; an overdue delivery of it keeps the worker (review of
            // #285).
            drainable.clear();
            keptLate = id;
        }
        if ( survived ) {
            if ( !warm )
                warmedBy = id;
            warm = true;
            starting.stop();
        }
        LOG_DEBUG << "Preview worker response id=" << id
                  << " fields=" << response.value( "fields" ).toList().size()
                  << " state=" << response.value( "state" ).toString()
                  << " reason=" << response.value( "reason" ).toString()
                  << " diagnostic_bytes=" << diagnostics;
        auto done = std::move( completion );
        completion = {};
        if ( !survived )
            retire( "worker_failure" );
        done( std::move( response ) );
    }
    void retire( const QString& reason )
    {
        if ( retired )
            return;
        retired = true;
        timeout.stop();
        starting.stop();
        draining.stop();
        process->terminateOwned();
        LOG_DEBUG << "Preview worker retiring backend=" << pool_->backend_.name
                  << " reason=" << reason << " request=" << id;
        auto done = std::move( completion );
        completion = {};
        if ( done )
            done( pool_->failure( reason ) );
        if ( process->state() == QProcess::NotRunning )
            cleanup();
    }
    void cleanup()
    {
        if ( process->state() != QProcess::NotRunning )
            return;
        if ( !process->descendantsStopped() ) {
            QTimer::singleShot( 20, this, [ this ] { cleanup(); } );
            return;
        }
        deleteLater();
    }
    PreviewWorkerClient* pool_;
    QPointer<QObject> owner;
    OwnedPreviewProcess* process;
    QTemporaryDir workspace;
    QTimer timeout;
    // #268: the start budget of a worker that has not answered yet, and since when it starts.
    QTimer starting;
    QElapsedTimer startedAt;
    // Review of #285: how long the host waits for the drained answer, and the current request's
    // budget it is based on.
    QTimer draining;
    int requestTimeoutMs = 0;
    // A request sent late (drainable) that was answered: an overdue delivery keeps the worker.
    QString keptLate;
    Completion completion;
    QByteArray pending, output;
    QString id;
    // The request that started the worker and ended at its deadline (#268), while its answer is
    // still due.
    QString staleId;
    // Its frame while the worker process has not started yet (review of #285).
    QByteArray stalePending;
    // A request that waited behind the start and was sent when the worker became warm (review of
    // #285): its deadline drains its answer instead of retiring the worker.
    QString drainable;
    // The request whose answer made the worker warm (review of #285): a timeout for it after its
    // answer (an overdue delivery) keeps the worker.
    QString warmedBy;
    quint64 used = 0;
    qint64 diagnostics = 0;
    bool retired = false;
    bool owned = false;
    // The worker has answered a request (#268): its engine is warm.
    bool warm = false;
    // The worker still owes the answer to `staleId` (#268).
    bool detached = false;
};

PreviewWorkerClient::PreviewWorkerClient( QObject* parent, Backend backend )
    : QObject( parent )
    , backend_( std::move( backend ) )
{
    initializePreviewDecoderResources();
    connect( &PreviewDecoderSettings::instance(), &PreviewDecoderSettings::changed, this,
             &PreviewWorkerClient::reset );
    connect( QCoreApplication::instance(), &QCoreApplication::aboutToQuit, this,
             &PreviewWorkerClient::reset );
}
PreviewWorkerClient::~PreviewWorkerClient()
{
    const auto sessions = sessions_;
    for ( auto* session : sessions ) {
        QObject::disconnect( session, nullptr, this, nullptr );
        delete session;
    }
    sessions_.clear();
}
int PreviewWorkerClient::startTimeoutMs() const
{
    if ( backend_.startTimeoutMs <= 0 )
        return 0;
    // A slower or faster start for this computer (or a test), within the worker's own limit.
    bool ok = false;
    const auto value = qEnvironmentVariableIntValue( "CILOGG_PREVIEW_START_TIMEOUT_MS", &ok );
    return ok ? qBound( 0, value, MaxStartTimeoutMs ) : backend_.startTimeoutMs;
}
QVariantMap PreviewWorkerClient::failure( const QString& reason ) const
{
    return { { "version", 1 },
             { "backend", backend_.name },
             { "state", "failed" },
             { "reason", reason },
             { "available", false },
             { "complete", false },
             { "limited", false },
             { "offsetSpace", backend_.offsetSpace },
             { "messageCompleteness", "not_reported" },
             { "messageIntegrity", "not_reported" },
             { "fields", QVariantList{} } };
}
void PreviewWorkerClient::submit( QObject* owner, const QVariantMap& fields,
                                  const QByteArray& payload, int timeoutMs, const QString& id,
                                  Completion done )
{
    if ( !owner )
        owner = QCoreApplication::instance();
    if ( !owner || timeoutMs < 1 || timeoutMs > 10000 || payload.isEmpty()
         || payload.size() > 65536 ) {
        done( failure( !owner ? "application_unavailable"
                       : payload.isEmpty() || payload.size() > 65536 ? "input_limit"
                                                                     : "invalid_timeout" ) );
        return;
    }
    // The failure an engine of this owner's answered late while it started (review of #285):
    // this request gets it once, with its details, instead of another cold start.
    for ( auto late = lateFailures_.begin(); late != lateFailures_.end(); ) {
        if ( !late->first ) {
            late = lateFailures_.erase( late );
            continue;
        }
        if ( late->first == owner ) {
            auto failed = late->second;
            lateFailures_.erase( late );
            LOG_INFO << "Preview worker gives the failure it answered while starting backend="
                     << backend_.name << " request=" << id
                     << " reason=" << failed.value( "reason" ).toString();
            done( std::move( failed ) );
            return;
        }
        ++late;
    }
    Session* selected = nullptr;
    QList<Session*> warm;
    for ( auto* session : sessions_ ) {
        if ( session->retired )
            continue;
        warm << session;
        if ( session->owner == owner )
            selected = session;
    }
    if ( selected && selected->completion ) {
        done( failure( "preview_busy" ) );
        return;
    }
    if ( !selected && warm.size() >= 2 ) {
        std::sort( warm.begin(), warm.end(),
                   []( Session* a, Session* b ) { return a->used < b->used; } );
        const auto idle
            = std::find_if( warm.begin(), warm.end(), []( Session* s ) {
                  // A worker still starting (its request ended at its deadline) is not idle
                  // (review of #285): evicting it would start the next request cold again.
                  return !s->completion && !s->detached;
              } );
        if ( idle == warm.end() ) {
            done( failure( "preview_busy" ) );
            return;
        }
        ( *idle )->retire( "idle_evicted" );
    }
    if ( !selected ) {
        selected = new Session( this, owner );
        sessions_ << selected;
        connect( selected, &QObject::destroyed, this,
                 [ this, selected ] { sessions_.removeAll( selected ); } );
    }
    selected->used = ++clock_;
    selected->submit( fields, payload, timeoutMs, id, std::move( done ) );
}
QString PreviewWorkerClient::cancel( const QString& id, const QString& reason )
{
    QString applied = reason;
    const auto sessions = sessions_;
    for ( auto* session : sessions )
        if ( !session->retired && session->id == id ) {
            // Delivery may reject an overdue success after read() moved the callback.
            // The last identity still owns this channel until a new submit replaces it.
            LOG_DEBUG << "Preview worker cancellation id=" << id << " reason=" << reason
                      << " pending=" << static_cast<bool>( session->completion );
            applied = session->end( reason );
        }
    return applied;
}
void PreviewWorkerClient::reset()
{
    // New settings may have fixed the Lua: a failure kept from before is not given.
    lateFailures_.clear();
    const auto sessions = sessions_;
    for ( auto* session : sessions )
        session->retire( "configuration_changed" );
}
