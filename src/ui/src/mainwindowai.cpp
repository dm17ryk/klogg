// Copyright (C) 2026 CILogg contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Ask AI (#261): the dock, the context menu entry and the ai_ask / ai_history / ai_cancel commands;
// ai_detect_local, the local setup help (#311).
// The lines are read through the same frozen analysis scopes Regex Lab uses; nothing is sent
// without `send`, and nothing changes the source.
#include "aiaskdock.h"
#include "aiembedservice.h"
#include "aisearch.h"
#include "aiservice.h"
#include "analysisjob.h"
#include "log.h"
#include "logdata.h"
#include "logmainview.h"
#include "mainwindow.h"

#include <QAction>
#include <QFileInfo>

#include <algorithm>

using namespace cilogg::ai;

namespace {
constexpr int MaxQuestionChars = 4000;
constexpr int DefaultHistoryLimit = 20;

CommanderResult aiFailure( const QString& reason, const QString& message,
                           CommanderResultCode code = CommanderResultCode::InvalidRequest )
{
    LOG_DEBUG << "Ask AI operation rejected reason=" << reason;
    return { code, message, { { "reason", reason } } };
}
} // namespace

void MainWindow::createAiAsk()
{
    aiAskDock_ = new AiAskDock(
        this,
        [ this ]( const CommanderRequest& request ) {
            // A search proposal runs as Regex Lab's Apply does: the tab keeps its context lines,
            // match limit and refresh options.
            if ( request.action == CommanderAction::Search ) {
                return applyAnalysisSearch( request );
            }
            return executeDockRequest( request );
        },
        [ this ]( const QString& entryId, quint64 line ) {
            return navigateToAiLine( entryId, line ).message;
        },
        [ this ] {
            auto* crawler = currentCrawlerWidget();
            return crawler ? paneArea_->tabIdAt( paneArea_->indexOf( crawler ) ) : QString{};
        },
        [ this ]( const QString& tabId, bool neverSend ) {
            if ( auto* crawler = crawlerWidgetByTabId( tabId ) ) {
                auto& history = AiService::instance().history();
                history.setNeverSend( session_.getFilename( crawler ), neverSend );
                history.save();
            }
        } );
    addDockWidget( Qt::RightDockWidgetArea, aiAskDock_ );
    aiAskDock_->hide();
    connect( &AiService::instance(), &AiService::enabledChanged, this,
             [ this ]( bool ) { updateAiAvailability(); } );
    // The panel always previews the current tab, so "Never send this tab" and Send describe the
    // tab the user is looking at.
    connect( paneArea_, &LogPaneArea::currentChanged, this, [ this ]( int ) {
        if ( aiAskDock_->isVisible() ) {
            aiAskDock_->refreshPreview();
        }
    } );
    // A tab that was still loading when it became current is previewed once it is ready.
    signalMux_.connect( SIGNAL( loadingFinished( LoadingStatus ) ), this,
                        SLOT( refreshAiPreview() ) );
}

void MainWindow::refreshAiPreview()
{
    if ( aiAskDock_ && aiAskDock_->isVisible() ) {
        aiAskDock_->refreshPreview();
    }
}

void MainWindow::updateAiAvailability()
{
    // Without a provider the feature is hidden and CILogg looks as it did before.
    const auto enabled = AiService::instance().isEnabled();
    if ( showAiAskAction ) {
        showAiAskAction->setVisible( enabled );
    }
    if ( !enabled && aiAskDock_ ) {
        aiAskDock_->hide();
    }
}

void MainWindow::showAiAskForSelection()
{
    if ( !AiService::instance().isEnabled() ) {
        return;
    }
    aiAskDock_->prepare( scope::Selection );
}

CommanderResult MainWindow::navigateToAiLine( const QString& entryId, quint64 line )
{
    const auto* entry = AiService::instance().history().find( entryId );
    if ( !entry ) {
        return aiFailure( "not_found", tr( "This answer is no longer stored." ),
                          CommanderResultCode::NotFound );
    }
    const auto tabId = entry->tabId;
    QPointer<CrawlerWidget> crawler = crawlerWidgetByTabId( tabId );
    if ( !crawler && windowForTab_ ) {
        if ( auto* owner = windowForTab_( tabId ); owner && owner != this ) {
            const auto result = owner->navigateToAiLine( entryId, line );
            if ( result.ok() ) {
                owner->raise();
                owner->activateWindow();
            }
            return result;
        }
    }
    if ( !crawler || line == 0 ) {
        return aiFailure( "source_not_found", tr( "The tab of this answer is closed." ),
                          CommanderResultCode::NotFound );
    }
    // A citation names a line of the log as it was sent. Reloaded or replaced since (same
    // source, new generation), that line holds other text: it is not shown as the evidence.
    // Opened again (another source, e.g. a later session), nothing can be checked: the line is
    // shown with a warning.
    QString note;
    if ( !entry->sourceId.isEmpty() ) {
        QString error;
        if ( const auto current = crawler->analysisRequest( QStringLiteral( "whole_file" ), &error ) ) {
            const auto currentId = current->snapshot.sourceId.toString( QUuid::WithoutBraces );
            if ( currentId == entry->sourceId
                 && current->snapshot.generation != entry->sourceGeneration ) {
                LOG_INFO << "Ask AI citation refused: source changed tab=" << tabId
                         << " line=" << line;
                return aiFailure( "source_changed",
                                  tr( "The log was reloaded or replaced after this answer: line %1 "
                                      "now holds other text, so it is not shown." )
                                      .arg( line ) );
            }
            if ( currentId != entry->sourceId ) {
                note = tr( "This answer is about an earlier opening of this log: line %1 may hold "
                           "other text now." )
                           .arg( line );
            }
        }
    }
    paneArea_->setCurrentWidget( crawler );
    auto* view = crawler->findChild<LogMainView*>();
    if ( !view ) {
        return aiFailure( "source_not_found", tr( "The tab of this answer is closed." ),
                          CommanderResultCode::NotFound );
    }
    view->selectAndDisplayLine( LineNumber( line - 1 ) );
    view->setFocus();
    LOG_DEBUG << "Ask AI citation activated tab=" << tabId << " line=" << line;
    return commanderSuccess( note );
}

CommanderResult MainWindow::commanderAi( const CommanderRequest& request )
{
    auto& service = AiService::instance();
    const auto& arguments = request.analysisArguments;

    if ( request.action == CommanderAction::AiHistory ) {
        const auto id = arguments.value( "id" ).toString();
        if ( !id.isEmpty() ) {
            const auto* entry = service.history().find( id );
            if ( !entry ) {
                return aiFailure( "not_found", tr( "No Ask AI entry %1." ).arg( id ),
                                  CommanderResultCode::NotFound );
            }
            return commanderSuccess( {}, { { "entry", entry->toVariantMap() } } );
        }
        const auto limit
            = std::clamp( arguments.value( "limit", DefaultHistoryLimit ).toInt(), 1,
                          AiHistory::MaxEntries );
        QVariantList entries;
        for ( const auto& entry : service.history().entries() ) {
            if ( entries.size() >= limit ) {
                break;
            }
            entries.append( entry.toVariantMap() );
        }
        return commanderSuccess( {}, { { "entries", entries },
                                       { "enabled", service.isEnabled() },
                                       { "total", static_cast<int>(
                                                      service.history().entries().size() ) } } );
    }

    if ( request.action == CommanderAction::AiDetectLocal ) {
        // Local setup help (#311): available while AI is off, since it is how a local provider
        // gets set up. Probes run only on this request, against loopback addresses only.
        const auto refreshValue = arguments.value( "refresh", false );
        if ( refreshValue.typeId() != QMetaType::Bool ) {
            return aiFailure( "invalid_refresh", tr( "refresh must be true or false." ) );
        }
        const auto state = service.localSetup().state;
        bool started = false;
        if ( refreshValue.toBool() || state == AiService::LocalSetup::State::Idle ) {
            started = service.startLocalDetection();
        }
        auto payload = service.localSetup().toVariantMap();
        payload.insert( "started", started );
        LOG_INFO << "AI local setup detection requested started=" << started
                 << " state=" << payload.value( "state" ).toString();
        return commanderSuccess( {}, payload );
    }

    if ( request.action == CommanderAction::AiIndex ) {
        return commanderAiIndex( request );
    }
    if ( request.action == CommanderAction::AiSimilar ) {
        return commanderAiSimilar( request );
    }

    if ( request.action == CommanderAction::AiCancel ) {
        const auto id = arguments.value( "id" ).toString();
        if ( AiEmbeddings::instance().cancelSimilar( id ) ) {
            return commanderSuccess( {}, { { "id", id }, { "state", "cancelled" } } );
        }
        if ( !service.cancel( id ) ) {
            return aiFailure( "not_running", tr( "Ask AI entry %1 is not running." ).arg( id ),
                              CommanderResultCode::NotFound );
        }
        return commanderSuccess( {}, { { "id", id }, { "state", "cancelled" } } );
    }

    // ai_ask, and ai_search (#340): the same scope, preview, redaction and digest; a search asks
    // for a proposed pattern, and its default scope is the visible lines, samples of the format.
    if ( !service.isEnabled() ) {
        return aiFailure( "ai_disabled",
                          tr( "No AI provider is configured (Preferences > AI)." ) );
    }
    const bool isSearch = request.action == CommanderAction::AiSearch;
    const auto question = arguments.value( "question" ).toString().trimmed();
    const auto kind
        = arguments.value( "scope", isSearch ? scope::Visible : scope::Selection ).toString();
    // Only a real boolean sends: "send":"no" must not turn into true.
    const auto sendValue = arguments.value( "send", false );
    if ( sendValue.typeId() != QMetaType::Bool ) {
        return aiFailure( "invalid_send", tr( "send must be true or false." ) );
    }
    const auto send = sendValue.toBool();
    if ( !scope::isValid( kind ) ) {
        return aiFailure( "invalid_scope",
                          tr( "The scope must be selection, visible, tab or search." ) );
    }
    if ( question.size() > MaxQuestionChars ) {
        return aiFailure( "question_too_long",
                          tr( "The question is longer than %1 characters." ).arg( MaxQuestionChars ) );
    }
    if ( send && question.isEmpty() ) {
        return aiFailure( "question_required", tr( "Enter a question." ) );
    }
    auto* crawler = commanderTargetCrawler( request );
    if ( !crawler ) {
        return aiFailure( "source_not_found", tr( "Requested tab was not found." ),
                          CommanderResultCode::NotFound );
    }
    const auto index = paneArea_->indexOf( crawler );
    const auto tabId = paneArea_->tabIdAt( index );
    if ( service.history().isNeverSend( session_.getFilename( crawler ) ) ) {
        return aiFailure( "never_send", tr( "This tab is marked \"never send\"." ) );
    }

    QString error;
    const auto analysisScope = kind == scope::Selection ? QStringLiteral( "selection" )
                               : kind == scope::Search  ? QStringLiteral( "matches" )
                                                        : QStringLiteral( "whole_file" );
    const auto source = crawler->analysisRequest( analysisScope, &error );
    if ( !source ) {
        return aiFailure( error, tr( "The lines of this scope cannot be read (%1)." ).arg( error ) );
    }
    const auto lineCount = source->snapshot.lineCount.get();
    std::vector<std::pair<quint64, quint64>> ranges;
    if ( kind == scope::Tab ) {
        if ( lineCount > 0 ) {
            ranges.emplace_back( 0, lineCount - 1 );
        }
    }
    else if ( kind == scope::Visible ) {
        const auto visible = crawler->mainVisibleLineRange();
        const auto first = visible.value( "start" ).toULongLong();
        const auto last = std::min<quint64>( visible.value( "end" ).toULongLong(), lineCount );
        if ( first >= 1 && last >= first ) {
            ranges.emplace_back( first - 1, last - 1 );
        }
    }
    else {
        ranges = source->ranges;
    }

    const auto& askSettings = ( AiConfiguration::isInitialized() ? AiConfiguration::get()
                                                                 : AiConfiguration::getSynced() )
                                  .askSettings();
    const auto logData = source->source;
    auto lines = readScope(
        kind, ranges,
        [ logData ]( quint64 first, quint64 count, qint64 maxBytes ) {
            // Sized from the line index before anything is read: never more than the budget left.
            const auto fitting = logData->linesFittingBytes( first, count, maxBytes );
            if ( fitting == 0 ) {
                return std::vector<QString>{};
            }
            const auto read = logData->getLines(
                LineNumber( static_cast<LineNumber::UnderlyingType>( first ) ),
                LinesCount( static_cast<LinesCount::UnderlyingType>( fitting ) ) );
            return std::vector<QString>( read.begin(), read.end() );
        },
        readBudgetFor( askSettings.maxSendBytes ) );
    lines.tabId = tabId;
    lines.tabName = paneArea_->tabDisplayNameAt( index );
    lines.scopeLimited = source->scopeLimited;
    lines.sourceId = source->snapshot.sourceId.toString( QUuid::WithoutBraces );
    lines.sourceGeneration = source->snapshot.generation;
    auto preview = buildPreview( lines, question, askSettings, service.destination(),
                                 isSearch ? cilogg::ai::kind::Search : cilogg::ai::kind::Ask );
    preview.sourcePath = session_.getFilename( crawler );

    auto payload = previewToVariantMap( preview, !send || arguments.value( "includeText" ).toBool() );
    payload.insert( "provider", service.providerDescription() );
    if ( send ) {
        // Only previewed text may go out: every send carries the digest of its preview, and a
        // selection, file or redaction rule that changed since the preview refuses the send.
        const auto expected = arguments.value( "digest" ).toString();
        if ( expected.isEmpty() ) {
            return aiFailure( "digest_required",
                              tr( "Preview first, then send with the preview's digest." ) );
        }
        if ( expected != preview.digest ) {
            return aiFailure( "preview_changed",
                              tr( "The lines or the redaction changed since the preview. Preview "
                                  "again before sending." ) );
        }
        QString reason;
        const auto id = isSearch ? service.startSearch( preview, &reason )
                                 : service.startAsk( preview, &reason );
        if ( id.isEmpty() ) {
            return aiFailure( reason, reason == QLatin1String( "empty_scope" )
                                          ? tr( "The scope has no lines to send." )
                                          : tr( "Ask AI could not start (%1)." ).arg( reason ) );
        }
        payload.insert( "id", id );
        payload.insert( "state", service.isRunning( id ) ? QStringLiteral( "running" )
                                                         : service.history().find( id )->state );
        LOG_INFO << ( isSearch ? "AI search sent id=" : "Ask AI sent id=" ) << id
                 << " scope=" << kind << " lines="
                 << preview.sentLines.size() << " bytes=" << preview.bytes
                 << " partial=" << preview.partial;
    }
    return commanderSuccess( {}, payload );
}
