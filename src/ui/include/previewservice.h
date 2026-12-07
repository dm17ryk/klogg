// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <QByteArray>
#include <QMap>
#include <QString>
#include <QVariantMap>
#include <QVector>
#include <functional>

#include "previewconfig.h"

class QObject;
class QProcess;
struct PreviewEvaluationRequest {
    QString text;
    QString previewName;
    QByteArray definitions;
    // The request's budget. #291: unless the caller fixed it (`timeoutFixed`), the route the
    // request resolves to may set its own (`timeoutMs` of a preview or protocol route), and this
    // one applies when it does not.
    int timeoutMs = 3000;
    bool timeoutFixed = false;
    // Set by the native caller; never accepted from a Commander/MCP request.
    QString executable;
    QString decoder = "auto";
    QString dissector;
    QString inputEncoding;
    QString assemblyProtocol;
    // The largest TShark/Lua result body this request accepts, in KiB (#183): 128 to 4096.
    // #291: the same for the result limit and a route's `resultLimitKiB`.
    int resultLimitKiB = 1024;
    bool resultLimitFixed = false;
    // #291: the previewer's remembered budgets, by route key (PreviewService::routeKey: route key
    // -> {timeoutMs, resultLimitKiB}): before the route's own, after a fixed one.
    QVariantMap rememberedBudgets;
    QObject* sessionOwner = nullptr;
};

class PreviewService {
public:
    using Completion = std::function<void( QVariantMap )>;
    // The `detail` of a `no_dissector` failure (#228): what would apply, and that none does.
    // Explicit TShark ignores Python routes, so it names TShark routes only.
    static constexpr const char* NoDissectorText
        = "No dissector applies: the line was not assembled into a message with a TShark "
          "protocol route, no TShark preview route matches it (Python routes do not apply to "
          "TShark), and no default dissector is set.";
    // The definitions evaluation uses: the user's previews and the enabled packs' previews
    // (PreviewManager::effective()). Empty when they exceed the service's limits.
    static QByteArray definitions();
    // #291: the key of the route a result was decoded through, as its `budget.route` gives it:
    // "protocol:<assembly protocol>" for an assembly protocol route, "preview:<preview name>" for
    // a preview's (also one only the default dissector decodes). A result with no route has an
    // empty one.
    static QString routeKey( const QString& protocol, const QString& previewName );
    // The same serialization and limits for any set of previews and blocks: 128 previews, 4,096
    // blocks, the text, entry and depth bounds and 1 MiB. Empty when a limit is exceeded.
    static QByteArray definitionsFor( const QVector<PreviewDefinition>& previews,
                                      const QMap<QString, PreviewFieldSpec>& blocks,
                                      const QString& revision = {} );
    static QProcess* evaluate( QObject* owner, PreviewEvaluationRequest request, Completion done );
    static QVariantMap evaluateAndWait( PreviewEvaluationRequest request,
                                        QObject* cancellationOwner = nullptr );
    static void cancel( QProcess* process );
    // Requests not finished yet. A cancelled request keeps its place until the event loop has
    // reaped its worker (the limit counts worker processes); evaluate() refuses a third one with
    // "preview_busy". Application thread only, like evaluate().
    static int activeRequestCount();
    static QString tooltipHtml( const QVariantMap& result );
    // Which limit cut a limited result, and by how much (#183), e.g. "390 of 768 rows: result
    // limit 1024 KiB, the whole result needs 1650 KiB". Empty when the result names no limit.
    static QString limitText( const QVariantMap& result );
    // E16b: the Python decoder that decoded `result`, "<pack-id>/<decoder-id>", followed by its
    // pack's name while that pack is enabled; empty for another backend. Plain text.
    static QString pythonDecoderLabel( const QVariantMap& result );
    // Issue #268: why the TShark/Lua engine failed, beyond its reason (`engineDetails`): one line
    // with the stage and the stage times ("TShark still starting: the next preview uses it",
    // "Lua error while TShark started (start 11.4 s)"), and the end of TShark's diagnostics. Empty
    // when the result has none. Plain text.
    static QString engineDetailLine( const QVariantMap& result );
    static QString engineDiagnostics( const QVariantMap& result );
    static int workerMain( int argc, char* argv[] );
};
