// Copyright (C) 2026 CILogg contributors
// SPDX-License-Identifier: GPL-3.0-or-later
// UT03a: armed direct input from the session's terminal to its checked serial writer.
#include "../streamsession_testaccess.h"
#include <QCoreApplication>
#include <QElapsedTimer>
#include <catch2/catch.hpp>
#if defined( KLOGG_SHARED_SERIAL_WRITER ) && defined( KLOGG_ENABLE_TERMINAL )
#include "../serial_owner_fixture.h"
#include "actionruntime.h"
#include "actionsmanager.h"
#include "persistentinfo.h"
#include <QScopeGuard>
using namespace cilogg_test;
using terminal::Lifecycle;
using terminal::Status;
using InputState = StreamSession::TerminalInputState;
namespace {
bool waitAttached( const StreamSession& session )
{
    return QTest::qWaitFor(
        [ & ] {
            const auto state = session.terminalStatus().attachment;
            return state && state->lifecycle == Lifecycle::Attached;
        },
        5000 );
}
bool waitInput( const StreamSession& session, InputState expected )
{
    return QTest::qWaitFor( [ & ] { return session.terminalStatus().inputState == expected; },
                            5000 );
}
bool waitConsumed( const StreamSession& session, quint64 bytes )
{
    QElapsedTimer timer;
    timer.start();
    const auto done = [ & ] {
        const auto state = session.terminalStatus().attachment;
        return state && state->consumedBytes >= bytes && state->retainedBytes == 0;
    };
    while ( !done() && timer.elapsed() < 5000 )
        QCoreApplication::processEvents( QEventLoop::AllEvents, 50 );
    return done();
}
QByteArray captured( const StreamSession& session )
{
    QFile file( session.filePath() );
    return file.open( QIODevice::ReadOnly ) ? file.readAll() : QByteArray{};
}
// Confirms on the worker thread that `count` bytes left the fake port.
void drain( StreamSession& session, qint64 count )
{
    StreamSessionTestAccess::postWorker( session, [ count ]( SerialCaptureWorker& w ) {
        SerialCaptureWorkerTestAccess::drain( w, count );
    } );
}
// An open, attached and armed session on a fake port.
struct ArmedFixture : OwnerFixture {
    terminal::Epoch epoch;
    bool arm()
    {
        session->start();
        if ( !ready() || session->attachTerminal().status != Status::Ok
             || !waitAttached( *session ) )
            return false;
        epoch = session->terminalEpoch();
        return session->setTerminalInput( epoch, true, false ).status == Status::Ok
               && waitInput( *session, InputState::Armed );
    }
};
ActionDefinition pingAction( int delayMs = 0 )
{
    ActionDefinition action;
    action.id = 4242;
    action.name = QStringLiteral( "UT03a ping" );
    action.sequence.value = QStringLiteral( "PING" );
    action.parameters.delay = delayMs;
    return action;
}
} // namespace

TEST_CASE( "Armed typing reaches the port exactly once and is never captured or published",
           "[terminal][UT03a][serial]" )
{
    ArmedFixture f;
    REQUIRE( f.arm() );
    QSignalSpy transmitted( f.session.get(), &StreamSession::dataTransmitted );
    QSignalSpy sent( f.session.get(), &StreamSession::actionSent );
    REQUIRE( f.session->sendTerminalText( f.epoch, QStringLiteral( "secret-typed" ), false ).status
             == Status::Ok );
    REQUIRE( f.session->sendTerminalKey( f.epoch, terminal::Key::Enter, false, false, false, false )
                 .status
             == Status::Ok );
    REQUIRE( QTest::qWaitFor( [ & ] { return f.sent() == "secret-typed\r"; }, 5000 ) );
    QTest::qWait( 100 );
    CHECK( f.sent() == "secret-typed\r" );
    CHECK( transmitted.isEmpty() );
    CHECK( sent.isEmpty() );
    // The writer keeps no typed payload once the writes retired.
    REQUIRE( QTest::qWaitFor(
        [ & ] { return StreamSessionTestAccess::retainedWriterBytes( *f.session ) == 0; },
        5000 ) );
    f.session->closeConnection();
    REQUIRE( f.stopped() );
    const auto file = captured( *f.session );
    CHECK_FALSE( file.contains( "secret-typed" ) );
    CHECK_FALSE( file.contains( "[TX]" ) );
}

TEST_CASE( "Arming waits for in-flight automated work and then refuses automation with input_armed",
           "[terminal][UT03a][serial]" )
{
    ArmedFixture f;
    f.session->start();
    REQUIRE( f.ready() );
    REQUIRE( f.session->attachTerminal().status == Status::Ok );
    REQUIRE( waitAttached( *f.session ) );
    const auto epoch = f.session->terminalEpoch();
    f.port->autoDrain = false;
    REQUIRE( f.session->submitActionWrite( "SLOW", false, f.stamp() ).value );
    REQUIRE( QTest::qWaitFor( [ & ] { return f.sent() == "SLOW"; }, 5000 ) );
    REQUIRE( f.session->setTerminalInput( epoch, true, false ).status == Status::Ok );
    CHECK( f.session->terminalStatus().inputState == InputState::Arming );
    const auto early = f.session->sendTerminalText( epoch, QStringLiteral( "x" ), false );
    CHECK( early.reason == QStringLiteral( "not_armed" ) );
    CHECK( f.session->terminalStatus().lastInputRefusal == QStringLiteral( "not_armed" ) );
    const auto pending = f.session->submitActionWrite( "LATE", false, f.stamp() );
    CHECK_FALSE( pending.value );
    CHECK( pending.error.code == QStringLiteral( "input_armed" ) );
    drain( *f.session, 4 );
    REQUIRE( waitInput( *f.session, InputState::Armed ) );
    const auto armed = f.session->submitActionWrite( "LATE", false, f.stamp() );
    CHECK( armed.error.code == QStringLiteral( "input_armed" ) );
    f.session->sendBytes( "LEGACY" );
    QTest::qWait( 100 );
    CHECK( f.sent() == "SLOW" );
    // Disarmed, automation works again.
    f.port->autoDrain = true;
    REQUIRE( f.session->setTerminalInput( epoch, false, false ).status == Status::Ok );
    REQUIRE( waitInput( *f.session, InputState::Disarmed ) );
    REQUIRE( f.session->submitActionWrite( "AFTER", false, f.stamp() ).value );
    REQUIRE( QTest::qWaitFor( [ & ] { return f.sent() == "SLOWAFTER"; }, 5000 ) );
    f.session->closeConnection();
    REQUIRE( f.stopped() );
}

TEST_CASE( "Queued automated writes cancelled by arming are reported",
           "[terminal][UT03a][serial]" )
{
    ArmedFixture f;
    f.session->start();
    REQUIRE( f.ready() );
    REQUIRE( f.session->attachTerminal().status == Status::Ok );
    REQUIRE( waitAttached( *f.session ) );
    f.port->autoDrain = false;
    REQUIRE( f.session->submitActionWrite( "FIRST", false, f.stamp() ).value );
    REQUIRE( QTest::qWaitFor( [ & ] { return f.sent() == "FIRST"; }, 5000 ) );
    const auto queued = f.session->submitActionWrite( "QUEUED", false, f.stamp() );
    REQUIRE( queued.value );
    QSignalSpy errors( f.session.get(), &StreamSession::errorOccurred );
    REQUIRE( f.session->setTerminalInput( f.session->terminalEpoch(), true, false ).status
             == Status::Ok );
    const auto cancelled
        = StreamSessionTestAccess::write( *f.session, queued.value->receipt.requestId() );
    REQUIRE( cancelled );
    CHECK( cancelled->receipt.stage() == WriteStage::Cancelled );
    REQUIRE( QTest::qWaitFor(
        [ & ] {
            for ( const auto& args : errors )
                if ( args.front().toString().contains( QStringLiteral( "input armed" ) ) )
                    return true;
            return false;
        },
        5000 ) );
    drain( *f.session, 5 );
    REQUIRE( waitInput( *f.session, InputState::Armed ) );
    QTest::qWait( 50 );
    CHECK( f.sent() == "FIRST" );
    f.session->closeConnection();
    REQUIRE( f.stopped() );
}

TEST_CASE( "Actions are refused while armed and never reported as sent",
           "[terminal][UT03a][serial]" )
{
    ArmedFixture f;
    REQUIRE( f.arm() );
    QSignalSpy sent( f.session.get(), &StreamSession::actionSent );
    QString error;
    CHECK_FALSE( sendActionDefinition( f.session.get(), pingAction(), ActionSendOrigin::Manual, {},
                                       -1, &error ) );
    CHECK( error.contains( QStringLiteral( "input_armed" ) ) );
    // A delayed (response step) send is refused when its timer fires.
    CHECK( sendActionDefinition( f.session.get(), pingAction( 20 ), ActionSendOrigin::Automatic,
                                 {}, 0, &error ) );
    QTest::qWait( 150 );
    CHECK( sent.isEmpty() );
    CHECK( f.sent().isEmpty() );
    REQUIRE( f.session->setTerminalInput( f.epoch, false, false ).status == Status::Ok );
    REQUIRE( waitInput( *f.session, InputState::Disarmed ) );
    REQUIRE( sendActionDefinition( f.session.get(), pingAction(), ActionSendOrigin::Manual, {}, -1,
                                   &error ) );
    REQUIRE( QTest::qWaitFor( [ & ] { return f.sent() == "PING"; }, 5000 ) );
    CHECK( sent.size() == 1 );
    f.session->closeConnection();
    REQUIRE( f.stopped() );
}

TEST_CASE( "A send observer that cancels the run withdraws the write it was told about",
           "[terminal][UT03a][serial][actions]" )
{
    // UT03a tells observers of a send only once the writer admitted it; a send observer that
    // cancels the response's run (here by changing the packs, #277) must then withdraw that write,
    // so its bytes never reach the device.
    auto& manager = ActionsManager::instance();
    auto& settings = PersistentInfo::getSettings( app_settings{} );
    const auto savedActions = manager.actions();
    const auto savedResponses = manager.responses();
    const bool savedAutomatic = manager.autoResponsesEnabled();
    const auto restore = qScopeGuard( [ & ] {
        manager.setPackItems( {} );
        settings.remove( "PackActions" );
        manager.importFromDefinitions( savedActions, savedResponses );
        manager.setAutoResponsesEnabled( savedAutomatic );
    } );
    settings.remove( "PackActions" );
    manager.setAutoResponsesEnabled( true );
    const int delayMs = GENERATE( 0, 20 );
    INFO( "step delay " << delayMs );
    ActionDefinition packed = pingAction();
    packed.id = 1;
    packed.sequence.value = QStringLiteral( "PACKED" );
    manager.setPackItems( { { "a.pack", "Pack A", { packed }, {} } } );
    REQUIRE( manager.packActions().size() == 1 );
    const auto packActionId = manager.packActions().first().action.id;
    ResponseDefinition response;
    response.id = 7501;
    response.name = QStringLiteral( "UT03a observer" );
    response.match.value = QStringLiteral( "READY" );
    response.response.steps = { { packActionId, delayMs } };

    OwnerFixture f;
    f.session->start();
    REQUIRE( f.ready() );
    int told = 0;
    QObject::connect( f.session.get(), &StreamSession::actionSent, f.session.get(),
                      [ & ]( int actionId ) {
                          if ( actionId == packActionId ) {
                              ++told;
                              manager.setPackItems( {} );
                          }
                      } );
    QString error;
    const bool started = executeResponseDefinition( f.session.get(), response, {}, &error );
    if ( delayMs == 0 ) {
        // An immediate send is cancelled within the call, which reports it.
        CHECK_FALSE( started );
        CHECK( error.contains( QStringLiteral( "send observer" ) ) );
    }
    else {
        REQUIRE( started );
    }
    REQUIRE( QTest::qWaitFor( [ & ] { return told == 1; }, 5000 ) );
    QTest::qWait( 200 );
    CHECK( f.sent().isEmpty() );
    f.session->closeConnection();
    REQUIRE( f.stopped() );
}

TEST_CASE( "An error observer may delete the session while input is being armed",
           "[terminal][UT03a][serial]" )
{
    ArmedFixture f;
    f.session->start();
    REQUIRE( f.ready() );
    REQUIRE( f.session->attachTerminal().status == Status::Ok );
    REQUIRE( waitAttached( *f.session ) );
    f.port->autoDrain = false;
    REQUIRE( f.session->submitActionWrite( "FIRST", false, f.stamp() ).value );
    REQUIRE( QTest::qWaitFor( [ & ] { return f.sent() == "FIRST"; }, 5000 ) );
    REQUIRE( f.session->submitActionWrite( "QUEUED", false, f.stamp() ).value );
    // Arming cancels QUEUED and reports it; the observer of that report closes the tab.
    bool deleted = false;
    QObject::connect( f.session.get(), &StreamSession::errorOccurred, [ & ] {
        if ( !deleted ) {
            deleted = true;
            f.session.reset();
        }
    } );
    const auto epoch = f.session->terminalEpoch();
    auto* session = f.session.get();
    session->setTerminalInput( epoch, true, false );
    CHECK( deleted );
    CHECK_FALSE( f.session );
}

TEST_CASE( "An observer that arms input cancels the Action send it was told about",
           "[terminal][UT03a][serial][actions]" )
{
    ArmedFixture f;
    f.session->start();
    REQUIRE( f.ready() );
    REQUIRE( f.session->attachTerminal().status == Status::Ok );
    REQUIRE( waitAttached( *f.session ) );
    const auto epoch = f.session->terminalEpoch();
    QObject::connect( f.session.get(), &StreamSession::actionSent, f.session.get(),
                      [ & ] { f.session->setTerminalInput( epoch, true, false ); } );
    QString error;
    CHECK_FALSE( sendActionDefinition( f.session.get(), pingAction(), ActionSendOrigin::Manual, {},
                                       -1, &error ) );
    CHECK( error.contains( QStringLiteral( "send observer" ) ) );
    QTest::qWait( 200 );
    CHECK( f.sent().isEmpty() );
    f.session->closeConnection();
    REQUIRE( f.stopped() );
}

TEST_CASE( "A failed attachment ends armed input and frees automation",
           "[terminal][UT03a][serial]" )
{
    ArmedFixture f;
    REQUIRE( f.arm() );
    REQUIRE( f.session->setTerminalInputPermission( f.epoch, true ).status == Status::Ok );
    const auto attachmentId = f.session->terminalStatus().attachment->attachmentId;
    StreamSessionTestAccess::terminalOverflow( *f.session, f.epoch.generation, attachmentId );
    REQUIRE( waitInput( *f.session, InputState::Disarmed ) );
    CHECK_FALSE( f.session->terminalStatus().inputPermitted );
    REQUIRE( f.session->submitActionWrite( "AUTO", false, f.stamp() ).value );
    REQUIRE( QTest::qWaitFor( [ & ] { return f.sent() == "AUTO"; }, 5000 ) );
    f.session->closeConnection();
    REQUIRE( f.stopped() );
}

TEST_CASE( "An Actions change does not cancel typed input", "[terminal][UT03a][serial]" )
{
    ArmedFixture f;
    REQUIRE( f.arm() );
    f.port->autoDrain = false;
    REQUIRE( f.session->sendTerminalText( f.epoch, QStringLiteral( "ONE" ), false ).status
             == Status::Ok );
    REQUIRE( QTest::qWaitFor( [ & ] { return f.sent() == "ONE"; }, 5000 ) );
    REQUIRE( f.session->sendTerminalText( f.epoch, QStringLiteral( "TWO" ), false ).status
             == Status::Ok );
    const auto before = f.session->actionsGeneration();
    f.session->setActionsEnabled( !f.session->actionsEnabled() );
    f.session->setActionsEnabled( !f.session->actionsEnabled() );
    REQUIRE( f.session->actionsGeneration() != before );
    f.port->autoDrain = true;
    drain( *f.session, 3 );
    REQUIRE( QTest::qWaitFor( [ & ] { return f.sent() == "ONETWO"; }, 5000 ) );
    f.session->closeConnection();
    REQUIRE( f.stopped() );
}

TEST_CASE( "Identity, detach, reconnect and permission changes disarm and revoke",
           "[terminal][UT03a][serial]" )
{
    ArmedFixture f;
    // No attachment: no input.
    f.session->start();
    REQUIRE( f.ready() );
    auto epoch = f.session->terminalEpoch();
    CHECK( f.session->setTerminalInput( epoch, true, false ).reason
           == QStringLiteral( "not_attached" ) );
    REQUIRE( f.session->attachTerminal().status == Status::Ok );
    REQUIRE( waitAttached( *f.session ) );
    CHECK( f.session->setTerminalInput( { epoch.endpointId, epoch.generation + 1 }, true, false )
               .status
           == Status::StaleGeneration );
    // Automation needs the input permission, which the display permission does not give.
    REQUIRE( f.session->setTerminalAutomationPermission( epoch, true ).status == Status::Ok );
    CHECK( f.session->setTerminalInput( epoch, true, true ).reason
           == QStringLiteral( "permission_denied" ) );
    REQUIRE( f.session->setTerminalInputPermission( epoch, true ).status == Status::Ok );
    REQUIRE( f.session->setTerminalInput( epoch, true, true ).status == Status::Ok );
    REQUIRE( waitInput( *f.session, InputState::Armed ) );
    CHECK( f.session->terminalStatus().inputPermitted );
    REQUIRE( f.session->sendTerminalText( epoch, QStringLiteral( "a" ), true ).status
             == Status::Ok );
    // Revoking the permission disarms.
    REQUIRE( f.session->setTerminalInputPermission( epoch, false ).status == Status::Ok );
    REQUIRE( waitInput( *f.session, InputState::Disarmed ) );
    CHECK( f.session->sendTerminalText( epoch, QStringLiteral( "b" ), true ).reason
           == QStringLiteral( "permission_denied" ) );
    // Detach (and so the log mode) disarms and revokes.
    REQUIRE( f.session->setTerminalInputPermission( epoch, true ).status == Status::Ok );
    REQUIRE( f.session->setTerminalInput( epoch, true, false ).status == Status::Ok );
    REQUIRE( waitInput( *f.session, InputState::Armed ) );
    f.session->detachTerminal();
    REQUIRE( waitInput( *f.session, InputState::Disarmed ) );
    CHECK_FALSE( f.session->terminalStatus().inputPermitted );
    REQUIRE( f.session->submitActionWrite( "AUTO", false, f.stamp() ).value );
    // A reconnect disarms and revokes too.
    REQUIRE( f.session->attachTerminal().status == Status::Ok );
    REQUIRE( waitAttached( *f.session ) );
    REQUIRE( f.session->setTerminalInputPermission( epoch, true ).status == Status::Ok );
    REQUIRE( f.session->setTerminalInput( epoch, true, false ).status == Status::Ok );
    REQUIRE( waitInput( *f.session, InputState::Armed ) );
    REQUIRE( f.session->pauseConnection() );
    REQUIRE( f.stopped() );
    CHECK( f.session->terminalStatus().inputState == InputState::Disarmed );
    CHECK_FALSE( f.session->terminalStatus().inputPermitted );
    CHECK( f.session->sendTerminalText( epoch, QStringLiteral( "c" ), false ).status
           == Status::StaleGeneration );
    REQUIRE( f.session->resumeConnection() );
    REQUIRE( f.ready() );
    REQUIRE( waitAttached( *f.session ) );
    epoch = f.session->terminalEpoch();
    CHECK( f.session->terminalStatus().inputState == InputState::Disarmed );
    CHECK_FALSE( f.session->terminalStatus().inputPermitted );
    CHECK( f.session->sendTerminalText( epoch, QStringLiteral( "d" ), false ).reason
           == QStringLiteral( "not_armed" ) );
    QTest::qWait( 50 );
    CHECK( f.sent() == "aAUTO" );
    f.session->closeConnection();
    REQUIRE( f.stopped() );
}

TEST_CASE( "Pastes convert line ends, need approval for many lines and are bounded",
           "[terminal][UT03a][serial]" )
{
    ArmedFixture f;
    REQUIRE( f.arm() );
    const auto lines = f.session->pasteTerminalText( f.epoch, QStringLiteral( "a\r\nb\nc" ), false,
                                                     false );
    CHECK( lines.reason == QStringLiteral( "multiline_confirmation_required" ) );
    REQUIRE( f.session->pasteTerminalText( f.epoch, QStringLiteral( "a\r\nb\nc" ), true, false )
                 .status
             == Status::Ok );
    REQUIRE( QTest::qWaitFor( [ & ] { return f.sent() == "a\rb\rc"; }, 5000 ) );
    // One line ending in a line break needs no approval.
    REQUIRE( f.session->pasteTerminalText( f.epoch, QStringLiteral( "one\n" ), false, false )
                 .status
             == Status::Ok );
    REQUIRE( QTest::qWaitFor( [ & ] { return f.sent() == "a\rb\rcone\r"; }, 5000 ) );
    CHECK( f.session
               ->pasteTerminalText( f.epoch, QString( 70000, QLatin1Char( 'x' ) ), true, false )
               .reason
           == QStringLiteral( "paste_limit" ) );
    // Bracketed paste markers only when the device enabled that mode.
    receiveOnWorker( *f.session, "\x1b[?2004h" );
    REQUIRE( waitConsumed( *f.session, 8 ) );
    REQUIRE( f.session->pasteTerminalText( f.epoch, QStringLiteral( "p" ), false, false ).status
             == Status::Ok );
    REQUIRE( QTest::qWaitFor(
        [ & ] { return f.sent().endsWith( QByteArray( "\x1b[200~p\x1b[201~" ) ); }, 5000 ) );
    // A pasted end marker cannot close the bracketed paste early: control characters are dropped.
    REQUIRE( f.session
                 ->pasteTerminalText( f.epoch, QStringLiteral( "a\x1b[201~b\x07" ), false, false )
                 .status
             == Status::Ok );
    REQUIRE( QTest::qWaitFor(
        [ & ] { return f.sent().endsWith( QByteArray( "\x1b[200~a[201~b\x1b[201~" ) ); }, 5000 ) );
    f.session->closeConnection();
    REQUIRE( f.stopped() );
}
#endif
