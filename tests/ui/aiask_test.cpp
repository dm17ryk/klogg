// #261 Ask AI in the main window with a fake provider: hidden without a provider, scope selection,
// redaction before send (asserted on the captured request), size cap, cited lines that jump to the
// right line, and the stored history.
#include "aiaskdock.h"
#include "aiembedservice.h"
#include "aifakeprovider.h"
#include "aiservice.h"
#include "crawlerwidget.h"
#include "logmainview.h"
#include "mainwindow.h"
#include "sessioninfo.h"
#include "tabbedcrawlerwidget.h"

#include <QAction>
#include <QComboBox>
#include <QFile>
#include <QLineEdit>
#include <QListWidget>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QTemporaryDir>
#include <QTest>
#include <QTextBrowser>
#include <catch2/catch.hpp>

using namespace cilogg::ai;

namespace {
CommanderResult aiCommand( MainWindow& window, CommanderAction action, QVariantMap arguments,
                           const QString& tabId = {} )
{
    CommanderRequest request;
    request.action = action;
    request.analysisArguments = std::move( arguments );
    request.tabId = tabId;
    return window.executeCommanderRequest( request );
}

struct ProviderReset {
    AskSettings saved = ( AiConfiguration::isInitialized() ? AiConfiguration::get()
                                                           : AiConfiguration::getSynced() )
                            .askSettings();
    ~ProviderReset()
    {
        AiService::instance().setProviderOverride( nullptr );
        AiConfiguration::get().setAskSettings( saved );
    }
};
} // namespace

TEST_CASE( "Ask AI is hidden without a provider and answers with cited lines", "[ui][ai]" )
{
    ProviderReset reset;
    auto& service = AiService::instance();
    service.setProviderOverride( nullptr );
    REQUIRE_FALSE( service.isEnabled() ); // the test configuration has no provider

    auto session = std::make_shared<Session>();
    auto& settings = SessionInfo::getSynced();
    const QString windowId = "AiAskIntegration";
    settings.add( windowId );
    settings.save();
    MainWindow window( WindowSession{ session, windowId, 0 } );
    window.show();

    auto* toggle = window.findChild<QAction*>( "showAiAskAction" );
    auto* dock = window.findChild<AiAskDock*>( "aiAskDock" );
    REQUIRE( toggle );
    REQUIRE( dock );
    CHECK_FALSE( toggle->isVisible() );
    CHECK_FALSE( dock->isVisible() );

    QTemporaryDir directory;
    const auto path = directory.filePath( "capture.log" );
    {
        QFile file( path );
        REQUIRE( file.open( QIODevice::WriteOnly ) );
        file.write( "boot ok\n"
                    "connect 192.168.7.20 failed password=hunter2\n"
                    "modem reset imei 356938035643809\n"
                    "boot ok\n" );
        for ( int i = 0; i < 200; ++i )
            file.write( "filler line that makes the tab larger than the size cap\n" );
    }
    CommanderRequest open;
    open.action = CommanderAction::OpenFile;
    open.filePath = path;
    REQUIRE( window.executeCommanderRequest( open ).ok() );
    auto* crawler = window.findChild<CrawlerWidget*>();
    REQUIRE( crawler );
    quint64 loadedLines = 0;
    QString loadError;
    const auto loaded = QTest::qWaitFor(
        [ & ] {
            if ( crawler->isLoadingInProgress() )
                return false;
            const auto request = crawler->analysisRequest( "whole_file", &loadError );
            loadedLines = request ? request->snapshot.lineCount.get() : 0;
            return loadedLines == 204;
        },
        10000 );
    INFO( "lines=" << loadedLines << " error=" << loadError.toStdString() );
    REQUIRE( loaded );
    const auto tabId = window.findChild<TabbedCrawlerWidget*>()->tabIdAt( 0 );
    auto* context = crawler->findChild<QAction*>( "askAiAction" );
    REQUIRE( context );
    CHECK_FALSE( context->isVisible() );

    // No provider: nothing can be asked, nothing else changes.
    auto refused = aiCommand( window, CommanderAction::AiAsk,
                              { { "question", "why?" }, { "scope", "tab" } } );
    CHECK_FALSE( refused.ok() );
    CHECK( refused.payload.value( "reason" ) == "ai_disabled" );

    auto fake = std::make_shared<FakeAiProvider>();
    ChatResult scripted;
    scripted.ok = true;
    scripted.text = "The connection failed at [L2]; the modem then reset [L3].";
    fake->queueChat( scripted );
    service.setProviderOverride( fake );
    CHECK( toggle->isVisible() );

    // Preview of the whole tab: redacted, nothing sent.
    auto preview = aiCommand( window, CommanderAction::AiAsk,
                              { { "question", "What failed?" }, { "scope", "tab" } }, tabId );
    REQUIRE( preview.ok() );
    CHECK( preview.payload.value( "sentLines" ).toInt() == 204 );
    CHECK( preview.payload.value( "totalLines" ).toInt() == 204 );
    CHECK_FALSE( preview.payload.value( "partial" ).toBool() );
    const auto text = preview.payload.value( "text" ).toString();
    CHECK( text.contains( "L2: connect <IP> failed password=<SECRET>" ) );
    CHECK( text.contains( "L3: modem reset imei <IMEI>" ) );
    CHECK_FALSE( text.contains( "192.168.7.20" ) );
    CHECK( fake->chatRequests().empty() );

    // Send with the preview's digest sends; a stale digest is refused and sends nothing.
    auto stale = aiCommand( window, CommanderAction::AiAsk,
                            { { "question", "What failed?" },
                              { "scope", "tab" },
                              { "send", true },
                              { "digest", QString( 64, QLatin1Char( '0' ) ) } },
                            tabId );
    CHECK_FALSE( stale.ok() );
    CHECK( stale.payload.value( "reason" ) == "preview_changed" );
    // A send without a preview's digest, or with a "send" that is not a boolean, sends nothing.
    auto undigested = aiCommand( window, CommanderAction::AiAsk,
                                 { { "question", "What failed?" }, { "scope", "tab" }, { "send", true } },
                                 tabId );
    CHECK_FALSE( undigested.ok() );
    CHECK( undigested.payload.value( "reason" ) == "digest_required" );
    auto textual = aiCommand( window, CommanderAction::AiAsk,
                              { { "question", "What failed?" },
                                { "scope", "tab" },
                                { "send", "no" },
                                { "digest", preview.payload.value( "digest" ) } },
                              tabId );
    CHECK_FALSE( textual.ok() );
    CHECK( textual.payload.value( "reason" ) == "invalid_send" );
    CHECK( fake->chatRequests().empty() );

    // The selection scope covers the selected line only.
    auto* view = crawler->findChild<LogMainView*>();
    REQUIRE( view );
    view->selectAndDisplayLine( LineNumber( 2 ) );
    preview = aiCommand( window, CommanderAction::AiAsk,
                         { { "question", "x" }, { "scope", "selection" } }, tabId );
    REQUIRE( preview.ok() );
    CHECK( preview.payload.value( "sentLines" ).toInt() == 1 );
    CHECK( preview.payload.value( "firstLine" ).toInt() == 3 );

    // A small size cap sends part of the scope and says so.
    auto capped = reset.saved;
    capped.maxSendBytes = AskSettings::MinMaxSendBytes;
    AiConfiguration::get().setAskSettings( capped );
    preview = aiCommand( window, CommanderAction::AiAsk,
                         { { "question", "x" }, { "scope", "tab" } }, tabId );
    REQUIRE( preview.ok() );
    CHECK( preview.payload.value( "partial" ).toBool() );
    CHECK( preview.payload.value( "bytes" ).toLongLong() <= AskSettings::MinMaxSendBytes );
    CHECK( preview.payload.value( "totalLines" ).toInt() == 204 );
    AiConfiguration::get().setAskSettings( reset.saved );

    // Send from the dock: the captured request is the redacted text.
    dock->prepare( "tab" );
    CHECK( dock->isVisible() );
    dock->findChild<QPlainTextEdit*>( "aiAskQuestion" )->setPlainText( "What failed?" );
    auto* send = dock->findChild<QPushButton*>( "aiAskSend" );
    REQUIRE( send );
    REQUIRE( send->isEnabled() );
    send->click();
    REQUIRE( QTest::qWaitFor( [ & ] { return !fake->chatRequests().empty(); }, 5000 ) );
    const auto sent = fake->chatRequests()[ 0 ].messages[ 0 ].text;
    CHECK( sent.contains( "L2: connect <IP> failed password=<SECRET>" ) );
    CHECK_FALSE( sent.contains( "192.168.7.20" ) );
    CHECK_FALSE( sent.contains( "hunter2" ) );
    CHECK_FALSE( sent.contains( "356938035643809" ) );

    auto* answer = dock->findChild<QTextBrowser*>( "aiAskAnswer" );
    REQUIRE( answer );
    REQUIRE( QTest::qWaitFor(
        [ & ] { return answer->toHtml().contains( "cilogg-line:3" ); }, 5000 ) );

    // The stored answer, through the history command.
    const auto history = aiCommand( window, CommanderAction::AiHistory, {} );
    REQUIRE( history.ok() );
    const auto entry = history.payload.value( "entries" ).toList().value( 0 ).toMap();
    CHECK( entry.value( "state" ) == "completed" );
    CHECK( entry.value( "tabId" ) == tabId );
    CHECK( entry.value( "citedLines" ).toList() == QVariantList{ 2, 3 } );

    // A cited line jumps to that line of the tab.
    view->selectAndDisplayLine( LineNumber( 0 ) );
    Q_EMIT answer->anchorClicked( QUrl( "cilogg-line:3" ) );
    CHECK( view->getSelectedText() == "modem reset imei 356938035643809" );

    // Once the log was reloaded or replaced (a new source generation), a citation is refused:
    // line 3 would show other text as the answer's evidence.
    {
        const auto answeredId = entry.value( "id" ).toString();
        REQUIRE( service.history().find( answeredId ) );
        auto reloaded = *service.history().find( answeredId );
        REQUIRE_FALSE( reloaded.sourceId.isEmpty() );
        const auto generation = reloaded.sourceGeneration;
        reloaded.sourceGeneration = generation + 1;
        service.history().put( reloaded );
        view->selectAndDisplayLine( LineNumber( 0 ) );
        Q_EMIT answer->anchorClicked( QUrl( "cilogg-line:3" ) );
        CHECK( view->getSelectedText() != "modem reset imei 356938035643809" );
        CHECK( dock->state().value( "summary" ).toString().contains( "reloaded or replaced" ) );
        reloaded.sourceGeneration = generation;
        service.history().put( reloaded );

        // A saved answer about a cut scope says so when it is shown again.
        auto cut = reloaded;
        cut.partial = true;
        cut.partialNote = "The search stopped at its match limit.";
        service.history().put( cut );
        Q_EMIT service.historyChanged( answeredId );
        CHECK( answer->toHtml().contains( "match limit" ) );
        service.history().put( reloaded );
        Q_EMIT service.historyChanged( answeredId );
        CHECK_FALSE( answer->toHtml().contains( "match limit" ) );
    }

    // A tab marked "never send" is refused.
    auto* never = dock->findChild<QAbstractButton*>( "aiAskNeverSend" );
    REQUIRE( never );
    never->click();
    refused = aiCommand( window, CommanderAction::AiAsk,
                         { { "question", "x" }, { "scope", "tab" } }, tabId );
    CHECK( refused.payload.value( "reason" ) == "never_send" );
    never->click();
    CHECK( aiCommand( window, CommanderAction::AiAsk, { { "question", "x" }, { "scope", "tab" } },
                      tabId )
               .ok() );

    // When another tab becomes current, the panel previews it, and "never send" flags that tab.
    const auto otherPath = directory.filePath( "other.log" );
    {
        QFile file( otherPath );
        REQUIRE( file.open( QIODevice::WriteOnly ) );
        file.write( "other line\n" );
    }
    open.filePath = otherPath;
    REQUIRE( window.executeCommanderRequest( open ).ok() );
    auto* tabs = window.findChild<TabbedCrawlerWidget*>();
    REQUIRE( QTest::qWaitFor( [ & ] { return tabs->count() == 2; }, 10000 ) );
    const auto otherTabId = tabs->tabIdAt( 1 );
    auto* otherCrawler = qobject_cast<CrawlerWidget*>( tabs->widget( 1 ) );
    REQUIRE( otherCrawler );
    REQUIRE( QTest::qWaitFor( [ & ] { return !otherCrawler->isLoadingInProgress(); }, 10000 ) );
    // Opening made it current while it loaded; the panel previews it once loading finished.
    REQUIRE( tabs->currentIndex() == 1 );
    REQUIRE( QTest::qWaitFor(
        [ & ] { return dock->state().value( "summary" ).toString().contains( "other.log" ); },
        5000 ) );
    never->click();
    CHECK( aiCommand( window, CommanderAction::AiAsk, { { "question", "x" }, { "scope", "tab" } },
                      otherTabId )
               .payload.value( "reason" )
           == "never_send" );
    CHECK( aiCommand( window, CommanderAction::AiAsk, { { "question", "x" }, { "scope", "tab" } },
                      tabId )
               .ok() );
    never->click();

    // Hidden, the panel follows no tab; shown again, it previews the tab that is current now.
    REQUIRE( dock->state().value( "previewTabId" ) == otherTabId );
    dock->hide();
    auto* historyList = dock->findChild<QListWidget*>( "aiAskHistory" );
    REQUIRE( historyList );
    historyList->clear(); // as after a restart: nothing listed until the panel is shown
    tabs->setCurrentIndex( 0 );
    dock->show();
    // Shown again, the panel lists the stored answers too.
    REQUIRE( QTest::qWaitFor( [ & ] { return historyList->count() > 0; }, 5000 ) );
    REQUIRE( QTest::qWaitFor( [ & ] { return dock->state().value( "previewTabId" ) == tabId; },
                              5000 ) );
    CHECK_FALSE( dock->state().value( "summary" ).toString().contains( "other.log" ) );

    // Without the provider the feature is hidden again.
    service.setProviderOverride( nullptr );
    CHECK_FALSE( toggle->isVisible() );
    CHECK_FALSE( dock->isVisible() );
}

TEST_CASE( "Find lines proposes a search that runs only when the user chooses", "[ui][ai]" )
{
    ProviderReset reset;
    auto& service = AiService::instance();
    auto session = std::make_shared<Session>();
    auto& settings = SessionInfo::getSynced();
    const QString windowId = "AiSearchIntegration";
    settings.add( windowId );
    settings.save();
    MainWindow window( WindowSession{ session, windowId, 0 } );
    window.show();

    QTemporaryDir directory;
    const auto path = directory.filePath( "sockets.log" );
    {
        QFile file( path );
        REQUIRE( file.open( QIODevice::WriteOnly ) );
        file.write( "tcp send failed err=-5\n"
                    "socket 3 closed\n"
                    "modem ready from 10.0.0.9\n"
                    "tcp send failed err=-11\n" );
    }
    CommanderRequest open;
    open.action = CommanderAction::OpenFile;
    open.filePath = path;
    REQUIRE( window.executeCommanderRequest( open ).ok() );
    auto* crawler = window.findChild<CrawlerWidget*>();
    REQUIRE( crawler );
    REQUIRE( QTest::qWaitFor(
        [ & ] {
            QString error;
            const auto request = crawler->analysisRequest( "whole_file", &error );
            return !crawler->isLoadingInProgress() && request
                   && request->snapshot.lineCount.get() == 4;
        },
        10000 ) );
    const auto tabId = window.findChild<TabbedCrawlerWidget*>()->tabIdAt( 0 );

    auto fake = std::make_shared<FakeAiProvider>();
    ChatResult scripted;
    scripted.ok = true;
    scripted.text = "```json\n{\"pattern\":\"send failed err=-\\\\d+\",\"regex\":true,"
                    "\"explanation\":\"Failed TCP sends.\"}\n```";
    fake->queueChat( scripted );
    service.setProviderOverride( fake );

    // The command previews like ai_ask, with its own digest: an ask digest does not send it.
    auto preview = aiCommand( window, CommanderAction::AiSearch,
                              { { "question", "failed sends" }, { "scope", "tab" } }, tabId );
    REQUIRE( preview.ok() );
    CHECK( preview.payload.value( "text" ).toString().contains( "L3: modem ready from <IP>" ) );
    const auto askPreview = aiCommand( window, CommanderAction::AiAsk,
                                       { { "question", "failed sends" }, { "scope", "tab" } },
                                       tabId );
    REQUIRE( askPreview.ok() );
    CHECK( askPreview.payload.value( "digest" ) != preview.payload.value( "digest" ) );
    auto refused = aiCommand( window, CommanderAction::AiSearch,
                              { { "question", "failed sends" },
                                { "scope", "tab" },
                                { "send", true },
                                { "digest", askPreview.payload.value( "digest" ) } },
                              tabId );
    CHECK( refused.payload.value( "reason" ) == "preview_changed" );
    CHECK( fake->chatRequests().empty() );

    // From the panel in Find lines mode.
    auto* dock = window.findChild<AiAskDock*>( "aiAskDock" );
    REQUIRE( dock );
    dock->prepare( "tab" );
    auto* mode = dock->findChild<QComboBox*>( "aiAskMode" );
    REQUIRE( mode );
    mode->setCurrentIndex( mode->findData( "search" ) );
    CHECK( dock->state().value( "mode" ) == "search" );
    dock->findChild<QPlainTextEdit*>( "aiAskQuestion" )->setPlainText( "failed sends" );
    auto* send = dock->findChild<QPushButton*>( "aiAskSend" );
    REQUIRE( send->isEnabled() );
    send->click();
    REQUIRE( QTest::qWaitFor( [ & ] { return !fake->chatRequests().empty(); }, 5000 ) );
    const auto sent = fake->chatRequests()[ 0 ].messages[ 0 ].text;
    CHECK( sent.contains( "L1: tcp send failed err=-5" ) );
    CHECK_FALSE( sent.contains( "10.0.0.9" ) );
    CHECK( sent.contains( "Find: failed sends" ) );

    auto* answer = dock->findChild<QTextBrowser*>( "aiAskAnswer" );
    auto* openLab = dock->findChild<QPushButton*>( "aiAskOpenLab" );
    auto* runSearch = dock->findChild<QPushButton*>( "aiAskRunSearch" );
    REQUIRE( openLab );
    REQUIRE( runSearch );
    REQUIRE( QTest::qWaitFor( [ & ] { return openLab->isEnabled(); }, 5000 ) );
    CHECK( runSearch->isEnabled() );
    const auto html = answer->toHtml();
    CHECK( html.contains( "send failed err=-\\d+" ) );
    CHECK( html.contains( "Failed TCP sends." ) );
    CHECK( html.contains( "Matches 2 of the 4 lines sent: L1, L4" ) );

    // Nothing was searched: the tab's search is untouched until the user chooses.
    auto* searchText = crawler->findChild<QLineEdit*>( "searchLineEditInner" );
    REQUIRE( searchText );
    CHECK( searchText->text().isEmpty() );

    // Open in Regex Lab fills the Lab's draft for the proposal's tab; it does not run it.
    openLab->click();
    CommanderRequest getLab;
    getLab.action = CommanderAction::GetRegexLab;
    const auto lab = window.executeCommanderRequest( getLab );
    REQUIRE( lab.ok() );
    CHECK( lab.payload.value( "visible" ).toBool() );
    const auto draft = lab.payload.value( "draft" ).toMap();
    CHECK( draft.value( "pattern" ) == "send failed err=-\\d+" );
    CHECK( draft.value( "scope" ) == "whole_file" );
    CHECK_FALSE( draft.value( "options" ).toMap().value( "plainText" ).toBool() );
    CHECK( lab.payload.value( "sourceTabId" ) == tabId );
    CHECK( lab.payload.value( "jobId" ).toString().isEmpty() );
    CHECK( searchText->text().isEmpty() );

    // Search runs it as the tab's search.
    runSearch->click();
    REQUIRE( QTest::qWaitFor( [ & ] { return searchText->text() == "send failed err=-\\d+"; },
                              5000 ) );

    // The stored entry is a search with its proposal, through the history command.
    const auto history = aiCommand( window, CommanderAction::AiHistory, { { "limit", 1 } } );
    const auto entry = history.payload.value( "entries" ).toList().value( 0 ).toMap();
    CHECK( entry.value( "kind" ) == "search" );
    CHECK( entry.value( "proposal" ).toMap().value( "sampleMatches" ).toInt() == 2 );

    // An answer entry shows no proposal buttons.
    dock->showEntry( "not-a-search" );
    CHECK_FALSE( openLab->isVisible() );
    CHECK_FALSE( dock->openProposalInLab().ok() );
    service.setProviderOverride( nullptr );
}

TEST_CASE( "Similar lines builds a local index and links the closest lines", "[ui][ai]" )
{
    ProviderReset reset;
    auto& service = AiService::instance();
    auto& embeddings = AiEmbeddings::instance();
    QTemporaryDir indexes;
    embeddings.setIndexDirectory( indexes.path() );
    struct EmbeddingReset {
        ~EmbeddingReset()
        {
            AiService::instance().setEmbeddingProviderOverride( nullptr );
            AiEmbeddings::instance().setIndexDirectory( {} );
        }
    } embeddingReset;

    auto session = std::make_shared<Session>();
    auto& settings = SessionInfo::getSynced();
    const QString windowId = "AiSimilarIntegration";
    settings.add( windowId );
    settings.save();
    MainWindow window( WindowSession{ session, windowId, 0 } );
    window.show();

    QTemporaryDir directory;
    const auto path = directory.filePath( "sockets.log" );
    {
        QFile file( path );
        REQUIRE( file.open( QIODevice::WriteOnly ) );
        file.write( "tcp send failed err=-5\n"
                    "socket 3 closed\n"
                    "modem ready from 10.0.0.9\n"
                    "tcp send failed err=-11\n" );
    }
    CommanderRequest open;
    open.action = CommanderAction::OpenFile;
    open.filePath = path;
    REQUIRE( window.executeCommanderRequest( open ).ok() );
    auto* crawler = window.findChild<CrawlerWidget*>();
    REQUIRE( crawler );
    REQUIRE( QTest::qWaitFor(
        [ & ] {
            QString error;
            const auto request = crawler->analysisRequest( "whole_file", &error );
            return !crawler->isLoadingInProgress() && request
                   && request->snapshot.lineCount.get() == 4;
        },
        10000 ) );
    const auto tabId = window.findChild<TabbedCrawlerWidget*>()->tabIdAt( 0 );
    REQUIRE( crawler->findChild<QAction*>( "similarLinesAction" ) );

    // Without an embedding model nothing is indexed or sent.
    auto refused = aiCommand( window, CommanderAction::AiIndex, { { "action", "build" } }, tabId );
    CHECK( refused.payload.value( "reason" ) == "embeddings_disabled" );

    auto chat = std::make_shared<FakeAiProvider>();
    auto fake = std::make_shared<FakeAiProvider>();
    service.setProviderOverride( chat );
    service.setEmbeddingProviderOverride( fake );
    const auto status = aiCommand( window, CommanderAction::AiIndex, {}, tabId );
    REQUIRE( status.ok() );
    CHECK( status.payload.value( "state" ) == "none" );
    refused = aiCommand( window, CommanderAction::AiSimilar, { { "text", "send failed" } }, tabId );
    CHECK( refused.payload.value( "reason" ) == "index_missing" );
    CHECK( aiCommand( window, CommanderAction::AiSimilar, { { "line", 9 } }, tabId )
               .payload.value( "reason" )
           == "invalid_line" );

    // The panel builds the index: the lines are redacted and grouped before they are sent.
    auto* dock = window.findChild<AiAskDock*>( "aiAskDock" );
    REQUIRE( dock );
    dock->prepareSimilar( 0 );
    CHECK( dock->state().value( "mode" ) == "similar" );
    CHECK( dock->state().value( "indexState" ) == "none" );
    auto* build = dock->findChild<QPushButton*>( "aiAskBuildIndex" );
    REQUIRE( build );
    REQUIRE( build->isEnabled() );
    build->click();
    REQUIRE( QTest::qWaitFor( [ & ] { return dock->state().value( "indexState" ) == "ready"; },
                              10000 ) );
    QStringList sentTexts;
    for ( const auto& request : fake->embedRequests() ) {
        sentTexts += request.inputs;
    }
    CHECK( sentTexts.size() == 3 ); // lines 1 and 4 differ only in a number
    CHECK_FALSE( sentTexts.join( '\n' ).contains( "10.0.0.9" ) );
    CHECK( chat->chatRequests().empty() );

    // A query from the panel lists the closest texts, linked to their lines.
    dock->findChild<QPlainTextEdit*>( "aiAskQuestion" )->setPlainText( "tcp send failed" );
    auto* send = dock->findChild<QPushButton*>( "aiAskSend" );
    REQUIRE( send->isEnabled() );
    send->click();
    auto* answer = dock->findChild<QTextBrowser*>( "aiAskAnswer" );
    REQUIRE( QTest::qWaitFor( [ & ] { return answer->toHtml().contains( "cilogg-line:4" ); },
                              5000 ) );
    const auto history = aiCommand( window, CommanderAction::AiHistory, { { "limit", 1 } } );
    const auto entry = history.payload.value( "entries" ).toList().value( 0 ).toMap();
    CHECK( entry.value( "kind" ) == "similar" );
    const auto hits = entry.value( "similar" ).toMap().value( "hits" ).toList();
    REQUIRE_FALSE( hits.isEmpty() );
    CHECK( hits.front().toMap().value( "lines" ).toList()
           == QVariantList{ QVariant::fromValue( quint64{ 1 } ),
                            QVariant::fromValue( quint64{ 4 } ) } );

    // "Find similar lines" on line 3: its own text comes first, redacted.
    dock->prepareSimilar( 3 );
    REQUIRE( QTest::qWaitFor(
        [ & ] {
            const auto latest = aiCommand( window, CommanderAction::AiHistory, { { "limit", 1 } } )
                                    .payload.value( "entries" )
                                    .toList()
                                    .value( 0 )
                                    .toMap();
            return latest.value( "similar" ).toMap().value( "origin" ) == "line 3"
                   && latest.value( "state" ) == "completed";
        },
        5000 ) );
    const auto byLine = aiCommand( window, CommanderAction::AiHistory, { { "limit", 1 } } )
                            .payload.value( "entries" )
                            .toList()
                            .value( 0 )
                            .toMap();
    CHECK_FALSE( byLine.value( "question" ).toString().contains( "10.0.0.9" ) );
    CHECK( byLine.value( "similar" )
               .toMap()
               .value( "hits" )
               .toList()
               .value( 0 )
               .toMap()
               .value( "lines" )
               .toList()
           == QVariantList{ QVariant::fromValue( quint64{ 3 } ) } );

    // Hiding ANSI colour sequences changes the texts the index was built from: it is stale until
    // they are shown again.
    const auto indexState = [ & ] {
        return aiCommand( window, CommanderAction::AiIndex, {}, tabId ).payload.value( "state" );
    };
    QString requestError;
    const auto logData = crawler->analysisRequest( "whole_file", &requestError )->source;
    logData->setPrefilter( QStringLiteral( "\\x1b\\[[0-9;]*m" ) );
    REQUIRE( QTest::qWaitFor( [ & ] { return indexState() == "stale"; }, 5000 ) );
    logData->setPrefilter( {} );
    REQUIRE( QTest::qWaitFor( [ & ] { return indexState() == "ready"; }, 5000 ) );

    // Deleting the index makes the queries refuse again.
    auto* remove = dock->findChild<QPushButton*>( "aiAskDeleteIndex" );
    REQUIRE( remove->isEnabled() );
    remove->click();
    CHECK( dock->state().value( "indexState" ) == "none" );
    CHECK( aiCommand( window, CommanderAction::AiSimilar, { { "text", "x" } }, tabId )
               .payload.value( "reason" )
           == "index_missing" );

    // A record larger than a read is never decoded: the index leaves it out and says so, and a
    // query by that line is refused.
    const auto bigPath = directory.filePath( "big.log" );
    {
        QFile file( bigPath );
        REQUIRE( file.open( QIODevice::WriteOnly ) );
        file.write( "first short line\n\n" ); // an empty line is no oversized record
        file.write( QByteArray( static_cast<int>( AiEmbeddings::ReadChunkBytes ) + 1024, 'a' ) );
        file.write( "\nlast short line\n" );
    }
    open.filePath = bigPath;
    REQUIRE( window.executeCommanderRequest( open ).ok() );
    auto* tabs = window.findChild<TabbedCrawlerWidget*>();
    REQUIRE( tabs->count() == 2 );
    const auto bigTab = tabs->tabIdAt( 1 );
    auto* bigCrawler = qobject_cast<CrawlerWidget*>( tabs->widget( 1 ) );
    REQUIRE( bigCrawler );
    REQUIRE( QTest::qWaitFor(
        [ & ] {
            QString error;
            const auto request = bigCrawler->analysisRequest( "whole_file", &error );
            return !bigCrawler->isLoadingInProgress() && request
                   && request->snapshot.lineCount.get() == 4;
        },
        10000 ) );
    REQUIRE( aiCommand( window, CommanderAction::AiIndex, { { "action", "build" } }, bigTab ).ok() );
    REQUIRE( QTest::qWaitFor(
        [ & ] {
            return aiCommand( window, CommanderAction::AiIndex, {}, bigTab ).payload.value( "state" )
                   != "building";
        },
        10000 ) );
    const auto bigStatus = aiCommand( window, CommanderAction::AiIndex, {}, bigTab ).payload;
    CHECK( bigStatus.value( "state" ) == "ready" );
    CHECK( bigStatus.value( "texts" ).toInt() == 2 );
    CHECK( bigStatus.value( "partial" ).toBool() );
    CHECK( bigStatus.value( "partialNote" ).toString().startsWith( "1 lines larger than 8 MiB" ) );
    CHECK( aiCommand( window, CommanderAction::AiSimilar, { { "line", 3 } }, bigTab )
               .payload.value( "reason" )
           == "line_too_large" );
    // A query text over the bound is refused, not cut before it is redacted.
    CHECK( aiCommand( window, CommanderAction::AiSimilar,
                      { { "text", QString( AiEmbeddings::MaxQueryChars + 1, QLatin1Char( 'x' ) ) } },
                      bigTab )
               .payload.value( "reason" )
           == "query_too_long" );
}
