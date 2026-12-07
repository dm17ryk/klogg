// SPDX-License-Identifier: GPL-3.0-or-later
#include "analysissource.h"
#include "crawlerwidget.h"
#include "log.h"
#include "logdata.h"
#include "mainwindow.h"
#include "previewassembly.h"
#include "previewdecodersettings.h"
#include "previewservice.h"
#include "previewsource.h"
#include <QPointer>
#include <QRegularExpression>
#include <QSet>

CommanderResult MainWindow::commanderPreview( const CommanderRequest& request )
{
    const auto invalid = []( const QString& reason ) {
        LOG_DEBUG << "Preview command rejected reason=" << reason;
        return CommanderResult{ CommanderResultCode::InvalidRequest,
                                reason,
                                { { "reason", reason } } };
    };
    const auto& args = request.analysisArguments;
    const QSet<QString> allowed{ "text",       "line",          "previewName",
                                 "reassemble", "timeoutMs",     "decoder",
                                 "dissector",  "inputEncoding", "requestRevision",
                                 "resultLimitKiB" };
    for ( auto it = args.cbegin(); it != args.cend(); ++it )
        if ( !allowed.contains( it.key() ) )
            return invalid( "unknown_preview_option" );
    for ( const auto* key : { "decoder", "dissector", "inputEncoding", "requestRevision" } ) {
        if ( args.contains( key )
             && ( args.value( key ).userType() != QMetaType::QString
                  || args.value( key ).toString().size() > 128
                  || args.value( key ).toString().contains( QChar::Null ) ) )
            return invalid( QString( "invalid_%1" ).arg( key ) );
    }
    const auto decoder = args.value( "decoder", "auto" ).toString();
    if ( decoder != "auto" && decoder != "json" && decoder != "tshark" )
        return invalid( "invalid_decoder" );
    const auto inputEncoding = args.value( "inputEncoding" ).toString();
    if ( args.contains( "inputEncoding" ) && inputEncoding != "utf8" && inputEncoding != "hex"
         && inputEncoding != "base64" )
        return invalid( "invalid_encoding" );
    const auto dissector = args.value( "dissector" ).toString();
    static const QRegularExpression namedDissector( "\\A[A-Za-z][A-Za-z0-9_.-]{0,127}\\z" );
    if ( args.contains( "dissector" ) && !namedDissector.match( dissector ).hasMatch() )
        return invalid( "invalid_dissector" );
    if ( decoder == "json" && ( args.contains( "dissector" ) || args.contains( "inputEncoding" ) ) )
        return invalid( "unsupported_decoder_options" );
    std::optional<quint64> line;
    if ( args.contains( "line" ) ) {
        const auto text = args.value( "line" ).toString();
        static const QRegularExpression number( "^[1-9][0-9]{0,15}$" );
        if ( !number.match( text ).hasMatch()
             || args.value( "line" ).userType() == QMetaType::Bool )
            return invalid( "invalid_line" );
        line = text.toULongLong();
    }
    if ( args.contains( "reassemble" ) && args.value( "reassemble" ).userType() != QMetaType::Bool )
        return invalid( "invalid_reassemble" );
    const bool reassemble = args.value( "reassemble", true ).toBool();
    if ( args.contains( "previewName" )
         && args.value( "previewName" ).userType() != QMetaType::QString )
        return invalid( "invalid_preview_name" );
    int timeoutMs = 3000;
    if ( args.contains( "timeoutMs" ) ) {
        bool ok = false;
        timeoutMs = args.value( "timeoutMs" ).toString().toInt( &ok );
        if ( !ok || timeoutMs < 100 || timeoutMs > 10000
             || args.value( "timeoutMs" ).userType() == QMetaType::Bool
             || args.value( "timeoutMs" ).toDouble() != timeoutMs )
            return invalid( "invalid_timeout" );
    }
    // The largest TShark/Lua result for this request (#183), in KiB.
    int resultLimitKiB = 1024;
    if ( args.contains( "resultLimitKiB" ) ) {
        bool ok = false;
        resultLimitKiB = args.value( "resultLimitKiB" ).toString().toInt( &ok );
        if ( !ok || resultLimitKiB < 128 || resultLimitKiB > 4096
             || args.value( "resultLimitKiB" ).userType() == QMetaType::Bool
             || args.value( "resultLimitKiB" ).toDouble() != resultLimitKiB )
            return invalid( "invalid_result_limit" );
    }
    PreparedPreview prepared;
    QPointer<CrawlerWidget> crawler;
    std::weak_ptr<LogData> source;
    if ( args.contains( "text" ) ) {
        if ( args.value( "text" ).userType() != QMetaType::QString )
            return invalid( "invalid_text" );
        prepared = preparePreviewText( args.value( "text" ).toString(), line, reassemble );
    }
    else {
        if ( !line )
            return invalid( "line_required" );
        auto target = request;
        if ( !request.source.isEmpty() && !hasCommanderTabSelector( request ) ) {
            // U15b: a line names one source (focused tab, a tab or a file).
            QString tabId;
            if ( auto settled = resolvePreviewSource( request.source, &tabId ) )
                return *settled;
            target.source.clear();
            target.windowIndex.reset();
            target.tabId = tabId;
            if ( !tabId.isEmpty() && !crawlerWidgetByTabId( tabId ) && windowForTab_ ) {
                if ( auto* owner = windowForTab_( tabId ); owner && owner != this ) {
                    LOG_DEBUG << "Routing preview_message to the window of tab " << tabId;
                    return owner->executeCommanderRequest( target );
                }
            }
        }
        crawler = commanderTargetCrawler( target );
        if ( !crawler )
            return invalid( "source_not_found" );
        QString error;
        auto selected = crawler->analysisRequest( "sample", &error );
        if ( !selected )
            return invalid( error );
        source = selected->source;
        prepared = preparePreviewSource( selected->source, *line - 1, reassemble );
        prepared.source[ "windowId" ] = session_.windowId();
        prepared.source[ "tabId" ] = paneArea_->tabIdAt( paneArea_->indexOf( crawler ) );
    }
    if ( !prepared.error.isEmpty() )
        return invalid( prepared.error );
    QVariantMap result;
    const bool incomplete = assemblyBlocksDecoding( prepared.assembly );
    if ( incomplete ) {
        result = { { "state", "incomplete" },
                   { "available", false },
                   { "complete", false },
                   { "reason", prepared.assembly.value( "reason", "more_data_required" ) },
                   { "backend", "json_preview" } };
    }
    else {
        PreviewEvaluationRequest evaluation;
        evaluation.text = prepared.text;
        evaluation.previewName = args.value( "previewName" ).toString();
        // #291: a value the caller gives is the request's; without one the route's applies.
        evaluation.timeoutMs = timeoutMs;
        evaluation.timeoutFixed = args.contains( "timeoutMs" );
        evaluation.resultLimitKiB = resultLimitKiB;
        evaluation.resultLimitFixed = args.contains( "resultLimitKiB" );
        evaluation.decoder = decoder;
        evaluation.dissector = dissector;
        evaluation.inputEncoding = inputEncoding;
        evaluation.assemblyProtocol = prepared.assembly.value( "protocol" ).toString();
        evaluation.sessionOwner = crawler ? static_cast<QObject*>( crawler.data() ) : this;
        result = PreviewService::evaluateAndWait( std::move( evaluation ), crawler );
    }
    result[ "assembly" ] = prepared.assembly;
    result[ "source" ] = prepared.source;
    if ( prepared.text.size() <= 65536 && prepared.text.toUtf8().size() <= 65536 )
        result[ "inputText" ] = prepared.text;
    else {
        result[ "inputTextOmitted" ] = true;
        result[ "inputTextBytes" ] = prepared.text.toUtf8().size();
        LOG_DEBUG << "Preview command input echo omitted bytes="
                  << result.value( "inputTextBytes" ).toLongLong();
    }
    if ( args.contains( "requestRevision" ) )
        result[ "requestRevision" ] = args.value( "requestRevision" );
    if ( prepared.snapshot.available ) {
        const auto current = source.lock();
        if ( !crawler
             || !previewSourceStillCurrent( current, prepared.snapshot,
                                            prepared.validationPhysicalLine ) ) {
            result[ "historical" ] = true;
            result[ "state" ] = "failed";
            result[ "complete" ] = false;
            result[ "reason" ] = "source_invalidated";
        }
        else
            result[ "newerDataAvailable" ]
                = current->sourceSnapshot().revision != prepared.snapshot.revision;
    }
    result[ "tooltipHtml" ] = PreviewService::tooltipHtml( result );
    LOG_DEBUG << "Preview command completed request=" << result.value( "requestId" ).toString()
              << " state=" << result.value( "state" ).toString()
              << " source=" << prepared.snapshot.sourceId;
    const bool failed = result.value( "state" ) == "failed";
    return { failed ? CommanderResultCode::ExecutionFailed : CommanderResultCode::Success,
             failed ? result.value( "reason" ).toString() : QString(), result };
}

std::optional<CommanderResult> MainWindow::resolvePreviewSource( const QString& source,
                                                                 QString* tabId )
{
    const auto refused = []( const QString& reason, const QString& message ) {
        LOG_DEBUG << "Preview source rejected reason=" << reason;
        return CommanderResult{ CommanderResultCode::InvalidRequest,
                                message,
                                { { "reason", reason } } };
    };
    QString message;
    const auto parsed = AnalysisSource::parse( source, &message );
    if ( !parsed )
        return refused( "invalid_source", message );
    auto resolution = resolveAnalysisSource( *parsed, OpenSource::fromVariantList( toolSources() ),
                                             SourceRules::oneSource() );
    if ( parsed->kind == AnalysisSource::Kind::Focused && !resolution.ok() ) {
        // Without a listed focused tab, the window's current tab (if any) is used.
        tabId->clear();
        return std::nullopt;
    }
    if ( !resolution.ok() )
        return refused( resolution.reason, resolution.message );
    if ( !resolution.fileToOpen.isEmpty() ) {
        // The line can be read once the file has loaded, as in the analysis docks.
        if ( !loadFile( resolution.fileToOpen, false ) )
            return refused( "source_not_found",
                            tr( "Failed to open %1." ).arg( resolution.fileToOpen ) );
        return commanderSuccess( tr( "Opened %1. Preview the line again once it has loaded." )
                                     .arg( resolution.fileToOpen ),
                                 { { "opened", resolution.fileToOpen },
                                   { "state", "opening" },
                                   { "complete", false } } );
    }
    *tabId = resolution.tabIds.front();
    return std::nullopt;
}

CommanderResult MainWindow::previewSourceLine( const QString& source, quint64 line )
{
    QString tabId;
    if ( auto settled = resolvePreviewSource( source, &tabId ) )
        return *settled;
    QPointer<CrawlerWidget> crawler
        = tabId.isEmpty() ? currentCrawlerWidget() : crawlerWidgetByTabId( tabId );
    auto* owner = this;
    if ( !crawler && windowForTab_ ) {
        if ( auto* window = windowForTab_( tabId ); window && window != this ) {
            owner = window;
            crawler = window->crawlerWidgetByTabId( tabId );
        }
    }
    if ( !crawler )
        return { CommanderResultCode::NotFound,
                 tr( "The selected tab is closed." ),
                 { { "reason", "source_not_found" } } };
    QString error;
    auto selected = crawler->analysisRequest( "sample", &error );
    if ( !selected )
        return { CommanderResultCode::InvalidRequest, error, { { "reason", error } } };
    auto prepared = preparePreviewSource( selected->source, line - 1, true );
    if ( !prepared.error.isEmpty() )
        return { CommanderResultCode::InvalidRequest,
                 prepared.error,
                 { { "reason", prepared.error } } };
    prepared.source[ "windowId" ] = owner->session_.windowId();
    prepared.source[ "tabId" ] = owner->paneArea_->tabIdAt( owner->paneArea_->indexOf( crawler ) );
    LOG_DEBUG << "Preview window line source=" << source.toStdString() << " line=" << line
              << " tab=" << prepared.source.value( "tabId" ).toString().toStdString();
    sendPreparedToPreview( prepared, QStringLiteral( "auto" ) );
    return commanderSuccess( {}, { { "source", prepared.source }, { "line", line } } );
}

CommanderResult MainWindow::commanderPreviewDecoder( const CommanderRequest& request )
{
    auto& settings = PreviewDecoderSettings::instance();
    if ( request.action == CommanderAction::SetPreviewDecoder ) {
        QString error;
        if ( !settings.setConfiguration( request.analysisArguments, &error ) )
            return { CommanderResultCode::InvalidRequest, error, { { "reason", error } } };
        LOG_DEBUG << "Preview decoder command applied revision=" << settings.revision();
    }
    else {
        if ( !request.analysisArguments.isEmpty() )
            return { CommanderResultCode::InvalidRequest,
                     "unknown_preview_decoder_option",
                     { { "reason", "unknown_preview_decoder_option" } } };
        if ( request.action == CommanderAction::ShowPreviewDecoderSettings )
            showPreviewDecoderSettings();
    }
    return commanderSuccess(
        {}, { { "configuration", settings.configuration() },
              { "revision", settings.revision() },
              { "status",
                settings.configuration().value( "enabled" ).toBool() ? "enabled" : "disabled" } } );
}
