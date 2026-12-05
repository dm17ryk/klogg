// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <QJsonObject>
#include <QList>
#include <QObject>
#include <QPair>
#include <QPointer>
#include <QStringList>
#include <QVariantMap>
#include <functional>

namespace cilogg::preview::detail {
// Client-level explicit and bundled choices retain precedence over this PATH fallback, which
// follows pythonruntime::pathInterpreterCandidates() (python.exe before launcher scripts).
QString findPythonOnPath();
// The interpreter a preview worker runs with: CILOGG_SCRIPT_PYTHON, a bundled interpreter, then
// PATH. Empty when none is found.
QString previewPython();
} // namespace cilogg::preview::detail

// The supervised preview worker transport of MD03a, shared by the TShark/Lua backend and the
// Python decoder backend (MD03b): one persistent Python worker per preview owner (channel), at
// most two warm workers, each in a process group (Unix) or job object (Windows) that ends its
// descendants. Requests and responses are four-byte big-endian length-prefixed JSON frames.
// A deadline, a cancellation, a configuration change or a protocol error retires the worker; the
// next request starts a new one.
class PreviewWorkerClient : public QObject {
public:
    using Completion = std::function<void( QVariantMap )>;
    struct Backend {
        QString name;          // the results' `backend`
        QString operation;     // the requests' `op`
        QString offsetSpace;   // the results' `offsetSpace`
        QString script;        // the resource that runs the worker
        QStringList resources; // every resource the worker needs, the script included
        // Whether a response is valid for request `id` (beyond the frame and JSON checks).
        std::function<bool( const QJsonObject&, const QString& )> validResponse;
        // The failure reasons a worker survives (a Python decoder's own failures). Any other
        // failed response ends the worker, as the worker exits after it: the next request
        // starts a new one instead of reaching the exiting process.
        QStringList survivedFailures;
        // The largest response body the host reads from this backend's worker.
        int responseLimit = 128 * 1024;
        // Issue #268: how long a worker may take to answer its first request (its engine
        // starting cold), or 0 when the request's own deadline applies. A first request past its
        // deadline then fails with `engine_starting` while the worker goes on starting; its late
        // answer is dropped and the next request finds it warm. The worker is told the budget as
        // `startTimeoutMs`. CILOGG_PREVIEW_START_TIMEOUT_MS (0 to MaxStartTimeoutMs; 0 turns it
        // off) replaces it, for a slow computer or a test.
        int startTimeoutMs = 0;
    };
    // The largest start budget (START_TIMEOUT_LIMIT_MS of message_decoder_preview_worker.py).
    static constexpr int MaxStartTimeoutMs = 60000;

    ~PreviewWorkerClient() override;
    // Ends request `requestId`: its worker is retired, except a worker still starting cold whose
    // request ends at its deadline (`reason` "timeout" with a start budget): it goes on starting.
    // Returns the reason the request failed with: `reason`, or `engine_starting` for that worker.
    QString cancel( const QString& requestId, const QString& reason = "cancelled" );
    void reset();
    const Backend& backend() const
    {
        return backend_;
    }

protected:
    PreviewWorkerClient( QObject* parent, Backend backend );
    // Sends `fields` (the backend's request members) with `payload`, the deadline and the ID.
    void submit( QObject* sessionOwner, const QVariantMap& fields, const QByteArray& payload,
                 int timeoutMs, const QString& requestId, Completion done );

private:
    class Session;
    QVariantMap failure( const QString& reason ) const;
    // The backend's start budget now (#268), or 0 for none.
    int startTimeoutMs() const;
    Backend backend_;
    QList<Session*> sessions_;
    // Review of #285: the failure a worker answered after its starting request had ended at its
    // deadline (a Lua error while TShark started), for the owner's next request, once.
    QList<QPair<QPointer<QObject>, QVariantMap>> lateFailures_;
    quint64 clock_ = 0;
};
