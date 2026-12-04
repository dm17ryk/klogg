// Copyright (C) 2026 CILogg contributors
// SPDX-License-Identifier: GPL-3.0-or-later
// UT02a: read-only terminal inspection attached to the checked serial owner.
#include "../streamsession_testaccess.h"
#include <QCoreApplication>
#include <QElapsedTimer>
#include <catch2/catch.hpp>
#if defined( KLOGG_SHARED_SERIAL_WRITER ) && defined( KLOGG_ENABLE_TERMINAL )
#include "../serial_owner_fixture.h"
using namespace cilogg_test;
using terminal::Lifecycle;
using terminal::Status;
namespace {
QString screenRow( const StreamSession& session, int row )
{
    const auto page = session.terminalScreen( 0, 2000, 0 );
    QString text;
    for ( int col = 0; col < page.size.columns; ++col ) {
        const int at = row * page.size.columns + col;
        if ( at < page.cells.size() )
            text += page.cells.at( at ).text;
    }
    return text;
}
std::optional<terminal::AttachmentState> attachment( const StreamSession& session )
{
    return session.terminalStatus().attachment;
}
bool waitAttached( const StreamSession& session )
{
    return QTest::qWaitFor(
        [ & ] {
            const auto state = attachment( session );
            return state && state->lifecycle == Lifecycle::Attached;
        },
        5000 );
}
// The terminal feeds one model quantum (256 bytes) per event-loop pass, by design. QTest::qWaitFor
// sleeps about 10 ms between passes, which would throttle it to ~25 KB/s; pump events without
// sleeping, as the application's own event loop does.
bool waitConsumed( const StreamSession& session, quint64 bytes, int timeoutMs = 20000 )
{
    const auto done = [ & ] {
        const auto state = attachment( session );
        return state && state->consumedBytes >= bytes && state->retainedBytes == 0;
    };
    QElapsedTimer timer;
    timer.start();
    while ( !done() && timer.elapsed() < timeoutMs ) {
        QCoreApplication::processEvents( QEventLoop::AllEvents, 50 );
    }
    return done();
}
QByteArray captured( const StreamSession& session )
{
    QFile file( session.filePath() );
    return file.open( QIODevice::ReadOnly ) ? file.readAll() : QByteArray{};
}
} // namespace

TEST_CASE( "Terminal inspection needs an open connection and starts at the current position",
           "[terminal][UT02a][serial]" )
{
    OwnerFixture f;
    const auto early = f.session->attachTerminal();
    CHECK( early.status == Status::InvalidRequest );
    CHECK( early.reason == QStringLiteral( "not_connected" ) );
    CHECK_FALSE( attachment( *f.session ) );
    f.port->banner = "before attach\r\n";
    f.session->start();
    REQUIRE( f.ready() );
    QTest::qWait( 50 );
    REQUIRE( f.session->attachTerminal().status == Status::Ok );
    REQUIRE( waitAttached( *f.session ) );
    const auto first = attachment( *f.session )->attachmentId;
    // Repeating the request for the same connection is idempotent.
    REQUIRE( f.session->attachTerminal().status == Status::Ok );
    CHECK( attachment( *f.session )->attachmentId == first );
    CHECK( attachment( *f.session )->epoch == f.session->terminalEpoch() );
    // Bytes from before the attachment are not replayed.
    CHECK( screenRow( *f.session, 0 ).trimmed().isEmpty() );
    f.session->closeConnection();
    REQUIRE( f.stopped() );
}

TEST_CASE( "The screen shows raw received bytes, not capture decorations or transmissions",
           "[terminal][UT02a][serial]" )
{
    OwnerFixture f;
    f.session->start();
    REQUIRE( f.ready() );
    REQUIRE( f.session->attachTerminal().status == Status::Ok );
    REQUIRE( waitAttached( *f.session ) );
    REQUIRE( f.session->submitActionWrite( "PING", false, f.stamp() ).value );
    REQUIRE( QTest::qWaitFor( [ & ] { return f.sent() == "PING"; }, 5000 ) );
    receiveOnWorker( *f.session, "boot ok\r\nlogin: " );
    REQUIRE( waitConsumed( *f.session, 16 ) );
    CHECK( screenRow( *f.session, 0 ).startsWith( "boot ok" ) );
    CHECK( screenRow( *f.session, 1 ).startsWith( "login: " ) );
    CHECK_FALSE( screenRow( *f.session, 0 ).contains( "PING" ) );
    CHECK_FALSE( screenRow( *f.session, 0 ).contains( "[TX]" ) );
    const auto state = *attachment( *f.session );
    CHECK( state.admittedBytes == 16 );
    CHECK( state.complete );
    f.session->closeConnection();
    REQUIRE( f.stopped() );
    CHECK( captured( *f.session ).contains( "[TX] - PING" ) );
    CHECK( captured( *f.session ).contains( "login: " ) );
}

TEST_CASE( "Device queries are never answered by inspection", "[terminal][UT02a][serial]" )
{
    OwnerFixture f;
    f.session->start();
    REQUIRE( f.ready() );
    REQUIRE( f.session->attachTerminal().status == Status::Ok );
    REQUIRE( waitAttached( *f.session ) );
    receiveOnWorker( *f.session, "\x1b[6n\x1b[c" );
    REQUIRE( waitConsumed( *f.session, 7 ) );
    QTest::qWait( 50 );
    CHECK( attachment( *f.session )->suppressedReplyBytes > 0 );
    CHECK( f.sent().isEmpty() );
    CHECK( f.port->calls.load() == 0 );
    f.session->closeConnection();
    REQUIRE( f.stopped() );
}

TEST_CASE( "Close freezes the screen and a reconnect attaches again with a fresh screen",
           "[terminal][UT02a][serial]" )
{
    OwnerFixture f;
    f.session->start();
    REQUIRE( f.ready() );
    REQUIRE( f.session->attachTerminal().status == Status::Ok );
    REQUIRE( waitAttached( *f.session ) );
    const auto oldEpoch = f.session->terminalEpoch();
    REQUIRE( f.session->setTerminalAutomationPermission( oldEpoch, true ).status == Status::Ok );
    receiveOnWorker( *f.session, "old screen" );
    REQUIRE( waitConsumed( *f.session, 10 ) );
    const auto oldId = attachment( *f.session )->attachmentId;
    REQUIRE( f.session->pauseConnection() );
    REQUIRE( f.stopped() );
    CHECK( attachment( *f.session )->lifecycle == Lifecycle::Historical );
    CHECK( screenRow( *f.session, 0 ).startsWith( "old screen" ) );
    CHECK_FALSE( f.session->terminalStatus().automationPermitted );
    REQUIRE( f.session->resumeConnection() );
    REQUIRE( f.ready() );
    REQUIRE( waitAttached( *f.session ) );
    const auto fresh = *attachment( *f.session );
    CHECK( fresh.attachmentId != oldId );
    CHECK( fresh.epoch.generation > oldEpoch.generation );
    CHECK( fresh.admittedBytes == 0 );
    CHECK( screenRow( *f.session, 0 ).trimmed().isEmpty() );
    // The permission of the old connection is gone, and the old identity is refused.
    CHECK_FALSE( f.session->terminalStatus().automationPermitted );
    CHECK( f.session->setTerminalAutomationPermission( oldEpoch, true ).status
           == Status::StaleGeneration );
    CHECK( f.session->resizeTerminal( f.session->terminalEpoch(), { 40, 10 }, true ).reason
           == QStringLiteral( "permission_denied" ) );
    f.session->closeConnection();
    REQUIRE( f.stopped() );
}

TEST_CASE( "Automated resize needs the runtime permission; detach revokes it",
           "[terminal][UT02a][serial]" )
{
    OwnerFixture f;
    f.session->start();
    REQUIRE( f.ready() );
    REQUIRE( f.session->attachTerminal().status == Status::Ok );
    REQUIRE( waitAttached( *f.session ) );
    const auto epoch = f.session->terminalEpoch();
    const bool actionsBefore = f.session->actionsEnabled();
    CHECK( f.session->resizeTerminal( epoch, { 40, 10 }, true ).reason
           == QStringLiteral( "permission_denied" ) );
    // A manual (GUI) resize does not need it.
    REQUIRE( f.session->resizeTerminal( epoch, { 40, 10 }, false ).status == Status::Ok );
    REQUIRE( f.session->setTerminalAutomationPermission( epoch, true ).status == Status::Ok );
    REQUIRE( f.session->resizeTerminal( epoch, { 50, 12 }, true ).status == Status::Ok );
    CHECK( attachment( *f.session )->size.columns == 50 );
    CHECK( f.session->resizeTerminal( epoch, { 1001, 12 }, true ).reason
           == QStringLiteral( "size_limit" ) );
    CHECK(
        f.session->resizeTerminal( { epoch.endpointId, epoch.generation + 1 }, { 50, 12 }, false )
            .status
        == Status::StaleGeneration );
    f.session->detachTerminal();
    CHECK_FALSE( attachment( *f.session ) );
    CHECK_FALSE( f.session->terminalStatus().automationPermitted );
    CHECK_FALSE( f.session->terminalStatus().requested );
    CHECK( f.session->terminalScreen( 0, 10, 0 ).result.reason
           == QStringLiteral( "not_attached" ) );
    // Presentation permission never touches the Actions flags.
    CHECK( f.session->actionsEnabled() == actionsBefore );
    f.session->closeConnection();
    REQUIRE( f.stopped() );
}

TEST_CASE( "A stalled terminal overflows once while capture and writes keep working",
           "[terminal][UT02a][serial]" )
{
    OwnerFixture f;
    f.session->start();
    REQUIRE( f.ready() );
    REQUIRE( f.session->attachTerminal().status == Status::Ok );
    REQUIRE( waitAttached( *f.session ) );
    QSignalSpy observed( f.session.get(), &StreamSession::dataObserved );
    // The session thread does not run while the worker reads 9 MiB, so the terminal cannot
    // acknowledge: its bounded queue must overflow instead of growing.
    const QByteArray line = QByteArray( 1023, 'x' ) + '\n';
    QByteArray block;
    for ( int n = 0; n < 1024; ++n )
        block += line;
    for ( int n = 0; n < 9; ++n )
        receiveOnWorker( *f.session, block );
    REQUIRE( QTest::qWaitFor(
        [ & ] {
            const auto state = attachment( *f.session );
            return state && state->lifecycle == Lifecycle::Failed;
        },
        10000 ) );
    const auto state = *attachment( *f.session );
    CHECK_FALSE( state.complete );
    CHECK( state.reason == QStringLiteral( "resource_limit" ) );
    CHECK( state.admittedBytes <= quint64( 8 * 1024 * 1024 ) );
    // The legacy publication and capture are unaffected.
    REQUIRE( QTest::qWaitFor(
        [ & ] {
            qint64 total = 0;
            for ( const auto& args : observed )
                total += args.front().toByteArray().size();
            return total == 9 * block.size();
        },
        20000 ) );
    REQUIRE( f.session->submitActionWrite( "STILL", false, f.stamp() ).value );
    REQUIRE( QTest::qWaitFor( [ & ] { return f.sent() == "STILL"; }, 5000 ) );
    f.session->closeConnection();
    REQUIRE( f.stopped() );
    CHECK( captured( *f.session ).size() >= 9 * block.size() );
}

TEST_CASE( "Closing with received bytes not yet on the screen keeps an incomplete history",
           "[terminal][UT02a][serial]" )
{
    OwnerFixture f;
    f.session->start();
    REQUIRE( f.ready() );
    REQUIRE( f.session->attachTerminal().status == Status::Ok );
    REQUIRE( waitAttached( *f.session ) );
    // 1 MiB is queued in the worker while the session thread is not running, then the
    // connection closes before the terminal could consume it.
    receiveOnWorker( *f.session, QByteArray( 1024 * 1024, 'z' ) );
    f.session->closeConnection();
    REQUIRE( f.stopped() );
    REQUIRE( QTest::qWaitFor(
        [ & ] {
            const auto state = attachment( *f.session );
            return state && !state->complete;
        },
        5000 ) );
    const auto state = *attachment( *f.session );
    CHECK( state.lifecycle == Lifecycle::Historical );
    CHECK( state.reason == QStringLiteral( "closed_with_pending_bytes" ) );
    CHECK( state.consumedBytes < quint64( 1024 * 1024 ) );
}

TEST_CASE( "Many deliveries are consumed in order through the acknowledgement loop",
           "[terminal][UT02a][serial]" )
{
    OwnerFixture f;
    f.session->start();
    REQUIRE( f.ready() );
    REQUIRE( f.session->attachTerminal().status == Status::Ok );
    REQUIRE( waitAttached( *f.session ) );
    // 4 reads of 50 KiB each: more than one 64 KiB delivery, so the reader must get every
    // credit back to deliver the rest.
    QByteArray total;
    for ( int part = 0; part < 4; ++part ) {
        QByteArray chunk;
        for ( int line = 0; line < 640; ++line )
            chunk += QByteArray( 78, char( 'a' + part ) ) + "\r\n";
        receiveOnWorker( *f.session, chunk );
        total += chunk;
    }
    receiveOnWorker( *f.session, "END-OF-STREAM" );
    total += "END-OF-STREAM";
    const bool consumed = waitConsumed( *f.session, quint64( total.size() ) );
    const auto state = *attachment( *f.session );
    INFO( "lifecycle=" << terminal::lifecycleName( state.lifecycle ).toStdString()
                       << " reason=" << state.reason.toStdString()
                       << " admitted=" << state.admittedBytes << " consumed=" << state.consumedBytes
                       << " retained=" << state.retainedBytes );
    REQUIRE( consumed );
    CHECK( state.admittedBytes == quint64( total.size() ) );
    CHECK( state.consumedBytes == quint64( total.size() ) );
    CHECK( state.complete );
    const auto rows = f.session->terminalScreen( 0, 1, 0 ).size.rows;
    CHECK( screenRow( *f.session, rows - 1 ).startsWith( "END-OF-STREAM" ) );
    CHECK( screenRow( *f.session, rows - 2 ).startsWith( QString( 78, QLatin1Char( 'd' ) ) ) );
    f.session->closeConnection();
    REQUIRE( f.stopped() );
}

TEST_CASE( "Deliveries and notices of an old connection or attachment are ignored",
           "[terminal][UT02a][serial]" )
{
    OwnerFixture f;
    f.session->start();
    REQUIRE( f.ready() );
    REQUIRE( f.session->attachTerminal().status == Status::Ok );
    REQUIRE( waitAttached( *f.session ) );
    const auto old = *attachment( *f.session );
    REQUIRE( f.session->pauseConnection() );
    REQUIRE( f.stopped() );
    REQUIRE( f.session->resumeConnection() );
    REQUIRE( f.ready() );
    REQUIRE( waitAttached( *f.session ) );
    const auto fresh = *attachment( *f.session );
    REQUIRE( fresh.attachmentId != old.attachmentId );

    auto stale = QSharedPointer<terminal::RxDelivery>::create();
    stale->epoch = old.epoch;
    stale->attachmentId = old.attachmentId;
    stale->sequence = 1;
    stale->bytes = "stale bytes";
    StreamSessionTestAccess::terminalDelivery( *f.session, stale );
    // The right connection but another attachment is not admitted either.
    auto foreign = QSharedPointer<terminal::RxDelivery>::create( *stale );
    foreign->epoch = fresh.epoch;
    foreign->attachmentId = QStringLiteral( "someone-else" );
    StreamSessionTestAccess::terminalDelivery( *f.session, foreign );
    StreamSessionTestAccess::terminalOverflow( *f.session, old.epoch.generation, old.attachmentId );
    StreamSessionTestAccess::terminalOverflow( *f.session, fresh.epoch.generation,
                                               QStringLiteral( "someone-else" ) );
    QTest::qWait( 50 );
    const auto now = *attachment( *f.session );
    CHECK( now.attachmentId == fresh.attachmentId );
    CHECK( now.lifecycle == Lifecycle::Attached );
    CHECK( now.complete );
    CHECK( now.admittedBytes == 0 );
    CHECK( screenRow( *f.session, 0 ).trimmed().isEmpty() );
    // A page continuation of the old attachment is refused even if its revision matches the
    // new screen (revisions restart with every attachment).
    const auto continuation = f.session->terminalScreen( 20, 20, fresh.revision, old.attachmentId );
    CHECK( continuation.result.status == Status::StaleGeneration );
    CHECK( f.session->terminalScreen( 20, 20, fresh.revision ).result.reason
           == QStringLiteral( "attachment_required" ) );
    CHECK( f.session->terminalScreen( 20, 20, fresh.revision, fresh.attachmentId ).result.status
           == Status::Ok );
    // The current attachment still works afterwards.
    receiveOnWorker( *f.session, "fresh" );
    REQUIRE( waitConsumed( *f.session, 5 ) );
    CHECK( screenRow( *f.session, 0 ).startsWith( "fresh" ) );
    f.session->closeConnection();
    REQUIRE( f.stopped() );
}

TEST_CASE( "An observer may delete the session while terminal work is queued",
           "[terminal][UT02a][serial]" )
{
    OwnerFixture f;
    f.session->start();
    REQUIRE( f.ready() );
    REQUIRE( f.session->attachTerminal().status == Status::Ok );
    REQUIRE( waitAttached( *f.session ) );
    bool deleted = false;
    QObject::connect( f.session.get(), &StreamSession::dataObserved, [ & ] {
        if ( !deleted ) {
            deleted = true;
            f.session.reset();
        }
    } );
    receiveOnWorker( *f.session, QByteArray( 5000, 'y' ) );
    REQUIRE( QTest::qWaitFor( [ & ] { return deleted; }, 5000 ) );
    QTest::qWait( 100 );
    CHECK_FALSE( f.session );
}
#endif
