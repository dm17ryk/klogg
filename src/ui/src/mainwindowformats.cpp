// Copyright (C) 2026 CILogg contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Format profiles (F02b): the application's profile registry, stored next to the settings file,
// and the list_formats / get_format / validate_format / put_format commands. The CLI, the native
// MCP, the Python client and (later) the profile dock all run the same operations through here.
#include "analysisjob.h"
#include "analysissource.h"
#include "crawlerwidget.h"
#include "formatoperations.h"
#include "formatprofilestore.h"
#include "log.h"
#include "logdata.h"
#include "mainwindow.h"
#include "persistentinfo.h"
#include "sourceformat.h"

#include <QDir>
#include <QFileInfo>
#include <QMutex>
#include <QMutexLocker>
#include <QPointer>
#include <QTextCodec>
#include <memory>

using namespace cilogg::logformat;

namespace {
QString formatProfilesPath()
{
    const auto settingsFile = PersistentInfo::getSettings( app_settings{} ).fileName();
    return QFileInfo( settingsFile ).absoluteDir().filePath( QStringLiteral( "format_profiles.json" ) );
}

// The registry and its store, loaded once, the first time a format command needs them. A store
// that is not fully understood is kept: the first save copies it to a .bak before replacing it.
struct ApplicationFormats {
    LogFormatRegistry registry;
    FormatProfileStore store{ formatProfilesPath() };
};
ApplicationFormats& applicationFormats()
{
    static ApplicationFormats formats;
    static QMutex loading;
    static bool loaded = false;
    QMutexLocker lock( &loading );
    if ( !loaded ) {
        loaded = true;
        for ( const auto& warning : formats.store.load( formats.registry ) )
            LOG_WARNING << "Format profile store: " << warning;
        LOG_INFO << "Format profiles loaded: " << formats.registry.list().size();
    }
    return formats;
}
} // namespace

CommanderResult MainWindow::commanderFormats( const CommanderRequest& request )
{
    auto& formats = applicationFormats();
    const auto operation = commanderActionToString( request.action );
    const auto result = executeFormatOperation( formats.registry, operation, request.analysisArguments, [ &formats ] {
        const auto saved = formats.store.save( formats.registry );
        if ( saved.ok && !formats.store.lastBackup().isEmpty() ) {
            LOG_WARNING << "Format profile store: kept the previous file as " << formats.store.lastBackup();
        }
        return saved;
    } );
    // Braces: the log macros expand to an if statement of their own.
    if ( !result.ok ) {
        LOG_DEBUG << "Format operation rejected operation=" << operation
                  << " reason=" << result.payload.value( QStringLiteral( "reason" ) ).toString();
    }
    else if ( result.payload.contains( QStringLiteral( "persistError" ) ) ) {
        LOG_WARNING << "Format profile store not written: "
                    << result.payload.value( QStringLiteral( "persistError" ) ).toString();
    }
    return { result.ok ? CommanderResultCode::Success : CommanderResultCode::InvalidRequest,
             result.ok ? QString{} : result.payload.value( QStringLiteral( "reason" ) ).toString(),
             result.payload };
}

namespace {
CommanderResult sourceFormatFailure( CommanderResultCode code, const QVariantMap& payload )
{
    const auto reason = payload.value( QStringLiteral( "reason" ) ).toString();
    LOG_DEBUG << "Source format command rejected reason=" << reason;
    return { code, payload.value( QStringLiteral( "message" ), reason ).toString(), payload };
}
CommanderResult sourceFormatFailure( const QString& reason, const QString& message = {} )
{
    QVariantMap payload{ { QStringLiteral( "reason" ), reason } };
    if ( !message.isEmpty() )
        payload.insert( QStringLiteral( "message" ), message );
    return sourceFormatFailure( reason == QLatin1String( "source_not_found" )
                                    ? CommanderResultCode::NotFound
                                    : CommanderResultCode::InvalidRequest,
                                payload );
}

// Detection reads the source the way the analysis jobs do (LogData::readAnalysisBlock): the line
// ends are frozen to the request's snapshot and sized and read under one index lock, so a line
// still growing at the end of the file is read only up to the snapshot's watermark and never
// beyond maxRawBytes. The text is the source as stored, without the display prefilter, which is
// what the analysis tools and record extraction parse, and keeps 4 raw bytes per decoded byte a
// true bound. A source closed, reloaded or truncated, or a short or undecodable read, is
// unreadable (nullopt), never a budget stop and never placeholder text.
ReadSourceLines readerFor( std::shared_ptr<LogData> logData, SourceSnapshot snapshot )
{
    struct DecoderState {
        QByteArray codec;
        std::unique_ptr<QTextDecoder> decoder;
    };
    auto state = std::make_shared<DecoderState>();
    return [ logData, snapshot, state ]( quint64 first, quint64 count,
                                         qint64 maxRawBytes ) -> std::optional<std::vector<QString>> {
        AnalysisLimits limits;
        limits.batchLines = static_cast<int>( std::min<quint64>( count, 256 ) );
        limits.batchBytes = std::min<qint64>( maxRawBytes, DetectRequest::MaxReadBytes );
        limits.recordBytes = limits.batchBytes;
        if ( limits.batchLines < 1 || limits.batchBytes < 1 )
            return std::vector<QString>{};
        const auto block = logData->readAnalysisBlock( snapshot, first, limits );
        if ( block.error == QLatin1String( "record_limit" ) )
            return std::vector<QString>{}; // the line at `first` does not fit maxRawBytes
        if ( block.retry || !block.error.isEmpty() || block.nextLine <= first )
            return std::nullopt;
        // One decoder across the reads of a detection, as the source is read in order.
        if ( !state->decoder ) {
            auto* codec = QTextCodec::codecForName( block.codec );
            const auto name = block.codec.toUpper();
            // As preview: a stateful codec, or UTF-16/32 without its BOM, cannot start mid-file.
            if ( !codec
                 || ( first > 0
                      && ( name.contains( "2022" ) || name == "UTF-7" || name.startsWith( "HZ" )
                           || name == "UTF-16" || name == "UTF-32" ) ) )
                return std::nullopt;
            state->codec = block.codec;
            state->decoder.reset( codec->makeDecoder() );
        }
        else if ( block.codec != state->codec ) {
            return std::nullopt; // the source's encoding changed under the snapshot
        }
        const auto text = state->decoder->toUnicode( block.bytes );
        auto decoded = text.split( QLatin1Char( '\n' ) );
        if ( text.endsWith( QLatin1Char( '\n' ) ) )
            decoded.removeLast();
        if ( static_cast<quint64>( decoded.size() ) != block.nextLine - first )
            return std::nullopt;
        std::vector<QString> lines;
        lines.reserve( static_cast<std::size_t>( decoded.size() ) );
        for ( auto& line : decoded ) {
            if ( line.endsWith( QChar::CarriageReturn ) )
                line.chop( 1 );
            lines.push_back( std::move( line ) );
        }
        return lines;
    };
}
} // namespace

CommanderResult MainWindow::commanderSourceFormat( const CommanderRequest& request )
{
    // A `source` names one tab (focused, tab:<id> or file:<path>); an explicit tab selector wins.
    auto target = request;
    if ( !request.source.isEmpty() && !hasCommanderTabSelector( request ) ) {
        QString message;
        const auto parsed = AnalysisSource::parse( request.source, &message );
        if ( !parsed )
            return sourceFormatFailure( QStringLiteral( "invalid_source" ), message );
        const auto resolution = resolveAnalysisSource(
            *parsed, OpenSource::fromVariantList( toolSources() ), SourceRules::oneSource() );
        target.source.clear();
        target.windowIndex.reset();
        // Without a listed focused tab, the window's current tab (if any) is used.
        if ( parsed->kind != AnalysisSource::Kind::Focused || resolution.ok() ) {
            if ( !resolution.ok() )
                return sourceFormatFailure( resolution.reason, resolution.message );
            if ( !resolution.fileToOpen.isEmpty() )
                return sourceFormatFailure( QStringLiteral( "source_not_found" ),
                                            tr( "%1 is not open." ).arg( resolution.fileToOpen ) );
            target.tabId = resolution.tabIds.front();
            if ( !crawlerWidgetByTabId( target.tabId ) && windowForTab_ ) {
                if ( auto* owner = windowForTab_( target.tabId ); owner && owner != this ) {
                    LOG_DEBUG << "Routing " << commanderActionToString( request.action )
                              << " to the window of tab " << target.tabId;
                    return owner->executeCommanderRequest( target );
                }
            }
        }
    }
    QPointer<CrawlerWidget> crawler = commanderTargetCrawler( target );
    if ( !crawler )
        return sourceFormatFailure( QStringLiteral( "source_not_found" ),
                                    tr( "No tab matches the request." ) );

    auto& formats = applicationFormats();
    QVariantMap source{ { QStringLiteral( "windowId" ), session_.windowId() },
                        { QStringLiteral( "tabId" ), paneArea_->tabIdAt( paneArea_->indexOf( crawler ) ) },
                        { QStringLiteral( "fileName" ),
                          QFileInfo( session_.getFilename( crawler ) ).fileName() } };
    const auto& arguments = request.analysisArguments;

    if ( request.action == CommanderAction::GetSourceFormat ) {
        if ( !arguments.isEmpty() )
            return sourceFormatFailure( QStringLiteral( "invalid_request" ),
                                        tr( "get_source_format takes no arguments." ) );
        return commanderSuccess( {}, { { QStringLiteral( "format" ),
                                         sourceFormatMap( formats.registry, crawler->sourceFormat() ) },
                                       { QStringLiteral( "source" ), source } } );
    }

    if ( request.action == CommanderAction::SetSourceFormat ) {
        std::optional<SourceFormatChoice> choice;
        const auto resolved = resolveSourceFormatChoice( formats.registry, arguments, &choice );
        if ( !resolved.ok )
            return sourceFormatFailure( CommanderResultCode::InvalidRequest, resolved.payload );
        crawler->setSourceFormat( choice );
        return commanderSuccess( {}, { { QStringLiteral( "format" ),
                                         sourceFormatMap( formats.registry, crawler->sourceFormat() ) },
                                       { QStringLiteral( "source" ), source } } );
    }

    // detect_format: report only; the source's chosen format stays as it is.
    FormatCommandResult invalid;
    const auto detect = parseDetectRequest( arguments, &invalid );
    if ( !detect )
        return sourceFormatFailure( CommanderResultCode::InvalidRequest, invalid.payload );
    QString error;
    const auto selected = crawler->analysisRequest( QStringLiteral( "sample" ), &error );
    if ( !selected )
        return sourceFormatFailure( error );
    const auto sourceLines = selected->snapshot.lineCount.get();
    if ( auto refused = checkDetectStart( *detect, sourceLines ) )
        return sourceFormatFailure( CommanderResultCode::InvalidRequest, refused->payload );
    const auto sample
        = readDetectionSample( sourceLines, *detect, readerFor( selected->source, selected->snapshot ) );
    const auto report = detectSourceFormat( sample, detect->policy, formats.registry,
                                            source.value( QStringLiteral( "fileName" ) ).toString() );
    auto payload = detectionReportMap( report );
    source.insert( QStringLiteral( "sourceId" ),
                   selected->snapshot.sourceId.toString( QUuid::WithoutBraces ) );
    source.insert( QStringLiteral( "generation" ), QString::number( selected->snapshot.generation ) );
    source.insert( QStringLiteral( "lineCount" ), QString::number( selected->snapshot.lineCount.get() ) );
    source.insert( QStringLiteral( "firstLine" ), QString::number( detect->firstLine ) );
    payload.insert( QStringLiteral( "source" ), source );
    payload.insert( QStringLiteral( "current" ),
                    sourceFormatMap( formats.registry, crawler->sourceFormat() ) );
    LOG_INFO << "Format detection outcome=" << payload.value( QStringLiteral( "outcome" ) ).toString()
             << " reason=" << report.reason << " lines=" << report.coverage.consideredLines
             << " stop=" << sampleStopName( report.coverage.stoppedBy );
    return commanderSuccess( {}, payload );
}
