// Copyright (C) 2026 CILogg contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Semantic search with local embeddings (#351): the ai_index and ai_similar commands. The index of
// a tab's file is built from the lines of the frozen whole-file analysis scope, on worker threads;
// nothing is sent unless an embedding model is set in Preferences > AI.
#include "aiaskdock.h"
#include "aiembedservice.h"
#include "aiservice.h"
#include "analysisjob.h"
#include "log.h"
#include "logdata.h"
#include "mainwindow.h"

#include <QCryptographicHash>
#include <QDateTime>
#include <QFileInfo>

#include <algorithm>
#include <limits>

using namespace cilogg::ai;

namespace {
CommanderResult embedFailure( const QString& reason, const QString& message,
                              CommanderResultCode code = CommanderResultCode::InvalidRequest )
{
    LOG_DEBUG << "AI similar-lines operation rejected reason=" << reason;
    return { code, message, { { "reason", reason } } };
}

QString reasonMessage( const QString& reason )
{
    if ( reason == QLatin1String( "embeddings_disabled" ) ) {
        return MainWindow::tr( "No embedding model is set (Preferences > AI)." );
    }
    if ( reason == QLatin1String( "never_send" ) ) {
        return MainWindow::tr( "This tab is marked \"never send\"." );
    }
    if ( reason == QLatin1String( "empty_source" ) ) {
        return MainWindow::tr( "The tab has no lines to index." );
    }
    if ( reason.startsWith( QLatin1String( "index_building" ) ) ) {
        return MainWindow::tr( "The index of this file is being built." );
    }
    if ( reason == QLatin1String( "index_missing" ) ) {
        return MainWindow::tr( "This file has no index yet: build it first." );
    }
    if ( reason == QLatin1String( "index_stale" ) ) {
        return MainWindow::tr( "The file or the embedding model changed since the index was built: "
                               "build it again." );
    }
    if ( reason == QLatin1String( "text_required" ) ) {
        return MainWindow::tr( "Enter the text to find similar lines for." );
    }
    if ( reason == QLatin1String( "query_too_long" ) ) {
        return MainWindow::tr( "The text is longer than %1 characters: search with a part of it." )
            .arg( AiEmbeddings::MaxQueryChars );
    }
    return MainWindow::tr( "Similar-lines search could not start (%1)." ).arg( reason );
}

// How the lines are decoded: the display encoding and the pattern removed from each line (hidden
// ANSI colour sequences). Either one changes the texts the index was built from.
QString decodingOf( const LogData& logData )
{
    const auto* codec = logData.getDisplayEncoding();
    const auto prefilter = logData.prefilter();
    return ( codec ? QString::fromLatin1( codec->name() ) : QString{} ) + QLatin1Char( '|' )
           + ( prefilter.isEmpty()
                   ? QString{}
                   : QString::fromLatin1(
                         QCryptographicHash::hash( prefilter.toUtf8(), QCryptographicHash::Sha1 )
                             .toHex()
                             .left( 12 ) ) );
}

// The index stays valid while the file keeps its size, time, line count and decoding, all as the
// tab has indexed them (not as the disk says now: a file rewritten before the tab reloads it must
// not lend its new key to the old lines). A reopened file finds its index again.
QString fileKeyFor( const LogData& logData, quint64 lineCount, const QString& decoding )
{
    const auto modified = logData.getLastModifiedDate();
    return QStringLiteral( "%1:%2:%3:%4" )
        .arg( logData.getFileSize() )
        .arg( modified.isValid() ? modified.toMSecsSinceEpoch() : 0 )
        .arg( lineCount )
        .arg( decoding );
}
} // namespace

void MainWindow::showAiSimilarForSelection()
{
    if ( !AiService::instance().embeddingsEnabled() || !aiAskDock_ ) {
        return;
    }
    // The first selected line of the view the menu was opened on, as a line of the file.
    quint64 line = 0;
    if ( auto* crawler = currentCrawlerWidget() ) {
        QString error;
        const auto selection = crawler->analysisRequest( QStringLiteral( "selection" ), &error );
        if ( selection && !selection->ranges.empty() ) {
            line = selection->ranges.front().first + 1;
        }
    }
    aiAskDock_->prepareSimilar( line );
}

CommanderResult MainWindow::commanderAiIndex( const CommanderRequest& request )
{
    auto& embeddings = AiEmbeddings::instance();
    const auto& arguments = request.analysisArguments;
    const auto deleteAllValue = arguments.value( "deleteAll", false );
    if ( deleteAllValue.typeId() != QMetaType::Bool ) {
        return embedFailure( "invalid_delete_all", tr( "deleteAll must be true or false." ) );
    }
    if ( deleteAllValue.toBool() ) {
        const auto deleted = embeddings.deleteAll();
        LOG_INFO << "AI vector indexes deleted count=" << deleted;
        return commanderSuccess( {}, { { "deleted", deleted } } );
    }
    const auto action = arguments.value( "action", QStringLiteral( "status" ) ).toString();
    if ( action != QLatin1String( "status" ) && action != QLatin1String( "build" )
         && action != QLatin1String( "cancel" ) && action != QLatin1String( "delete" ) ) {
        return embedFailure( "invalid_action",
                             tr( "The action must be status, build, cancel or delete." ) );
    }
    auto* crawler = commanderTargetCrawler( request );
    if ( !crawler ) {
        return embedFailure( "source_not_found", tr( "Requested tab was not found." ),
                             CommanderResultCode::NotFound );
    }
    const auto tabId = paneArea_->tabIdAt( paneArea_->indexOf( crawler ) );
    const auto path = session_.getFilename( crawler );
    QString error;
    const auto source = crawler->analysisRequest( QStringLiteral( "whole_file" ), &error );
    if ( !source ) {
        return embedFailure( error, tr( "The lines of this tab cannot be read (%1)." ).arg( error ) );
    }
    const auto lineCount = static_cast<quint64>( source->snapshot.lineCount.get() );
    const auto decoding = decodingOf( *source->source );
    const auto fileKey = fileKeyFor( *source->source, lineCount, decoding );

    if ( action == QLatin1String( "build" ) ) {
        AiEmbeddings::Source build;
        build.path = path;
        build.fileKey = fileKey;
        build.lineCount = lineCount;
        build.owner = crawler; // closing the tab stops the build
        const auto logData = source->source;
        build.read = [ logData, decoding ]( quint64 first, quint64 count ) {
            // Another encoding or prefilter gives other texts than the key says: nothing more is
            // read, and the build fails as a file changed while it was read.
            if ( first >= logData->getNbLine().get() || decodingOf( *logData ) != decoding ) {
                return std::vector<QString>{};
            }
            // Sized from the line index before anything is read; a single record larger than
            // the budget is not read at all (a null string marks it).
            const auto fitting
                = logData->linesFittingBytes( first, count, AiEmbeddings::ReadChunkBytes );
            if ( fitting == 0 ) {
                // No line at all (the source is unavailable) ends the read like a short file.
                const bool lineThere
                    = logData->linesFittingBytes( first, 1, std::numeric_limits<qint64>::max() ) > 0;
                return lineThere ? std::vector<QString>{ QString{} } : std::vector<QString>{};
            }
            const auto read = logData->getLines(
                LineNumber( static_cast<LineNumber::UnderlyingType>( first ) ),
                LinesCount( static_cast<LinesCount::UnderlyingType>( fitting ) ) );
            std::vector<QString> lines;
            lines.reserve( static_cast<size_t>( read.size() ) );
            for ( const auto& line : read ) {
                // A null string marks an oversized record: an empty line that a decoder gave as
                // null is still an empty line.
                lines.push_back( line.isNull() ? QString( QLatin1String( "" ) ) : line );
            }
            return lines;
        };
        QString reason;
        if ( !embeddings.startBuild( std::move( build ), &reason ) ) {
            return embedFailure( reason, reasonMessage( reason ) );
        }
        LOG_INFO << "AI vector index build started tab=" << tabId << " lines=" << lineCount;
    }
    else if ( action == QLatin1String( "cancel" ) ) {
        if ( !embeddings.cancelBuild( path ) ) {
            return embedFailure( "not_running", tr( "No index of this file is being built." ),
                                 CommanderResultCode::NotFound );
        }
    }
    else if ( action == QLatin1String( "delete" ) ) {
        if ( !embeddings.deleteIndex( path, &error ) ) {
            return embedFailure( "delete_failed", error );
        }
    }
    auto payload = embeddings.status( path, fileKey );
    payload.insert( "tabId", tabId );
    return commanderSuccess( {}, payload );
}

CommanderResult MainWindow::commanderAiSimilar( const CommanderRequest& request )
{
    const auto& arguments = request.analysisArguments;
    auto* crawler = commanderTargetCrawler( request );
    if ( !crawler ) {
        return embedFailure( "source_not_found", tr( "Requested tab was not found." ),
                             CommanderResultCode::NotFound );
    }
    const auto index = paneArea_->indexOf( crawler );
    QString error;
    const auto source = crawler->analysisRequest( QStringLiteral( "whole_file" ), &error );
    if ( !source ) {
        return embedFailure( error, tr( "The lines of this tab cannot be read (%1)." ).arg( error ) );
    }
    const auto lineCount = static_cast<quint64>( source->snapshot.lineCount.get() );

    AiEmbeddings::Query query;
    query.path = session_.getFilename( crawler );
    query.fileKey = fileKeyFor( *source->source, lineCount, decodingOf( *source->source ) );
    query.tabId = paneArea_->tabIdAt( index );
    query.tabName = paneArea_->tabDisplayNameAt( index );
    query.sourceId = source->snapshot.sourceId.toString( QUuid::WithoutBraces );
    query.sourceGeneration = source->snapshot.generation;

    const auto limitValue = arguments.value( "limit", AiEmbeddings::DefaultLimit );
    bool limitOk = false;
    const auto limit = limitValue.toInt( &limitOk );
    if ( !limitOk || limit < 1 || limit > AiEmbeddings::MaxLimit ) {
        return embedFailure( "invalid_limit",
                             tr( "limit must be 1 to %1." ).arg( AiEmbeddings::MaxLimit ) );
    }
    query.limit = limit;

    if ( arguments.contains( "line" ) ) {
        bool lineOk = false;
        const auto line = arguments.value( "line" ).toULongLong( &lineOk );
        if ( !lineOk || line == 0 || line > lineCount ) {
            return embedFailure( "invalid_line",
                                 tr( "line must be 1 to %1." ).arg( lineCount ) );
        }
        // Sized from the line index before it is read: a record the index leaves out as too
        // large is not decoded here either.
        // A line longer than a query may be is refused before it is read (a character takes one
        // byte or more, so a line within MaxQueryChars bytes is within MaxQueryChars characters).
        if ( source->source->linesFittingBytes( line - 1, 1, AiEmbeddings::MaxQueryChars ) == 0 ) {
            // No size at all: the tab is reloading its file, not a large line.
            if ( source->source->linesFittingBytes( line - 1, 1,
                                                    std::numeric_limits<qint64>::max() )
                 == 0 ) {
                return embedFailure( "source_unavailable",
                                     tr( "The lines of this tab are being reloaded: try again." ) );
            }
            return embedFailure( "line_too_large",
                                 tr( "Line %1 is larger than %2 KiB: it cannot be used as a "
                                     "query." )
                                     .arg( line )
                                     .arg( AiEmbeddings::MaxQueryChars / 1024 ) );
        }
        query.text = source->source->getLineString(
            LineNumber( static_cast<LineNumber::UnderlyingType>( line - 1 ) ) );
        query.origin = QStringLiteral( "line %1" ).arg( line );
    }
    else {
        query.text = arguments.value( "text" ).toString();
        query.origin = QStringLiteral( "text" );
    }

    QString reason;
    const auto id = AiEmbeddings::instance().startSimilar( query, &reason );
    if ( id.isEmpty() ) {
        return embedFailure( reason, reasonMessage( reason ) );
    }
    const auto& embeddings = AiEmbeddings::instance();
    const auto* entry = AiService::instance().history().find( id );
    const auto state = embeddings.isRunning( id ) ? QStringLiteral( "running" )
                       : entry                    ? entry->state
                                                  : QStringLiteral( "failed" );
    LOG_INFO << "AI similar lines requested id=" << id << " tab=" << query.tabId
             << " origin=" << query.origin << " limit=" << limit;
    return commanderSuccess( {}, { { "id", id }, { "state", state } } );
}
