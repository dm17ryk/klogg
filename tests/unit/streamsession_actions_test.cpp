#include <catch2/catch.hpp>

#include <algorithm>
#include <filesystem>
#include <memory>
#include <system_error>

#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QRegularExpression>
#include <QPointer>
#include <QScopeGuard>
#include <QSignalSpy>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTest>
#include <QThread>
#include <QTimer>

#include "../streamsession_testaccess.h"
#include "actionruntime.h"
#include "actionsmanager.h"
#include "actionsrepository.h"
#include "diagnostics.h"
#include "persistentinfo.h"
#include "processstepcases.h"
#include "processstepsafety.h"
#include "responseslog.h"
#include "responsestablemodel.h"
#include "serialcaptureworker.h"

namespace {
class ScopedActionsState {
public:
    ScopedActionsState()
        : actions_( ActionsManager::instance().actions() )
        , responses_( ActionsManager::instance().responses() )
        , automatic_( ActionsManager::instance().autoResponsesEnabled() )
    {
    }

    ~ScopedActionsState()
    {
        const auto restored
            = ActionsManager::instance().importFromDefinitions( actions_, responses_ );
        CHECK( restored.ok );
        ActionsManager::instance().setAutoResponsesEnabled( automatic_ );
    }

private:
    QVector<ActionDefinition> actions_;
    QVector<ResponseDefinition> responses_;
    bool automatic_;
};

SerialCaptureSettings settingsFor( const QString& portName, bool enabled = true )
{
    SerialCaptureSettings settings;
    settings.portName = portName;
    settings.filePath = QStringLiteral( "logical-actions-test.log" );
    settings.useForActions = enabled;
    return settings;
}

ActionDefinition testAction( int id )
{
    ActionDefinition action;
    action.id = id;
    action.name = QStringLiteral( "Logical action %1" ).arg( id );
    action.sequence.value = QStringLiteral( "PING" );
    return action;
}

ResponseDefinition testResponse( int id )
{
    ResponseDefinition response;
    response.id = id;
    response.name = QStringLiteral( "Logical response %1" ).arg( id );
    response.match.value = QStringLiteral( "READY" );
    return response;
}

bool waitForActionTimers()
{
    // Negative assertions need event-loop progress, not an immediately true
    // zero-count predicate. This timer is later than every queued action in
    // these fixtures (at most 40 ms), with room for slow CI event delivery.
    QTimer sentinel;
    sentinel.setSingleShot( true );
    QSignalSpy elapsed( &sentinel, &QTimer::timeout );
    sentinel.start( 150 );
    return QTest::qWaitFor( [&elapsed] { return !elapsed.isEmpty(); }, 5000 );
}
} // namespace

TEST_CASE( "Actions setting is authoritative idempotent and persisted per session",
           "[serial][session][actions]" )
{
    const auto initiallyEnabled = GENERATE( false, true );
    StreamSession session(
        settingsFor( QStringLiteral( "TEST_ACTIONS_STATE" ), initiallyEnabled ) );
    QSignalSpy changes( &session, &StreamSession::actionsEnabledChanged );
    const auto initialGeneration = session.actionsGeneration();
    CHECK( session.actionsEnabled() == initiallyEnabled );
    session.setActionsEnabled( initiallyEnabled );
    CHECK( changes.isEmpty() );
    CHECK( session.actionsGeneration() == initialGeneration );

    session.setActionsEnabled( !initiallyEnabled );
    REQUIRE( changes.size() == 1 );
    CHECK( changes.front().front().toBool() == !initiallyEnabled );
    CHECK( session.actionsGeneration() == initialGeneration + 1 );
    CHECK( session.captureSettings().useForActions == !initiallyEnabled );
    const auto restored = deserializeSerialCaptureSettings(
        serializeSerialCaptureSettings( session.captureSettings() ) );
    REQUIRE( restored.has_value() );
    CHECK( restored->useForActions == !initiallyEnabled );

    session.setActionsEnabled( !initiallyEnabled );
    CHECK( changes.size() == 1 );
    StreamSessionTestAccess::openConnection( session );
    session.closeConnection();
    CHECK( session.actionsGeneration() == initialGeneration + 2 );
    CHECK( session.actionsEnabled() == !initiallyEnabled );
    session.closeConnection();
    CHECK( session.actionsGeneration() == initialGeneration + 2 );
    CHECK( changes.size() == 1 );
}

TEST_CASE( "New tabs initialize automatic responses from their Actions choice",
           "[serial][session][actions][auto-responses]" )
{
    const auto actionsEnabled = GENERATE( false, true );
    StreamSession session( settingsFor( "TEST_INITIAL_ACTIONS", actionsEnabled ) );
    CHECK( session.actionsEnabled() == actionsEnabled );
    CHECK( session.autoResponsesEnabled() == actionsEnabled );
}

TEST_CASE( "Actions and automatic responses transitions publish consistent state",
           "[serial][session][actions][auto-responses]" )
{
    StreamSession session( settingsFor( "TEST_COUPLED_ACTIONS", false ) );
    QSignalSpy actions( &session, &StreamSession::actionsEnabledChanged );
    QSignalSpy responses( &session, &StreamSession::autoResponsesEnabledChanged );
    const auto checkState = [&] {
        CHECK( ( !session.autoResponsesEnabled() || session.actionsEnabled() ) );
        CHECK( session.captureSettings().useForActions == session.actionsEnabled() );
        CHECK( session.captureSettings().autoResponsesEnabled == session.autoResponsesEnabled() );
    };
    QObject::connect( &session, &StreamSession::actionsEnabledChanged, &session, checkState );
    QObject::connect( &session, &StreamSession::autoResponsesEnabledChanged, &session, checkState );
    const auto manualGeneration = session.actionsGeneration();
    const auto automaticGeneration = session.autoResponsesGeneration();

    session.setActionsEnabled( true );
    CHECK( session.actionsEnabled() );
    CHECK_FALSE( session.autoResponsesEnabled() );
    session.setAutoResponsesEnabled( true );
    CHECK( session.actionsEnabled() );
    CHECK( session.autoResponsesEnabled() );
    session.setActionsEnabled( false );
    CHECK_FALSE( session.actionsEnabled() );
    CHECK_FALSE( session.autoResponsesEnabled() );
    session.setAutoResponsesEnabled( true );
    CHECK( session.actionsEnabled() );
    CHECK( session.autoResponsesEnabled() );
    session.setAutoResponsesEnabled( false );
    CHECK( session.actionsEnabled() );
    CHECK_FALSE( session.autoResponsesEnabled() );
    CHECK( session.actionsGeneration() == manualGeneration + 3 );
    CHECK( session.autoResponsesGeneration() == automaticGeneration + 5 );
    CHECK( actions.count() == 3 );
    CHECK( responses.count() == 4 );

    session.setActionsEnabled( true );
    session.setAutoResponsesEnabled( false );
    CHECK( session.actionsGeneration() == manualGeneration + 3 );
    CHECK( session.autoResponsesGeneration() == automaticGeneration + 5 );
    CHECK( actions.count() == 3 );
    CHECK( responses.count() == 4 );
}

TEST_CASE( "Coupled notifications tolerate reentrant changes and session deletion",
           "[serial][session][actions][auto-responses]" )
{
    SECTION( "A reentrant Actions observer supersedes the pending response notification" )
    {
        StreamSession session( settingsFor( "TEST_REENTRANT_FLAGS", false ) );
        QSignalSpy responses( &session, &StreamSession::autoResponsesEnabledChanged );
        QObject::connect( &session, &StreamSession::actionsEnabledChanged, &session,
                          [&]( bool enabled ) {
                              if ( enabled ) {
                                  CHECK( session.autoResponsesEnabled() );
                                  session.setAutoResponsesEnabled( false );
                              }
                          } );
        session.setAutoResponsesEnabled( true );
        CHECK( session.actionsEnabled() );
        CHECK_FALSE( session.autoResponsesEnabled() );
        REQUIRE( responses.count() == 1 );
        CHECK_FALSE( responses.front().front().toBool() );
    }
    SECTION( "Reentrant off and on does not duplicate the pending response notification" )
    {
        StreamSession session( settingsFor( "TEST_REENTRANT_ROUNDTRIP", false ) );
        QSignalSpy responses( &session, &StreamSession::autoResponsesEnabledChanged );
        QObject::connect( &session, &StreamSession::actionsEnabledChanged, &session,
                          [&]( bool enabled ) {
                              if ( enabled ) {
                                  session.setAutoResponsesEnabled( false );
                                  session.setAutoResponsesEnabled( true );
                              }
                          } );
        session.setAutoResponsesEnabled( true );
        CHECK( session.actionsEnabled() );
        CHECK( session.autoResponsesEnabled() );
        REQUIRE( responses.count() == 2 );
        CHECK_FALSE( responses.at( 0 ).front().toBool() );
        CHECK( responses.at( 1 ).front().toBool() );
    }
    SECTION( "An Actions observer may delete the session before the second notification" )
    {
        auto session = std::make_unique<StreamSession>( settingsFor( "TEST_DELETED_FLAGS", false ) );
        QSignalSpy responses( session.get(), &StreamSession::autoResponsesEnabledChanged );
        QObject::connect( session.get(), &StreamSession::actionsEnabledChanged,
                          [&] { session.reset(); } );
        session->setAutoResponsesEnabled( true );
        CHECK_FALSE( session );
        CHECK( responses.isEmpty() );
    }
}

TEST_CASE( "Automatic response counters are independent and disabled tabs still observe lines",
           "[serial][session][actions]" )
{
    ScopedActionsState restore;
    auto& manager = ActionsManager::instance();
    const auto response = testResponse( 7101 );
    REQUIRE( manager.importFromDefinitions( {}, { response } ).ok );
    manager.setAutoResponsesEnabled( true );
    StreamSession first( settingsFor( QStringLiteral( "TEST_ACTIONS_FIRST" ) ) );
    StreamSession second( settingsFor( QStringLiteral( "TEST_ACTIONS_SECOND" ) ) );
    StreamSession disabled( settingsFor( QStringLiteral( "TEST_ACTIONS_DISABLED" ), false ) );
    StreamSessionTestAccess::openConnection( first );
    StreamSessionTestAccess::openConnection( second );
    StreamSessionTestAccess::openConnection( disabled );
    QSignalSpy firstMatches( &first, &StreamSession::responseMatched );
    QSignalSpy secondMatches( &second, &StreamSession::responseMatched );
    QSignalSpy disabledMatches( &disabled, &StreamSession::responseMatched );
    QSignalSpy disabledLines( &disabled, &StreamSession::lineObserved );
    StreamSessionTestAccess::feedData( first, QByteArrayLiteral( "REA" ) );
    StreamSessionTestAccess::feedData( first, QByteArrayLiteral( "DY\r\nREADY\n" ) );
    StreamSessionTestAccess::feedData( second, QByteArrayLiteral( "READY\n" ) );
    StreamSessionTestAccess::feedData( disabled, QByteArrayLiteral( "READY\r\n" ) );
    CHECK( first.responseCounter( response.id ) == 2 );
    CHECK( second.responseCounter( response.id ) == 1 );
    CHECK( disabled.responseCounter( response.id ) == 0 );
    CHECK( firstMatches.size() == 2 );
    CHECK( secondMatches.size() == 1 );
    CHECK( disabledMatches.isEmpty() );
    REQUIRE( disabledLines.size() == 1 );
    CHECK( disabledLines.front().front().toByteArray() == QByteArrayLiteral( "READY" ) );

    manager.setAutoResponsesEnabled( false );
    StreamSessionTestAccess::feedData( first, QByteArrayLiteral( "READY\n" ) );
    CHECK( first.responseCounter( response.id ) == 2 );
    disabled.setActionsEnabled( true );
    manager.setAutoResponsesEnabled( true );
    StreamSessionTestAccess::feedData( disabled, QByteArrayLiteral( "READY\n" ) );
    CHECK( disabled.responseCounter( response.id ) == 0 );
    disabled.setAutoResponsesEnabled( true );
    StreamSessionTestAccess::feedData( disabled, QByteArrayLiteral( "READY\n" ) );
    CHECK( disabled.responseCounter( response.id ) == 1 );
    first.setActionsEnabled( false );
    CHECK( first.responseCounter( response.id ) == 2 );
    StreamSessionTestAccess::feedData( second, QByteArrayLiteral( "READY\n" ) );
    CHECK( second.responseCounter( response.id ) == 2 );
}

TEST_CASE( "Pack responses are matched after the user's, and only once turned on",
           "[serial][session][actions][E16]" )
{
    // E16c3: an enabled configuration pack's responses follow the user's and start off.
    ScopedActionsState restore;
    auto& settings = PersistentInfo::getSettings( app_settings{} );
    settings.remove( "PackActions" );
    auto& manager = ActionsManager::instance();
    REQUIRE( manager.importFromDefinitions( {}, { testResponse( 7201 ) } ).ok );
    manager.setAutoResponsesEnabled( true );
    auto packResponse = testResponse( 1 );
    packResponse.name = QStringLiteral( "Pack response" );
    manager.setPackItems( { { "a.pack", "Pack A", {}, { packResponse } } } );
    REQUIRE( manager.packResponses().size() == 1 );
    const auto packId = manager.packResponses().first().response.id;
    StreamSession session( settingsFor( QStringLiteral( "TEST_PACK_RESPONSES" ) ) );
    StreamSessionTestAccess::openConnection( session );
    QSignalSpy matches( &session, &StreamSession::responseMatched );
    StreamSessionTestAccess::feedData( session, QByteArrayLiteral( "READY\n" ) );
    CHECK( session.responseCounter( 7201 ) == 1 );
    CHECK( session.responseCounter( packId ) == 0 );
    REQUIRE( manager.setResponseEnabled( packId, true ) );
    StreamSessionTestAccess::feedData( session, QByteArrayLiteral( "READY\n" ) );
    CHECK( session.responseCounter( packId ) == 1 );
    REQUIRE( matches.size() == 3 );
    CHECK( matches.at( 1 ).at( 0 ).toInt() == 7201 );
    CHECK( matches.at( 2 ).at( 0 ).toInt() == packId );
    // The counters list the packs' responses too.
    CHECK( session.responseCounters().size() == 2 );
    manager.setPackItems( {} );
    settings.remove( "PackActions" );
}

TEST_CASE( "Per-tab automatic response switches preserve manual actions and persisted state",
           "[serial][session][actions][auto-responses]" )
{
    ScopedActionsState restore;
    auto& manager = ActionsManager::instance();
    const auto response = testResponse( 7120 );
    REQUIRE( manager.importFromDefinitions( {}, { response } ).ok );
    manager.setAutoResponsesEnabled( true );
    StreamSession first( settingsFor( "TEST_AUTO_FIRST" ) );
    StreamSession second( settingsFor( "TEST_AUTO_SECOND" ) );
    StreamSessionTestAccess::openConnection( first );
    StreamSessionTestAccess::openConnection( second );
    QSignalSpy changes( &first, &StreamSession::autoResponsesEnabledChanged );
    QSignalSpy observed( &first, &StreamSession::lineObserved );
    const auto manualGeneration = first.actionsGeneration();
    const auto automaticGeneration = first.autoResponsesGeneration();
    CHECK( first.autoResponsesEnabled() );
    first.setAutoResponsesEnabled( true );
    CHECK( changes.isEmpty() );
    first.setAutoResponsesEnabled( false );
    CHECK( changes.size() == 1 );
    CHECK( first.actionsEnabled() );
    CHECK( first.actionsGeneration() == manualGeneration );
    CHECK( first.autoResponsesGeneration() == automaticGeneration + 1 );
    first.setAutoResponsesEnabled( false );
    CHECK( changes.size() == 1 );
    StreamSessionTestAccess::feedData( first, "READY\n" );
    StreamSessionTestAccess::feedData( second, "READY\n" );
    CHECK( observed.size() == 1 );
    CHECK( first.responseCounter( response.id ) == 0 );
    CHECK( second.responseCounter( response.id ) == 1 );
    const auto saved = serializeSerialCaptureSettings( first.captureSettings() );
    const auto restored = deserializeSerialCaptureSettings( saved );
    REQUIRE( restored );
    CHECK_FALSE( restored->autoResponsesEnabled );
    const auto legacy
        = deserializeSerialCaptureSettings( "{\"portName\":\"LEGACY\",\"useForActions\":true}" );
    REQUIRE( legacy );
    CHECK( legacy->autoResponsesEnabled );
    first.setAutoResponsesEnabled( true );
    StreamSessionTestAccess::feedData( first, "READY\n" );
    CHECK( first.responseCounter( response.id ) == 1 );
}

TEST_CASE( "Per-tab response changes invalidate buffered lineage and automatic timers only",
           "[serial][session][actions][auto-responses]" )
{
    ScopedActionsState restore;
    auto& manager = ActionsManager::instance();
    const auto response = testResponse( 7121 );
    REQUIRE( manager.importFromDefinitions( {}, { response } ).ok );
    manager.setAutoResponsesEnabled( true );
    StreamSession session( settingsFor( "TEST_AUTO_LINEAGE" ) );
    StreamSessionTestAccess::openConnection( session );
    QSignalSpy observed( &session, &StreamSession::lineObserved );
    StreamSessionTestAccess::feedData( session, "REA" );
    session.setAutoResponsesEnabled( false );
    session.setAutoResponsesEnabled( true );
    StreamSessionTestAccess::feedData( session, "DY\nREADY\n" );
    CHECK( observed.size() == 2 );
    CHECK( session.responseCounter( response.id ) == 1 );

    auto manual = testAction( 7122 );
    manual.parameters.delay = 30;
    auto automatic = testAction( 7123 );
    automatic.parameters.delay = 10;
    automatic.parameters.repeatCount = 2;
    automatic.parameters.repeatInterval = 10;
    QSignalSpy sent( &session, &StreamSession::actionSent );
    REQUIRE( sendActionDefinition( &session, manual, ActionSendOrigin::Manual, {}, -1, nullptr ) );
    REQUIRE(
        sendActionDefinition( &session, automatic, ActionSendOrigin::Automatic, {}, -1, nullptr ) );
    session.setAutoResponsesEnabled( false );
    session.setAutoResponsesEnabled( true );
    REQUIRE( waitForActionTimers() );
    REQUIRE( sent.size() == 1 );
    CHECK( sent.front().front().toInt() == manual.id );
}

TEST_CASE( "Buffered response lines preserve text without inheriting newer Actions eligibility",
           "[serial][session][actions][response-lineage]" )
{
    ScopedActionsState restore;
    const auto transition = GENERATE( 0, 1, 2 );
    const auto fragmented = GENERATE( false, true );
    CAPTURE( transition, fragmented );
    auto& manager = ActionsManager::instance();
    const auto response = testResponse( 7112 );
    REQUIRE( manager.importFromDefinitions( {}, { response } ).ok );
    manager.setAutoResponsesEnabled( transition != 2 );
    StreamSession session(
        settingsFor( QStringLiteral( "TEST_PARTIAL_ACTIONS" ), transition != 0 ) );
    StreamSessionTestAccess::openConnection( session );
    QSignalSpy observed( &session, &StreamSession::lineObserved );
    QSignalSpy matched( &session, &StreamSession::responseMatched );
    StreamSessionTestAccess::feedData( session, QByteArrayLiteral( "R" ) );
    StreamSessionTestAccess::feedData( session, fragmented ? QByteArrayLiteral( "E" )
                                                           : QByteArrayLiteral( "EA" ) );
    if ( transition == 1 ) {
        session.setActionsEnabled( false );
    }
    session.setActionsEnabled( true );
    session.setAutoResponsesEnabled( true );
    manager.setAutoResponsesEnabled( true );
    if ( fragmented ) {
        StreamSessionTestAccess::feedData( session, QByteArrayLiteral( "A" ) );
    }
    StreamSessionTestAccess::feedData( session, QByteArrayLiteral( "DY\r\nREADY\nRE" ) );
    REQUIRE( observed.size() == 2 );
    CHECK( observed.at( 0 ).front().toByteArray() == QByteArrayLiteral( "READY" ) );
    CHECK( observed.at( 1 ).front().toByteArray() == QByteArrayLiteral( "READY" ) );
    CHECK( matched.size() == 1 );
    CHECK( session.responseCounter( response.id ) == 1 );

    // The remaining partial line belongs to the completing chunk, rather than
    // the stale first line or the generation in which its newline later arrives.
    session.setActionsEnabled( false );
    session.setActionsEnabled( true );
    session.setAutoResponsesEnabled( true );
    StreamSessionTestAccess::feedData( session, QByteArrayLiteral( "ADY\nREADY\n" ) );
    REQUIRE( observed.size() == 4 );
    CHECK( observed.at( 2 ).front().toByteArray() == QByteArrayLiteral( "READY" ) );
    CHECK( observed.at( 3 ).front().toByteArray() == QByteArrayLiteral( "READY" ) );
    CHECK( matched.size() == 2 );
    CHECK( session.responseCounter( response.id ) == 2 );
}

TEST_CASE( "A globally disabled middle chunk makes only its partial response line ineligible",
           "[serial][session][actions][response-lineage]" )
{
    ScopedActionsState restore;
    auto& manager = ActionsManager::instance();
    const auto response = testResponse( 7113 );
    REQUIRE( manager.importFromDefinitions( {}, { response } ).ok );
    manager.setAutoResponsesEnabled( true );
    StreamSession session( settingsFor( QStringLiteral( "TEST_PARTIAL_GLOBAL_ACTIONS" ) ) );
    StreamSessionTestAccess::openConnection( session );
    QSignalSpy observed( &session, &StreamSession::lineObserved );
    StreamSessionTestAccess::feedData( session, QByteArrayLiteral( "R" ) );
    manager.setAutoResponsesEnabled( false );
    StreamSessionTestAccess::feedData( session, QByteArrayLiteral( "EA" ) );
    manager.setAutoResponsesEnabled( true );
    StreamSessionTestAccess::feedData( session, QByteArrayLiteral( "DY\nREADY\n" ) );
    REQUIRE( observed.size() == 2 );
    CHECK( observed.at( 0 ).front().toByteArray() == QByteArrayLiteral( "READY" ) );
    CHECK( observed.at( 1 ).front().toByteArray() == QByteArrayLiteral( "READY" ) );
    CHECK( session.responseCounter( response.id ) == 1 );
}

TEST_CASE( "Reentrant line input retains the lineage and order of already buffered lines",
           "[serial][session][actions][response-lineage]" )
{
    ScopedActionsState restore;
    auto& manager = ActionsManager::instance();
    const auto response = testResponse( 7114 );
    REQUIRE( manager.importFromDefinitions( {}, { response } ).ok );
    manager.setAutoResponsesEnabled( true );
    StreamSession session( settingsFor( QStringLiteral( "TEST_REENTRANT_PARTIAL_ACTIONS" ) ) );
    StreamSessionTestAccess::openConnection( session );
    QSignalSpy observed( &session, &StreamSession::lineObserved );
    bool completed = false;
    QObject::connect( &session, &StreamSession::lineObserved, &session, [ & ] {
        if ( completed ) {
            return;
        }
        completed = true;
        session.setActionsEnabled( false );
        session.setActionsEnabled( true );
        session.setAutoResponsesEnabled( true );
        StreamSessionTestAccess::feedData( session, QByteArrayLiteral( "ADY\nREADY\n" ) );
    } );
    StreamSessionTestAccess::feedData( session, QByteArrayLiteral( "READY\nREADY\nRE" ) );
    REQUIRE( completed );
    REQUIRE( observed.size() == 4 );
    for ( const auto& line : observed ) {
        CHECK( line.front().toByteArray() == QByteArrayLiteral( "READY" ) );
    }
    CHECK( session.responseCounter( response.id ) == 1 );
    StreamSessionTestAccess::feedData( session, QByteArrayLiteral( "READY\n" ) );
    CHECK( session.responseCounter( response.id ) == 2 );
}

TEST_CASE( "Reentrant data observers cannot make an older completing chunk eligible",
           "[serial][session][actions][response-lineage]" )
{
    ScopedActionsState restore;
    auto& manager = ActionsManager::instance();
    const auto response = testResponse( 7115 );
    REQUIRE( manager.importFromDefinitions( {}, { response } ).ok );
    manager.setAutoResponsesEnabled( true );
    StreamSession session( settingsFor( QStringLiteral( "TEST_REENTRANT_DATA_ACTIONS" ) ) );
    StreamSessionTestAccess::openConnection( session );
    QSignalSpy observed( &session, &StreamSession::lineObserved );
    bool completed = false;
    QObject::connect( &session, &StreamSession::dataObserved, &session, [ & ] {
        if ( completed ) {
            return;
        }
        completed = true;
        session.setActionsEnabled( false );
        session.setActionsEnabled( true );
        session.setAutoResponsesEnabled( true );
        StreamSessionTestAccess::feedData( session, QByteArrayLiteral( "RE" ) );
    } );
    StreamSessionTestAccess::feedData( session, QByteArrayLiteral( "ADY\nREADY\n" ) );
    REQUIRE( completed );
    REQUIRE( observed.size() == 2 );
    CHECK( observed.at( 0 ).front().toByteArray() == QByteArrayLiteral( "READY" ) );
    CHECK( observed.at( 1 ).front().toByteArray() == QByteArrayLiteral( "READY" ) );
    CHECK( session.responseCounter( response.id ) == 0 );
    StreamSessionTestAccess::feedData( session, QByteArrayLiteral( "READY\n" ) );
    CHECK( session.responseCounter( response.id ) == 1 );
}

TEST_CASE( "Delayed actions validate the tab generation and automatic eligibility",
           "[serial][session][actions][actionruntime]" )
{
    ScopedActionsState restore;
    const auto automatic = GENERATE( false, true );
    const auto change = GENERATE( 0, 1, 2, 3, 4 );
    CAPTURE( automatic, change );
    auto& manager = ActionsManager::instance();
    manager.setAutoResponsesEnabled( true );
    StreamSession session( settingsFor( QStringLiteral( "TEST_DELAYED_ACTIONS" ) ) );
    StreamSessionTestAccess::openConnection( session );
    auto action = testAction( 7102 );
    action.parameters.delay = 10;
    action.parameters.repeatCount = 3;
    action.parameters.repeatInterval = 10;
    QSignalSpy dispatched( &session, &StreamSession::actionSent );
    QSignalSpy transmitted( &session, &StreamSession::dataTransmitted );
    QString error;
    REQUIRE( sendActionDefinition(
        &session, action, automatic ? ActionSendOrigin::Automatic : ActionSendOrigin::Manual, {},
        -1, &error ) );
    REQUIRE( error.isEmpty() );
    if ( change == 1 ) {
        session.setActionsEnabled( false );
        session.setActionsEnabled( true );
    }
    else if ( change == 2 ) {
        session.closeConnection();
        StreamSessionTestAccess::openConnection( session );
    }
    else if ( change == 3 ) {
        manager.setAutoResponsesEnabled( false );
    }
    if ( change == 4 ) {
        session.setAutoResponsesEnabled( false );
        session.setAutoResponsesEnabled( true );
    }
    const bool cancelled
        = change == 1 || change == 2 || ( automatic && ( change == 3 || change == 4 ) );
    if ( cancelled ) {
        REQUIRE( waitForActionTimers() );
    }
    else {
        REQUIRE( QTest::qWaitFor( [&dispatched] { return dispatched.size() >= 3; }, 5000 ) );
    }
    // A manual send ignores the initial delay (#142): its first transmission already happened
    // when the change came; only the remaining repeats are cancelled.
    const auto alreadySent = automatic ? 0 : 1;
    CHECK( dispatched.size() == ( cancelled ? alreadySent : 3 ) );
    // An actionSent signal proves logical dispatch only; there is no transport worker.
    CHECK( transmitted.isEmpty() );
    CHECK( session.isConnectionOpen() );
}

TEST_CASE( "The diagnostic journal records action sends when they happen and cancellations",
           "[serial][session][actions][actionruntime][diagnostics]" )
{
    using cilogg::diagnostics::ActivityJournal;
    ScopedActionsState restore;
    ActionsManager::instance().setAutoResponsesEnabled( true );
    StreamSession session( settingsFor( QStringLiteral( "TEST_JOURNAL_ACTIONS" ) ) );
    StreamSessionTestAccess::openConnection( session );
    QSignalSpy dispatched( &session, &StreamSession::actionSent );

    const auto outcomes = []( int actionId ) {
        QMap<QString, int> counts;
        for ( const auto& entry : ActivityJournal::entries() ) {
            if ( entry.category == "action" && entry.data.value( "actionId" ).toInt() == actionId ) {
                counts[ entry.data.value( "outcome" ).toString() ] += entry.repeats;
            }
        }
        return counts;
    };

    ActivityJournal::clear();
    auto sent = testAction( 7110 );
    sent.parameters.delay = 10;
    sent.parameters.repeatCount = 2;
    sent.parameters.repeatInterval = 10;
    REQUIRE( sendActionDefinition( &session, sent, ActionSendOrigin::Manual, {}, -1, nullptr ) );
    // A manual send goes out at once (#142); the repeat is still scheduled and not journaled.
    const auto immediate = outcomes( 7110 );
    CHECK( immediate.value( "sent" ) + immediate.value( "rejected" ) == 1 );
    REQUIRE( QTest::qWaitFor( [&dispatched] { return dispatched.size() >= 2; }, 5000 ) );
    const auto delivered = outcomes( 7110 );
    // The checked serial owner may reject a write on this logical test session; either way the
    // journal says what happened to each of the two sends.
    CHECK( delivered.value( "sent" ) + delivered.value( "rejected" ) == 2 );
    CHECK( delivered.value( "cancelled" ) == 0 );

    auto cancelled = testAction( 7111 );
    cancelled.parameters.delay = 10;
    cancelled.parameters.repeatCount = 2;
    cancelled.parameters.repeatInterval = 10;
    REQUIRE(
        sendActionDefinition( &session, cancelled, ActionSendOrigin::Manual, {}, -1, nullptr ) );
    session.setActionsEnabled( false );
    session.setActionsEnabled( true );
    REQUIRE( waitForActionTimers() );
    const auto dropped = outcomes( 7111 );
    CHECK( dropped.value( "cancelled" ) == 1 );
    CHECK( dropped.value( "sent" ) + dropped.value( "rejected" ) == 1 );
}

TEST_CASE( "Explicit manual sends remain available on an unmarked tab",
           "[serial][session][actions][actionruntime]" )
{
    ScopedActionsState restore;
    ActionsManager::instance().setAutoResponsesEnabled( false );
    StreamSession session( settingsFor( QStringLiteral( "TEST_MANUAL_ACTIONS" ), false ) );
    StreamSessionTestAccess::openConnection( session );
    auto action = testAction( 7103 );
    QSignalSpy dispatched( &session, &StreamSession::actionSent );
    QString error;
    REQUIRE( sendActionDefinition( &session, action, ActionSendOrigin::Manual, {}, -1, &error ) );
    CHECK( dispatched.size() == 1 );
    action.parameters.delay = 10;
    REQUIRE( sendActionDefinition( &session, action, ActionSendOrigin::Manual, {}, -1, &error ) );
    REQUIRE( QTest::qWaitFor( [&dispatched] { return dispatched.size() >= 2; }, 5000 ) );
    CHECK( dispatched.size() == 2 );
    CHECK_FALSE(
        sendActionDefinition( &session, action, ActionSendOrigin::Automatic, {}, -1, &error ) );
    CHECK_FALSE( error.isEmpty() );
    CHECK( dispatched.size() == 2 );
}

TEST_CASE( "Disabling a tab cancels remaining repeats after an immediate dispatch",
           "[serial][session][actions][actionruntime]" )
{
    ScopedActionsState restore;
    ActionsManager::instance().setAutoResponsesEnabled( true );
    const auto automatic = GENERATE( false, true );
    StreamSession session( settingsFor( QStringLiteral( "TEST_ACTION_REPEATS" ) ) );
    StreamSessionTestAccess::openConnection( session );
    auto action = testAction( 7104 );
    action.parameters.repeatCount = 3;
    action.parameters.repeatInterval = 10;
    QSignalSpy dispatched( &session, &StreamSession::actionSent );
    REQUIRE( sendActionDefinition(
        &session, action, automatic ? ActionSendOrigin::Automatic : ActionSendOrigin::Manual, {},
        -1, nullptr ) );
    REQUIRE( dispatched.size() == 1 );
    session.setActionsEnabled( false );
    session.setActionsEnabled( true );
    REQUIRE( waitForActionTimers() );
    CHECK( dispatched.size() == 1 );
}

TEST_CASE( "Delayed response steps and finalization cannot revive after tab changes",
           "[serial][session][actions][actionruntime]" )
{
    ScopedActionsState restore;
    const auto change = GENERATE( 0, 1, 2, 3, 4 );
    const auto finalize = GENERATE( false, true );
    CAPTURE( change, finalize );
    auto& manager = ActionsManager::instance();
    manager.setAutoResponsesEnabled( true );
    auto action = testAction( 7105 );
    // With finalization the action also has a delay of its own: the finalization (here closing
    // the connection) follows the action's last send, never the other way round (#259, Codex
    // review of #277), so the action goes out first when nothing changed.
    action.parameters.delay = finalize ? 30 : 0;
    REQUIRE( manager.importFromDefinitions( { action }, {} ).ok );
    auto response = testResponse( 7106 );
    response.response.steps = { { action.id, 10 } };
    response.response.stopCommunication = finalize;
    StreamSession session( settingsFor( QStringLiteral( "TEST_RESPONSE_FINALIZATION" ) ) );
    StreamSessionTestAccess::openConnection( session );
    QSignalSpy dispatched( &session, &StreamSession::actionSent );
    QSignalSpy closed( &session, &StreamSession::connectionClosed );
    QString error;
    REQUIRE( executeResponseDefinition( &session, response, {}, &error ) );
    REQUIRE( error.isEmpty() );
    if ( change == 1 ) {
        session.setActionsEnabled( false );
        session.setActionsEnabled( true );
    }
    else if ( change == 2 ) {
        session.closeConnection();
        StreamSessionTestAccess::openConnection( session );
        closed.clear();
    }
    else if ( change == 3 ) {
        manager.setAutoResponsesEnabled( false );
    }
    if ( change == 4 ) {
        session.setAutoResponsesEnabled( false );
        session.setAutoResponsesEnabled( true );
    }
    if ( change == 0 ) {
        REQUIRE( QTest::qWaitFor(
            [&] { return finalize ? !closed.isEmpty() : !dispatched.isEmpty(); }, 5000 ) );
    }
    if ( change != 0 || finalize ) {
        REQUIRE( waitForActionTimers() );
    }
    CHECK( dispatched.size() == ( change == 0 ? 1 : 0 ) );
    CHECK( closed.size() == ( change == 0 && finalize ? 1 : 0 ) );
    CHECK( session.isConnectionOpen() == ( change != 0 || !finalize ) );
}

TEST_CASE( "Delayed work of a pack's response stops when the packs change",
           "[serial][session][actions][actionruntime][E16]" )
{
    // E16c3 (Codex review of #176): a pack disabled, updated or removed before a delayed step or
    // the finalization of its response leaves nothing to send or close.
    ScopedActionsState restore;
    auto& settings = PersistentInfo::getSettings( app_settings{} );
    settings.remove( "PackActions" );
    const auto change = GENERATE( false, true );
    const auto finalize = GENERATE( false, true );
    CAPTURE( change, finalize );
    auto& manager = ActionsManager::instance();
    manager.setAutoResponsesEnabled( true );
    auto action = testAction( 1 );
    action.parameters.delay = finalize ? 30 : 0;
    auto response = testResponse( 1 );
    response.response.steps = { { 1, 10 } };
    response.response.stopCommunication = finalize;
    manager.setPackItems( { { "a.pack", "Pack A", { action }, { response } } } );
    REQUIRE( manager.packResponses().size() == 1 );
    const auto packResponse = manager.packResponses().first().response;
    StreamSession session( settingsFor( QStringLiteral( "TEST_PACK_DELAYED" ) ) );
    StreamSessionTestAccess::openConnection( session );
    QSignalSpy dispatched( &session, &StreamSession::actionSent );
    QSignalSpy closed( &session, &StreamSession::connectionClosed );
    QString error;
    REQUIRE( executeResponseDefinition( &session, packResponse, {}, &error ) );
    if ( change ) {
        manager.setPackItems( {} );
    }
    else {
        // The packs as they were: the delayed work runs.
        REQUIRE( QTest::qWaitFor(
            [ & ] { return finalize ? !closed.isEmpty() : !dispatched.isEmpty(); }, 5000 ) );
    }
    REQUIRE( waitForActionTimers() );
    // The finalization follows the action's last send (#259), so the action goes out first.
    CHECK( dispatched.size() == ( !change ? 1 : 0 ) );
    CHECK( closed.size() == ( !change && finalize ? 1 : 0 ) );
    CHECK( session.isConnectionOpen() == ( change || !finalize ) );
    manager.setPackItems( {} );
    settings.remove( "PackActions" );
}

TEST_CASE( "A pack action's later sends stop when the packs change",
           "[serial][session][actions][actionruntime][E16]" )
{
    // E16c3 (independent review of #176): its repeats (and a delayed first send) are scheduled in
    // sendActionDefinition, apart from the response's steps.
    ScopedActionsState restore;
    auto& settings = PersistentInfo::getSettings( app_settings{} );
    settings.remove( "PackActions" );
    const auto change = GENERATE( false, true );
    CAPTURE( change );
    auto& manager = ActionsManager::instance();
    auto action = testAction( 1 );
    action.parameters.repeat = true;
    action.parameters.repeatCount = 3;
    action.parameters.repeatInterval = 20;
    manager.setPackItems( { { "a.pack", "Pack A", { action }, {} } } );
    REQUIRE( manager.packActions().size() == 1 );
    const auto packAction = manager.packActions().first().action;
    StreamSession session( settingsFor( QStringLiteral( "TEST_PACK_REPEATS" ) ) );
    StreamSessionTestAccess::openConnection( session );
    QSignalSpy dispatched( &session, &StreamSession::actionSent );
    QString error;
    REQUIRE(
        sendActionDefinition( &session, packAction, ActionSendOrigin::Manual, {}, -1, &error ) );
    CHECK( dispatched.size() == 1 );
    if ( change ) {
        manager.setPackItems( {} );
    }
    REQUIRE( waitForActionTimers() );
    CHECK( dispatched.size() == ( change ? 1 : 3 ) );
    manager.setPackItems( {} );
    settings.remove( "PackActions" );
}

TEST_CASE( "A response that cannot run every step sends nothing, its inline action included",
           "[serial][session][actions][actionruntime][E16]" )
{
    // E16c3 (independent review of #176): a step whose pack action no enabled pack has.
    ScopedActionsState restore;
    auto& manager = ActionsManager::instance();
    manager.setAutoResponsesEnabled( true );
    auto response = testResponse( 7301 );
    response.response.hasInlineAction = true;
    response.response.inlineAction.value = QStringLiteral( "INLINE" );
    response.response.steps = { { -2, 0, {}, QStringLiteral( "a.pack/1" ) } };
    StreamSession session( settingsFor( QStringLiteral( "TEST_RESPONSE_UNRESOLVED" ) ) );
    StreamSessionTestAccess::openConnection( session );
    QSignalSpy dispatched( &session, &StreamSession::actionSent );
    QString error;
    CHECK_FALSE( executeResponseDefinition( &session, response, {}, &error ) );
    CHECK( error.contains( "Unknown action id" ) );
    REQUIRE( waitForActionTimers() );
    CHECK( dispatched.isEmpty() );
}

TEST_CASE( "Synchronous observers can invalidate automatic work before subsequent effects",
           "[serial][session][actions][actionruntime]" )
{
    ScopedActionsState restore;
    const auto observer = GENERATE( 0, 1, 2, 3 );
    const auto automaticToggle = GENERATE( false, true );
    CAPTURE( observer );
    auto& manager = ActionsManager::instance();
    manager.setAutoResponsesEnabled( true );
    const auto first = testAction( 7107 );
    const auto second = testAction( 7108 );
    auto response = testResponse( 7109 );
    response.response.steps = { { first.id, 0 }, { second.id, 0 } };
    response.response.stopCommunication = true;
    REQUIRE( manager.importFromDefinitions( { first, second }, { response } ).ok );
    StreamSession session( settingsFor( QStringLiteral( "TEST_ACTION_OBSERVERS" ) ) );
    StreamSessionTestAccess::openConnection( session );
    const auto invalidate = [ &session, automaticToggle ] {
        if ( automaticToggle ) {
            session.setAutoResponsesEnabled( false );
            session.setAutoResponsesEnabled( true );
        }
        else {
            session.setActionsEnabled( false );
            session.setActionsEnabled( true );
        }
    };
    if ( observer == 0 ) {
        QObject::connect( &session, &StreamSession::lineObserved, &session, invalidate );
    }
    else if ( observer == 1 ) {
        QObject::connect( &session, &StreamSession::responseMatched, &session, invalidate );
    }
    else if ( observer == 2 ) {
        QObject::connect( &session, &StreamSession::actionSent, &session, invalidate );
    }
    else {
        QObject::connect( &session, &StreamSession::dataObserved, &session, invalidate );
    }
    QSignalSpy dispatched( &session, &StreamSession::actionSent );
    QSignalSpy closed( &session, &StreamSession::connectionClosed );
    QSignalSpy lines( &session, &StreamSession::lineObserved );
    StreamSessionTestAccess::feedData( session, QByteArrayLiteral( "READY\n" ) );
    CHECK( lines.size() == 1 );
    CHECK( session.responseCounter( response.id ) == ( observer == 0 || observer == 3 ? 0 : 1 ) );
    CHECK( dispatched.size() == ( observer == 2 ? 1 : 0 ) );
    CHECK( closed.isEmpty() );
    CHECK( session.isConnectionOpen() );
}

TEST_CASE( "Destroyed action sessions leave no queued logical dispatch",
           "[serial][session][actions][actionruntime]" )
{
    ScopedActionsState restore;
    ActionsManager::instance().setAutoResponsesEnabled( true );
    auto session = std::make_unique<StreamSession>(
        settingsFor( QStringLiteral( "TEST_DESTROYED_ACTIONS" ) ) );
    StreamSessionTestAccess::openConnection( *session );
    QSignalSpy dispatched( session.get(), &StreamSession::actionSent );
    auto action = testAction( 7110 );
    action.parameters.delay = 10;
    REQUIRE( sendActionDefinition( session.get(), action, ActionSendOrigin::Automatic, {}, -1,
                                   nullptr ) );
    session.reset();
    REQUIRE( waitForActionTimers() );
    CHECK( dispatched.isEmpty() );
}

TEST_CASE( "An observation handler may destroy its session safely",
           "[serial][session][actions][actionruntime]" )
{
    const auto sendObserver = GENERATE( false, true );
    auto session = std::make_unique<StreamSession>(
        settingsFor( QStringLiteral( "TEST_DESTROYED_OBSERVER" ) ) );
    StreamSessionTestAccess::openConnection( *session );
    const QPointer<StreamSession> guard = session.get();
    if ( sendObserver ) {
        QObject::connect( session.get(), &StreamSession::actionSent, session.get(),
                          [ &session ] { session.reset(); } );
        const auto action = testAction( 7111 );
        CHECK_FALSE( sendActionDefinition( session.get(), action, ActionSendOrigin::Manual ) );
    }
    else {
        QObject::connect( session.get(), &StreamSession::lineObserved, session.get(),
                          [ &session ] { session.reset(); } );
        StreamSessionTestAccess::feedData( *session, QByteArrayLiteral( "READY\n" ) );
    }
    CHECK( guard.isNull() );
}

TEST_CASE( "Only confirmed serial writes count as transmitted", "[serial][session][actions]" )
{
    const auto request = QByteArrayLiteral( "GET VERSION:00;\r\n" );
    // A write the port confirmed is logged and reported in full.
    CHECK( SerialCaptureWorker::confirmedTransmission( request, request.size(), true ) == request );
    // A partial write: only the bytes the port accepted.
    CHECK( SerialCaptureWorker::confirmedTransmission( request, 4, true ) == "GET " );
    // A timed-out or failed write is not a transmission: nothing goes into the [TX] record.
    CHECK( SerialCaptureWorker::confirmedTransmission( request, request.size(), false ).isEmpty() );
    CHECK( SerialCaptureWorker::confirmedTransmission( request, -1, true ).isEmpty() );
    CHECK( SerialCaptureWorker::confirmedTransmission( request, 0, true ).isEmpty() );
}

TEST_CASE( "Capture file notices name the file the bytes were written to",
           "[serial][session][actions]" )
{
    // The COM tab reloads on these notices instead of waiting for the native watcher. A notice
    // still queued when the capture moves to a new file must name the old file.
    QTemporaryDir directory;
    REQUIRE( directory.isValid() );
    const auto oldFile = directory.filePath( QStringLiteral( "capture-old.log" ) );
    const auto newFile = directory.filePath( QStringLiteral( "capture-new.log" ) );

    SerialCaptureSettings settings;
    settings.portName = QStringLiteral( "TEST_CAPTURE_NOTICE" );
    settings.filePath = oldFile;
    SerialCaptureWorker worker( settings );
    REQUIRE( worker.switchCaptureFile( oldFile ) );

    QObject receiver;
    QStringList delivered;
    QObject::connect(
        &worker, &SerialCaptureWorker::captureFileWritten, &receiver,
        [ &delivered ]( const QString& path ) { delivered.append( path ); }, Qt::QueuedConnection );

    worker.appendToFile( QByteArrayLiteral( "RX into the old file\n" ) );
    // The capture moves on before the queued notice is delivered.
    REQUIRE( worker.switchCaptureFile( newFile ) );
    worker.appendToFile( QByteArrayLiteral( "RX into the new file\n" ) );

    REQUIRE( QTest::qWaitFor( [ &delivered ] { return delivered.size() == 2; }, 5000 ) );
    CHECK( delivered.at( 0 ) == oldFile );
    CHECK( delivered.at( 1 ) == newFile );
}

TEST_CASE( "A manual send ignores the action's initial delay; automatic sends keep it (#142)",
           "[serial][session][actions][actionruntime][send-latency]" )
{
    ScopedActionsState restore;
    ActionsManager::instance().setAutoResponsesEnabled( true );
    StreamSession session( settingsFor( QStringLiteral( "TEST_SEND_LATENCY" ) ) );
    StreamSessionTestAccess::openConnection( session );
    // A legacy-imported "Read Version" action: a 3600 ms initial delay.
    auto action = testAction( 7130 );
    action.sequence.value = QStringLiteral( "GET VERSION:01;" );
    action.parameters.delay = 3600;
    CHECK( initialSendDelayMs( action, ActionSendOrigin::Manual ) == 0 );
    CHECK( initialSendDelayMs( action, ActionSendOrigin::Automatic ) == 3600 );
    action.parameters.delay = -5;
    CHECK( initialSendDelayMs( action, ActionSendOrigin::Automatic ) == 0 );
    action.parameters.delay = 3600;

    // The bytes the session hands to its serial transport (admission into the checked writer in
    // the shared-writer build), and when.
    QElapsedTimer pressed;
    struct Write {
        QByteArray bytes;
        qint64 atMs = -1;
    };
    QVector<Write> written;
    StreamSessionTestAccess::setTransportSink(
        session, [ &written, &pressed ]( const QByteArray& bytes, bool ) {
            written.push_back( { bytes, pressed.elapsed() } );
        } );
    // A failing run may leave a timer pending: detach the sink before the locals go.
    const auto detachSink
        = qScopeGuard( [ &session ] { StreamSessionTestAccess::setTransportSink( session, {} ); } );

    pressed.start();
    REQUIRE( sendActionDefinition( &session, action, ActionSendOrigin::Manual, {}, -1, nullptr ) );
    // Written inside the call: nothing waits between the press and the transport.
    REQUIRE( written.size() == 1 );
    CHECK( written.front().bytes == QByteArrayLiteral( "GET VERSION:01;" ) );
    INFO( "press to write took " << written.front().atMs << " ms" );
    CHECK( written.front().atMs < 1000 ); // the old delay was 3600 ms

    // A response running the same action still waits for its configured delay.
    auto automatic = testAction( 7131 );
    automatic.parameters.delay = 40;
    pressed.restart();
    REQUIRE(
        sendActionDefinition( &session, automatic, ActionSendOrigin::Automatic, {}, -1, nullptr ) );
    CHECK( written.size() == 1 );
    REQUIRE( QTest::qWaitFor( [ &written ] { return written.size() == 2; }, 5000 ) );
    CHECK( written.back().bytes == QByteArrayLiteral( "PING" ) );
    // Qt's coarse timers may fire up to 5% early; the point is only "not immediate".
    CHECK( written.back().atMs >= 30 );

    // Manual repeats: the first goes out at once, the next after the repeat interval.
    auto repeated = testAction( 7132 );
    repeated.parameters.delay = 3600;
    repeated.parameters.repeatCount = 2;
    repeated.parameters.repeatInterval = 20;
    pressed.restart();
    REQUIRE(
        sendActionDefinition( &session, repeated, ActionSendOrigin::Manual, {}, -1, nullptr ) );
    CHECK( written.size() == 3 );
    REQUIRE( QTest::qWaitFor( [ &written ] { return written.size() == 4; }, 1000 ) );
    CHECK( written.back().atMs >= 15 );
    CHECK( written.back().atMs < 3600 );
}

namespace {
ResponseActionStep inlineResponseStep( const QString& value, int delayMs )
{
    ResponseActionStep step;
    step.kind = ResponseStepKind::Inline;
    step.inlineAction.value = value;
    step.delayMs = delayMs;
    return step;
}

struct JournaledSend {
    int actionId = -1;
    QDateTime time;
};

// The sends the diagnostic journal recorded, in order. An inline step sends an action without an
// id (-1), which actionSent does not announce (as for the legacy inline action), so the journal is
// where every step's send shows. The checked serial owner may reject a write on these logical
// test sessions; either way the send happened.
QVector<JournaledSend> journaledSends()
{
    QVector<JournaledSend> sends;
    for ( const auto& entry : cilogg::diagnostics::ActivityJournal::entries() ) {
        const auto outcome = entry.data.value( "outcome" ).toString();
        if ( entry.category == "action" && ( outcome == "sent" || outcome == "rejected" ) ) {
            for ( int repeat = 0; repeat < entry.repeats; ++repeat ) {
                sends.push_back( { entry.data.value( "actionId" ).toInt(), entry.time } );
            }
        }
    }
    return sends;
}
} // namespace

TEST_CASE( "A step waits for the previous saved action's own delay and repeats",
           "[serial][session][actions][actionruntime][responses]" )
{
    // Codex review of #277: a saved action with an initial delay of its own (automatic sends)
    // and repeats goes out later than when it is started; the next step follows its last send.
    ScopedActionsState restore;
    auto& manager = ActionsManager::instance();
    manager.setAutoResponsesEnabled( true );
    auto slow = testAction( 7411 );
    slow.sequence.value = QStringLiteral( "SLOW" );
    slow.parameters.delay = 30;
    slow.parameters.repeatCount = 2;
    slow.parameters.repeat = true;
    slow.parameters.repeatInterval = 20;
    REQUIRE( manager.importFromDefinitions( { slow }, {} ).ok );
    auto response = testResponse( 7412 );
    response.response.steps = { { slow.id, 0 }, inlineResponseStep( QStringLiteral( "AFTER" ), 0 ) };
    StreamSession session( settingsFor( QStringLiteral( "TEST_STEP_ORDER" ) ) );
    StreamSessionTestAccess::openConnection( session );
    cilogg::diagnostics::ActivityJournal::clear();
    const auto startedAt = QDateTime::currentDateTimeUtc();
    QString error;
    REQUIRE( executeResponseDefinition( &session, response, {}, &error ) );
    // Nothing goes out before the saved action's own delay: not the inline step either.
    CHECK( journaledSends().isEmpty() );
    REQUIRE( QTest::qWaitFor( [] { return journaledSends().size() >= 3; }, 5000 ) );
    REQUIRE( waitForActionTimers() );
    const auto sends = journaledSends();
    REQUIRE( sends.size() == 3 );
    // Both repeats of the saved action, then the inline step: never the inline step first.
    CHECK( sends.at( 0 ).actionId == slow.id );
    CHECK( sends.at( 1 ).actionId == slow.id );
    CHECK( sends.at( 2 ).actionId == -1 );
    CHECK( sends.at( 1 ).time <= sends.at( 2 ).time );
    // The inline step waits for the second repeat: 30 + 20 ms (one allowed for rounding).
    CHECK( startedAt.msecsTo( sends.at( 2 ).time ) >= 49 );

    // The same with a delay on the saved action's step (Codex review of #277): the steps are
    // chained, so the inline step still follows the last repeat, at 15 + 30 + 20 ms or later.
    auto delayed = testResponse( 7413 );
    delayed.response.steps = { { slow.id, 15 }, inlineResponseStep( QStringLiteral( "LAST" ), 0 ) };
    cilogg::diagnostics::ActivityJournal::clear();
    const auto delayedAt = QDateTime::currentDateTimeUtc();
    REQUIRE( executeResponseDefinition( &session, delayed, {}, &error ) );
    CHECK( journaledSends().isEmpty() );
    REQUIRE( QTest::qWaitFor( [] { return journaledSends().size() >= 3; }, 5000 ) );
    REQUIRE( waitForActionTimers() );
    const auto chained = journaledSends();
    REQUIRE( chained.size() == 3 );
    CHECK( chained.at( 0 ).actionId == slow.id );
    CHECK( chained.at( 1 ).actionId == slow.id );
    CHECK( chained.at( 2 ).actionId == -1 );
    CHECK( delayedAt.msecsTo( chained.at( 2 ).time ) >= 64 );
}

TEST_CASE( "A step's delay counts from the previous action's actual last send",
           "[serial][session][actions][actionruntime][responses]" )
{
    // Local Codex review of #277: when the event loop stalls past a saved action's own delay,
    // the next step still waits its whole delay after that action actually went out.
    ScopedActionsState restore;
    auto& manager = ActionsManager::instance();
    manager.setAutoResponsesEnabled( true );
    auto slow = testAction( 7421 );
    slow.sequence.value = QStringLiteral( "SLOW" );
    slow.parameters.delay = 20;
    REQUIRE( manager.importFromDefinitions( { slow }, {} ).ok );
    auto response = testResponse( 7422 );
    response.response.steps = { { slow.id, 0 }, inlineResponseStep( QStringLiteral( "NEXT" ), 60 ) };
    StreamSession session( settingsFor( QStringLiteral( "TEST_STEP_STALL" ) ) );
    StreamSessionTestAccess::openConnection( session );
    cilogg::diagnostics::ActivityJournal::clear();
    QString error;
    REQUIRE( executeResponseDefinition( &session, response, {}, &error ) );
    QThread::msleep( 200 ); // the event loop stalls past both nominal deadlines
    REQUIRE( QTest::qWaitFor( [] { return journaledSends().size() >= 2; }, 5000 ) );
    REQUIRE( waitForActionTimers() );
    const auto sends = journaledSends();
    REQUIRE( sends.size() == 2 );
    CHECK( sends.at( 0 ).actionId == slow.id );
    CHECK( sends.at( 1 ).actionId == -1 );
    CHECK( sends.at( 0 ).time.msecsTo( sends.at( 1 ).time ) >= 59 );
}

TEST_CASE( "A pack change stops the inline steps after a pending pack action",
           "[serial][session][actions][actionruntime][responses][E16]" )
{
    // Local Codex review of #277: a response that runs a pack action stops as a whole when the
    // packs change, so it never sends the inline steps of a sequence whose pack action was
    // cancelled.
    ScopedActionsState restore;
    auto& settings = PersistentInfo::getSettings( app_settings{} );
    settings.remove( "PackActions" );
    auto& manager = ActionsManager::instance();
    manager.setAutoResponsesEnabled( true );
    auto packed = testAction( 1 );
    packed.parameters.delay = 50;
    manager.setPackItems( { { "a.pack", "Pack A", { packed }, {} } } );
    REQUIRE( manager.packActions().size() == 1 );
    const auto packActionId = manager.packActions().first().action.id;
    auto response = testResponse( 7423 );
    response.response.steps = { { packActionId, 0 }, inlineResponseStep( QStringLiteral( "AFTER" ), 0 ) };
    StreamSession session( settingsFor( QStringLiteral( "TEST_PACK_INLINE" ) ) );
    StreamSessionTestAccess::openConnection( session );
    cilogg::diagnostics::ActivityJournal::clear();
    QString error;
    REQUIRE( executeResponseDefinition( &session, response, {}, &error ) );
    manager.setPackItems( {} );
    REQUIRE( waitForActionTimers() );
    QTest::qWait( 100 );
    for ( const auto& send : journaledSends() ) {
        CHECK( send.actionId != -1 );
    }
    settings.remove( "PackActions" );
}

TEST_CASE( "A step follows every repeat of the previous action across the 2 s timer boundary",
           "[serial][session][actions][actionruntime][responses]" )
{
    // Local Codex review of #277: the first repeat's timer is under 2 s and the second's over
    // it (where Qt's default timer is a coarse one that may fire early); the next step still
    // waits for both, and both go out.
    ScopedActionsState restore;
    auto& manager = ActionsManager::instance();
    manager.setAutoResponsesEnabled( true );
    auto repeated = testAction( 7431 );
    repeated.sequence.value = QStringLiteral( "REP" );
    repeated.parameters.delay = 1990;
    repeated.parameters.repeat = true;
    repeated.parameters.repeatCount = 2;
    repeated.parameters.repeatInterval = 20;
    REQUIRE( manager.importFromDefinitions( { repeated }, {} ).ok );
    auto response = testResponse( 7432 );
    response.response.steps = { { repeated.id, 0 }, inlineResponseStep( QStringLiteral( "AFTER" ), 0 ) };
    response.response.stopCommunication = true;
    StreamSession session( settingsFor( QStringLiteral( "TEST_STEP_BOUNDARY" ) ) );
    StreamSessionTestAccess::openConnection( session );
    QSignalSpy closed( &session, &StreamSession::connectionClosed );
    cilogg::diagnostics::ActivityJournal::clear();
    QString error;
    REQUIRE( executeResponseDefinition( &session, response, {}, &error ) );
    REQUIRE( QTest::qWaitFor( [ & ] { return !closed.isEmpty(); }, 10000 ) );
    const auto sends = journaledSends();
    REQUIRE( sends.size() == 3 );
    CHECK( sends.at( 0 ).actionId == repeated.id );
    CHECK( sends.at( 1 ).actionId == repeated.id );
    CHECK( sends.at( 2 ).actionId == -1 );
}

TEST_CASE( "A pack change stops a user action's own timed sends in a run with a pack action",
           "[serial][session][actions][actionruntime][responses][E16]" )
{
    // Local Codex review of #277: the run as a whole is cancelled, also inside a user action's
    // initial delay and repeats.
    ScopedActionsState restore;
    auto& settings = PersistentInfo::getSettings( app_settings{} );
    settings.remove( "PackActions" );
    auto& manager = ActionsManager::instance();
    manager.setAutoResponsesEnabled( true );
    auto mine = testAction( 7433 );
    mine.sequence.value = QStringLiteral( "MINE" );
    mine.parameters.delay = 50;
    REQUIRE( manager.importFromDefinitions( { mine }, {} ).ok );
    manager.setPackItems( { { "a.pack", "Pack A", { testAction( 1 ) }, {} } } );
    REQUIRE( manager.packActions().size() == 1 );
    const auto packActionId = manager.packActions().first().action.id;
    auto response = testResponse( 7434 );
    response.response.steps = { { packActionId, 0 }, { mine.id, 0 } };
    StreamSession session( settingsFor( QStringLiteral( "TEST_PACK_USER_TIMED" ) ) );
    StreamSessionTestAccess::openConnection( session );
    cilogg::diagnostics::ActivityJournal::clear();
    QString error;
    REQUIRE( executeResponseDefinition( &session, response, {}, &error ) );
    manager.setPackItems( {} );
    REQUIRE( waitForActionTimers() );
    QTest::qWait( 100 );
    for ( const auto& send : journaledSends() ) {
        CHECK( send.actionId != mine.id );
    }
    settings.remove( "PackActions" );
}

TEST_CASE( "A send observer that changes the packs cancels the run's current send",
           "[serial][session][actions][actionruntime][responses][E16]" )
{
    // Local Codex review of #277: the run's cancellation is checked again after the send
    // observers (actionSent) ran, so a pack change made there stops that very send.
    ScopedActionsState restore;
    auto& settings = PersistentInfo::getSettings( app_settings{} );
    settings.remove( "PackActions" );
    auto& manager = ActionsManager::instance();
    manager.setAutoResponsesEnabled( true );
    auto mine = testAction( 7435 );
    mine.sequence.value = QStringLiteral( "MINE" );
    mine.parameters.delay = 30;
    REQUIRE( manager.importFromDefinitions( { mine }, {} ).ok );
    manager.setPackItems( { { "a.pack", "Pack A", { testAction( 1 ) }, {} } } );
    REQUIRE( manager.packActions().size() == 1 );
    const auto packActionId = manager.packActions().first().action.id;
    auto response = testResponse( 7436 );
    response.response.steps = { { packActionId, 0 }, { mine.id, 0 } };
    StreamSession session( settingsFor( QStringLiteral( "TEST_PACK_OBSERVER" ) ) );
    StreamSessionTestAccess::openConnection( session );
    QObject::connect( &session, &StreamSession::actionSent, &session,
                      [ &manager, id = mine.id ]( int actionId ) {
                          if ( actionId == id ) {
                              manager.setPackItems( {} );
                          }
                      } );
    cilogg::diagnostics::ActivityJournal::clear();
    QString error;
    REQUIRE( executeResponseDefinition( &session, response, {}, &error ) );
    REQUIRE( waitForActionTimers() );
    QTest::qWait( 100 );
    for ( const auto& send : journaledSends() ) {
        CHECK( send.actionId != mine.id );
    }
    settings.remove( "PackActions" );
}

TEST_CASE( "Inline response steps run in order with cumulative delays between saved actions",
           "[serial][session][actions][actionruntime][responses]" )
{
    // #259: each step's delay counts from the previous one, whatever its kind.
    using cilogg::diagnostics::ActivityJournal;
    ScopedActionsState restore;
    auto& manager = ActionsManager::instance();
    manager.setAutoResponsesEnabled( true );
    auto first = testAction( 7401 );
    first.sequence.value = QStringLiteral( "SAVED1" );
    auto second = testAction( 7402 );
    second.sequence.value = QStringLiteral( "SAVED2" );
    REQUIRE( manager.importFromDefinitions( { first, second }, {} ).ok );
    auto response = testResponse( 7403 );
    response.response.steps = { inlineResponseStep( QStringLiteral( "A${1}" ), 0 ),
                                { first.id, 10 },
                                inlineResponseStep( QStringLiteral( "B" ), 10 ),
                                { second.id, 5 } };
    StreamSession session( settingsFor( QStringLiteral( "TEST_INLINE_STEPS" ) ) );
    StreamSessionTestAccess::openConnection( session );
    QSignalSpy dispatched( &session, &StreamSession::actionSent );
    ActivityJournal::clear();
    const auto matchedAt = QDateTime::currentDateTimeUtc();
    QString error;
    REQUIRE( executeResponseDefinition( &session, response,
                                        { { QStringLiteral( "1" ), QStringLiteral( "7" ) } },
                                        &error ) );
    REQUIRE( error.isEmpty() );
    // The first step has no delay: it goes out at once.
    REQUIRE( journaledSends().size() == 1 );
    REQUIRE( QTest::qWaitFor( [] { return journaledSends().size() >= 4; }, 5000 ) );
    REQUIRE( waitForActionTimers() );
    const auto sends = journaledSends();
    REQUIRE( sends.size() == 4 );

    const QVector<int> ids{ -1, first.id, -1, second.id };
    // Cumulative: 0, 10, 20 and 25 ms after the match (timers never fire early; the journal keeps
    // milliseconds, so one is allowed for rounding).
    const QVector<qint64> earliest{ 0, 9, 19, 24 };
    for ( int index = 0; index < 4; ++index ) {
        CAPTURE( index );
        CHECK( sends.at( index ).actionId == ids.at( index ) );
        CHECK( matchedAt.msecsTo( sends.at( index ).time ) >= earliest.at( index ) );
        if ( index > 0 ) {
            CHECK( sends.at( index - 1 ).time <= sends.at( index ).time );
        }
    }
    // The saved actions are announced with their place among the saved actions (the numbers
    // scripts saw before steps had kinds) and their bytes.
    REQUIRE( dispatched.size() == 2 );
    CHECK( dispatched.at( 0 ).at( 0 ).toInt() == first.id );
    CHECK( dispatched.at( 0 ).at( 2 ).toInt() == 0 );
    CHECK( dispatched.at( 0 ).at( 3 ).toByteArray() == QByteArrayLiteral( "SAVED1" ) );
    CHECK( dispatched.at( 1 ).at( 0 ).toInt() == second.id );
    CHECK( dispatched.at( 1 ).at( 2 ).toInt() == 1 );
    CHECK( dispatched.at( 1 ).at( 3 ).toByteArray() == QByteArrayLiteral( "SAVED2" ) );
}

TEST_CASE( "A response with an unresolvable action step sends none of its inline steps",
           "[serial][session][actions][actionruntime][responses]" )
{
    // #259: every saved action is resolved before anything is sent.
    using cilogg::diagnostics::ActivityJournal;
    ScopedActionsState restore;
    auto& manager = ActionsManager::instance();
    manager.setAutoResponsesEnabled( true );
    auto response = testResponse( 7404 );
    response.response.steps = { inlineResponseStep( QStringLiteral( "BEFORE" ), 0 ),
                                { -2, 0, {}, QStringLiteral( "a.pack/1" ) },
                                inlineResponseStep( QStringLiteral( "AFTER" ), 0 ) };
    StreamSession session( settingsFor( QStringLiteral( "TEST_INLINE_UNRESOLVED" ) ) );
    StreamSessionTestAccess::openConnection( session );
    QSignalSpy dispatched( &session, &StreamSession::actionSent );
    ActivityJournal::clear();
    QString error;
    CHECK_FALSE( executeResponseDefinition( &session, response, {}, &error ) );
    CHECK( error.contains( "Unknown action id" ) );
    REQUIRE( waitForActionTimers() );
    CHECK( journaledSends().isEmpty() );
    CHECK( dispatched.isEmpty() );
}

TEST_CASE( "Delayed inline response steps stop when the tab or automatic responses change",
           "[serial][session][actions][actionruntime][responses]" )
{
    using cilogg::diagnostics::ActivityJournal;
    ScopedActionsState restore;
    const auto change = GENERATE( 0, 1, 2, 3, 4 );
    CAPTURE( change );
    auto& manager = ActionsManager::instance();
    manager.setAutoResponsesEnabled( true );
    auto response = testResponse( 7405 );
    response.response.steps = { inlineResponseStep( QStringLiteral( "LATE" ), 10 ) };
    StreamSession session( settingsFor( QStringLiteral( "TEST_INLINE_DELAYED" ) ) );
    StreamSessionTestAccess::openConnection( session );
    ActivityJournal::clear();
    QString error;
    REQUIRE( executeResponseDefinition( &session, response, {}, &error ) );
    CHECK( journaledSends().isEmpty() );
    if ( change == 1 ) {
        session.setActionsEnabled( false );
        session.setActionsEnabled( true );
    }
    else if ( change == 2 ) {
        session.closeConnection();
        StreamSessionTestAccess::openConnection( session );
    }
    else if ( change == 3 ) {
        manager.setAutoResponsesEnabled( false );
    }
    else if ( change == 4 ) {
        session.setAutoResponsesEnabled( false );
        session.setAutoResponsesEnabled( true );
    }
    if ( change == 0 ) {
        REQUIRE( QTest::qWaitFor( [] { return !journaledSends().isEmpty(); }, 5000 ) );
    }
    REQUIRE( waitForActionTimers() );
    CHECK( journaledSends().size() == ( change == 0 ? 1 : 0 ) );
}

namespace {
// #259b: a process step that runs the test fixture with `arguments`.
ResponseActionStep fixtureStep( const QStringList& arguments, bool wait = true, int delayMs = 0 )
{
    ResponseActionStep step;
    step.kind = ResponseStepKind::Process;
    step.delayMs = delayMs;
    step.process.program = QStringLiteral( RESPONSE_PROCESS_FIXTURE_PATH );
    step.process.arguments = arguments;
    step.process.wait = wait;
    return step;
}

// The response journal entries with `outcome`, in order; an entry the journal folded (identical
// to a recent one) counts once for each time it was recorded.
QVector<cilogg::diagnostics::JournalEntry> responseEntries( const QString& outcome )
{
    QVector<cilogg::diagnostics::JournalEntry> found;
    for ( const auto& entry : cilogg::diagnostics::ActivityJournal::entries() ) {
        if ( entry.category == "response" && entry.data.value( "outcome" ).toString() == outcome ) {
            for ( int repeat = 0; repeat < entry.repeats; ++repeat ) {
                found.push_back( entry );
            }
        }
    }
    return found;
}

// The kept output lines the steps' summary entries carry (#259b review round 2: one journal entry
// per step when it ends, with its last kept lines, never one per line).
QStringList keptOutput()
{
    QStringList lines;
    for ( const auto* outcome : { "process_exited", "process_failed" } ) {
        for ( const auto& entry : responseEntries( QLatin1String( outcome ) ) ) {
            lines.append( entry.data.value( "lastLines" ).toStringList() );
        }
    }
    return lines;
}

// How many lines the program's step has kept so far (the run's buffer, as its QProcess reports it).
qint64 keptLineCount( const QProcess* program )
{
    return program->property( "ciloggKeptLineCount" ).toLongLong();
}

// Approves the response's programs for the test, and forgets the approval after it.
class ScopedProcessApproval {
public:
    explicit ScopedProcessApproval( const ResponseDefinition& response )
        : response_( response )
    {
        ActionsManager::instance().approveProcesses( response_ );
    }
    ~ScopedProcessApproval()
    {
        auto none = response_;
        none.response.steps.clear();
        ActionsManager::instance().approveProcesses( none );
    }

private:
    ResponseDefinition response_;
};

// Waits until no program the fixture started for `session` still runs.
bool waitForPrograms( StreamSession& session )
{
    return QTest::qWaitFor(
        [ &session ] {
            const auto processes = session.findChildren<QProcess*>();
            return std::none_of( processes.cbegin(), processes.cend(), []( const QProcess* process ) {
                return process->state() != QProcess::NotRunning;
            } );
        },
        15000 );
}
} // namespace

TEST_CASE( "A process step that waits holds the next step until its program exits (#259b)",
           "[serial][session][actions][actionruntime][responses][process]" )
{
    using cilogg::diagnostics::ActivityJournal;
    ScopedActionsState restore;
    ActionsManager::instance().setAutoResponsesEnabled( true );
    const bool waits = GENERATE( true, false );
    CAPTURE( waits );
    auto response = testResponse( 7501 );
    response.response.steps = { fixtureStep( { "--sleep", "400" }, waits ),
                                inlineResponseStep( QStringLiteral( "AFTER" ), 0 ) };
    ScopedProcessApproval approval( response );
    StreamSession session( settingsFor( QStringLiteral( "TEST_PROCESS_WAIT" ) ) );
    StreamSessionTestAccess::openConnection( session );
    ActivityJournal::clear();
    QElapsedTimer elapsed;
    elapsed.start();
    QString error;
    REQUIRE( executeResponseDefinition( &session, response, {}, &error ) );
    CHECK( error.isEmpty() );
    CHECK( responseEntries( QStringLiteral( "process_started" ) ).size() == 1 );
    if ( waits ) {
        // The inline step goes out only after the program's exit.
        CHECK( journaledSends().isEmpty() );
        REQUIRE( QTest::qWaitFor( [] { return !journaledSends().isEmpty(); }, 15000 ) );
        CHECK( elapsed.elapsed() >= 390 );
        CHECK( responseEntries( QStringLiteral( "process_exited" ) ).size() == 1 );
    }
    else {
        // As soon as the program started (the start does not block, so on some platforms that
        // comes from the event loop), while it still runs.
        REQUIRE( QTest::qWaitFor( [] { return !journaledSends().isEmpty(); }, 15000 ) );
        CHECK( journaledSends().size() == 1 );
        CHECK( responseEntries( QStringLiteral( "process_exited" ) ).isEmpty() );
    }
    REQUIRE( waitForPrograms( session ) );
    REQUIRE( waitForActionTimers() );
    CHECK( journaledSends().size() == 1 );
    CHECK( responseEntries( QStringLiteral( "process_exited" ) ).size() == 1 );
}

TEST_CASE( "A process step fails on a timeout or an exit code, and stops the run only when asked",
           "[serial][session][actions][actionruntime][responses][process]" )
{
    using cilogg::diagnostics::ActivityJournal;
    ScopedActionsState restore;
    ActionsManager::instance().setAutoResponsesEnabled( true );
    const bool timeout = GENERATE( true, false );
    const bool stop = GENERATE( true, false );
    CAPTURE( timeout, stop );
    auto step = timeout ? fixtureStep( { "--sleep", "20000" } ) : fixtureStep( { "--exit", "3" } );
    // Long enough for a loaded machine to start the program, far below its sleep.
    step.process.timeoutMs = timeout ? 1500 : 15000;
    step.process.stopOnFailure = stop;
    auto response = testResponse( 7502 );
    response.response.steps = { step, inlineResponseStep( QStringLiteral( "AFTER" ), 0 ) };
    ScopedProcessApproval approval( response );
    StreamSession session( settingsFor( QStringLiteral( "TEST_PROCESS_FAIL" ) ) );
    StreamSessionTestAccess::openConnection( session );
    ActivityJournal::clear();
    QElapsedTimer elapsed;
    elapsed.start();
    QString error;
    REQUIRE( executeResponseDefinition( &session, response, {}, &error ) );
    REQUIRE( QTest::qWaitFor(
        [] { return !responseEntries( QStringLiteral( "process_failed" ) ).isEmpty(); }, 15000 ) );
    const auto failed = responseEntries( QStringLiteral( "process_failed" ) ).front();
    if ( timeout ) {
        // Killed at its timeout, long before its own end.
        CHECK( failed.text.contains( "timed out" ) );
        CHECK( elapsed.elapsed() < 15000 );
    }
    else {
        CHECK( failed.data.value( "exitCode" ).toInt() == 3 );
    }
    CHECK( failed.data.value( "program" ).toString() == QStringLiteral( RESPONSE_PROCESS_FIXTURE_PATH ) );
    REQUIRE( waitForPrograms( session ) );
    REQUIRE( waitForActionTimers() );
    CHECK( journaledSends().size() == ( stop ? 0 : 1 ) );
}

TEST_CASE( "A process step's arguments get the placeholders, each staying one argument",
           "[serial][session][actions][actionruntime][responses][process]" )
{
    ScopedActionsState restore;
    ActionsManager::instance().setAutoResponsesEnabled( true );
    QTemporaryDir folder;
    REQUIRE( folder.isValid() );
    const auto record = folder.filePath( "args.json" );
    auto response = testResponse( 7503 );
    response.match.type = ResponseMatchType::Regex;
    response.match.value = QStringLiteral( "READY (?<who>\\w+) (\\d+)" );
    response.match.compiled = QRegularExpression( response.match.value );
    response.response.steps = { fixtureStep( { "--record", record, "${line}", "${match}",
                                               "two ${who} words", "${2}", "${port}", "${tab}",
                                               "${timestamp}", "{who} stays" } ) };
    ScopedProcessApproval approval( response );
    StreamSession session( settingsFor( QStringLiteral( "TEST_PROCESS_ARGS" ) ) );
    StreamSessionTestAccess::openConnection( session );
    const auto line = QStringLiteral( "boot: READY alice 42 now" );
    const auto match = matchResponseDefinition( response, line.toLatin1(), line );
    REQUIRE( match.matched );
    QString error;
    REQUIRE( executeResponseDefinition( &session, response, match.captures, &error, line ) );
    REQUIRE( waitForPrograms( session ) );
    QFile file( record );
    REQUIRE( file.open( QIODevice::ReadOnly ) );
    const auto recorded = file.readAll();
    CAPTURE( recorded.toStdString() );
    const auto arguments = QJsonDocument::fromJson( recorded ).array();
    REQUIRE( arguments.size() == 10 );
    CHECK( arguments.at( 2 ).toString() == line );
    CHECK( arguments.at( 3 ).toString() == QStringLiteral( "READY alice 42" ) );
    CHECK( arguments.at( 4 ).toString() == QStringLiteral( "two alice words" ) );
    CHECK( arguments.at( 5 ).toString() == QStringLiteral( "42" ) );
    CHECK( arguments.at( 6 ).toString() == QStringLiteral( "TEST_PROCESS_ARGS" ) );
    CHECK( arguments.at( 7 ).toString() == QStringLiteral( "logical-actions-test.log" ) );
    CHECK( QDateTime::fromString( arguments.at( 8 ).toString(), Qt::ISODateWithMs ).isValid() );
    CHECK( arguments.at( 9 ).toString() == QStringLiteral( "{who} stays" ) );

    // A placeholder with no value runs nothing.
    response.response.steps = { fixtureStep( { "${nothing}" } ) };
    ScopedProcessApproval again( response );
    cilogg::diagnostics::ActivityJournal::clear();
    CHECK_FALSE( executeResponseDefinition( &session, response, match.captures, &error, line ) );
    CHECK( error.contains( "nothing" ) );
    CHECK( responseEntries( QStringLiteral( "process_started" ) ).isEmpty() );

    // And the plain placeholders of a string match: the text as the line spells it.
    ResponseDefinition plain = testResponse( 7504 );
    const auto values = responseProcessPlaceholders( plain, {}, QStringLiteral( "x ready y" ),
                                                     "P", "T", QDateTime::currentDateTime() );
    CHECK( values.value( "match" ) == QStringLiteral( "ready" ) );
    CHECK( values.value( "port" ) == QStringLiteral( "P" ) );
    CHECK( values.value( "tab" ) == QStringLiteral( "T" ) );

    // A hex match's ${match} is the bytes it matched, not the hex expression (Codex review of
    // #324).
    ResponseDefinition hex = testResponse( 7505 );
    hex.match.type = ResponseMatchType::HexString;
    hex.match.value = QStringLiteral( "41 42" );
    const auto hexValues = responseProcessPlaceholders( hex, {}, QStringLiteral( "xxABxx" ), "P",
                                                        "T", QDateTime::currentDateTime() );
    CHECK( hexValues.value( "match" ) == QStringLiteral( "AB" ) );
}

TEST_CASE( "A process step keeps the output lines its filter keeps (#259b)",
           "[serial][session][actions][actionruntime][responses][process]" )
{
    using cilogg::diagnostics::ActivityJournal;
    ScopedActionsState restore;
    ActionsManager::instance().setAutoResponsesEnabled( true );
    const auto mode = GENERATE( 0, 1, 2, 3, 4, 5 );
    CAPTURE( mode );
    auto step = fixtureStep( { "--print", "OK 1", "--print", "skip me", "--stderr", "ok 2 err",
                               "--print", "OK 3" } );
    step.process.capture = true;
    QStringList expected;
    switch ( mode ) {
    case 0: // no filter: every stdout line
        expected = { "OK 1", "skip me", "OK 3" };
        break;
    case 1: // plain
        step.process.filter.pattern = QStringLiteral( "^OK" );
        expected = { "OK 1", "OK 3" };
        break;
    case 2: // inverted
        step.process.filter.pattern = QStringLiteral( "^OK" );
        step.process.filter.invert = true;
        expected = { "skip me" };
        break;
    case 3: // case-insensitive, with stderr
        step.process.captureStderr = true;
        step.process.filter.pattern = QStringLiteral( "^ok" );
        step.process.filter.caseInsensitive = true;
        expected = { "OK 1", "ok 2 err", "OK 3" };
        break;
    case 4: // a capture group
        step.process.filter.pattern = QStringLiteral( "^OK (\\d)" );
        step.process.filter.group = QStringLiteral( "1" );
        expected = { "1", "3" };
        break;
    default: // not captured: nothing is kept
        step.process.capture = false;
        break;
    }
    auto response = testResponse( 7505 );
    response.response.steps = { step };
    ScopedProcessApproval approval( response );
    StreamSession session( settingsFor( QStringLiteral( "TEST_PROCESS_OUTPUT" ) ) );
    StreamSessionTestAccess::openConnection( session );
    ActivityJournal::clear();
    QString error;
    REQUIRE( executeResponseDefinition( &session, response, {}, &error ) );
    REQUIRE( QTest::qWaitFor(
        [] { return !responseEntries( QStringLiteral( "process_exited" ) ).isEmpty(); }, 15000 ) );
    // Stdout and stderr are separate pipes unless merged: compare as sets when merged.
    auto kept = keptOutput();
    if ( mode == 3 ) {
        kept.sort();
        expected.sort();
    }
    CHECK( kept == expected );
}

TEST_CASE( "A response skips while its program still runs, and runs nothing unapproved (#259b)",
           "[serial][session][actions][actionruntime][responses][process]" )
{
    using cilogg::diagnostics::ActivityJournal;
    ScopedActionsState restore;
    ActionsManager::instance().setAutoResponsesEnabled( true );
    auto response = testResponse( 7506 );
    response.response.steps = { fixtureStep( { "--sleep", "800" }, false ),
                                inlineResponseStep( QStringLiteral( "SENT" ), 0 ) };
    response.response.skipIfRunning = true;
    StreamSession session( settingsFor( QStringLiteral( "TEST_PROCESS_SKIP" ) ) );
    StreamSessionTestAccess::openConnection( session );
    ActivityJournal::clear();
    QString error;
    {
        // Not approved: none of its steps runs, not even the inline one.
        CHECK_FALSE( executeResponseDefinition( &session, response, {}, &error ) );
        CHECK( error.contains( "not approved" ) );
        CHECK( responseEntries( QStringLiteral( "process_not_approved" ) ).size() == 1 );
        CHECK( responseEntries( QStringLiteral( "process_started" ) ).isEmpty() );
        CHECK( journaledSends().isEmpty() );
        // An approval of other arguments does not count.
        auto other = response;
        other.response.steps[ 0 ].process.arguments = { "--sleep", "1" };
        ScopedProcessApproval approvedOther( other );
        CHECK_FALSE( ActionsManager::instance().processesApproved( response ) );
        CHECK_FALSE( executeResponseDefinition( &session, response, {}, &error ) );
    }
    ScopedProcessApproval approval( response );
    REQUIRE( executeResponseDefinition( &session, response, {}, &error ) );
    // While its program runs, a second match starts no run.
    REQUIRE( executeResponseDefinition( &session, response, {}, &error ) );
    CHECK( responseEntries( QStringLiteral( "skipped_running" ) ).size() == 1 );
    CHECK( responseEntries( QStringLiteral( "process_started" ) ).size() == 1 );
    // A step that does not wait goes on once its program has started: on Windows that is inside
    // start(), on Linux and macOS only when the event loop delivers started().
    CHECK( QTest::qWaitFor( [] { return journaledSends().size() == 1; }, 5000 ) );
    CHECK( journaledSends().size() == 1 );
    REQUIRE( waitForPrograms( session ) );
    // Once it has exited, it runs again; without skip_if_running it would not have waited.
    REQUIRE( executeResponseDefinition( &session, response, {}, &error ) );
    CHECK( responseEntries( QStringLiteral( "process_started" ) ).size() == 2 );
    response.response.skipIfRunning = false;
    REQUIRE( executeResponseDefinition( &session, response, {}, &error ) );
    CHECK( responseEntries( QStringLiteral( "process_started" ) ).size() == 3 );
    REQUIRE( waitForPrograms( session ) );
}

TEST_CASE( "Turning automatic responses off stops a run after its program, not the program",
           "[serial][session][actions][actionruntime][responses][process]" )
{
    using cilogg::diagnostics::ActivityJournal;
    ScopedActionsState restore;
    auto& manager = ActionsManager::instance();
    manager.setAutoResponsesEnabled( true );
    auto step = fixtureStep( { "--sleep", "400", "--print", "LATE" } );
    step.process.capture = true;
    auto response = testResponse( 7507 );
    response.response.steps = { step, inlineResponseStep( QStringLiteral( "AFTER" ), 0 ) };
    ScopedProcessApproval approval( response );
    StreamSession session( settingsFor( QStringLiteral( "TEST_PROCESS_OFF" ) ) );
    StreamSessionTestAccess::openConnection( session );
    ActivityJournal::clear();
    QString error;
    REQUIRE( executeResponseDefinition( &session, response, {}, &error ) );
    manager.setAutoResponsesEnabled( false );
    // The program is not killed: it runs to its end; its output and end do nothing for the run.
    REQUIRE( QTest::qWaitFor(
        [] { return !responseEntries( QStringLiteral( "process_exited" ) ).isEmpty(); }, 15000 ) );
    REQUIRE( waitForActionTimers() );
    CHECK( journaledSends().isEmpty() );
    CHECK( keptOutput().isEmpty() );
}
TEST_CASE( "A waiting process step chains into a timed saved action and a delayed inline step",
           "[serial][session][actions][actionruntime][responses][process]" )
{
    // #259b in #277's chain: the step after a waiting program starts after the program's exit,
    // its own delay after it; a saved action whose initial delay sends later continues the run
    // from that send, as it does after any other step.
    using cilogg::diagnostics::ActivityJournal;
    ScopedActionsState restore;
    auto& manager = ActionsManager::instance();
    manager.setAutoResponsesEnabled( true );
    auto slow = testAction( 7511 );
    slow.sequence.value = QStringLiteral( "SLOW" );
    slow.parameters.delay = 40;
    REQUIRE( manager.importFromDefinitions( { slow }, {} ).ok );
    auto response = testResponse( 7512 );
    response.response.steps = { fixtureStep( { "--sleep", "300" } ),
                                { slow.id, 50 },
                                inlineResponseStep( QStringLiteral( "NEXT" ), 60 ) };
    ScopedProcessApproval approval( response );
    StreamSession session( settingsFor( QStringLiteral( "TEST_PROCESS_CHAIN" ) ) );
    StreamSessionTestAccess::openConnection( session );
    ActivityJournal::clear();
    QString error;
    REQUIRE( executeResponseDefinition( &session, response, {}, &error ) );
    CHECK( error.isEmpty() );
    CHECK( journaledSends().isEmpty() );
    REQUIRE( QTest::qWaitFor( [] { return journaledSends().size() >= 2; }, 15000 ) );
    REQUIRE( waitForPrograms( session ) );
    REQUIRE( waitForActionTimers() );
    const auto exited = responseEntries( QStringLiteral( "process_exited" ) );
    REQUIRE( exited.size() == 1 );
    const auto sends = journaledSends();
    REQUIRE( sends.size() == 2 );
    CHECK( sends.at( 0 ).actionId == slow.id );
    CHECK( sends.at( 1 ).actionId == -1 );
    // The step's delay (50) and the action's own delay (40) count from the program's exit; the
    // inline step's 60 from the action's actual send.
    CHECK( exited.front().time.msecsTo( sends.at( 0 ).time ) >= 89 );
    CHECK( sends.at( 0 ).time.msecsTo( sends.at( 1 ).time ) >= 59 );
}

TEST_CASE( "A program that fails to start fails its step without blocking, and stops the run "
           "only when asked (#259b review)",
           "[serial][session][actions][actionruntime][responses][process]" )
{
    // The start is asynchronous: a missing program is the errorOccurred( FailedToStart ) path,
    // waiting or not, and the run goes on (or stops) once.
    using cilogg::diagnostics::ActivityJournal;
    ScopedActionsState restore;
    ActionsManager::instance().setAutoResponsesEnabled( true );
    const bool waits = GENERATE( true, false );
    const bool stop = GENERATE( true, false );
    CAPTURE( waits, stop );
    QTemporaryDir folder;
    REQUIRE( folder.isValid() );
    auto step = fixtureStep( { "--print", "never" }, waits );
    step.process.program = folder.filePath( QStringLiteral( "missing-program-259b.exe" ) );
    step.process.stopOnFailure = stop;
    auto response = testResponse( 7521 );
    response.response.steps = { step, inlineResponseStep( QStringLiteral( "AFTER" ), 0 ) };
    ScopedProcessApproval approval( response );
    StreamSession session( settingsFor( QStringLiteral( "TEST_PROCESS_MISSING" ) ) );
    StreamSessionTestAccess::openConnection( session );
    ActivityJournal::clear();
    QString error;
    REQUIRE( executeResponseDefinition( &session, response, {}, &error ) );
    REQUIRE( QTest::qWaitFor(
        [] { return !responseEntries( QStringLiteral( "process_failed" ) ).isEmpty(); }, 15000 ) );
    REQUIRE( waitForActionTimers() );
    const auto failed = responseEntries( QStringLiteral( "process_failed" ) );
    REQUIRE( failed.size() == 1 );
    CHECK( failed.front().text.contains( "failed to start" ) );
    CHECK( failed.front().data.value( "exitCode" ).toInt() == -1 );
    CHECK( responseEntries( QStringLiteral( "process_exited" ) ).isEmpty() );
    // The step after it runs exactly once, or never with stop on failure.
    CHECK( journaledSends().size() == ( stop ? 0 : 1 ) );
    CHECK( session.findChildren<QProcess*>().isEmpty() );
}

TEST_CASE( "Destroying the session while a waiting program runs neither crashes nor goes on",
           "[serial][session][actions][actionruntime][responses][process]" )
{
    using cilogg::diagnostics::ActivityJournal;
    ScopedActionsState restore;
    ActionsManager::instance().setAutoResponsesEnabled( true );
    auto step = fixtureStep( { "--print", "EARLY", "--sleep", "5000", "--print", "LATE" } );
    step.process.capture = true;
    step.process.timeoutMs = 0;
    auto response = testResponse( 7522 );
    response.response.steps = { step, inlineResponseStep( QStringLiteral( "AFTER" ), 0 ) };
    ScopedProcessApproval approval( response );
    auto session
        = std::make_unique<StreamSession>( settingsFor( QStringLiteral( "TEST_PROCESS_DESTROY" ) ) );
    StreamSessionTestAccess::openConnection( *session );
    ActivityJournal::clear();
    QString error;
    REQUIRE( executeResponseDefinition( session.get(), response, {}, &error ) );
    // Running, and its first line read (kept in the run's buffer; the journal gets the step's
    // summary only when it ends).
    QPointer<QProcess> program = session->findChildren<QProcess*>().value( 0 );
    REQUIRE( program );
    REQUIRE( QTest::qWaitFor( [ &program ] { return program && keptLineCount( program ) == 1; },
                              15000 ) );
    CHECK( program->state() != QProcess::NotRunning );
    CHECK( responseEntries( QStringLiteral( "process_output" ) ).isEmpty() );
    // The session goes, and its program with it; nothing more happens for the run.
    session.reset();
    CHECK( program.isNull() );
    REQUIRE( waitForActionTimers() );
    CHECK( journaledSends().isEmpty() );
    CHECK( responseEntries( QStringLiteral( "process_exited" ) ).isEmpty() );
    CHECK( responseEntries( QStringLiteral( "process_failed" ) ).isEmpty() );
    CHECK_FALSE( keptOutput().contains( QStringLiteral( "LATE" ) ) );
}

TEST_CASE( "A process step that may not run as written keeps its whole response from running "
           "(#259b review)",
           "[serial][session][actions][actionruntime][responses][process]" )
{
    // The validation refuses these; a step that still reaches the runtime (an older file, which
    // the parser now keeps the step of, a pack read another way) starts nothing, and its program
    // and working directory are never resolved. Review round 6: the response's other steps do not
    // run either, earlier or later, whatever "stop on failure" says: the refused step may be the
    // guard they depend on.
    using cilogg::diagnostics::ActivityJournal;
    ScopedActionsState restore;
    ActionsManager::instance().setAutoResponsesEnabled( true );
    const auto kind = GENERATE( 0, 1, 2, 3, 4, 5, 6, 7, 8, 9 );
    const bool stop = GENERATE( true, false );
    CAPTURE( kind, stop );
    auto step = fixtureStep( { "--print", "x" } );
    switch ( kind ) {
    case 0: // a batch file whose argument comes from the log
        step.process.program = QStringLiteral( "C:/tools/Run.CMD " );
        step.process.arguments = { QStringLiteral( "${line}" ) };
        break;
    case 1: // a program chosen by the log
        step.process.program = QStringLiteral( "${1}" );
        break;
    case 3: // review round 2: a quoted program ("Copy as path"), passed on as it is
        step.process.program = QStringLiteral( "\"" RESPONSE_PROCESS_FIXTURE_PATH "\"" );
        break;
    case 4: // cmd.exe itself, reading the log's text as commands
        step.process.program = QStringLiteral( "C:\\Windows\\System32\\CMD.EXE" );
        step.process.arguments = { QStringLiteral( "/c" ), QStringLiteral( "echo" ),
                                   QStringLiteral( "${line}" ) };
        break;
    case 5: // review round 3: an NTFS stream (any colon but the drive's) is refused
        step.process.program = QStringLiteral( "C:/tools/run.bat::$DATA" );
        step.process.arguments = { QStringLiteral( "${line}" ) };
        break;
    case 7: // review round 3: a batch stream behind a plain file name, even with fixed arguments
        step.process.program = QStringLiteral( "C:\\x\\notes.txt:run.bat" );
        step.process.arguments = { QStringLiteral( "--fixed" ) };
        break;
    case 6: // a batch file behind a trailing dot, which Windows strips (round 5: the shape rule)
        step.process.program = QStringLiteral( "C:/tools/run.bat." );
        step.process.arguments = { QStringLiteral( "${line}" ) };
        break;
    case 8: // review round 5: a batch file behind "\.", whose text has an empty file name
        step.process.program = QStringLiteral( "C:\\tools\\run.bat\\." );
        step.process.arguments = { QStringLiteral( "${line}" ) };
        break;
    case 9: // review round 5: the fixture itself behind "/.", even with fixed arguments
        step.process.program = QStringLiteral( RESPONSE_PROCESS_FIXTURE_PATH "/." );
        step.process.arguments = { QStringLiteral( "--fixed" ) };
        break;
    default: // a working directory chosen by the log
        step.process.workingDirectory = QStringLiteral( "${1}" );
        break;
    }
    step.process.stopOnFailure = stop;
    auto response = testResponse( 7523 );
    response.response.steps = { inlineResponseStep( QStringLiteral( "BEFORE" ), 0 ), step,
                                inlineResponseStep( QStringLiteral( "AFTER" ), 0 ) };
    ScopedProcessApproval approval( response );
    StreamSession session( settingsFor( QStringLiteral( "TEST_PROCESS_REFUSED" ) ) );
    StreamSessionTestAccess::openConnection( session );
    ActivityJournal::clear();
    // The match offers the fixture itself as ${1}: it is still not run.
    const QMap<QString, QString> captures{ { QStringLiteral( "1" ),
                                             QStringLiteral( RESPONSE_PROCESS_FIXTURE_PATH ) } };
    for ( int match = 0; match < 2; ++match ) {
        CAPTURE( match );
        QString error;
        CHECK_FALSE( executeResponseDefinition( &session, response, captures, &error,
                                                QStringLiteral( "\" & calc & \"" ) ) );
        CHECK( error.contains( "refused" ) );
    }
    REQUIRE( waitForActionTimers() );
    CHECK( responseEntries( QStringLiteral( "process_started" ) ).isEmpty() );
    CHECK( responseEntries( QStringLiteral( "process_failed" ) ).isEmpty() );
    // Journaled once per response, as an unapproved one is, not on every match.
    const auto refused = responseEntries( QStringLiteral( "process_refused" ) );
    REQUIRE( refused.size() == 1 );
    CHECK( refused.front().data.value( "refusal" ).toString().startsWith( "step 2 " ) );
    CHECK( session.findChildren<QProcess*>().isEmpty() );
    CHECK( journaledSends().isEmpty() );
}

TEST_CASE( "A process step keeps its last kept lines and counts the dropped ones (#259b review)",
           "[serial][session][actions][actionruntime][responses][process]" )
{
    using cilogg::diagnostics::ActivityJournal;
    ScopedActionsState restore;
    ActionsManager::instance().setAutoResponsesEnabled( true );
    QStringList arguments;
    constexpr int Lines = 1005;
    for ( int line = 0; line < Lines; ++line ) {
        arguments << QStringLiteral( "--print" ) << QStringLiteral( "L%1" ).arg( line );
    }
    auto step = fixtureStep( arguments );
    step.process.capture = true;
    auto response = testResponse( 7524 );
    response.response.steps = { step };
    ScopedProcessApproval approval( response );
    StreamSession session( settingsFor( QStringLiteral( "TEST_PROCESS_MANY" ) ) );
    StreamSessionTestAccess::openConnection( session );
    ActivityJournal::clear();
    QString error;
    REQUIRE( executeResponseDefinition( &session, response, {}, &error ) );
    REQUIRE( QTest::qWaitFor(
        [] { return !responseEntries( QStringLiteral( "process_exited" ) ).isEmpty(); }, 15000 ) );
    const auto exited = responseEntries( QStringLiteral( "process_exited" ) ).front();
    CHECK( exited.data.value( "keptLines" ).toInt() == 1000 );
    CHECK( exited.data.value( "droppedLines" ).toLongLong() == Lines - 1000 );
    // #259b review round 2: one summary entry for the step, with its last few kept lines; no
    // journal entry per line, so a chatty program does not push out the diagnostics history.
    CHECK( exited.data.value( "lastLines" ).toStringList()
           == QStringList{ "L1000", "L1001", "L1002", "L1003", "L1004" } );
    CHECK( exited.text.contains( QStringLiteral( "1000 line(s) kept, 5 dropped" ) ) );
    CHECK( responseEntries( QStringLiteral( "process_output" ) ).isEmpty() );
}

TEST_CASE( "A process step's summary cuts its long kept lines (#259b review)",
           "[serial][session][actions][actionruntime][responses][process]" )
{
    using cilogg::diagnostics::ActivityJournal;
    ScopedActionsState restore;
    ActionsManager::instance().setAutoResponsesEnabled( true );
    const QString longLine( 5000, QLatin1Char( 'x' ) );
    auto step = fixtureStep( { "--print", longLine, "--print", "short" } );
    step.process.capture = true;
    auto response = testResponse( 7525 );
    response.response.steps = { step };
    ScopedProcessApproval approval( response );
    StreamSession session( settingsFor( QStringLiteral( "TEST_PROCESS_LONG" ) ) );
    StreamSessionTestAccess::openConnection( session );
    ActivityJournal::clear();
    QString error;
    REQUIRE( executeResponseDefinition( &session, response, {}, &error ) );
    REQUIRE( QTest::qWaitFor(
        [] { return !responseEntries( QStringLiteral( "process_exited" ) ).isEmpty(); }, 15000 ) );
    const auto lines = keptOutput();
    REQUIRE( lines.size() == 2 );
    // Cut, and marked with its full length; the short one as it is.
    CHECK( lines.front().size() < 300 );
    CHECK( lines.front().startsWith( QString( 200, QLatin1Char( 'x' ) ) ) );
    CHECK( lines.front().contains( QStringLiteral( "5000 characters" ) ) );
    CHECK( lines.back() == QStringLiteral( "short" ) );
}

TEST_CASE( "A pack's response runs its programs only once its pack is trusted with them",
           "[serial][session][actions][actionruntime][responses][process][E16]" )
{
    // The pack branch of processesApproved (#259b review): the approval is the pack's, by its
    // pack-local id, given when the user trusts the pack.
    using cilogg::diagnostics::ActivityJournal;
    ScopedActionsState restore;
    auto& settings = PersistentInfo::getSettings( app_settings{} );
    settings.remove( "PackActions" );
    const auto approvals = QStringLiteral( "Actions/processApprovals/pack/process.pack" );
    settings.remove( approvals );
    auto& manager = ActionsManager::instance();
    manager.setAutoResponsesEnabled( true );
    auto local = testResponse( 4 );
    local.name = QStringLiteral( "Pack program" );
    local.response.steps = { fixtureStep( { "--print", "x" } ),
                             inlineResponseStep( QStringLiteral( "AFTER" ), 0 ) };
    manager.setPackItems( { { "process.pack", "Process pack", {}, { local } } } );
    REQUIRE( manager.packResponses().size() == 1 );
    const auto packResponse = manager.packResponses().first().response;
    REQUIRE( packResponse.id >= PackItemIdBase );
    StreamSession session( settingsFor( QStringLiteral( "TEST_PROCESS_PACK" ) ) );
    StreamSessionTestAccess::openConnection( session );
    ActivityJournal::clear();
    QString error;
    // Not trusted: nothing runs, and it is logged once, not on every match.
    CHECK_FALSE( manager.processesApproved( packResponse ) );
    CHECK_FALSE( executeResponseDefinition( &session, packResponse, {}, &error ) );
    CHECK( error.contains( "not approved" ) );
    // The caller is told the refusal is reported (Codex review of #324), so the line handler does
    // not log it again on every match, also once the report itself is folded.
    bool reported = false;
    CHECK_FALSE( executeResponseDefinition( &session, packResponse, {}, &error, {}, &reported ) );
    CHECK( reported );
    CHECK( responseEntries( QStringLiteral( "process_not_approved" ) ).size() == 1 );
    CHECK( responseEntries( QStringLiteral( "process_started" ) ).isEmpty() );
    CHECK( journaledSends().isEmpty() );
    // A user's approval of the same id does not count for the pack's response.
    ActionsManager::instance().approveProcesses( local );
    CHECK_FALSE( manager.processesApproved( packResponse ) );
    // Approval changed: refused again, it is logged again (once).
    CHECK_FALSE( executeResponseDefinition( &session, packResponse, {}, &error ) );
    CHECK( responseEntries( QStringLiteral( "process_not_approved" ) ).size() == 2 );
    auto none = local;
    none.response.steps.clear();
    ActionsManager::instance().approveProcesses( none );

    // Trusted with these programs: it runs.
    manager.approvePackProcesses( QStringLiteral( "process.pack" ), { local } );
    CHECK( manager.processesApproved( packResponse ) );
    REQUIRE( executeResponseDefinition( &session, packResponse, {}, &error ) );
    REQUIRE( QTest::qWaitFor( [] { return !journaledSends().isEmpty(); }, 15000 ) );
    CHECK( responseEntries( QStringLiteral( "process_started" ) ).size() == 1 );
    REQUIRE( waitForPrograms( session ) );
    // Its programs changed (an update or an edit): not approved any more.
    auto changed = local;
    changed.response.steps[ 0 ].process.arguments = { QStringLiteral( "--print" ),
                                                      QStringLiteral( "y" ) };
    manager.setPackItems( { { "process.pack", "Process pack", {}, { changed } } } );
    REQUIRE( manager.packResponses().size() == 1 );
    CHECK_FALSE( manager.processesApproved( manager.packResponses().first().response ) );
    manager.setPackItems( {} );
    settings.remove( "PackActions" );
    settings.remove( approvals );
}

TEST_CASE( "A duplicate or a copy keeps the approval of the same programs, and only then",
           "[actions][responses][process][E16]" )
{
    // #259b review round 2: Duplicate and Copy to My Responses give the copy a new id; the
    // approval goes with it when the source's programs were approved and the copy starts the very
    // same ones, else the copy runs nothing until it is allowed (the window then asks).
    ScopedActionsState restore;
    auto& settings = PersistentInfo::getSettings( app_settings{} );
    settings.remove( "PackActions" );
    const auto approvals = QStringLiteral( "Actions/processApprovals/pack/copy.pack" );
    settings.remove( approvals );
    auto& manager = ActionsManager::instance();
    // Review round 3: the import forgets the approvals of every id it does not keep, so no
    // approval left by an earlier run waits under the id the next copy gets.
    REQUIRE( manager.importFromDefinitions( {}, {} ).ok );
    auto source = testResponse( 7531 );
    source.response.steps = { fixtureStep( { "--print", "x" } ) };
    const auto forget = [ &manager ]( ResponseDefinition response ) {
        response.response.steps.clear();
        manager.approveProcesses( response );
    };
    const bool approved = GENERATE( true, false );
    CAPTURE( approved );
    QString error;

    // A user's response.
    forget( source );
    REQUIRE( manager.createResponse( source, &error, approved ) );
    CHECK( manager.processesApproved( source ) == approved );
    const auto duplicate = manager.duplicateResponse( source.id, &error );
    REQUIRE( duplicate );
    CHECK( *duplicate != source.id );
    const auto* copy = manager.findResponseById( *duplicate );
    REQUIRE( copy != nullptr );
    CHECK( copy->name == QStringLiteral( "Logical response 7531 Copy" ) );
    CHECK( copy->response.steps.size() == 1 );
    CHECK( manager.processesApproved( *copy ) == approved );
    forget( *copy );
    forget( source );

    // A pack's response: carried by the pack's trust approval of these exact commands.
    auto local = testResponse( 5 );
    local.response.steps = { fixtureStep( { "--print", "pack" } ) };
    manager.setPackItems( { { "copy.pack", "Copy pack", {}, { local } } } );
    REQUIRE( manager.packResponses().size() == 1 );
    if ( approved ) {
        manager.approvePackProcesses( QStringLiteral( "copy.pack" ), { local } );
    }
    const auto packResponse = manager.packResponses().first().response;
    CHECK( manager.processesApproved( packResponse ) == approved );
    const auto copied = manager.copyPackResponse( packResponse.id, &error );
    REQUIRE( copied );
    const auto* ownCopy = manager.findResponseById( *copied );
    REQUIRE( ownCopy != nullptr );
    CHECK( ownCopy->id < PackItemIdBase );
    CHECK( manager.processesApproved( *ownCopy ) == approved );
    forget( *ownCopy );

    // Trusted with other commands than the pack now has: not carried.
    if ( approved ) {
        auto changed = local;
        changed.response.steps[ 0 ].process.arguments = { QStringLiteral( "--print" ),
                                                          QStringLiteral( "other" ) };
        manager.setPackItems( { { "copy.pack", "Copy pack", {}, { changed } } } );
        REQUIRE( manager.packResponses().size() == 1 );
        const auto again
            = manager.copyPackResponse( manager.packResponses().first().response.id, &error );
        REQUIRE( again );
        const auto* otherCopy = manager.findResponseById( *again );
        REQUIRE( otherCopy != nullptr );
        CHECK_FALSE( manager.processesApproved( *otherCopy ) );
    }
    manager.setPackItems( {} );
    settings.remove( "PackActions" );
    settings.remove( approvals );
}

TEST_CASE( "A response's programs are approved only once it is saved",
           "[actions][responses][process]" )
{
    // #259b review round 2: Edit Response asks, the save stores the approval, and only when the
    // save succeeded.
    ScopedActionsState restore;
    auto& manager = ActionsManager::instance();
    REQUIRE( manager.importFromDefinitions( {}, {} ).ok );
    auto response = testResponse( 7541 );
    response.response.steps = { fixtureStep( { "--print", "x" } ) };
    const auto forget = [ &manager ]( ResponseDefinition definition ) {
        definition.response.steps.clear();
        manager.approveProcesses( definition );
    };
    forget( response );
    QString error;
    // An update of a response that does not exist fails: nothing is approved.
    CHECK_FALSE( manager.updateResponse( response.id, response, &error, true ) );
    CHECK_FALSE( manager.processesApproved( response ) );
    // Saved without the approval: not approved.
    REQUIRE( manager.createResponse( response, &error, false ) );
    CHECK_FALSE( manager.processesApproved( response ) );
    // A create that fails (the id is taken) stores nothing either.
    CHECK_FALSE( manager.createResponse( response, &error, true ) );
    CHECK( error.contains( "already exists" ) );
    CHECK_FALSE( manager.processesApproved( response ) );
    // An update that fails validation stores nothing.
    auto invalid = response;
    invalid.response.steps[ 0 ].process.program = QStringLiteral( "\"quoted.exe\"" );
    CHECK_FALSE( manager.updateResponse( response.id, invalid, &error, true ) );
    CHECK_FALSE( manager.processesApproved( invalid ) );
    // Saved with it: approved.
    auto edited = response;
    edited.response.steps[ 0 ].process.arguments = { QStringLiteral( "--print" ),
                                                      QStringLiteral( "y" ) };
    REQUIRE( manager.updateResponse( response.id, edited, &error, true ) );
    CHECK( manager.processesApproved( edited ) );
    forget( response );
}

TEST_CASE( "An import or a load forgets the approvals of the responses it removes",
           "[actions][responses][process]" )
{
    // #259b review round 3: an approval is kept per id, so one left behind by a response an import
    // or a reload removed would approve a later response that gets the same id and starts the same
    // program, without asking.
    ScopedActionsState restore;
    auto& manager = ActionsManager::instance();
    auto& settings = PersistentInfo::getSettings( app_settings{} );
    REQUIRE( manager.importFromDefinitions( {}, {} ).ok );
    auto response = testResponse( 7551 );
    response.response.steps = { fixtureStep( { "--print", "x" } ) };
    const auto key = QStringLiteral( "Actions/processApprovals/7551" );
    QString error;
    REQUIRE( manager.createResponse( response, &error, true ) );
    REQUIRE( manager.processesApproved( response ) );

    // An import of a set without it: its approval goes too.
    auto other = testResponse( 7552 );
    other.response.steps = { fixtureStep( { "--print", "other" } ) };
    REQUIRE( manager.importFromDefinitions( {}, { other } ).ok );
    CHECK_FALSE( settings.contains( key ) );
    // A response added later with the same id and the same command is asked about again.
    REQUIRE( manager.createResponse( response, &error, false ) );
    CHECK_FALSE( manager.processesApproved( response ) );

    // An import that keeps the id keeps its approval.
    manager.approveProcesses( response );
    REQUIRE( manager.importFromDefinitions( {}, { response, other } ).ok );
    CHECK( manager.processesApproved( response ) );

    // A load: the saved set no longer has 7552, whose approval was left (written outside CILogg,
    // say); it goes, 7551's stays. A pack's approvals are not the user's ids: they stay.
    manager.approveProcesses( other );
    REQUIRE( manager.importFromDefinitions( {}, { response } ).ok );
    CHECK_FALSE( manager.processesApproved( other ) );
    manager.approveProcesses( other );
    const auto packKey = QStringLiteral( "Actions/processApprovals/pack/forget.pack/3" );
    settings.setValue( packKey, QStringLiteral( "kept" ) );
    manager.loadFromRepository();
    CHECK_FALSE( settings.contains( QStringLiteral( "Actions/processApprovals/7552" ) ) );
    CHECK( manager.processesApproved( response ) );
    CHECK( settings.value( packKey ).toString() == QStringLiteral( "kept" ) );
    settings.remove( packKey );

    // A failed import changes nothing (a pack id is refused before anything is saved).
    auto packRange = testResponse( PackItemIdBase );
    CHECK_FALSE( manager.importFromDefinitions( {}, { packRange } ).ok );
    CHECK( manager.processesApproved( response ) );
}

TEST_CASE( "A pack change while a waiting program runs stops the rest of the run, not the program",
           "[serial][session][actions][actionruntime][responses][process][E16]" )
{
    // A run that sends a pack action is stale once the packs change (#277); a waiting process
    // step before it continues the run on its exit, and the stale run then sends nothing.
    using cilogg::diagnostics::ActivityJournal;
    ScopedActionsState restore;
    auto& settings = PersistentInfo::getSettings( app_settings{} );
    settings.remove( "PackActions" );
    auto& manager = ActionsManager::instance();
    manager.setAutoResponsesEnabled( true );
    manager.setPackItems( { { "a.pack", "Pack A", { testAction( 1 ) }, {} } } );
    REQUIRE( manager.packActions().size() == 1 );
    const auto packActionId = manager.packActions().first().action.id;
    const bool changePacks = GENERATE( true, false );
    CAPTURE( changePacks );
    auto response = testResponse( 7513 );
    response.response.steps = { fixtureStep( { "--sleep", "300" } ),
                                { packActionId, 0 },
                                inlineResponseStep( QStringLiteral( "AFTER" ), 0 ) };
    ScopedProcessApproval approval( response );
    StreamSession session( settingsFor( QStringLiteral( "TEST_PROCESS_PACKS" ) ) );
    StreamSessionTestAccess::openConnection( session );
    ActivityJournal::clear();
    QString error;
    REQUIRE( executeResponseDefinition( &session, response, {}, &error ) );
    if ( changePacks ) {
        manager.setPackItems( {} );
    }
    REQUIRE( QTest::qWaitFor(
        [] { return !responseEntries( QStringLiteral( "process_exited" ) ).isEmpty(); }, 15000 ) );
    REQUIRE( waitForActionTimers() );
    // The program ran to its end either way; only the unchanged packs let the run go on.
    CHECK( responseEntries( QStringLiteral( "process_failed" ) ).isEmpty() );
    CHECK( journaledSends().size() == ( changePacks ? 0 : 2 ) );
    manager.setPackItems( {} );
    settings.remove( "PackActions" );
}

TEST_CASE( "A process step with a control character in its program or folder starts nothing",
           "[serial][session][actions][actionruntime][responses][process]" )
{
    // #259b review round 4: Windows ends the program at a tab as at a space (and the command line
    // at a NUL), so such a program could run another file than the one checked. The runtime
    // refuses the step before anything starts, whatever its approval.
    using cilogg::diagnostics::ActivityJournal;
    ScopedActionsState restore;
    ActionsManager::instance().setAutoResponsesEnabled( true );
    const auto fixture = QStringLiteral( RESPONSE_PROCESS_FIXTURE_PATH );
    QStringList texts{ fixture + QLatin1Char( '\t' ) + QStringLiteral( "x" ),
                       fixture + QChar( 0 ) + QStringLiteral( "x" ) };
    for ( const auto* text : processstepcases::ControlCharacters ) {
        texts.append( QString::fromUtf16( text ) );
    }
    StreamSession session( settingsFor( QStringLiteral( "TEST_PROCESS_CONTROL" ) ) );
    StreamSessionTestAccess::openConnection( session );
    for ( const auto& text : texts ) {
        for ( const bool inFolder : { false, true } ) {
            CAPTURE( text, inFolder );
            auto step = fixtureStep( { "--print", "x" } );
            if ( inFolder ) {
                step.process.workingDirectory = QDir::tempPath() + QLatin1Char( '/' ) + text;
            }
            else {
                step.process.program = text;
            }
            auto response = testResponse( 7561 );
            response.response.steps = { step, inlineResponseStep( QStringLiteral( "AFTER" ), 0 ) };
            ScopedProcessApproval approval( response );
            ActivityJournal::clear();
            QString error;
            // Review round 6: refused before any step, the later send included.
            CHECK_FALSE( executeResponseDefinition( &session, response, {}, &error ) );
            const auto refused = responseEntries( QStringLiteral( "process_refused" ) );
            REQUIRE( refused.size() == 1 );
            CHECK( refused.front().text.contains( QStringLiteral( "control character" ) ) );
            CHECK( responseEntries( QStringLiteral( "process_started" ) ).isEmpty() );
            CHECK( session.findChildren<QProcess*>().isEmpty() );
            CHECK( journaledSends().isEmpty() );
        }
    }
}

#ifdef Q_OS_WIN
TEST_CASE( "A batch file followed by a tab in the program is refused before Windows can run it",
           "[serial][session][actions][actionruntime][responses][process]" )
{
    // #259b review round 4, as the reviewer showed with CreateProcessW: QProcess does not quote a
    // program without a space, and Windows ends the program at a tab, so "<dir>\run.bat<TAB>foo"
    // would run run.bat through cmd.exe. Harmless here: the batch file only writes a marker.
    using cilogg::diagnostics::ActivityJournal;
    ScopedActionsState restore;
    ActionsManager::instance().setAutoResponsesEnabled( true );
    QTemporaryDir folder;
    REQUIRE( folder.isValid() );
    const auto batch = QDir::toNativeSeparators( folder.filePath( QStringLiteral( "run.bat" ) ) );
    const auto marker = folder.filePath( QStringLiteral( "marker.txt" ) );
    {
        QFile file( batch );
        REQUIRE( file.open( QIODevice::WriteOnly ) );
        file.write( "@echo off\r\necho ran> \"%~dp0marker.txt\"\r\n" );
    }
    REQUIRE_FALSE( batch.contains( QLatin1Char( ' ' ) ) ); // else QProcess would quote it
    StreamSession session( settingsFor( QStringLiteral( "TEST_PROCESS_TAB" ) ) );
    StreamSessionTestAccess::openConnection( session );
    const auto run = [ &session ]( const QString& program ) {
        auto step = fixtureStep( { QStringLiteral( "fixed" ) } );
        step.process.program = program;
        auto response = testResponse( 7562 );
        response.response.steps = { step };
        ScopedProcessApproval approval( response );
        ActivityJournal::clear();
        QString error;
        const auto ran = executeResponseDefinition( &session, response, {}, &error );
        REQUIRE( waitForPrograms( session ) );
        return ran;
    };

    // Review round 6: refused when the response fires, before any step.
    CHECK_FALSE( run( batch + QLatin1Char( '\t' ) + QStringLiteral( "foo" ) ) );
    CHECK( responseEntries( QStringLiteral( "process_started" ) ).isEmpty() );
    const auto refused = responseEntries( QStringLiteral( "process_refused" ) );
    REQUIRE( refused.size() == 1 );
    CHECK( refused.front().text.contains( QStringLiteral( "control character" ) ) );
    CHECK_FALSE( QFile::exists( marker ) );

    // The same batch file without the tab runs (the marker shows the check above would see it).
    CHECK( run( batch ) );
    CHECK( responseEntries( QStringLiteral( "process_started" ) ).size() == 1 );
    REQUIRE( QTest::qWaitFor( [ &marker ] { return QFile::exists( marker ); }, 15000 ) );
}
#endif

namespace {
// Puts `folder` first on PATH for the test, and restores PATH after it.
class ScopedPathFolder {
public:
    explicit ScopedPathFolder( const QString& folder )
        : saved_( qgetenv( "PATH" ) )
    {
        qputenv( "PATH", QDir::toNativeSeparators( folder ).toLocal8Bit() + QDir::listSeparator().toLatin1()
                             + saved_ );
    }
    ~ScopedPathFolder()
    {
        qputenv( "PATH", saved_ );
    }
    ScopedPathFolder( const ScopedPathFolder& ) = delete;
    ScopedPathFolder& operator=( const ScopedPathFolder& ) = delete;

private:
    QByteArray saved_;
};

bool sameFile( const QString& left, const QString& right )
{
    const auto canonical = QFileInfo( left ).canonicalFilePath();
    return !canonical.isEmpty() && canonical == QFileInfo( right ).canonicalFilePath();
}

#ifdef Q_OS_WIN
// Writes a harmless batch file that only leaves a marker next to itself.
bool writeMarkerBatch( const QString& path )
{
    QFile file( path );
    return file.open( QIODevice::WriteOnly )
           && file.write( "@echo off\r\necho ran> \"%~dp0marker.txt\"\r\n" ) > 0;
}
#endif
} // namespace

TEST_CASE( "A process step's program resolves to the file the platform would run (#259b review "
           "round 5)",
           "[actionruntime][responses][process]" )
{
    using cilogg::plugins::processstep::resolvedProgram;
    const QFileInfo fixture( QStringLiteral( RESPONSE_PROCESS_FIXTURE_PATH ) );
    REQUIRE( fixture.isFile() );
    // An absolute path is that file, as an absolute path; spaces around it are not part of it.
    CHECK( sameFile( resolvedProgram( fixture.absoluteFilePath(), {} ), fixture.absoluteFilePath() ) );
    CHECK( sameFile( resolvedProgram( QStringLiteral( "  " ) + fixture.absoluteFilePath() + "  ", {} ),
                     fixture.absoluteFilePath() ) );
    CHECK( QFileInfo( resolvedProgram( fixture.absoluteFilePath(), {} ) ).isAbsolute() );
    // A bare name is found on PATH.
    {
        ScopedPathFolder path( fixture.absolutePath() );
        CHECK( sameFile( resolvedProgram( fixture.fileName(), {} ), fixture.absoluteFilePath() ) );
#ifdef Q_OS_WIN
        // Windows appends ".exe" to a name without an extension.
        CHECK( sameFile( resolvedProgram( fixture.completeBaseName(), {} ),
                         fixture.absoluteFilePath() ) );
#endif
    }
    // A program that is not there, or a folder, resolves to nothing.
    QTemporaryDir folder;
    REQUIRE( folder.isValid() );
    CHECK( resolvedProgram( folder.filePath( QStringLiteral( "missing-259b.exe" ) ), {} ).isEmpty() );
    CHECK( resolvedProgram( QStringLiteral( "missing-program-259b-round5" ), {} ).isEmpty() );
    CHECK( resolvedProgram( folder.path(), {} ).isEmpty() );
    CHECK( resolvedProgram( QString{}, {} ).isEmpty() );
#ifdef Q_OS_WIN
    // Windows appends ".exe" and nothing else: "notify259b" is not notify259b.bat, which
    // QStandardPaths::findExecutable (every PATHEXT extension) would have found.
    REQUIRE( writeMarkerBatch( folder.filePath( QStringLiteral( "notify259b.bat" ) ) ) );
    {
        ScopedPathFolder path( folder.path() );
        CHECK( resolvedProgram( QStringLiteral( "notify259b" ), {} ).isEmpty() );
        CHECK_FALSE( QStandardPaths::findExecutable( QStringLiteral( "notify259b" ) ).isEmpty() );
        const auto batch = resolvedProgram( QStringLiteral( "notify259b.bat" ), {} );
        CHECK( sameFile( batch, folder.filePath( QStringLiteral( "notify259b.bat" ) ) ) );
        CHECK( cilogg::plugins::processstep::resolvedParsesOwnArguments( batch ) );
    }
    // The working directory plays no part on Windows.
    CHECK( resolvedProgram( QStringLiteral( "notify259b.bat" ), folder.path() ).isEmpty() );
    CHECK( cilogg::plugins::processstep::resolvedParsesOwnArguments(
        resolvedProgram( QStringLiteral( "cmd" ), {} ) ) );
    CHECK_FALSE( cilogg::plugins::processstep::resolvedParsesOwnArguments( fixture.absoluteFilePath() ) );
#else
    // A path with '/' is relative to the working directory, as execve sees it after the chdir.
    REQUIRE( QFile::copy( fixture.absoluteFilePath(), folder.filePath( QStringLiteral( "tool" ) ) ) );
    CHECK( sameFile( resolvedProgram( QStringLiteral( "./tool" ), folder.path() ),
                     folder.filePath( QStringLiteral( "tool" ) ) ) );
    // Review round 6: "./" and "../" programs are allowed, against the working directory.
    REQUIRE( QDir( folder.path() ).mkpath( QStringLiteral( "sub" ) ) );
    CHECK( sameFile( resolvedProgram( QStringLiteral( "../tool" ), folder.filePath( "sub" ) ),
                     folder.filePath( QStringLiteral( "tool" ) ) ) );
    CHECK( cilogg::plugins::processstep::refusal( QStringLiteral( "../tool" ), {}, {} )
           == cilogg::plugins::processstep::Refusal::None );
    // Only Windows runs a batch file through cmd.exe.
    CHECK_FALSE( cilogg::plugins::processstep::resolvedParsesOwnArguments(
        folder.filePath( QStringLiteral( "tool" ) ) ) );
#endif
}

TEST_CASE( "A bare-name program runs from PATH, started by the absolute path it resolves to "
           "(#259b review round 5)",
           "[serial][session][actions][actionruntime][responses][process]" )
{
    using cilogg::diagnostics::ActivityJournal;
    ScopedActionsState restore;
    ActionsManager::instance().setAutoResponsesEnabled( true );
    const QFileInfo fixture( QStringLiteral( RESPONSE_PROCESS_FIXTURE_PATH ) );
    QTemporaryDir folder;
    REQUIRE( folder.isValid() );
    const auto record = folder.filePath( QStringLiteral( "bare.json" ) );
    ScopedPathFolder path( fixture.absolutePath() );
    const auto program = GENERATE_COPY( fixture.fileName(), fixture.absoluteFilePath() );
    CAPTURE( program );
    auto step = fixtureStep( { QStringLiteral( "--record" ), record, QStringLiteral( "${line}" ) } );
    step.process.program = program;
    auto response = testResponse( 7563 );
    response.response.steps = { step };
    ScopedProcessApproval approval( response );
    StreamSession session( settingsFor( QStringLiteral( "TEST_PROCESS_BARE" ) ) );
    StreamSessionTestAccess::openConnection( session );
    ActivityJournal::clear();
    QFile::remove( record );
    QString error;
    REQUIRE( executeResponseDefinition( &session, response, {}, &error,
                                        QStringLiteral( "a line" ) ) );
    REQUIRE( waitForPrograms( session ) );
    const auto started = responseEntries( QStringLiteral( "process_started" ) );
    REQUIRE( started.size() == 1 );
    CHECK( started.front().data.value( "program" ).toString() == program );
    const auto resolved = started.front().data.value( "resolvedProgram" ).toString();
    CHECK( QFileInfo( resolved ).isAbsolute() );
    CHECK( sameFile( resolved, fixture.absoluteFilePath() ) );
    REQUIRE( QTest::qWaitFor( [ &record ] { return QFile::exists( record ); }, 15000 ) );
    CHECK( responseEntries( QStringLiteral( "process_exited" ) ).size() == 1 );
}

TEST_CASE( "A program that resolves to no file fails as a failed start, and stops the run only "
           "when asked (#259b review round 5)",
           "[serial][session][actions][actionruntime][responses][process]" )
{
    using cilogg::diagnostics::ActivityJournal;
    ScopedActionsState restore;
    ActionsManager::instance().setAutoResponsesEnabled( true );
    const bool stop = GENERATE( true, false );
    CAPTURE( stop );
    auto step = fixtureStep( { QStringLiteral( "--print" ), QStringLiteral( "never" ) } );
    step.process.program = QStringLiteral( "missing-program-259b-round5" );
    step.process.stopOnFailure = stop;
    auto response = testResponse( 7564 );
    response.response.steps = { step, inlineResponseStep( QStringLiteral( "AFTER" ), 0 ) };
    ScopedProcessApproval approval( response );
    StreamSession session( settingsFor( QStringLiteral( "TEST_PROCESS_UNRESOLVED" ) ) );
    StreamSessionTestAccess::openConnection( session );
    ActivityJournal::clear();
    QString error;
    REQUIRE( executeResponseDefinition( &session, response, {}, &error ) );
    REQUIRE( waitForActionTimers() );
    const auto failed = responseEntries( QStringLiteral( "process_failed" ) );
    REQUIRE( failed.size() == 1 );
    CHECK( failed.front().text.contains( "failed to start" ) );
    CHECK( failed.front().data.value( "exitCode" ).toInt() == -1 );
    CHECK_FALSE( failed.front().data.value( "refused" ).toBool() );
    CHECK( responseEntries( QStringLiteral( "process_started" ) ).isEmpty() );
    CHECK( session.findChildren<QProcess*>().isEmpty() );
    CHECK( journaledSends().size() == ( stop ? 0 : 1 ) );
}

#ifdef Q_OS_WIN
TEST_CASE( "A step whose program resolves to a batch file or cmd.exe through a link is refused "
           "before it starts (#259b review round 5)",
           "[serial][session][actions][actionruntime][responses][process]" )
{
    // The static rule reads the name as written ("tool.exe"); the runtime checks the file it
    // resolves to, and the file that one links to, so a link named tool.exe to a batch file or to
    // cmd.exe may not take a placeholder argument either. Harmless: the batch file only writes a
    // marker, and cmd.exe is never started with the log's text.
    using cilogg::diagnostics::ActivityJournal;
    ScopedActionsState restore;
    ActionsManager::instance().setAutoResponsesEnabled( true );
    QTemporaryDir folder;
    REQUIRE( folder.isValid() );
    const auto batch = folder.filePath( QStringLiteral( "run.bat" ) );
    REQUIRE( writeMarkerBatch( batch ) );
    const auto marker = folder.filePath( QStringLiteral( "marker.txt" ) );
    const auto system = QStandardPaths::findExecutable( QStringLiteral( "cmd.exe" ) );
    REQUIRE_FALSE( system.isEmpty() );
    const auto batchLink = folder.filePath( QStringLiteral( "tool.exe" ) );
    const auto shellLink = folder.filePath( QStringLiteral( "shell.exe" ) );
    std::error_code failure;
    std::filesystem::create_symlink( batch.toStdWString(), batchLink.toStdWString(), failure );
    if ( failure ) {
        WARN( "symbolic links cannot be created here (no Developer Mode or privilege), test "
              "skipped: "
              << failure.message() );
        return;
    }
    std::filesystem::create_symlink( system.toStdWString(), shellLink.toStdWString(), failure );
    REQUIRE_FALSE( failure );
    // The static rule takes both names, and the runtime check sees what they link to.
    for ( const auto& link : { batchLink, shellLink } ) {
        CAPTURE( link );
        CHECK_FALSE( cilogg::plugins::processstep::parsesOwnArguments( link ) );
        CHECK( cilogg::plugins::processstep::refusal( link, {}, { QStringLiteral( "${line}" ) } )
               == cilogg::plugins::processstep::Refusal::None );
        CHECK( cilogg::plugins::processstep::resolvedParsesOwnArguments(
            cilogg::plugins::processstep::resolvedProgram( link, {} ) ) );
    }

    StreamSession session( settingsFor( QStringLiteral( "TEST_PROCESS_LINK" ) ) );
    StreamSessionTestAccess::openConnection( session );
    const auto run = [ &session ]( const QString& program, const QStringList& arguments ) {
        ResponseActionStep step;
        step.kind = ResponseStepKind::Process;
        step.process.program = program;
        step.process.arguments = arguments;
        step.process.wait = true;
        auto response = testResponse( 7565 );
        response.response.steps = { step };
        ScopedProcessApproval approval( response );
        ActivityJournal::clear();
        QString error;
        CHECK( executeResponseDefinition( &session, response, {}, &error,
                                          QStringLiteral( "\" & echo pwned & \"" ) ) );
        REQUIRE( waitForPrograms( session ) );
        REQUIRE( waitForActionTimers() );
    };
    for ( const auto& link : { batchLink, shellLink } ) {
        CAPTURE( link );
        run( link, { QStringLiteral( "/c" ), QStringLiteral( "${line}" ) } );
        CHECK( responseEntries( QStringLiteral( "process_started" ) ).isEmpty() );
        const auto refused = responseEntries( QStringLiteral( "process_failed" ) );
        REQUIRE( refused.size() == 1 );
        CHECK( refused.front().data.value( "refused" ).toBool() );
        CHECK( refused.front().text.contains( "cmd.exe or a batch file" ) );
        CHECK( session.findChildren<QProcess*>().isEmpty() );
        CHECK_FALSE( QFile::exists( marker ) );
    }
    // Without a placeholder the cmd.exe link starts, by its resolved absolute path.
    run( shellLink, { QStringLiteral( "/c" ), QStringLiteral( "exit" ), QStringLiteral( "0" ) } );
    const auto started = responseEntries( QStringLiteral( "process_started" ) );
    REQUIRE( started.size() == 1 );
    // The link's own path (not its target): what was checked is what CreateProcess is given.
    CHECK( QFileInfo( started.front().data.value( "resolvedProgram" ).toString() ).absoluteFilePath()
           == QFileInfo( shellLink ).absoluteFilePath() );
}
#endif

TEST_CASE( "A delete, a revoke or an edit during a process step's delay starts nothing",
           "[serial][session][actions][actionruntime][responses][process]" )
{
    // #259b review round 4: the approval is checked when the response fires, and again just
    // before each program starts. A run waiting on a step's delay when its response is deleted,
    // its approval revoked, or its programs changed without a new approval, starts nothing, and
    // the whole run stops (its later steps too), as a response not approved runs none of its steps.
    using cilogg::diagnostics::ActivityJournal;
    ScopedActionsState restore;
    auto& manager = ActionsManager::instance();
    auto& settings = PersistentInfo::getSettings( app_settings{} );
    manager.setAutoResponsesEnabled( true );
    REQUIRE( manager.importFromDefinitions( {}, {} ).ok );
    // 0: nothing changes (it starts); 1: deleted; 2: approval revoked; 3: edited, not approved.
    const auto change = GENERATE( 0, 1, 2, 3 );
    CAPTURE( change );
    auto response = testResponse( 7571 );
    response.response.steps = { inlineResponseStep( QStringLiteral( "FIRST" ), 0 ),
                                fixtureStep( { "--print", "x" }, true, 300 ),
                                inlineResponseStep( QStringLiteral( "AFTER" ), 0 ) };
    QString error;
    REQUIRE( manager.createResponse( response, &error, true ) );
    const auto* listed = manager.findResponseById( response.id );
    REQUIRE( listed != nullptr );
    const ResponseDefinition fired = *listed;
    REQUIRE( manager.processesApproved( fired ) );
    StreamSession session( settingsFor( QStringLiteral( "TEST_PROCESS_REVOKE" ) ) );
    StreamSessionTestAccess::openConnection( session );
    ActivityJournal::clear();
    REQUIRE( executeResponseDefinition( &session, fired, {}, &error ) );
    // The first step went out; the program waits for its delay.
    CHECK( journaledSends().size() == 1 );
    CHECK( responseEntries( QStringLiteral( "process_started" ) ).isEmpty() );
    if ( change == 1 ) {
        REQUIRE( manager.deleteResponse( response.id, &error ) );
    }
    else if ( change == 2 ) {
        settings.remove( QStringLiteral( "Actions/processApprovals/%1" ).arg( response.id ) );
        REQUIRE_FALSE( manager.processesApproved( fired ) );
    }
    else if ( change == 3 ) {
        auto edited = fired;
        edited.response.steps[ 1 ].process.arguments = { QStringLiteral( "--print" ),
                                                         QStringLiteral( "y" ) };
        REQUIRE( manager.updateResponse( response.id, edited, &error, false ) );
        // The old approval is still stored, for the old programs: it does not cover the new ones.
        REQUIRE( manager.processesApproved( fired ) );
        REQUIRE_FALSE( manager.processesApproved( edited ) );
    }
    if ( change == 0 ) {
        REQUIRE( QTest::qWaitFor(
            [] { return !responseEntries( QStringLiteral( "process_exited" ) ).isEmpty(); },
            15000 ) );
        REQUIRE( QTest::qWaitFor( [] { return journaledSends().size() == 2; }, 15000 ) );
        CHECK( responseEntries( QStringLiteral( "process_not_approved" ) ).isEmpty() );
    }
    else {
        REQUIRE( QTest::qWaitFor(
            [] { return !responseEntries( QStringLiteral( "process_not_approved" ) ).isEmpty(); },
            15000 ) );
        const auto refused = responseEntries( QStringLiteral( "process_not_approved" ) ).front();
        CHECK( refused.data.value( "reason" ).toString() == QStringLiteral( "approval_revoked" ) );
        CHECK( refused.data.value( "step" ).toInt() == 1 );
        const auto* expected = change == 1 ? "deleted" : change == 2 ? "not approved" : "changed";
        CHECK( refused.data.value( "detail" ).toString().contains( QLatin1String( expected ) ) );
        REQUIRE( waitForActionTimers() );
        CHECK( responseEntries( QStringLiteral( "process_started" ) ).isEmpty() );
        CHECK( session.findChildren<QProcess*>().isEmpty() );
        // The run stopped: the step after the program is not sent.
        CHECK( journaledSends().size() == 1 );
    }
    REQUIRE( waitForPrograms( session ) );
}

TEST_CASE( "A pack's revoked trust during a process step's delay starts nothing",
           "[serial][session][actions][actionruntime][responses][process][E16]" )
{
    // #259b review round 4, the pack branch: the approval is the pack's trust, checked again just
    // before the program starts. (A pack disabled, updated or removed meanwhile stops the run as
    // the packs' change always did.)
    using cilogg::diagnostics::ActivityJournal;
    ScopedActionsState restore;
    auto& settings = PersistentInfo::getSettings( app_settings{} );
    settings.remove( "PackActions" );
    const auto approvals = QStringLiteral( "Actions/processApprovals/pack/revoke.pack" );
    settings.remove( approvals );
    auto& manager = ActionsManager::instance();
    manager.setAutoResponsesEnabled( true );
    const bool revoke = GENERATE( true, false );
    CAPTURE( revoke );
    auto local = testResponse( 6 );
    local.response.steps = { fixtureStep( { "--print", "x" }, true, 300 ) };
    manager.setPackItems( { { "revoke.pack", "Revoke pack", {}, { local } } } );
    REQUIRE( manager.packResponses().size() == 1 );
    manager.approvePackProcesses( QStringLiteral( "revoke.pack" ), { local } );
    const auto packResponse = manager.packResponses().first().response;
    REQUIRE( manager.processesApproved( packResponse ) );
    StreamSession session( settingsFor( QStringLiteral( "TEST_PROCESS_PACK_REVOKE" ) ) );
    StreamSessionTestAccess::openConnection( session );
    ActivityJournal::clear();
    QString error;
    REQUIRE( executeResponseDefinition( &session, packResponse, {}, &error ) );
    if ( revoke ) {
        settings.remove( approvals );
        REQUIRE_FALSE( manager.processesApproved( packResponse ) );
        REQUIRE( QTest::qWaitFor(
            [] { return !responseEntries( QStringLiteral( "process_not_approved" ) ).isEmpty(); },
            15000 ) );
        CHECK( responseEntries( QStringLiteral( "process_not_approved" ) )
                   .front()
                   .data.value( "reason" )
                   .toString()
               == QStringLiteral( "approval_revoked" ) );
        REQUIRE( waitForActionTimers() );
        CHECK( responseEntries( QStringLiteral( "process_started" ) ).isEmpty() );
    }
    else {
        REQUIRE( QTest::qWaitFor(
            [] { return !responseEntries( QStringLiteral( "process_exited" ) ).isEmpty(); },
            15000 ) );
        CHECK( responseEntries( QStringLiteral( "process_not_approved" ) ).isEmpty() );
    }
    REQUIRE( waitForPrograms( session ) );
    manager.setPackItems( {} );
    settings.remove( "PackActions" );
    settings.remove( approvals );
}

TEST_CASE( "A load that fails keeps every approval", "[actions][responses][process]" )
{
    // #259b review round 4: a file CILogg cannot read loads as no responses at all; forgetting the
    // approvals of the responses "removed" would take every approval with it. Only a load that
    // read the file forgets (review round 3).
    ScopedActionsState restore;
    auto& manager = ActionsManager::instance();
    auto& settings = PersistentInfo::getSettings( app_settings{} );
    REQUIRE( manager.importFromDefinitions( {}, {} ).ok );
    auto response = testResponse( 7581 );
    response.response.steps = { fixtureStep( { "--print", "x" } ) };
    QString error;
    REQUIRE( manager.createResponse( response, &error, true ) );
    REQUIRE( manager.processesApproved( response ) );
    // An approval of an id the saved set does not have: a good load forgets it.
    auto gone = testResponse( 7582 );
    gone.response.steps = { fixtureStep( { "--print", "gone" } ) };
    manager.approveProcesses( gone );
    const auto keyOf = []( int id ) {
        return QStringLiteral( "Actions/processApprovals/%1" ).arg( id );
    };

    // Where ActionsRepository keeps the file: actions.json next to the settings file.
    const auto path = QFileInfo( settings.fileName() ).absoluteDir().filePath( "actions.json" );
    {
        QFile file( path );
        REQUIRE( file.open( QIODevice::WriteOnly | QIODevice::Truncate ) );
        file.write( "{ this is not an actions file" );
    }
    REQUIRE_FALSE( ActionsRepository().load().errors.isEmpty() );
    manager.loadFromRepository();
    CHECK( manager.responses().isEmpty() );
    CHECK( settings.contains( keyOf( 7581 ) ) );
    CHECK( settings.contains( keyOf( 7582 ) ) );
    CHECK( manager.processesApproved( response ) );

    // Once the file reads again, the load forgets only the approvals of ids it does not have.
    REQUIRE( ActionsRepository().save( {}, { response } ) );
    manager.loadFromRepository();
    CHECK( manager.findResponseById( response.id ) != nullptr );
    CHECK( manager.processesApproved( response ) );
    CHECK_FALSE( settings.contains( keyOf( 7582 ) ) );
}

namespace {
// An actions file (version 5) with these responses (id, steps), each matching "READY".
QByteArray actionsFile( const QVector<QPair<int, QJsonArray>>& responses )
{
    QJsonArray list;
    for ( const auto& response : responses ) {
        list.append( QJsonObject{
            { "id", response.first },
            { "name", QStringLiteral( "Round 6 response %1" ).arg( response.first ) },
            { "enabled", true },
            { "hidden", false },
            { "match", QJsonObject{ { "type", "string" }, { "value", "READY" } } },
            { "response", QJsonObject{ { "steps", response.second } } } } );
    }
    return QJsonDocument( QJsonObject{ { "version", 5 },
                                       { "actions", QJsonArray{} },
                                       { "responses", list } } )
        .toJson( QJsonDocument::Compact );
}

// Step `index` of response `id` as the actions file on disk now holds it (its compact JSON): the
// parser keeps such a step's object as it read it.
QByteArray savedStep( int id, int index )
{
    const auto loaded = ActionsRepository().load();
    for ( const auto& response : loaded.responses ) {
        if ( response.id == id && index < response.response.steps.size() ) {
            // The step as read: a refused process step keeps its source, a step of an unknown
            // kind all of its object.
            const auto& step = response.response.steps.at( index );
            return QJsonDocument( QJsonObject::fromVariantMap(
                                      step.isUnknown() ? step.unknownSource : step.process.source ) )
                .toJson( QJsonDocument::Compact );
        }
    }
    return {};
}

QJsonObject firstStepOf( const ResponseDefinition& response )
{
    return QJsonObject::fromVariantMap( responseDefinitionToVariantMap( response )
                                            .value( "response" )
                                            .toMap()
                                            .value( "steps" )
                                            .toList()
                                            .front()
                                            .toMap() );
}
} // namespace

TEST_CASE( "A refused process step is kept at load, keeps its response from running, and survives "
           "a save (#259b review round 6)",
           "[serial][session][actions][actionruntime][responses][process]" )
{
    // A response guarded by a program ("back up first, then erase"): when the safety rules refuse
    // the program, leaving the step out would let the ERASE run on every match, and the next save
    // would delete the guard for good. It is kept, as written, and the response runs nothing.
    using cilogg::diagnostics::ActivityJournal;
    ScopedActionsState restore;
    auto& manager = ActionsManager::instance();
    manager.setAutoResponsesEnabled( true );
    const QJsonObject refusedStep{ { "kind", "process" },
                                   { "program", "C:\\tools\\backup.bat." },
                                   { "wait", true },
                                   { "stop_on_failure", true } };
    const QJsonObject eraseStep{ { "kind", "inline" },
                                 { "delay_ms", 0 },
                                 { "action", QJsonObject{ { "type", "string" },
                                                          { "value", "ERASE" } } } };
    // A step with fields this CILogg does not know (a newer CILogg's): kept as it is too.
    const QJsonObject futureStep{ { "kind", "process" },
                                  { "program", "tool.exe" },
                                  { "arguments", QJsonArray{ "--fixed" } },
                                  { "future_option", QJsonObject{ { "level", 3 } } },
                                  { "filter", QJsonObject{ { "pattern", "x" }, { "later", true } } } };
    // A step without a program cannot be represented: kept as read, and its response refused.
    const QJsonObject noProgramStep{ { "kind", "process" }, { "arguments", QJsonArray{ "a" } } };
    QTemporaryDir folder;
    REQUIRE( folder.isValid() );
    const auto path = folder.filePath( QStringLiteral( "round6.json" ) );
    {
        QFile file( path );
        REQUIRE( file.open( QIODevice::WriteOnly ) );
        file.write( actionsFile( { { 7590, QJsonArray{ refusedStep, eraseStep } },
                                   { 7591, QJsonArray{ futureStep } },
                                   { 7592, QJsonArray{ eraseStep, noProgramStep } } } ) );
    }
    const auto imported = manager.importFromFile( path );
    REQUIRE( imported.ok );
    const auto warnings = imported.warnings.join( '\n' );
    CHECK( warnings.contains( "must be a plain path" ) );
    CHECK( warnings.contains( "future_option" ) );
    CHECK( warnings.contains( "needs a program" ) );

    // Kept with all its fields.
    const auto* guarded = manager.findResponseById( 7590 );
    REQUIRE( guarded != nullptr );
    REQUIRE( guarded->response.steps.size() == 2 );
    const auto& kept = guarded->response.steps.front();
    CHECK( kept.isProcess() );
    CHECK( kept.process.program == QStringLiteral( "C:\\tools\\backup.bat." ) );
    CHECK( kept.process.wait );
    CHECK( kept.process.stopOnFailure );
    CHECK( responseProcessRefusal( *guarded ).contains( "must be a plain path" ) );
    REQUIRE( manager.findResponseById( 7591 ) != nullptr );
    REQUIRE( manager.findResponseById( 7592 ) != nullptr );
    CHECK( responseProcessRefusal( *manager.findResponseById( 7591 ) ).isEmpty() );
    CHECK( responseProcessRefusal( *manager.findResponseById( 7592 ) ).contains( "needs a program" ) );

    // On a match nothing is sent, whatever its approval, and the journal says it was refused.
    ScopedProcessApproval approval( *guarded );
    StreamSession session( settingsFor( QStringLiteral( "TEST_PROCESS_ROUND6" ) ) );
    StreamSessionTestAccess::openConnection( session );
    ActivityJournal::clear();
    for ( const int id : { 7590, 7592 } ) {
        CAPTURE( id );
        QString error;
        CHECK_FALSE( executeResponseDefinition( &session, *manager.findResponseById( id ), {},
                                                &error, QStringLiteral( "READY" ) ) );
        CHECK( error.contains( "refused" ) );
    }
    REQUIRE( waitForActionTimers() );
    CHECK( journaledSends().isEmpty() );
    CHECK( responseEntries( QStringLiteral( "process_refused" ) ).size() == 2 );
    CHECK( responseEntries( QStringLiteral( "process_started" ) ).isEmpty() );
    CHECK( session.findChildren<QProcess*>().isEmpty() );

    // The responses list says it cannot run, and why.
    {
        ResponsesTableModel model;
        model.refresh();
        bool found = false;
        for ( int row = 0; row < model.rowCount(); ++row ) {
            if ( model.data( model.index( row, 0 ), ResponsesTableModel::ResponseIdRole ).toInt()
                 != 7590 ) {
                continue;
            }
            found = true;
            CHECK( model.data( model.index( row, 2 ), Qt::DisplayRole )
                       .toString()
                       .contains( "[cannot run" ) );
            CHECK( model.data( model.index( row, 2 ), Qt::ToolTipRole )
                       .toString()
                       .contains( "Cannot run" ) );
        }
        CHECK( found );
    }

    // Saving another response keeps each step in the file as it was (its JSON), and a load reads
    // it back the same.
    const auto compact = []( const QJsonObject& object ) {
        return QJsonDocument( object ).toJson( QJsonDocument::Compact );
    };
    auto other = testResponse( 7593 );
    other.response.comment = QStringLiteral( "another response" );
    QString error;
    REQUIRE( manager.createResponse( other, &error ) );
    CHECK( savedStep( 7590, 0 ) == compact( refusedStep ) );
    CHECK( savedStep( 7591, 0 ) == compact( futureStep ) );
    CHECK( savedStep( 7592, 1 ) == compact( noProgramStep ) );
    manager.loadFromRepository();
    REQUIRE( manager.findResponseById( 7590 ) != nullptr );
    CHECK( manager.findResponseById( 7590 )->response.steps.size() == 2 );
    CHECK_FALSE( responseProcessRefusal( *manager.findResponseById( 7590 ) ).isEmpty() );
    // A delay changed elsewhere is written; the rest of the step stays as read.
    REQUIRE( manager.findResponseById( 7591 ) != nullptr );
    auto delayed = *manager.findResponseById( 7591 );
    delayed.response.steps.front().delayMs = 25;
    const auto delayedStep = firstStepOf( delayed );
    CHECK( delayedStep.value( "delay_ms" ).toInt() == 25 );
    CHECK( delayedStep.value( "future_option" ).toObject().value( "level" ).toInt() == 3 );
    // Once its fields are edited, the step is written from them.
    auto edited = *manager.findResponseById( 7591 );
    edited.response.steps.front().process.arguments = { QStringLiteral( "--other" ) };
    const auto editedStep = firstStepOf( edited );
    CHECK_FALSE( editedStep.contains( "future_option" ) );
    CHECK( editedStep.value( "arguments" ).toArray() == QJsonArray{ "--other" } );
    // An editor that rebuilds an unedited step keeps its source; an edited one does not.
    auto rebuilt = manager.findResponseById( 7591 )->response.steps.front().process;
    rebuilt.source.clear();
    rebuilt.sourceFields.clear();
    carryResponseProcessStepSource( &rebuilt,
                                    manager.findResponseById( 7591 )->response.steps.front().process );
    CHECK( rebuilt.source.contains( "future_option" ) );
    auto changed = rebuilt;
    changed.source.clear();
    changed.wait = !changed.wait;
    carryResponseProcessStepSource( &changed,
                                    manager.findResponseById( 7591 )->response.steps.front().process );
    CHECK( changed.source.isEmpty() );
    // Through a definition map (Commander, the JSON view), a refused step stays refused and kept.
    QString mapError;
    const auto throughMap = responseDefinitionFromVariantMap(
        responseDefinitionToVariantMap( *manager.findResponseById( 7590 ) ), &mapError );
    CHECK_FALSE( responseProcessRefusal( throughMap ).isEmpty() );
    CHECK( firstStepOf( throughMap ) == refusedStep );
    // A program that is not text is no program there either.
    auto numbered = futureStep.toVariantMap();
    numbered.insert( "program", 5 );
    auto mapped = responseDefinitionToVariantMap( *manager.findResponseById( 7591 ) );
    auto mappedResponse = mapped.value( "response" ).toMap();
    mappedResponse.insert( "steps", QVariantList{ numbered } );
    mapped.insert( "response", mappedResponse );
    const auto numberedResponse = responseDefinitionFromVariantMap( mapped, &mapError );
    CHECK( responseProcessRefusal( numberedResponse ).contains( "needs a program" ) );
    CHECK( firstStepOf( numberedResponse ).value( "program" ).toInt() == 5 );
}

TEST_CASE( "A response step of an unknown kind is kept at load, keeps its response from running, "
           "and survives a save (#322)",
           "[serial][session][actions][actionruntime][responses]" )
{
    // A later CILogg's step kind (or a typo) in front of a send: left out, the ERASE would run on
    // every match, and the next save would delete the step for good. It is kept, as written, and
    // its response runs nothing.
    using cilogg::diagnostics::ActivityJournal;
    ScopedActionsState restore;
    auto& manager = ActionsManager::instance();
    manager.setAutoResponsesEnabled( true );
    const QJsonObject futureStep{ { "kind", "confirm" },
                                  { "delay_ms", 5 },
                                  { "prompt", "Really erase?" } };
    const QJsonObject eraseStep{ { "kind", "inline" },
                                 { "delay_ms", 0 },
                                 { "action", QJsonObject{ { "type", "string" },
                                                          { "value", "ERASE" } } } };
    // A kind that is not text at all.
    const QJsonObject numberKindStep{ { "kind", 7 } };
    QTemporaryDir folder;
    REQUIRE( folder.isValid() );
    const auto path = folder.filePath( QStringLiteral( "unknown-kind.json" ) );
    {
        QFile file( path );
        REQUIRE( file.open( QIODevice::WriteOnly ) );
        file.write( actionsFile( { { 7620, QJsonArray{ futureStep, eraseStep } },
                                   { 7621, QJsonArray{ eraseStep, numberKindStep } } } ) );
    }
    const auto imported = manager.importFromFile( path );
    REQUIRE( imported.ok );
    // The load warns, naming the kind.
    const auto warnings = imported.warnings.join( '\n' );
    CHECK( warnings.contains( "Unknown kind 'confirm' in response step 0" ) );
    CHECK( warnings.contains( "Unknown kind '7' in response step 1" ) );

    // Kept as written, in its place.
    const auto* guarded = manager.findResponseById( 7620 );
    REQUIRE( guarded != nullptr );
    REQUIRE( guarded->response.steps.size() == 2 );
    const auto& kept = guarded->response.steps.front();
    CHECK( kept.isUnknown() );
    CHECK( kept.unknownSource == futureStep.toVariantMap() );
    CHECK( guarded->response.steps.back().isInline() );
    CHECK( responseProcessRefusal( *guarded ) == QStringLiteral( "step 1: unknown kind 'confirm'" ) );
    REQUIRE( manager.findResponseById( 7621 ) != nullptr );
    CHECK( responseProcessRefusal( *manager.findResponseById( 7621 ) )
           == QStringLiteral( "step 2: unknown kind '7'" ) );

    // On a match nothing is sent, and the journal says it was refused.
    StreamSession session( settingsFor( QStringLiteral( "TEST_UNKNOWN_STEP_KIND" ) ) );
    StreamSessionTestAccess::openConnection( session );
    ActivityJournal::clear();
    for ( const int id : { 7620, 7621 } ) {
        CAPTURE( id );
        QString error;
        CHECK_FALSE( executeResponseDefinition( &session, *manager.findResponseById( id ), {},
                                                &error, QStringLiteral( "READY" ) ) );
        CHECK( error.contains( "unknown kind" ) );
    }
    REQUIRE( waitForActionTimers() );
    CHECK( journaledSends().isEmpty() );
    CHECK( responseEntries( QStringLiteral( "process_refused" ) ).size() == 2 );

    // The responses list says it cannot run.
    {
        ResponsesTableModel model;
        model.refresh();
        bool found = false;
        for ( int row = 0; row < model.rowCount(); ++row ) {
            if ( model.data( model.index( row, 0 ), ResponsesTableModel::ResponseIdRole ).toInt()
                 != 7620 ) {
                continue;
            }
            found = true;
            CHECK( model.data( model.index( row, 2 ), Qt::DisplayRole )
                       .toString()
                       .contains( "[cannot run: a step is refused]" ) );
            CHECK( model.data( model.index( row, 2 ), Qt::ToolTipRole )
                       .toString()
                       .contains( "unknown kind 'confirm'" ) );
        }
        CHECK( found );
    }

    // An edit is not saved with the step in it: delete it, or edit it in a CILogg that knows it.
    QString why;
    CHECK_FALSE( validateResponseDefinition( *guarded, &why ) );
    CHECK( why.contains( "'confirm'" ) );

    // Saving another response writes each kept step back as it was, and a load reads it the same.
    const auto compact = []( const QJsonObject& object ) {
        return QJsonDocument( object ).toJson( QJsonDocument::Compact );
    };
    auto other = testResponse( 7622 );
    other.response.comment = QStringLiteral( "another response" );
    QString error;
    REQUIRE( manager.createResponse( other, &error ) );
    CHECK( savedStep( 7620, 0 ) == compact( futureStep ) );
    CHECK( savedStep( 7621, 1 ) == compact( numberKindStep ) );
    manager.loadFromRepository();
    REQUIRE( manager.findResponseById( 7620 ) != nullptr );
    CHECK( manager.findResponseById( 7620 )->response.steps.size() == 2 );
    CHECK( manager.findResponseById( 7620 )->response.steps.front().isUnknown() );
    CHECK_FALSE( responseProcessRefusal( *manager.findResponseById( 7620 ) ).isEmpty() );

    // Deleting the step is the way out: the edit then saves, and the response runs again.
    auto fixed = *manager.findResponseById( 7620 );
    fixed.response.steps.removeFirst();
    REQUIRE( manager.updateResponse( 7620, fixed, &error ) );
    REQUIRE( manager.findResponseById( 7620 ) != nullptr );
    CHECK( responseProcessRefusal( *manager.findResponseById( 7620 ) ).isEmpty() );
    CHECK( manager.findResponseById( 7620 )->response.steps.size() == 1 );
    CHECK( manager.findResponseById( 7620 )->response.steps.front().isInline() );

    // The kind is the file's text: a line break shows escaped, and a long kind is cut.
    ResponseActionStep forged;
    forged.kind = ResponseStepKind::Unknown;
    forged.unknownSource = QVariantMap{ { "kind", QStringLiteral( "x\n[forged line]" ) } };
    CHECK( forged.unknownKindText() == QStringLiteral( "\"x\\n[forged line]\"" ) );
    forged.unknownSource = QVariantMap{ { "kind", QString( 200, QLatin1Char( 'k' ) ) } };
    CHECK( forged.unknownKindText() == QString( 64, QLatin1Char( 'k' ) ) + QStringLiteral( "..." ) );
}

TEST_CASE( "The step's journal summary names the file its program resolved to (#259b review "
           "round 6)",
           "[serial][session][actions][actionruntime][responses][process]" )
{
    // The approval covers the command as written (a PATH change may make it another file), so
    // the summary of each step says which file ran.
    using cilogg::diagnostics::ActivityJournal;
    ScopedActionsState restore;
    ActionsManager::instance().setAutoResponsesEnabled( true );
    const QFileInfo fixture( QStringLiteral( RESPONSE_PROCESS_FIXTURE_PATH ) );
    ScopedPathFolder path( fixture.absolutePath() );
    auto step = fixtureStep( { QStringLiteral( "--print" ), QStringLiteral( "x" ) } );
    step.process.program = fixture.fileName();
    auto response = testResponse( 7594 );
    response.response.steps = { step };
    ScopedProcessApproval approval( response );
    StreamSession session( settingsFor( QStringLiteral( "TEST_PROCESS_SUMMARY" ) ) );
    StreamSessionTestAccess::openConnection( session );
    ActivityJournal::clear();
    QString error;
    REQUIRE( executeResponseDefinition( &session, response, {}, &error ) );
    REQUIRE( waitForPrograms( session ) );
    REQUIRE( QTest::qWaitFor(
        [] { return !responseEntries( QStringLiteral( "process_exited" ) ).isEmpty(); }, 15000 ) );
    const auto exited = responseEntries( QStringLiteral( "process_exited" ) );
    REQUIRE( exited.size() == 1 );
    CHECK( exited.front().data.value( "program" ).toString() == fixture.fileName() );
    CHECK( sameFile( exited.front().data.value( "resolvedProgram" ).toString(),
                     fixture.absoluteFilePath() ) );
}

#ifdef Q_OS_WIN
namespace {
// Sets (or, with an empty value, removes) an environment variable for a scope.
class ScopedEnvironment {
public:
    ScopedEnvironment( const char* name, const QByteArray& value )
        : name_( name )
        , had_( qEnvironmentVariableIsSet( name ) )
        , saved_( qgetenv( name ) )
    {
        if ( value.isEmpty() ) {
            qunsetenv( name );
        }
        else {
            qputenv( name, value );
        }
    }
    ~ScopedEnvironment()
    {
        if ( had_ ) {
            qputenv( name_, saved_ );
        }
        else {
            qunsetenv( name_ );
        }
    }
    ScopedEnvironment( const ScopedEnvironment& ) = delete;
    ScopedEnvironment& operator=( const ScopedEnvironment& ) = delete;

private:
    const char* name_;
    bool had_;
    QByteArray saved_;
};
} // namespace

TEST_CASE( "A dot-relative or extensionless program resolves as CreateProcess resolves it (#259b "
           "review round 6)",
           "[actionruntime][responses][process]" )
{
    // Probed with CreateProcessW (no application name): ".\x.exe" and "..\x.exe" are taken
    // against the current folder only; a program with a folder that is not searched (drive,
    // rooted, UNC or dot-relative) and no extension is the file as written if there is one, else
    // the file with ".exe"; a searched one ("sub\tool") only ever gets ".exe".
    using cilogg::plugins::processstep::resolvedProgram;
    const QFileInfo fixture( QStringLiteral( RESPONSE_PROCESS_FIXTURE_PATH ) );
    QTemporaryDir folder;
    QTemporaryDir elsewhere;
    REQUIRE( folder.isValid() );
    REQUIRE( elsewhere.isValid() );
    const QDir base( folder.path() );
    REQUIRE( base.mkpath( QStringLiteral( "sub" ) ) );
    for ( const auto* name : { "round6tool.exe", "both", "both.exe", "onlyexe.exe", "onlybare",
                               "sub/subtool.exe", "sub/subbare" } ) {
        REQUIRE( QFile::copy( fixture.absoluteFilePath(), base.filePath( QLatin1String( name ) ) ) );
    }
    REQUIRE( QFile::copy( fixture.absoluteFilePath(),
                          QDir( elsewhere.path() ).filePath( QStringLiteral( "pathonly6.exe" ) ) ) );
    const auto in = [ &base ]( const char* name ) { return base.filePath( QLatin1String( name ) ); };
    const auto native = [ &base ]( const char* name ) {
        return QDir::toNativeSeparators( base.filePath( QLatin1String( name ) ) );
    };

    // Drive-absolute without an extension: the exact file first, then ".exe".
    CHECK( sameFile( resolvedProgram( native( "both" ), {} ), in( "both" ) ) );
    CHECK( sameFile( resolvedProgram( native( "onlyexe" ), {} ), in( "onlyexe.exe" ) ) );
    CHECK( sameFile( resolvedProgram( native( "onlybare" ), {} ), in( "onlybare" ) ) );

    const auto current = QDir::currentPath();
    const auto restoreCurrent = qScopeGuard( [ &current ] { QDir::setCurrent( current ); } );
    REQUIRE( QDir::setCurrent( folder.path() ) );
    ScopedPathFolder path( elsewhere.path() );
    // Rooted (no drive, so on the current folder's drive): the same.
    CHECK( sameFile( resolvedProgram( native( "both" ).mid( 2 ), {} ), in( "both" ) ) );
    CHECK( sameFile( resolvedProgram( native( "onlyexe" ).mid( 2 ), {} ), in( "onlyexe.exe" ) ) );
    // Dot-relative: against the current folder, with either separator; not searched.
    CHECK( sameFile( resolvedProgram( QStringLiteral( ".\\round6tool.exe" ), {} ),
                     in( "round6tool.exe" ) ) );
    CHECK( sameFile( resolvedProgram( QStringLiteral( "./round6tool.exe" ), {} ),
                     in( "round6tool.exe" ) ) );
    CHECK( sameFile( resolvedProgram( QStringLiteral( ".\\both" ), {} ), in( "both" ) ) );
    CHECK( sameFile( resolvedProgram( QStringLiteral( ".\\onlyexe" ), {} ), in( "onlyexe.exe" ) ) );
    CHECK( sameFile( resolvedProgram( QStringLiteral( ".\\sub\\subtool.exe" ), {} ),
                     in( "sub/subtool.exe" ) ) );
    CHECK( sameFile( resolvedProgram( QStringLiteral( "..\\" ) + QDir( folder.path() ).dirName()
                                          + QStringLiteral( "\\round6tool.exe" ),
                                      {} ),
                     in( "round6tool.exe" ) ) );
    CHECK( sameFile( resolvedProgram( QStringLiteral( "sub\\..\\round6tool.exe" ), {} ),
                     in( "round6tool.exe" ) ) );
    CHECK( resolvedProgram( QStringLiteral( ".\\pathonly6.exe" ), {} ).isEmpty() );
    CHECK_FALSE( resolvedProgram( QStringLiteral( "pathonly6.exe" ), {} ).isEmpty() );
    // The working directory plays no part.
    CHECK( resolvedProgram( QStringLiteral( ".\\pathonly6.exe" ), elsewhere.path() ).isEmpty() );
    // A searched program with a folder and no extension gets ".exe" only.
    CHECK( resolvedProgram( QStringLiteral( "sub\\subbare" ), {} ).isEmpty() );
    CHECK( sameFile( resolvedProgram( QStringLiteral( "sub\\subtool" ), {} ),
                     in( "sub/subtool.exe" ) ) );
    // With NoDefaultCurrentDirectoryInExePath set, a program with a folder is still looked for in
    // the current folder, written with '/' too (QProcess turns it into '\' before CreateProcess,
    // and NeedCurrentDirectoryForExePathW looks for a '\'), while a bare name is not.
    {
        ScopedEnvironment noCurrent( "NoDefaultCurrentDirectoryInExePath", "1" );
        CHECK( sameFile( resolvedProgram( QStringLiteral( "sub/subtool.exe" ), {} ),
                         in( "sub/subtool.exe" ) ) );
        CHECK( sameFile( resolvedProgram( QStringLiteral( "sub\\subtool.exe" ), {} ),
                         in( "sub/subtool.exe" ) ) );
        CHECK( resolvedProgram( QStringLiteral( "round6tool.exe" ), {} ).isEmpty() );
    }
    {
        ScopedEnvironment withCurrent( "NoDefaultCurrentDirectoryInExePath", {} );
        CHECK( sameFile( resolvedProgram( QStringLiteral( "round6tool.exe" ), {} ),
                         in( "round6tool.exe" ) ) );
    }
}
#endif

#ifdef Q_OS_DARWIN
TEST_CASE( "On macOS an application bundle resolves to its executable, as QProcess runs it "
           "(#259b review round 6)",
           "[actionruntime][responses][process]" )
{
    using cilogg::plugins::processstep::resolvedProgram;
    const QFileInfo fixture( QStringLiteral( RESPONSE_PROCESS_FIXTURE_PATH ) );
    QTemporaryDir folder;
    REQUIRE( folder.isValid() );
    const auto bundle = QDir( folder.path() ).filePath( QStringLiteral( "Round6.app" ) );
    REQUIRE( QDir().mkpath( bundle + QStringLiteral( "/Contents/MacOS" ) ) );
    {
        QFile plist( bundle + QStringLiteral( "/Contents/Info.plist" ) );
        REQUIRE( plist.open( QIODevice::WriteOnly ) );
        plist.write( R"(<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0">
<dict>
  <key>CFBundleExecutable</key><string>round6tool</string>
  <key>CFBundleIdentifier</key><string>org.cilogg.tests.round6</string>
  <key>CFBundlePackageType</key><string>APPL</string>
</dict>
</plist>
)" );
    }
    const auto executable = bundle + QStringLiteral( "/Contents/MacOS/round6tool" );
    REQUIRE( QFile::copy( fixture.absoluteFilePath(), executable ) );
    REQUIRE( QFile::setPermissions( executable, QFile::permissions( executable )
                                                    | QFileDevice::ExeOwner | QFileDevice::ExeUser ) );
    CHECK( sameFile( resolvedProgram( bundle, {} ), executable ) );
    CHECK( sameFile( resolvedProgram( QStringLiteral( "./Round6.app" ), folder.path() ),
                     executable ) );
    // Another folder is not a program.
    CHECK( resolvedProgram( bundle + QStringLiteral( "/Contents" ), {} ).isEmpty() );
}
#endif

namespace {
// #259c: the arguments the fixture recorded (--record), or none while the file is not complete.
QJsonArray recordedArguments( const QString& path )
{
    QFile file( path );
    if ( !file.open( QIODevice::ReadOnly ) ) {
        return {};
    }
    return QJsonDocument::fromJson( file.readAll() ).array();
}

// How many process steps have ended (exited or failed) since the journal was cleared.
qsizetype processEnds()
{
    return responseEntries( QStringLiteral( "process_exited" ) ).size()
           + responseEntries( QStringLiteral( "process_failed" ) ).size();
}

// The Responses log's texts of `responseId`: its kept output lines, or its events.
QStringList responsesLogTexts( int responseId, bool output )
{
    QStringList texts;
    for ( const auto& entry : ResponsesLog::instance().entries() ) {
        if ( entry.responseId == responseId && entry.output == output ) {
            texts.append( entry.text );
        }
    }
    return texts;
}

// The bytes the session hands to its serial transport, for the scope of a test.
class ScopedTransportSink {
public:
    explicit ScopedTransportSink( StreamSession& session )
        : session_( session )
    {
        StreamSessionTestAccess::setTransportSink(
            session_, [ this ]( const QByteArray& bytes, bool ) { written.push_back( bytes ); } );
    }
    ~ScopedTransportSink()
    {
        StreamSessionTestAccess::setTransportSink( session_, {} );
    }
    ScopedTransportSink( const ScopedTransportSink& ) = delete;
    ScopedTransportSink& operator=( const ScopedTransportSink& ) = delete;

    QByteArrayList written;

private:
    StreamSession& session_;
};

// What appendToFile is asked to add to the capture file (markers), for the scope of a test.
class ScopedAppendSink {
public:
    explicit ScopedAppendSink( StreamSession& session )
        : session_( session )
    {
        StreamSessionTestAccess::setAppendSink(
            session_, [ this ]( const QByteArray& bytes ) { appended.push_back( bytes ); } );
    }
    ~ScopedAppendSink()
    {
        StreamSessionTestAccess::setAppendSink( session_, {} );
    }
    ScopedAppendSink( const ScopedAppendSink& ) = delete;
    ScopedAppendSink& operator=( const ScopedAppendSink& ) = delete;

    QByteArrayList appended;

private:
    StreamSession& session_;
};

// Output tabs written into `folder` for the scope of a test, and forgotten after it.
class ScopedOutputTabs {
public:
    explicit ScopedOutputTabs( const QString& folder )
    {
        auto& tabs = ResponseOutputTabs::instance();
        tabs.reset();
        tabs.setDirectory( folder );
    }
    ~ScopedOutputTabs()
    {
        auto& tabs = ResponseOutputTabs::instance();
        tabs.reset();
        tabs.setDirectory( {} );
    }
    ScopedOutputTabs( const ScopedOutputTabs& ) = delete;
    ScopedOutputTabs& operator=( const ScopedOutputTabs& ) = delete;
};

// The lines of an output tab's file once what is queued is written.
QStringList outputTabLines( const QString& path )
{
    ResponseOutputTabs::instance().flush();
    QFile file( path );
    if ( !file.open( QIODevice::ReadOnly ) ) {
        return {};
    }
    return QString::fromUtf8( file.readAll() ).split( QLatin1Char( '\n' ), Qt::SkipEmptyParts );
}
} // namespace

TEST_CASE( "${output} and ${exit_code} of a waiting process step reach the later steps (#259c)",
           "[serial][session][actions][actionruntime][responses][process]" )
{
    using cilogg::diagnostics::ActivityJournal;
    ScopedActionsState restore;
    ActionsManager::instance().setAutoResponsesEnabled( true );
    QTemporaryDir folder;
    REQUIRE( folder.isValid() );
    const auto record = folder.filePath( "output.json" );
    // The kept lines (the filter keeps two of three), joined with "\n", in a later inline step and
    // in a later program's argument (still one argument): both follow the waiting step, with
    // no other process step between.
    auto first = fixtureStep( { "--print", "alpha", "--print", "skip", "--print", "beta" } );
    first.process.capture = true;
    first.process.filter.pattern = QStringLiteral( "^(alpha|beta)$" );
    auto response = testResponse( 7601 );
    response.response.steps
        = { first, inlineResponseStep( QStringLiteral( "OUT=${output};RC=${exit_code}" ), 0 ),
            fixtureStep( { "--record", record, "${output}", "got ${exit_code}" } ) };
    ScopedProcessApproval approval( response );
    StreamSession session( settingsFor( QStringLiteral( "TEST_OUTPUT_VARIABLES" ) ) );
    StreamSessionTestAccess::openConnection( session );
    ScopedTransportSink sink( session );
    ActivityJournal::clear();
    QString error;
    REQUIRE( executeResponseDefinition( &session, response, {}, &error ) );
    INFO( error.toStdString() );
    REQUIRE( QTest::qWaitFor( [] { return processEnds() == 2; }, 15000 ) );
    REQUIRE( waitForPrograms( session ) );
    REQUIRE( sink.written.size() == 1 );
    CHECK( sink.written.front() == QByteArrayLiteral( "OUT=alpha\nbeta;RC=0" ) );
    const auto arguments = recordedArguments( record );
    REQUIRE( arguments.size() == 4 );
    CHECK( arguments.at( 2 ).toString() == QStringLiteral( "alpha\nbeta" ) );
    CHECK( arguments.at( 3 ).toString() == QStringLiteral( "got 0" ) );
}

TEST_CASE( "A program whose ${output} arguments add up past the command line limit is refused, "
           "starting nothing (#259c review round 2)",
           "[serial][session][actions][actionruntime][responses][process]" )
{
    using cilogg::diagnostics::ActivityJournal;
    STATIC_REQUIRE( MaxProcessCommandLineChars < 32767 );
    CHECK( responseProcessCommandLineBound( QStringLiteral( "p" ), { QStringLiteral( "ab" ) } )
           == 2 + 2 + 1 + 4 + 2 );
    ScopedActionsState restore;
    ActionsManager::instance().setAutoResponsesEnabled( true );
    QTemporaryDir folder;
    REQUIRE( folder.isValid() );
    const auto record = folder.filePath( "too_long.json" );
    // About 8 KB of output: ten lines of 800 characters (${output} keeps the last ones within
    // its 8192 characters).
    QStringList printArguments;
    for ( int line = 0; line < 10; ++line ) {
        printArguments << QStringLiteral( "--print" ) << QString( 800, QLatin1Char( 'x' ) );
    }
    auto first = fixtureStep( printArguments );
    first.process.capture = true;
    // Five ${output}: each fits, together they do not. "Stop on failure" is off, so the step
    // after it runs and sees its ${exit_code}.
    auto tooLong = fixtureStep( { "--record", record, "${output}", "${output}", "${output}",
                                  "${output}", "${output}" } );
    tooLong.process.stopOnFailure = false;
    auto response = testResponse( 7690 );
    response.response.steps
        = { first, tooLong, inlineResponseStep( QStringLiteral( "RC=${exit_code}" ), 0 ) };
    ScopedProcessApproval approval( response );
    StreamSession session( settingsFor( QStringLiteral( "TEST_OUTPUT_TOO_LONG" ) ) );
    StreamSessionTestAccess::openConnection( session );
    ScopedTransportSink sink( session );
    ActivityJournal::clear();
    ResponsesLog::instance().clear();
    QString error;
    REQUIRE( executeResponseDefinition( &session, response, {}, &error ) );
    INFO( error.toStdString() );
    REQUIRE( QTest::qWaitFor( [ &sink ] { return !sink.written.isEmpty(); }, 15000 ) );
    REQUIRE( waitForPrograms( session ) );
    CHECK( sink.written.front() == QByteArrayLiteral( "RC=-1" ) );
    // Only the first program started; the second recorded nothing.
    CHECK( responseEntries( QStringLiteral( "process_started" ) ).size() == 1 );
    CHECK_FALSE( QFileInfo::exists( record ) );
    const auto refused = responseEntries( QStringLiteral( "process_failed" ) );
    REQUIRE( refused.size() == 1 );
    CHECK( refused.front().data.value( QStringLiteral( "refused" ) ).toBool() );
    CHECK( refused.front().data.value( QStringLiteral( "exitCode" ) ).toInt() == -1 );
    const auto texts = responsesLogTexts( response.id, false );
    const auto limit = QStringLiteral( "past the limit of %1" ).arg( MaxProcessCommandLineChars );
    CHECK( std::any_of( texts.cbegin(), texts.cend(), [ &limit ]( const QString& text ) {
        return text.startsWith( QStringLiteral( "step 2: " ) ) && text.contains( limit )
               && text.contains( QStringLiteral( "exit code -1" ) );
    } ) );
}

TEST_CASE( "${exit_code} is the waiting step's exit code, or -1 when it did not exit by itself "
           "(#259c)",
           "[serial][session][actions][actionruntime][responses][process]" )
{
    using cilogg::diagnostics::ActivityJournal;
    ScopedActionsState restore;
    ActionsManager::instance().setAutoResponsesEnabled( true );
    // It exits with 0, exits with 3, or is killed at its timeout; "stop on failure" is off, so
    // the next step runs after a failure too.
    const auto mode = GENERATE( 0, 1, 2 );
    CAPTURE( mode );
    QTemporaryDir folder;
    REQUIRE( folder.isValid() );
    const auto record = folder.filePath( "exit.json" );
    auto first = mode == 0   ? fixtureStep( { "--print", "fine" } )
                 : mode == 1 ? fixtureStep( { "--exit", "3" } )
                             : fixtureStep( { "--sleep", "20000" } );
    first.process.stopOnFailure = false;
    if ( mode == 2 ) {
        first.process.timeoutMs = 1000;
    }
    const auto expected = mode == 0   ? QStringLiteral( "0" )
                          : mode == 1 ? QStringLiteral( "3" )
                                      : QStringLiteral( "-1" );
    auto response = testResponse( 7602 );
    response.response.steps = { first, fixtureStep( { "--record", record, "${exit_code}" } ) };
    ScopedProcessApproval approval( response );
    StreamSession session( settingsFor( QStringLiteral( "TEST_OUTPUT_EXIT_CODE" ) ) );
    StreamSessionTestAccess::openConnection( session );
    // Each mode reads its own entries only.
    ResponsesLog::instance().clear();
    ActivityJournal::clear();
    QString error;
    REQUIRE( executeResponseDefinition( &session, response, {}, &error ) );
    REQUIRE( QTest::qWaitFor( [] { return processEnds() == 2; }, 20000 ) );
    REQUIRE( waitForPrograms( session ) );
    const auto arguments = recordedArguments( record );
    REQUIRE( arguments.size() == 3 );
    CHECK( arguments.at( 2 ).toString() == expected );
    // The Responses log's entry for the first step's end names its exit code (the second step's
    // own entry, "exit code 0", does not count).
    const auto events = responsesLogTexts( response.id, false );
    CAPTURE( events );
    const auto stepOneEnd = std::find_if( events.cbegin(), events.cend(), []( const QString& text ) {
        return text.startsWith( QStringLiteral( "step 1: program" ) );
    } );
    REQUIRE( stepOneEnd != events.cend() );
    CHECK( stepOneEnd->contains( QStringLiteral( "exit code %1;" ).arg( expected ) ) );
}

TEST_CASE( "${output} and ${exit_code} are unknown placeholders where no waiting step comes "
           "just before (#259c)",
           "[serial][session][actions][actionruntime][responses][process]" )
{
    using cilogg::diagnostics::ActivityJournal;
    ScopedActionsState restore;
    ActionsManager::instance().setAutoResponsesEnabled( true );
    QTemporaryDir folder;
    REQUIRE( folder.isValid() );
    const auto record = folder.filePath( "never.json" );
    auto noWait = fixtureStep( { "--print", "x" }, false );
    noWait.process.capture = true;
    const auto user = fixtureStep( { "--record", record, "${output}", "${exit_code}" } );
    StreamSession session( settingsFor( QStringLiteral( "TEST_OUTPUT_UNKNOWN" ) ) );
    StreamSessionTestAccess::openConnection( session );
    // After a step that does not wait, with no process step before it, and after a waiting step
    // that a step that does not wait follows: a program's argument refuses the whole response.
    const QVector<QVector<ResponseActionStep>> shapes{
        { noWait, user }, { user }, { fixtureStep( { "--print", "y" } ), noWait, user } };
    for ( qsizetype shape = 0; shape < shapes.size(); ++shape ) {
        CAPTURE( shape );
        auto response = testResponse( 7610 + static_cast<int>( shape ) );
        response.response.steps = shapes.at( shape );
        ScopedProcessApproval approval( response );
        ActivityJournal::clear();
        QString error;
        CHECK_FALSE( executeResponseDefinition( &session, response, {}, &error ) );
        CHECK( error.contains( QStringLiteral( "output" ) ) );
        CHECK( error.contains( QStringLiteral( "exit_code" ) ) );
        CHECK( responseEntries( QStringLiteral( "process_started" ) ).isEmpty() );
        CHECK( responsesLogTexts( response.id, false ).join( ' ' ).contains( "not run" ) );
    }
    CHECK_FALSE( QFile::exists( record ) );

    // An inline step leaves them as written, as it leaves any unknown placeholder.
    auto response = testResponse( 7614 );
    response.response.steps = { noWait, inlineResponseStep( QStringLiteral( "RAW ${output}" ), 0 ) };
    ScopedProcessApproval approval( response );
    ScopedTransportSink sink( session );
    ActivityJournal::clear();
    QString error;
    REQUIRE( executeResponseDefinition( &session, response, {}, &error ) );
    REQUIRE( QTest::qWaitFor( [ &sink ] { return !sink.written.isEmpty(); }, 15000 ) );
    CHECK( sink.written.front() == QByteArrayLiteral( "RAW ${output}" ) );
    REQUIRE( waitForPrograms( session ) );
}

TEST_CASE( "A saved action step's binding takes ${exit_code} after a waiting program (#259c)",
           "[serial][session][actions][actionruntime][responses][process]" )
{
    using cilogg::diagnostics::ActivityJournal;
    ScopedActionsState restore;
    auto& manager = ActionsManager::instance();
    manager.setAutoResponsesEnabled( true );
    auto action = testAction( 7620 );
    action.sequence.value = QStringLiteral( "RC ${code}" );
    REQUIRE( manager.importFromDefinitions( { action }, {} ).ok );
    ResponseActionStep send{ action.id, 0 };
    send.parameters = { { QStringLiteral( "code" ), QStringLiteral( "${exit_code}" ) } };
    StreamSession session( settingsFor( QStringLiteral( "TEST_OUTPUT_BINDING" ) ) );
    StreamSessionTestAccess::openConnection( session );
    ScopedTransportSink sink( session );

    // Before any process step the binding has no value: the response runs nothing.
    auto alone = testResponse( 7621 );
    alone.response.steps = { send };
    QString error;
    CHECK_FALSE( executeResponseDefinition( &session, alone, {}, &error ) );
    CHECK( error.contains( QStringLiteral( "exit_code" ) ) );

    // After a program that exits with 4 ("stop on failure" off), it is "4".
    auto response = testResponse( 7622 );
    response.response.steps = { fixtureStep( { "--exit", "4" } ), send };
    ScopedProcessApproval approval( response );
    ActivityJournal::clear();
    REQUIRE( executeResponseDefinition( &session, response, {}, &error ) );
    REQUIRE( QTest::qWaitFor( [ &sink ] { return !sink.written.isEmpty(); }, 15000 ) );
    CHECK( sink.written.front() == QByteArrayLiteral( "RC 4" ) );
    REQUIRE( waitForPrograms( session ) );
}

TEST_CASE( "A waiting step's kept lines go to the Responses log, its output tab and a marker "
           "(#259c)",
           "[serial][session][actions][actionruntime][responses][process]" )
{
    using cilogg::diagnostics::ActivityJournal;
    ScopedActionsState restore;
    ActionsManager::instance().setAutoResponsesEnabled( true );
    // A few lines are marked as they are; many make a summary with the last of them.
    const bool many = GENERATE( false, true );
    CAPTURE( many );
    QTemporaryDir folder;
    REQUIRE( folder.isValid() );
    ScopedOutputTabs tabs( folder.path() );
    QStringList printed;
    QStringList arguments;
    for ( int line = 1; line <= ( many ? 25 : 2 ); ++line ) {
        printed.append( QStringLiteral( "line %1" ).arg( line ) );
        arguments << QStringLiteral( "--print" ) << printed.last();
    }
    auto step = fixtureStep( arguments );
    step.process.capture = true;
    step.process.outputTab = QStringLiteral( "Routing 259c" );
    step.process.outputMarker = true;
    auto response = testResponse( 7630 );
    response.name = QStringLiteral( "Router" );
    response.response.steps = { step };
    ScopedProcessApproval approval( response );
    StreamSession session( settingsFor( QStringLiteral( "TEST_OUTPUT_ROUTING" ) ) );
    StreamSessionTestAccess::openConnection( session );
    ScopedAppendSink markers( session );
    QSignalSpy created( &ResponseOutputTabs::instance(), &ResponseOutputTabs::tabFileCreated );
    ResponsesLog::instance().clear();
    ActivityJournal::clear();
    QString error;
    REQUIRE( executeResponseDefinition( &session, response, {}, &error ) );
    REQUIRE( QTest::qWaitFor( [] { return processEnds() == 1; }, 15000 ) );

    // The Responses log: every kept line, and the run's events.
    QStringList logged;
    for ( const auto& line : printed ) {
        logged.append( QStringLiteral( "step 1: " ) + line );
    }
    CHECK( responsesLogTexts( response.id, true ) == logged );
    const auto events = responsesLogTexts( response.id, false ).join( QLatin1Char( '\n' ) );
    CAPTURE( events );
    CHECK( events.contains( QStringLiteral( "fired on TEST_OUTPUT_ROUTING" ) ) );
    CHECK( events.contains( QStringLiteral( "step 1: starts" ) ) );
    CHECK( events.contains( QStringLiteral( "exited; exit code 0;" ) ) );
    CHECK( events.contains( QStringLiteral( "run done" ) ) );

    // The tab: a file of its own in the folder, made once, named after the tab (any case finds
    // it), for the window of the tab whose line fired.
    ResponseOutputTabs::instance().flush();
    REQUIRE( created.size() == 1 );
    const auto path = created.front().at( 0 ).toString();
    CHECK( created.front().at( 1 ).toString() == session.filePath() );
    CHECK( QFileInfo( path ).absoluteDir() == QDir( folder.path() ) );
    CHECK( QFileInfo( path ).fileName().startsWith( QStringLiteral( "Routing 259c_" ) ) );
    CHECK( ResponseOutputTabs::instance().filePath( QStringLiteral( "ROUTING 259C" ),
                                                     session.filePath() )
           == path );
    const auto lines = outputTabLines( path );
    REQUIRE( lines.size() == printed.size() + 2 );
    CHECK( lines.front().contains( QStringLiteral( "\"Router\" step 1" ) ) );
    CHECK( lines.front().contains( QStringLiteral( "started" ) ) );
    CHECK( lines.mid( 1, printed.size() ) == printed );
    CHECK( lines.back().contains( QStringLiteral( "exited with code 0" ) ) );

    // The marker: one block in the source tab when the program exits.
    REQUIRE( markers.appended.size() == 1 );
    const auto block = QString::fromUtf8( markers.appended.front() )
                           .split( QStringLiteral( "\r\n" ), Qt::SkipEmptyParts );
    const auto prefix = QStringLiteral( "[Router step 1] " );
    if ( many ) {
        REQUIRE( block.size() == 6 );
        CHECK( block.at( 0 )
               == prefix + QStringLiteral( "exited with code 0; 25 line(s) kept, the last 5:" ) );
        CHECK( block.at( 1 ) == prefix + QStringLiteral( "line 21" ) );
        CHECK( block.at( 5 ) == prefix + QStringLiteral( "line 25" ) );
    }
    else {
        REQUIRE( block.size() == 3 );
        CHECK( block.at( 0 ) == prefix + QStringLiteral( "line 1" ) );
        CHECK( block.at( 1 ) == prefix + QStringLiteral( "line 2" ) );
        CHECK( block.at( 2 ) == prefix + QStringLiteral( "exited with code 0" ) );
    }
}

TEST_CASE( "A step without capture routes nothing but its events (#259c)",
           "[serial][session][actions][actionruntime][responses][process]" )
{
    using cilogg::diagnostics::ActivityJournal;
    ScopedActionsState restore;
    ActionsManager::instance().setAutoResponsesEnabled( true );
    QTemporaryDir folder;
    REQUIRE( folder.isValid() );
    ScopedOutputTabs tabs( folder.path() );
    auto step = fixtureStep( { "--print", "unseen" } );
    step.process.outputTab = QStringLiteral( "Uncaptured 259c" );
    step.process.outputMarker = true;
    auto response = testResponse( 7631 );
    response.response.steps = { step };
    ScopedProcessApproval approval( response );
    StreamSession session( settingsFor( QStringLiteral( "TEST_OUTPUT_UNCAPTURED" ) ) );
    StreamSessionTestAccess::openConnection( session );
    ScopedAppendSink markers( session );
    ActivityJournal::clear();
    QString error;
    REQUIRE( executeResponseDefinition( &session, response, {}, &error ) );
    REQUIRE( QTest::qWaitFor( [] { return processEnds() == 1; }, 15000 ) );
    ResponseOutputTabs::instance().flush();
    CHECK( responsesLogTexts( response.id, true ).isEmpty() );
    CHECK( responsesLogTexts( response.id, false ).join( ' ' ).contains( "exit code 0" ) );
    CHECK( ResponseOutputTabs::instance()
               .filePath( step.process.outputTab, session.filePath() )
               .isEmpty() );
    CHECK( ResponseOutputTabs::instance().tabCount() == 0 );
    CHECK( markers.appended.isEmpty() );
}

TEST_CASE( "A captured program that is not waited for streams its kept lines as they come "
           "(#259c)",
           "[serial][session][actions][actionruntime][responses][process]" )
{
    using cilogg::diagnostics::ActivityJournal;
    ScopedActionsState restore;
    ActionsManager::instance().setAutoResponsesEnabled( true );
    QTemporaryDir folder;
    REQUIRE( folder.isValid() );
    ScopedOutputTabs tabs( folder.path() );
    // The program prints LATE only once the test made `go`, after it checked EARLY (#259c review
    // round 2: no timing to race).
    const auto go = folder.filePath( QStringLiteral( "go" ) );
    auto step
        = fixtureStep( { "--print", "EARLY", "--wait-file", go, "--print", "LATE" }, false );
    step.process.capture = true;
    step.process.outputTab = QStringLiteral( "Streaming 259c" );
    step.process.outputMarker = true;
    auto response = testResponse( 7640 );
    response.name = QStringLiteral( "Streamer" );
    response.response.steps = { step };
    ScopedProcessApproval approval( response );
    StreamSession session( settingsFor( QStringLiteral( "TEST_OUTPUT_STREAMING" ) ) );
    StreamSessionTestAccess::openConnection( session );
    ScopedAppendSink markers( session );
    ActivityJournal::clear();
    QString error;
    REQUIRE( executeResponseDefinition( &session, response, {}, &error ) );
    QPointer<QProcess> program = session.findChildren<QProcess*>().value( 0 );
    REQUIRE( program );
    const auto id = response.id;
    const auto early = QStringLiteral( "step 1: EARLY" );
    const auto late = QStringLiteral( "step 1: LATE" );

    // The first line arrives everywhere while the program still runs, the last one not yet.
    REQUIRE( QTest::qWaitFor(
        [ id, &early ] { return responsesLogTexts( id, true ).contains( early ); }, 15000 ) );
    CHECK( program );
    CHECK( ( program && program->state() != QProcess::NotRunning ) );
    CHECK_FALSE( responsesLogTexts( id, true ).contains( late ) );
    REQUIRE( markers.appended.size() == 1 );
    CHECK( markers.appended.front() == QByteArrayLiteral( "[Streamer step 1] EARLY\r\n" ) );
    ResponseOutputTabs::instance().flush();
    const auto path
        = ResponseOutputTabs::instance().filePath( step.process.outputTab, session.filePath() );
    REQUIRE_FALSE( path.isEmpty() );
    auto lines = outputTabLines( path );
    CHECK( lines.contains( QStringLiteral( "EARLY" ) ) );
    CHECK_FALSE( lines.contains( QStringLiteral( "LATE" ) ) );

    // Then the rest, and its end.
    {
        QFile goFile( go );
        REQUIRE( goFile.open( QIODevice::WriteOnly ) );
    }
    REQUIRE( QTest::qWaitFor( [] { return processEnds() == 1; }, 15000 ) );
    CHECK( responsesLogTexts( id, true ) == QStringList{ early, late } );
    REQUIRE( markers.appended.size() == 3 );
    CHECK( markers.appended.at( 1 ) == QByteArrayLiteral( "[Streamer step 1] LATE\r\n" ) );
    CHECK( markers.appended.at( 2 )
           == QByteArrayLiteral( "[Streamer step 1] exited with code 0\r\n" ) );
    lines = outputTabLines( path );
    CHECK( lines.contains( QStringLiteral( "LATE" ) ) );
    REQUIRE_FALSE( lines.isEmpty() );
    CHECK( lines.back().contains( QStringLiteral( "exited with code 0" ) ) );
    CHECK( ResponseOutputTabs::instance().filePath( step.process.outputTab, session.filePath() )
           == path );
}

TEST_CASE( "Each source capture file gets its own output tab file, and a new capture file a new "
           "one (#259c review)",
           "[actionruntime][responses][process]" )
{
    QTemporaryDir boardA;
    QTemporaryDir boardB;
    REQUIRE( boardA.isValid() );
    REQUIRE( boardB.isValid() );
    // No folder of its own: each file goes beside its source's capture file.
    ScopedOutputTabs tabs( QString{} );
    auto& outputTabs = ResponseOutputTabs::instance();
    QSignalSpy created( &outputTabs, &ResponseOutputTabs::tabFileCreated );
    const auto captureA = boardA.filePath( QStringLiteral( "COM5_2026-12-07_09-00-00.log" ) );
    const auto captureB = boardB.filePath( QStringLiteral( "COM3_2026-12-07_09-00-00.log" ) );
    const auto name = QStringLiteral( "Process output" );

    // Two boards write the same tab name (any case): a file each, each beside its own capture,
    // each announced for its own source, each with only its own lines.
    outputTabs.append( name, { QStringLiteral( "from A" ) }, captureA );
    outputTabs.append( QStringLiteral( "process OUTPUT" ), { QStringLiteral( "from B" ) },
                       captureB );
    outputTabs.append( name, { QStringLiteral( "more A" ) }, captureA );
    outputTabs.flush();
    REQUIRE( created.size() == 2 );
    QMap<QString, QString> fileOf;
    for ( const auto& announced : std::as_const( created ) ) {
        fileOf.insert( announced.at( 1 ).toString(), announced.at( 0 ).toString() );
    }
    REQUIRE( fileOf.size() == 2 );
    const auto fileA = fileOf.value( captureA );
    const auto fileB = fileOf.value( captureB );
    REQUIRE_FALSE( fileA.isEmpty() );
    REQUIRE_FALSE( fileB.isEmpty() );
    CHECK( QFileInfo( fileA ).absoluteDir() == QDir( boardA.path() ) );
    CHECK( QFileInfo( fileB ).absoluteDir() == QDir( boardB.path() ) );
    CHECK( outputTabLines( fileA ) == QStringList{ "from A", "more A" } );
    CHECK( outputTabLines( fileB ) == QStringList{ "from B" } );
    CHECK( outputTabs.filePath( name, captureA ) == fileA );
    CHECK( outputTabs.filePath( name.toUpper(), captureB ) == fileB );

    // A reconnect starts a new capture file: a new tab file beside it, announced for it; the old
    // one gets nothing more.
    const auto reconnected = boardA.filePath( QStringLiteral( "COM5_2026-12-07_09-05-00.log" ) );
    outputTabs.append( name, { QStringLiteral( "after reconnect" ) }, reconnected );
    outputTabs.flush();
    REQUIRE( created.size() == 3 );
    const auto fileA2 = created.at( 2 ).at( 0 ).toString();
    CHECK( created.at( 2 ).at( 1 ).toString() == reconnected );
    CHECK( fileA2 != fileA );
    CHECK( QFileInfo( fileA2 ).absoluteDir() == QDir( boardA.path() ) );
    CHECK( outputTabLines( fileA2 ) == QStringList{ "after reconnect" } );
    CHECK( outputTabLines( fileA ) == QStringList{ "from A", "more A" } );

    // A file that was deleted is made again, and announced again.
    REQUIRE( QFile::remove( fileB ) );
    outputTabs.append( name, { QStringLiteral( "B again" ) }, captureB );
    outputTabs.flush();
    REQUIRE( created.size() == 4 );
    CHECK( created.at( 3 ).at( 1 ).toString() == captureB );
    CHECK( outputTabLines( created.at( 3 ).at( 0 ).toString() ) == QStringList{ "B again" } );
}

TEST_CASE( "At most MaxTabs output tab files are followed at once (#259c review)",
           "[actionruntime][responses][process]" )
{
    QTemporaryDir folder;
    REQUIRE( folder.isValid() );
    ScopedOutputTabs tabs( folder.path() );
    auto& outputTabs = ResponseOutputTabs::instance();
    QSignalSpy created( &outputTabs, &ResponseOutputTabs::tabFileCreated );
    const auto total = ResponseOutputTabs::MaxTabs + 10;
    const auto source = [ &folder ]( qsizetype index ) {
        return folder.filePath( QStringLiteral( "capture%1.log" ).arg( index ) );
    };
    const auto name = QStringLiteral( "Bounded" );

    // One source after another: the ones written to longest ago are forgotten.
    for ( qsizetype index = 0; index < total; ++index ) {
        outputTabs.append( name, { QStringLiteral( "line" ) }, source( index ) );
        outputTabs.flush();
        CHECK( outputTabs.tabCount() <= ResponseOutputTabs::MaxTabs );
    }
    CHECK( created.size() == total );
    CHECK( outputTabs.tabCount() == ResponseOutputTabs::MaxTabs );
    CHECK( outputTabs.filePath( name, source( 0 ) ).isEmpty() );
    CHECK( outputTabs.filePath( name, source( 9 ) ).isEmpty() );
    CHECK_FALSE( outputTabs.filePath( name, source( 10 ) ).isEmpty() );
    CHECK_FALSE( outputTabs.filePath( name, source( total - 1 ) ).isEmpty() );
    // A forgotten one written again gets a new file.
    outputTabs.append( name, { QStringLiteral( "again" ) }, source( 0 ) );
    outputTabs.flush();
    CHECK( created.size() == total + 1 );
    CHECK( outputTabs.tabCount() == ResponseOutputTabs::MaxTabs );

    // Many at once: every queued line is written first, then the oldest are forgotten; the ones
    // forgotten in the same flush are never announced (#259c Codex round 3).
    outputTabs.reset();
    const auto before = created.size();
    for ( qsizetype index = 0; index < total; ++index ) {
        outputTabs.append( name, { QStringLiteral( "burst" ) }, source( 1000 + index ) );
    }
    outputTabs.flush();
    CHECK( created.size() == before + ResponseOutputTabs::MaxTabs );
    CHECK( outputTabs.tabCount() == ResponseOutputTabs::MaxTabs );
}

TEST_CASE( "A forgotten or deleted output tab file is retired, and the views opened of them stay "
           "within MaxTabs (#259c review round 3)",
           "[actionruntime][responses][process]" )
{
    QTemporaryDir folder;
    REQUIRE( folder.isValid() );
    ScopedOutputTabs tabs( folder.path() );
    auto& outputTabs = ResponseOutputTabs::instance();
    const auto total = ResponseOutputTabs::MaxTabs + 10;
    const auto source = [ &folder ]( qsizetype index ) {
        return folder.filePath( QStringLiteral( "capture%1.log" ).arg( index ) );
    };
    const auto name = QStringLiteral( "Retired" );

    // What the main window does with the signals: it opens a view of each new file, and asks
    // what to do with the view of each retired one (none is shown here).
    ResponseOutputViews views;
    QStringList createdFiles;
    QStringList retiredFiles;
    QVector<ResponseOutputViews::Retire> decisions;
    qsizetype mostViews = 0;
    QObject context;
    QObject::connect( &outputTabs, &ResponseOutputTabs::tabFileCreated, &context,
                      [ & ]( const QString& path, const QString& ) {
                          createdFiles.append( path );
                          const auto overflow = views.opened( path );
                          for ( const auto& oldest : overflow ) {
                              decisions.append( views.retire( oldest, false ) );
                          }
                          mostViews = std::max( mostViews, views.count() );
                      } );
    QObject::connect( &outputTabs, &ResponseOutputTabs::tabFileRetired, &context,
                      [ & ]( const QString& path ) {
                          retiredFiles.append( path );
                          decisions.append( views.retire( path, false ) );
                      } );

    // One source after another: each tab forgotten past MaxTabs retires its file, and its view
    // closes, so the views stay within the bound as the files do.
    for ( qsizetype index = 0; index < total; ++index ) {
        outputTabs.append( name, { QStringLiteral( "line" ) }, source( index ) );
        outputTabs.flush();
    }
    REQUIRE( createdFiles.size() == total );
    CHECK( retiredFiles == createdFiles.mid( 0, 10 ) );
    CHECK( decisions.size() == 10 );
    CHECK( decisions.count( ResponseOutputViews::Retire::Close ) == 10 );
    CHECK( views.count() == ResponseOutputTabs::MaxTabs );
    // Each forgotten tab is retired when the new one is queued, before the new file opens.
    CHECK( mostViews == ResponseOutputViews::MaxViews );
    CHECK_FALSE( views.contains( createdFiles.front() ) );
    CHECK( views.contains( createdFiles.back() ) );
    // A forgotten one written again gets a new file and a new view, and the oldest goes.
    outputTabs.append( name, { QStringLiteral( "again" ) }, source( 0 ) );
    outputTabs.flush();
    REQUIRE( createdFiles.size() == total + 1 );
    CHECK( createdFiles.back() != createdFiles.front() );
    CHECK( retiredFiles.size() == 11 );
    CHECK( views.count() == ResponseOutputTabs::MaxTabs );

    // A deleted file is retired before its new file is announced (which, made in the same
    // second, may have the same name: its view then closes and opens again).
    const auto deleted = outputTabs.filePath( name, source( total - 1 ) );
    REQUIRE( QFile::remove( deleted ) );
    const auto createdBefore = createdFiles.size();
    const auto decisionsBefore = decisions.size();
    outputTabs.append( name, { QStringLiteral( "made again" ) }, source( total - 1 ) );
    outputTabs.flush();
    CHECK( retiredFiles.back() == deleted );
    REQUIRE( decisions.size() == decisionsBefore + 1 );
    CHECK( decisions.back() == ResponseOutputViews::Retire::Close );
    REQUIRE( createdFiles.size() == createdBefore + 1 );
    CHECK( views.contains( createdFiles.back() ) );
    CHECK( views.count() == ResponseOutputTabs::MaxTabs );

    // reset() is for tests: it retires nothing.
    const auto retiredBefore = retiredFiles.size();
    outputTabs.reset();
    CHECK( retiredFiles.size() == retiredBefore );
}

TEST_CASE( "More than MaxTabs new output tabs in one flush: the ones forgotten in it are never "
           "announced, and the rest open oldest first (#259c Codex round 3)",
           "[actionruntime][responses][process]" )
{
    QTemporaryDir folder;
    REQUIRE( folder.isValid() );
    ScopedOutputTabs tabs( folder.path() );
    auto& outputTabs = ResponseOutputTabs::instance();
    const qsizetype extra = 5;
    const auto total = ResponseOutputTabs::MaxTabs + extra;
    const auto source = [ &folder ]( qsizetype index ) {
        return folder.filePath( QStringLiteral( "burst%1.log" ).arg( index ) );
    };
    const auto name = QStringLiteral( "Burst" );

    ResponseOutputViews views;
    QStringList createdFiles;
    QStringList retiredFiles;
    qsizetype closed = 0;
    QObject context;
    QObject::connect( &outputTabs, &ResponseOutputTabs::tabFileCreated, &context,
                      [ & ]( const QString& path, const QString& ) {
                          createdFiles.append( path );
                          for ( const auto& oldest : views.opened( path ) ) {
                              if ( views.retire( oldest, false )
                                   == ResponseOutputViews::Retire::Close ) {
                                  ++closed;
                              }
                          }
                      } );
    QObject::connect( &outputTabs, &ResponseOutputTabs::tabFileRetired, &context,
                      [ & ]( const QString& path ) { retiredFiles.append( path ); } );

    // All queued before one flush (a burst of responses within 100 ms).
    for ( qsizetype index = 0; index < total; ++index ) {
        outputTabs.append( name, { QStringLiteral( "line" ) }, source( index ) );
    }
    outputTabs.flush();

    // The first `extra` were written to longest ago: forgotten in the same flush, so neither
    // opened nor retired, and their tabs are gone.
    CHECK( retiredFiles.isEmpty() );
    CHECK( outputTabs.tabCount() == ResponseOutputTabs::MaxTabs );
    for ( qsizetype index = 0; index < extra; ++index ) {
        CHECK( outputTabs.filePath( name, source( index ) ).isEmpty() );
    }
    // The rest open in the order they were written, so the view bound closes none of them.
    QStringList expected;
    for ( qsizetype index = extra; index < total; ++index ) {
        expected.append( outputTabs.filePath( name, source( index ) ) );
    }
    CHECK( createdFiles == expected );
    CHECK( closed == 0 );
    CHECK( views.count() == ResponseOutputViews::MaxViews );
    for ( const auto& path : std::as_const( expected ) ) {
        CHECK( views.contains( path ) );
    }
}

TEST_CASE( "ResponseOutputViews closes the views CILogg opened, stops following a shown one and "
           "keeps the others (#259c review round 3)",
           "[actionruntime][responses][process]" )
{
    using Retire = ResponseOutputViews::Retire;
    ResponseOutputViews views;
    const auto file = []( qsizetype index ) {
        return QDir( QDir::tempPath() ).absoluteFilePath( QStringLiteral( "view%1.log" ).arg( index ) );
    };

    // Up to MaxViews nothing is retired; one more retires the one opened longest ago.
    for ( qsizetype index = 0; index < ResponseOutputViews::MaxViews; ++index ) {
        CHECK( views.opened( file( index ) ).isEmpty() );
    }
    CHECK( views.count() == ResponseOutputViews::MaxViews );
    // Opened again: the newest, not a second entry.
    CHECK( views.opened( file( 0 ) ).isEmpty() );
    CHECK( views.count() == ResponseOutputViews::MaxViews );
    const auto overflow = views.opened( file( ResponseOutputViews::MaxViews ) );
    REQUIRE( overflow.size() == 1 );
    CHECK( overflow.front() == file( 1 ) );
    CHECK( views.retire( overflow.front(), false ) == Retire::Close );
    CHECK( views.count() == ResponseOutputViews::MaxViews );

    // A shown view stays open and stops following; either way it is not tracked any more.
    CHECK( views.retire( file( 2 ), true ) == Retire::StopFollowing );
    CHECK_FALSE( views.contains( file( 2 ) ) );
    CHECK( views.retire( file( 2 ), false ) == Retire::Keep );
    // One the user closed, or one CILogg did not open, is left as it is.
    views.closed( file( 3 ) );
    CHECK( views.retire( file( 3 ), false ) == Retire::Keep );
    CHECK( views.retire( file( 9999 ), false ) == Retire::Keep );
    // The same file however its path is spelled.
    CHECK( views.retire( QDir::tempPath() + QStringLiteral( "/./view4.log" ), false )
           == Retire::Close );
    CHECK( views.count() == ResponseOutputViews::MaxViews - 3 );
}

TEST_CASE( "An output tab write that fails is not announced, is logged once and keeps its lines, "
           "up to a cap (#259c review round 3)",
           "[actionruntime][responses][process]" )
{
    QTemporaryDir folder;
    REQUIRE( folder.isValid() );
    ScopedOutputTabs tabs( folder.path() );
    auto& outputTabs = ResponseOutputTabs::instance();
    QSignalSpy created( &outputTabs, &ResponseOutputTabs::tabFileCreated );
    QSignalSpy updated( &outputTabs, &ResponseOutputTabs::tabFileUpdated );
    QSignalSpy retired( &outputTabs, &ResponseOutputTabs::tabFileRetired );
    ResponsesLog::instance().clear();
    const auto name = QStringLiteral( "Failing 259c" );
    const auto source = folder.filePath( QStringLiteral( "COM9_capture.log" ) );
    // Not a constant: the lambda below captures it (a constant would not need capturing).
    int responseId = 7680;
    const auto responseName = QStringLiteral( "Writer" );
    const auto entriesContaining = [ responseId ]( const QString& text ) {
        qsizetype count = 0;
        for ( const auto& entry : ResponsesLog::instance().entries() ) {
            if ( entry.responseId == responseId && entry.text.contains( text ) ) {
                ++count;
            }
        }
        return count;
    };

    outputTabs.append( name, { QStringLiteral( "one" ) }, source, responseId, responseName );
    outputTabs.flush();
    REQUIRE( created.size() == 1 );
    const auto path = created.front().at( 0 ).toString();
    REQUIRE( updated.size() == 1 );

    // A folder where the file was: every platform refuses to open it as a file.
    REQUIRE( QFile::remove( path ) );
    REQUIRE( QDir().mkdir( path ) );
    outputTabs.append( name, { QStringLiteral( "two" ) }, source, responseId, responseName );
    outputTabs.flush();
    outputTabs.append( name, { QStringLiteral( "three" ) }, source, responseId, responseName );
    outputTabs.flush();
    // Not announced as written, and logged once (not on every retry), naming the tab and file.
    CHECK( created.size() == 1 );
    CHECK( updated.size() == 1 );
    CHECK( retired.isEmpty() );
    CHECK( entriesContaining( QStringLiteral( "cannot be written" ) ) == 1 );
    CHECK( entriesContaining( name ) == 1 );
    CHECK( entriesContaining( QDir::toNativeSeparators( path ) ) == 1 );
    CHECK( outputTabs.filePath( name, source ) == path );

    // Once it can be written (here: a new file, the old one being gone), the kept lines are.
    REQUIRE( QDir().rmdir( path ) );
    outputTabs.flush();
    REQUIRE( retired.size() == 1 );
    CHECK( retired.front().at( 0 ).toString() == path );
    REQUIRE( created.size() == 2 );
    const auto newPath = created.at( 1 ).at( 0 ).toString();
    CHECK( outputTabLines( newPath ) == QStringList{ "two", "three" } );
    CHECK( entriesContaining( QStringLiteral( "is written again" ) ) == 1 );

    // Past MaxPendingLines while it fails, the oldest lines are dropped, and counted in the file.
    REQUIRE( QFile::remove( newPath ) );
    REQUIRE( QDir().mkdir( newPath ) );
    outputTabs.append( name, { QStringLiteral( "dropped" ) }, source, responseId, responseName );
    outputTabs.flush();
    CHECK( created.size() == 2 );
    QStringList many;
    for ( qsizetype index = 0; index < ResponseOutputTabs::MaxPendingLines; ++index ) {
        many.append( QStringLiteral( "kept %1" ).arg( index ) );
    }
    outputTabs.append( name, many, source, responseId, responseName );
    outputTabs.flush();
    CHECK( entriesContaining( QStringLiteral( "cannot be written" ) ) == 2 );
    REQUIRE( QDir().rmdir( newPath ) );
    outputTabs.flush();
    REQUIRE( created.size() == 3 );
    const auto lines = outputTabLines( created.at( 2 ).at( 0 ).toString() );
    REQUIRE( lines.size() == ResponseOutputTabs::MaxPendingLines + 1 );
    CHECK( lines.front() == QStringLiteral( "--- 1 line(s) lost: this file could not be written ---" ) );
    CHECK( lines.at( 1 ) == QStringLiteral( "kept 0" ) );
    CHECK( lines.back()
           == QStringLiteral( "kept %1" ).arg( ResponseOutputTabs::MaxPendingLines - 1 ) );
}

TEST_CASE( "A run that goes stale while its waiting program runs routes and sends nothing more "
           "(#259c review)",
           "[serial][session][actions][actionruntime][responses][process]" )
{
    using cilogg::diagnostics::ActivityJournal;
    ScopedActionsState restore;
    ActionsManager::instance().setAutoResponsesEnabled( true );
    QTemporaryDir folder;
    REQUIRE( folder.isValid() );
    ScopedOutputTabs tabs( folder.path() );
    auto step = fixtureStep( { "--sleep", "1000", "--print", "late" } );
    step.process.capture = true;
    step.process.outputTab = QStringLiteral( "Stale 259c" );
    step.process.outputMarker = true;
    auto response = testResponse( 7650 );
    response.name = QStringLiteral( "Stale" );
    // The next step would be resolved with ${output} and ${exit_code} once the program ends.
    response.response.steps
        = { step, inlineResponseStep( QStringLiteral( "AFTER ${output} ${exit_code}" ), 0 ) };
    ScopedProcessApproval approval( response );
    StreamSession session( settingsFor( QStringLiteral( "TEST_OUTPUT_STALE" ) ) );
    StreamSessionTestAccess::openConnection( session );
    ScopedTransportSink sink( session );
    ScopedAppendSink markers( session );
    ResponsesLog::instance().clear();
    ActivityJournal::clear();
    QString error;
    REQUIRE( executeResponseDefinition( &session, response, {}, &error ) );
    // While the program sleeps (started now, or soon on Linux and macOS), automatic responses
    // are turned off: the run is stale.
    ActionsManager::instance().setAutoResponsesEnabled( false );
    REQUIRE( QTest::qWaitFor( [] { return processEnds() == 1; }, 15000 ) );
    REQUIRE( waitForPrograms( session ) );
    REQUIRE( waitForActionTimers() );

    // Nothing is sent, no marker, no kept line, no footer in the tab (only its header, written
    // when the program started, before the run went stale).
    CHECK( sink.written.isEmpty() );
    CHECK( markers.appended.isEmpty() );
    CHECK( responsesLogTexts( response.id, true ).isEmpty() );
    ResponseOutputTabs::instance().flush();
    const auto path
        = ResponseOutputTabs::instance().filePath( step.process.outputTab, session.filePath() );
    REQUIRE_FALSE( path.isEmpty() );
    const auto lines = outputTabLines( path );
    REQUIRE( lines.size() == 1 );
    CHECK( lines.front().contains( QStringLiteral( "started" ) ) );
    const auto events = responsesLogTexts( response.id, false ).join( QLatin1Char( '\n' ) );
    CAPTURE( events );
    CHECK( events.contains( QStringLiteral( "stopped before step 2" ) ) );
    CHECK_FALSE( events.contains( QStringLiteral( "run done" ) ) );
}

TEST_CASE( "A waiting step that is not found or refused gives the next steps ${exit_code} -1 and "
           "an empty ${output} (#259c review)",
           "[serial][session][actions][actionruntime][responses][process]" )
{
    using cilogg::diagnostics::ActivityJournal;
    ScopedActionsState restore;
    ActionsManager::instance().setAutoResponsesEnabled( true );
    const auto after = inlineResponseStep( QStringLiteral( "RC=${exit_code};OUT=[${output}]" ), 0 );
    StreamSession session( settingsFor( QStringLiteral( "TEST_OUTPUT_FAILED_STEP" ) ) );
    StreamSessionTestAccess::openConnection( session );
    ScopedTransportSink sink( session );

    // A program that is not found ("stop on failure" off): the next step still runs.
    auto missing = fixtureStep( { "--print", "never" } );
    missing.process.program = QStringLiteral( "missing-program-259c-review" );
    missing.process.capture = true;
    missing.process.stopOnFailure = false;
    auto response = testResponse( 7660 );
    response.response.steps = { missing, after };
    ScopedProcessApproval approval( response );
    ActivityJournal::clear();
    QString error;
    REQUIRE( executeResponseDefinition( &session, response, {}, &error ) );
    REQUIRE( QTest::qWaitFor( [ &sink ] { return !sink.written.isEmpty(); }, 15000 ) );
    CHECK( sink.written.front() == QByteArrayLiteral( "RC=-1;OUT=[]" ) );
    CHECK( responseEntries( QStringLiteral( "process_started" ) ).isEmpty() );

#ifdef Q_OS_WIN
    // A step refused when it is reached: a link to cmd.exe with a placeholder argument.
    QTemporaryDir folder;
    REQUIRE( folder.isValid() );
    const auto system = QStandardPaths::findExecutable( QStringLiteral( "cmd.exe" ) );
    REQUIRE_FALSE( system.isEmpty() );
    const auto shellLink = folder.filePath( QStringLiteral( "shell259c.exe" ) );
    std::error_code failure;
    std::filesystem::create_symlink( system.toStdWString(), shellLink.toStdWString(), failure );
    if ( failure ) {
        WARN( "symbolic links cannot be created here (no Developer Mode or privilege), the "
              "refused case is skipped: "
              << failure.message() );
        return;
    }
    ResponseActionStep refused;
    refused.kind = ResponseStepKind::Process;
    refused.process.program = shellLink;
    refused.process.arguments = { QStringLiteral( "/c" ), QStringLiteral( "${line}" ) };
    refused.process.wait = true;
    refused.process.capture = true;
    refused.process.stopOnFailure = false;
    auto second = testResponse( 7661 );
    second.response.steps = { refused, after };
    ScopedProcessApproval secondApproval( second );
    sink.written.clear();
    ActivityJournal::clear();
    REQUIRE( executeResponseDefinition( &session, second, {}, &error,
                                        QStringLiteral( "a line" ) ) );
    REQUIRE( QTest::qWaitFor( [ &sink ] { return !sink.written.isEmpty(); }, 15000 ) );
    CHECK( sink.written.front() == QByteArrayLiteral( "RC=-1;OUT=[]" ) );
    const auto failed = responseEntries( QStringLiteral( "process_failed" ) );
    REQUIRE( failed.size() == 1 );
    CHECK( failed.front().data.value( "refused" ).toBool() );
    CHECK( session.findChildren<QProcess*>().isEmpty() );
#endif
}

TEST_CASE( "A named capture called output keeps its value over the waiting step's ${output} "
           "(#259c review)",
           "[serial][session][actions][actionruntime][responses][process]" )
{
    using cilogg::diagnostics::ActivityJournal;
    ScopedActionsState restore;
    ActionsManager::instance().setAutoResponsesEnabled( true );
    auto first = fixtureStep( { "--print", "real" } );
    first.process.capture = true;
    auto response = testResponse( 7665 );
    response.response.steps
        = { first, inlineResponseStep( QStringLiteral( "OUT=${output};RC=${exit_code}" ), 0 ) };
    ScopedProcessApproval approval( response );
    StreamSession session( settingsFor( QStringLiteral( "TEST_OUTPUT_NAMED" ) ) );
    StreamSessionTestAccess::openConnection( session );
    ScopedTransportSink sink( session );
    ActivityJournal::clear();
    QString error;
    const QMap<QString, QString> captures{ { QStringLiteral( "output" ),
                                             QStringLiteral( "NAMED" ) } };
    REQUIRE( executeResponseDefinition( &session, response, captures, &error ) );
    REQUIRE( QTest::qWaitFor( [ &sink ] { return !sink.written.isEmpty(); }, 15000 ) );
    // The capture wins; ${exit_code}, which no capture names, is the program's.
    CHECK( sink.written.front() == QByteArrayLiteral( "OUT=NAMED;RC=0" ) );
    REQUIRE( waitForPrograms( session ) );
}

TEST_CASE( "A saved action step's expression binding is evaluated with the real ${output} when "
           "it runs (#259c review)",
           "[serial][session][actions][actionruntime][responses][process]" )
{
    using cilogg::diagnostics::ActivityJournal;
    ScopedActionsState restore;
    auto& manager = ActionsManager::instance();
    manager.setAutoResponsesEnabled( true );
    auto action = testAction( 7670 );
    action.sequence.value = QStringLiteral( "N ${n}" );
    REQUIRE( manager.importFromDefinitions( { action }, {} ).ok );
    const auto expression = []( const QString& text ) {
        return QVariant( QVariantMap{ { QStringLiteral( "source" ), QStringLiteral( "expression" ) },
                                      { QStringLiteral( "value" ), text } } );
    };
    StreamSession session( settingsFor( QStringLiteral( "TEST_OUTPUT_EXPRESSION" ) ) );
    StreamSessionTestAccess::openConnection( session );
    ScopedTransportSink sink( session );
    auto first = fixtureStep( { "--print", "41" } );
    first.process.capture = true;

    // "41" parsed as a number: with the fire-time stand-in (an empty ${output}) it would not
    // parse, but it is evaluated only when the step runs, with the program's output.
    ResponseActionStep send{ action.id, 0 };
    send.parameters
        = { { QStringLiteral( "n" ), expression( QStringLiteral( "int(${output}) + 1" ) ) } };
    auto response = testResponse( 7671 );
    response.response.steps = { first, send };
    ScopedProcessApproval approval( response );
    ActivityJournal::clear();
    QString error;
    REQUIRE( executeResponseDefinition( &session, response, {}, &error ) );
    INFO( error.toStdString() );
    REQUIRE( QTest::qWaitFor( [ &sink ] { return !sink.written.isEmpty(); }, 15000 ) );
    CHECK( sink.written.front() == QByteArrayLiteral( "N 42" ) );
    REQUIRE( waitForPrograms( session ) );

    // A reference without a value still refuses the whole response when it fires.
    send.parameters
        = { { QStringLiteral( "n" ), expression( QStringLiteral( "int(${nope259c})" ) ) } };
    auto unknown = testResponse( 7672 );
    unknown.response.steps = { first, send };
    ScopedProcessApproval unknownApproval( unknown );
    ActivityJournal::clear();
    CHECK_FALSE( executeResponseDefinition( &session, unknown, {}, &error ) );
    CHECK( error.contains( QStringLiteral( "nope259c" ) ) );
    CHECK( responseEntries( QStringLiteral( "process_started" ) ).isEmpty() );

    // #259c review round 2: an expression that does not use ${output} or ${exit_code} is
    // evaluated when the response fires, as before process steps: a capture that does not parse
    // refuses the whole response, before the waiting program starts, and nothing is sent.
    sink.written.clear();
    send.parameters = { { QStringLiteral( "n" ), expression( QStringLiteral( "int(${1})" ) ) } };
    auto unparsable = testResponse( 7673 );
    unparsable.response.steps = { first, send };
    ScopedProcessApproval unparsableApproval( unparsable );
    ActivityJournal::clear();
    error.clear();
    const QMap<QString, QString> notNumeric{ { QStringLiteral( "1" ), QStringLiteral( "abc" ) } };
    CHECK_FALSE( executeResponseDefinition( &session, unparsable, notNumeric, &error ) );
    CHECK( error.contains( QStringLiteral( "expression failed" ) ) );
    CHECK( responseEntries( QStringLiteral( "process_started" ) ).isEmpty() );
    QTest::qWait( 200 );
    CHECK( sink.written.isEmpty() );
}

TEST_CASE( "An expression that uses a named capture called output is evaluated when the response "
           "fires (#259c review round 3)",
           "[serial][session][actions][actionruntime][responses][process]" )
{
    using cilogg::diagnostics::ActivityJournal;
    ScopedActionsState restore;
    auto& manager = ActionsManager::instance();
    manager.setAutoResponsesEnabled( true );
    auto action = testAction( 7674 );
    action.sequence.value = QStringLiteral( "N ${n}" );
    REQUIRE( manager.importFromDefinitions( { action }, {} ).ok );
    const auto expression = []( const QString& text ) {
        return QVariant( QVariantMap{ { QStringLiteral( "source" ), QStringLiteral( "expression" ) },
                                      { QStringLiteral( "value" ), text } } );
    };
    StreamSession session( settingsFor( QStringLiteral( "TEST_OUTPUT_CAPTURE_EXPR" ) ) );
    StreamSessionTestAccess::openConnection( session );
    ScopedTransportSink sink( session );
    // The program prints 7: a send of 8 would mean the program's output was used.
    auto waiting = fixtureStep( { "--print", "7" } );
    waiting.process.capture = true;
    ResponseActionStep send{ action.id, 0 };
    send.parameters
        = { { QStringLiteral( "n" ), expression( QStringLiteral( "int(${output}) + 1" ) ) } };

    // The capture's value is known when the response fires: one that does not parse refuses the
    // whole response there, before the earlier send and the program, and nothing is sent.
    auto refused = testResponse( 7675 );
    refused.response.steps
        = { inlineResponseStep( QStringLiteral( "BEFORE" ), 0 ), waiting, send };
    ScopedProcessApproval refusedApproval( refused );
    ActivityJournal::clear();
    QString error;
    const QMap<QString, QString> notNumeric{ { QStringLiteral( "output" ),
                                               QStringLiteral( "abc" ) } };
    CHECK_FALSE( executeResponseDefinition( &session, refused, notNumeric, &error ) );
    CHECK( error.contains( QStringLiteral( "expression failed" ) ) );
    CHECK( responseEntries( QStringLiteral( "process_started" ) ).isEmpty() );
    QTest::qWait( 200 );
    CHECK( sink.written.isEmpty() );
    CHECK( session.findChildren<QProcess*>().isEmpty() );

    // One that parses is the value the step sends with, not the program's output.
    auto numeric = testResponse( 7676 );
    numeric.response.steps = { waiting, send };
    ScopedProcessApproval numericApproval( numeric );
    ActivityJournal::clear();
    error.clear();
    const QMap<QString, QString> fortyOne{ { QStringLiteral( "output" ),
                                             QStringLiteral( "41" ) } };
    REQUIRE( executeResponseDefinition( &session, numeric, fortyOne, &error ) );
    INFO( error.toStdString() );
    REQUIRE( QTest::qWaitFor( [ &sink ] { return !sink.written.isEmpty(); }, 15000 ) );
    CHECK( sink.written.front() == QByteArrayLiteral( "N 42" ) );
    REQUIRE( waitForPrograms( session ) );
}

TEST_CASE( "${output} holds the kept lines, and only the last of them past its cap (#259c)",
           "[actionruntime][responses][process]" )
{
    // A program gets ${output} as an argument: the cap leaves most of the 32767 characters a
    // Windows command line may hold to the program and its other arguments.
    STATIC_REQUIRE( MaxProcessOutputPlaceholderChars == 8192 );
    STATIC_REQUIRE( MaxProcessOutputPlaceholderChars < 32767 / 2 );
    CHECK( responseProcessOutputText( {} ).isEmpty() );
    CHECK( responseProcessOutputText( { QStringLiteral( "a" ), QStringLiteral( "b" ) } )
           == QStringLiteral( "a\nb" ) );
    // Whole lines of 99 characters: the last ones that fit, from a line's start.
    QStringList many;
    for ( int line = 0; line < 1000; ++line ) {
        many.append( QString( 99, QLatin1Char( 'x' ) ) );
    }
    const auto capped = responseProcessOutputText( many );
    CHECK( capped.size() <= MaxProcessOutputPlaceholderChars );
    CHECK( capped.size() > MaxProcessOutputPlaceholderChars - 100 );
    const auto cappedLines = capped.split( QLatin1Char( '\n' ) );
    CHECK( std::all_of( cappedLines.cbegin(), cappedLines.cend(),
                        []( const QString& line ) { return line.size() == 99; } ) );
    // A line longer than the cap: its last characters.
    const QString huge( MaxProcessOutputPlaceholderChars + 10, QLatin1Char( 'y' ) );
    CHECK( responseProcessOutputText( { QStringLiteral( "a" ), huge } )
           == huge.right( MaxProcessOutputPlaceholderChars ) );
    // A tail that starts with a whole line keeps it.
    const QString exact( MaxProcessOutputPlaceholderChars, QLatin1Char( 'z' ) );
    CHECK( responseProcessOutputText( { QStringLiteral( "a" ), exact } ) == exact );
}

TEST_CASE( "The Responses log keeps its last entries and cuts long ones (#259c)",
           "[actionruntime][responses]" )
{
    auto& log = ResponsesLog::instance();
    log.clear();
    int added = 0;
    const auto connection = QObject::connect( &log, &ResponsesLog::entryAdded,
                                              [ &added ]( const ResponsesLogEntry& ) { ++added; } );
    const auto total = ResponsesLog::MaxEntries + 10;
    for ( qsizetype index = 0; index < total; ++index ) {
        log.append( 1, QStringLiteral( "r" ), QString::number( index ) );
    }
    QObject::disconnect( connection );
    CHECK( added == total );
    const auto entries = log.entries();
    REQUIRE( entries.size() == ResponsesLog::MaxEntries );
    CHECK( entries.front().text == QStringLiteral( "10" ) );
    CHECK( entries.back().text == QString::number( total - 1 ) );
    CHECK( log.droppedEntries() == 10 );

    // One line, cut and marked.
    log.append( 2, QStringLiteral( "long" ),
                QString( ResponsesLog::MaxEntryChars + 5, QLatin1Char( 'z' ) )
                    + QStringLiteral( "\nnext" ),
                true );
    const auto last = log.entries().back();
    CHECK( last.output );
    CHECK( last.text.startsWith( QString( ResponsesLog::MaxEntryChars, QLatin1Char( 'z' ) ) ) );
    CHECK( last.text.contains( QStringLiteral( "characters" ) ) );
    CHECK_FALSE( last.text.contains( QLatin1Char( '\n' ) ) );
    CHECK( ResponsesLog::format( last ).contains( QStringLiteral( "[2 \"long\"] | zzz" ) ) );

    QSignalSpy cleared( &log, &ResponsesLog::cleared );
    log.clear();
    CHECK( cleared.size() == 1 );
    CHECK( log.entries().isEmpty() );
    CHECK( log.droppedEntries() == 0 );
}

TEST_CASE( "An output tab's file is named after the tab, without characters a file name may not "
           "hold (#259c)",
           "[actionruntime][responses][process]" )
{
    const QDateTime time( QDate( 2026, 12, 7 ), QTime( 9, 8, 7 ) );
    CHECK( ResponseOutputTabs::fileNameFor( QStringLiteral( "Process output" ), time )
           == QStringLiteral( "Process output_2026-12-07_09-08-07.log" ) );
    CHECK( ResponseOutputTabs::fileNameFor( QStringLiteral( " a/b:c*? " ), time )
           == QStringLiteral( "a_b_c___2026-12-07_09-08-07.log" ) );
    CHECK( ResponseOutputTabs::fileNameFor( QStringLiteral( "..\\up|<x>\"" ), time )
           == QStringLiteral( ".._up__x___2026-12-07_09-08-07.log" ) );
}

TEST_CASE( "An output tab's file name stays within 255 UTF-8 bytes for any valid tab name "
           "(#259c review)",
           "[actionruntime][responses][process]" )
{
    using cilogg::plugins::processstep::MaxOutputTabNameChars;
    using cilogg::plugins::processstep::validOutputTabName;
    constexpr qsizetype MaxFileNameBytes = 255;
    QTemporaryDir folder;
    REQUIRE( folder.isValid() );
    ScopedOutputTabs tabs( folder.path() );
    auto& outputTabs = ResponseOutputTabs::instance();
    const char32_t astralCodePoint = 0x1F600; // 4 bytes in UTF-8
    QString astral;
    QString cjk;
    for ( int index = 0; index < MaxOutputTabNameChars; ++index ) {
        astral.append( QChar( QChar::highSurrogate( astralCodePoint ) ) );
        astral.append( QChar( QChar::lowSurrogate( astralCodePoint ) ) );
        cjk.append( QChar( 0x4E2D ) ); // 3 bytes in UTF-8
    }
    // The same first 200 bytes as `cjk`: its file name must still be its own.
    auto cjkTwin = cjk;
    cjkTwin.back() = QLatin1Char( 'x' );
    const QStringList names{ astral, cjk, cjkTwin };
    QStringList paths;
    for ( const auto& name : names ) {
        REQUIRE( validOutputTabName( name ) );
        const auto fileName = ResponseOutputTabs::fileNameFor( name, QDateTime::currentDateTime() );
        CHECK( fileName.toUtf8().size() <= MaxFileNameBytes );
        // Cut between characters: nothing is replaced in the round trip.
        CHECK( QString::fromUtf8( fileName.toUtf8() ) == fileName );
        CHECK_FALSE( fileName.contains( QChar( QChar::ReplacementCharacter ) ) );

        // The file is made and written.
        const QStringList lines{ QStringLiteral( "line %1" ).arg( paths.size() ) };
        outputTabs.append( name, lines, QString{} );
        outputTabs.flush();
        const auto path = outputTabs.filePath( name, QString{} );
        REQUIRE_FALSE( path.isEmpty() );
        CHECK( QFileInfo( path ).fileName().toUtf8().size() <= MaxFileNameBytes );
        CHECK( outputTabLines( path ) == lines );
        paths.append( path );
    }
    CHECK( paths.at( 1 ) != paths.at( 2 ) );
    CHECK( paths.removeDuplicates() == 0 );
}
