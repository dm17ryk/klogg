// Copyright (C) 2026 CILogg contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "terminalcontroller.h"
#include <catch2/catch.hpp>
#include <thread>

using namespace terminal;
namespace {
const Epoch epoch{ QStringLiteral( "endpoint-1" ), 7 };
const QString attachment = QStringLiteral( "attachment-1" );

struct Fixture {
    TerminalController controller{ epoch, attachment, { 20, 3 } };
    quint64 sequence = 1;
    quint64 offset = 0;
    Fixture()
    {
        REQUIRE( controller.markAttached( epoch ).status == Status::Ok );
    }
    RxDeliveryPtr make( const QByteArray& bytes )
    {
        auto delivery = QSharedPointer<RxDelivery>::create();
        delivery->epoch = epoch;
        delivery->attachmentId = attachment;
        delivery->sequence = sequence;
        delivery->offset = offset;
        delivery->bytes = bytes;
        return delivery;
    }
    // Delivers `bytes` and advances until the controller acknowledges the delivery.
    Advance deliver( const QByteArray& bytes )
    {
        REQUIRE( controller.accept( make( bytes ) ).status == Status::Ok );
        const quint64 expected = sequence;
        ++sequence;
        offset += quint64( bytes.size() );
        Advance step;
        for ( int turns = 0; turns < 1000; ++turns ) {
            step = controller.advance();
            if ( step.acknowledgedSequence )
                break;
            REQUIRE( step.needsContinuation );
        }
        REQUIRE( step.acknowledgedSequence );
        CHECK( *step.acknowledgedSequence == expected );
        return step;
    }
    QString row( int index ) const
    {
        const auto page = controller.snapshot( 0, 60, 0 );
        QString text;
        for ( int col = 0; col < page.size.columns; ++col ) {
            const int at = index * page.size.columns + col;
            if ( at < page.cells.size() )
                text += page.cells.at( at ).text;
        }
        return text;
    }
};
} // namespace

TEST_CASE( "Attachment starts detached and attaches only for its own epoch",
           "[terminal][UT02a][controller]" )
{
    TerminalController controller( epoch, attachment, { 20, 3 } );
    CHECK( controller.state().lifecycle == Lifecycle::Attaching );
    CHECK( controller.markAttached( { epoch.endpointId, 6 } ).status == Status::StaleGeneration );
    CHECK( controller.state().lifecycle == Lifecycle::Attaching );
    REQUIRE( controller.markAttached( epoch ).status == Status::Ok );
    const auto state = controller.state();
    CHECK( state.lifecycle == Lifecycle::Attached );
    CHECK( state.attachmentId == attachment );
    CHECK( state.epoch == epoch );
    CHECK( state.complete );
    CHECK( state.size.columns == 20 );
    CHECK( lifecycleName( Lifecycle::Historical ) == QStringLiteral( "historical" ) );
}

TEST_CASE( "A prompt without a newline is on the screen", "[terminal][UT02a][controller]" )
{
    Fixture fixture;
    fixture.deliver( "login: " );
    CHECK( fixture.row( 0 ).startsWith( "login: " ) );
    const auto state = fixture.controller.state();
    CHECK( state.admittedBytes == 7 );
    CHECK( state.consumedBytes == 7 );
    CHECK( state.retainedBytes == 0 );
    CHECK( state.retainedChunks == 0 );
}

TEST_CASE( "Split UTF-8 and CSI give the same screen at every boundary",
           "[terminal][UT02a][controller]" )
{
    const QByteArray bytes = QString::fromUtf8( "ab\x1b[31mé中\rX\bY" ).toUtf8();
    Fixture whole;
    whole.deliver( bytes );
    const auto expected = whole.controller.snapshot( 0, 60, 0 );
    for ( int split = 1; split < bytes.size(); ++split ) {
        Fixture fixture;
        fixture.deliver( bytes.left( split ) );
        fixture.deliver( bytes.mid( split ) );
        const auto page = fixture.controller.snapshot( 0, 60, 0 );
        REQUIRE( page.cells.size() == expected.cells.size() );
        for ( int n = 0; n < page.cells.size(); ++n ) {
            CHECK( page.cells.at( n ).text == expected.cells.at( n ).text );
            CHECK( page.cells.at( n ).foreground == expected.cells.at( n ).foreground );
        }
        CHECK( page.cursorColumn == expected.cursorColumn );
    }
    CHECK( whole.row( 0 ).startsWith( QString::fromUtf8( "Yb" ) ) );
}

TEST_CASE( "A large delivery is consumed one quantum per advance with the exact suffix",
           "[terminal][UT02a][controller]" )
{
    Fixture fixture;
    QByteArray bytes( 1000, 'x' );
    bytes.append( "END" );
    REQUIRE( fixture.controller.accept( fixture.make( bytes ) ).status == Status::Ok );
    int turns = 0;
    Advance step;
    do {
        step = fixture.controller.advance();
        ++turns;
        REQUIRE( step.result.status != Status::ResourceLimit );
        const auto state = fixture.controller.state();
        CHECK( state.consumedBytes
               <= quint64( turns ) * quint64( TerminalEmulator::InputQuantumBytes ) );
        if ( !step.acknowledgedSequence )
            CHECK( state.retainedBytes == quint64( bytes.size() ) );
    } while ( !step.acknowledgedSequence );
    CHECK( turns == 4 );
    CHECK_FALSE( step.needsContinuation );
    CHECK( fixture.controller.state().consumedBytes == quint64( bytes.size() ) );
    CHECK( fixture.controller.state().retainedBytes == 0 );
    // 1003 cells on a 20x3 screen scroll: the end of the delivery is the last thing written.
    CHECK( fixture.row( 2 ).contains( "END" ) );
}

TEST_CASE( "Deliveries are admitted only in order and with one credit",
           "[terminal][UT02a][controller]" )
{
    Fixture fixture;
    auto first = fixture.make( "abc" );
    REQUIRE( fixture.controller.accept( first ).status == Status::Ok );
    // The credit is in use until the first delivery is acknowledged.
    fixture.sequence = 2;
    fixture.offset = 3;
    auto second = fixture.make( "def" );
    auto busy = fixture.controller.accept( second );
    CHECK( busy.status == Status::InvalidRequest );
    CHECK( busy.reason == QStringLiteral( "credit_in_use" ) );
    CHECK( fixture.controller.state().admittedBytes == 3 );
    // Duplicate of the in-flight delivery is also refused.
    CHECK( fixture.controller.accept( first ).status == Status::InvalidRequest );
    while ( !fixture.controller.advance().acknowledgedSequence ) {
    }
    // A gap in the sequence or the offset is refused and consumes nothing.
    fixture.sequence = 3;
    auto gap = fixture.controller.accept( fixture.make( "x" ) );
    CHECK( gap.status == Status::InvalidRequest );
    CHECK( gap.reason == QStringLiteral( "sequence_gap" ) );
    fixture.sequence = 2;
    fixture.offset = 4;
    auto hole = fixture.controller.accept( fixture.make( "x" ) );
    CHECK( hole.status == Status::InvalidRequest );
    CHECK( hole.reason == QStringLiteral( "offset_gap" ) );
    fixture.offset = 3;
    CHECK( fixture.controller.accept( second ).status == Status::Ok );
    CHECK( fixture.controller.state().admittedBytes == 6 );
}

TEST_CASE( "Deliveries for another epoch or attachment are refused",
           "[terminal][UT02a][controller]" )
{
    Fixture fixture;
    auto stale = QSharedPointer<RxDelivery>::create();
    stale->epoch = { epoch.endpointId, epoch.generation - 1 };
    stale->attachmentId = attachment;
    stale->sequence = 1;
    stale->bytes = "old";
    CHECK( fixture.controller.accept( stale ).status == Status::StaleGeneration );
    auto other = QSharedPointer<RxDelivery>::create( *stale );
    other->epoch = epoch;
    other->attachmentId = QStringLiteral( "other" );
    CHECK( fixture.controller.accept( other ).status == Status::StaleGeneration );
    CHECK( fixture.controller.accept( {} ).status == Status::InvalidRequest );
    CHECK( fixture.controller.state().admittedBytes == 0 );
    CHECK( fixture.row( 0 ).trimmed().isEmpty() );
}

TEST_CASE( "Chunk size is bounded at 64 KiB and empty chunks are refused",
           "[terminal][UT02a][controller]" )
{
    Fixture fixture;
    CHECK( fixture.controller.accept( fixture.make( {} ) ).status == Status::InvalidRequest );
    const auto over = fixture.controller.accept( fixture.make( QByteArray( 65537, 'x' ) ) );
    CHECK( over.status == Status::InvalidRequest );
    CHECK( over.reason == QStringLiteral( "chunk_limit" ) );
    CHECK( fixture.controller.state().admittedBytes == 0 );
    CHECK( fixture.controller.accept( fixture.make( QByteArray( 65536, 'x' ) ) ).status
           == Status::Ok );
    CHECK( fixture.controller.state().retainedBytes == 65536 );
    CHECK( fixture.controller.state().retainedChunks == 1 );
}

TEST_CASE( "A small chunk in a large buffer does not keep the buffer alive",
           "[terminal][UT02a][controller]" )
{
    Fixture fixture;
    auto delivery = QSharedPointer<RxDelivery>::create();
    delivery->epoch = epoch;
    delivery->attachmentId = attachment;
    delivery->sequence = 1;
    delivery->bytes.reserve( 4 * 1024 * 1024 );
    delivery->bytes.append( "tiny" );
    REQUIRE( delivery->bytes.capacity() > TerminalController::MaxChunkBytes );
    QWeakPointer<RxDelivery> watch = delivery;
    REQUIRE( fixture.controller.accept( delivery ).status == Status::Ok );
    delivery.reset();
    // The controller kept its own exact-size copy, not the 4 MiB original.
    CHECK( watch.isNull() );
    CHECK( fixture.controller.state().retainedBytes == 4 );
    while ( !fixture.controller.advance().acknowledgedSequence ) {
    }
    CHECK( fixture.row( 0 ).startsWith( "tiny" ) );
}

TEST_CASE( "Borrowed delivery bytes are copied before they are retained",
           "[terminal][UT02a][controller]" )
{
    Fixture fixture;
    QByteArray storage( 1000, 'a' );
    auto delivery = fixture.make( QByteArray::fromRawData( storage.constData(), storage.size() ) );
    REQUIRE( fixture.controller.accept( delivery ).status == Status::Ok );
    delivery.reset();
    // The producer reuses its buffer while the delivery is still being consumed.
    storage.fill( 'b' );
    Advance step;
    do
        step = fixture.controller.advance();
    while ( !step.acknowledgedSequence );
    CHECK( fixture.row( 0 ).startsWith( "aaaa" ) );
    CHECK_FALSE( fixture.row( 0 ).contains( 'b' ) );
}

TEST_CASE( "The controller holds its own copy of every delivery", "[terminal][UT02a][controller]" )
{
    Fixture fixture;
    QWeakPointer<const RxDelivery> watch;
    {
        auto delivery = fixture.make( "shared" );
        watch = delivery;
        REQUIRE( fixture.controller.accept( delivery ).status == Status::Ok );
    }
    CHECK( watch.isNull() );
    CHECK( fixture.controller.state().retainedBytes == 6 );
    while ( !fixture.controller.advance().acknowledgedSequence ) {
    }
    CHECK( fixture.row( 0 ).startsWith( "shared" ) );
}

TEST_CASE( "Device queries never produce a write and are counted", "[terminal][UT02a][controller]" )
{
    Fixture fixture;
    quint64 discarded = 0;
    for ( int n = 0; n < 50; ++n )
        discarded += fixture.deliver( "\x1b[6n\x1b[c" ).discardedReplyBytes;
    CHECK( discarded > 0 );
    CHECK( fixture.controller.state().suppressedReplyBytes == discarded );
    CHECK( fixture.controller.state().lifecycle == Lifecycle::Attached );
    CHECK( fixture.controller.state().complete );
}

TEST_CASE( "A model resource limit freezes an incomplete projection",
           "[terminal][UT02a][controller]" )
{
    Fixture fixture;
    fixture.deliver( "before" );
    const auto frozen = fixture.controller.snapshot( 0, 60, 0 );
    QByteArray osc( "\x1b]2;" );
    osc.append( QByteArray( 65536 - osc.size(), 'x' ) );
    REQUIRE( fixture.controller.accept( fixture.make( osc ) ).status == Status::Ok );
    ++fixture.sequence;
    fixture.offset += quint64( osc.size() );
    Advance step;
    do
        step = fixture.controller.advance();
    while ( !step.acknowledgedSequence && step.needsContinuation );
    QByteArray more( 1000, 'y' );
    REQUIRE( fixture.controller.accept( fixture.make( more ) ).status == Status::Ok );
    do
        step = fixture.controller.advance();
    while ( !step.acknowledgedSequence && step.needsContinuation );
    CHECK( step.result.status == Status::ResourceLimit );
    REQUIRE( step.acknowledgedSequence );
    const auto state = fixture.controller.state();
    CHECK( state.lifecycle == Lifecycle::Failed );
    CHECK_FALSE( state.complete );
    CHECK( state.reason == QStringLiteral( "resource_limit" ) );
    CHECK( state.retainedBytes == 0 );
    // No further bytes are admitted, and the last valid screen stays readable.
    ++fixture.sequence;
    fixture.offset += quint64( more.size() );
    CHECK( fixture.controller.accept( fixture.make( "z" ) ).status == Status::ResourceLimit );
    CHECK( fixture.row( 0 ).startsWith( "before" ) );
    const auto page = fixture.controller.snapshot( 0, 60, 0 );
    CHECK( page.cells.size() == frozen.cells.size() );
    CHECK( page.result.status == Status::ResourceLimit );
    CHECK_FALSE( page.result.reason.isEmpty() );
}

TEST_CASE( "Reader overflow marks the projection incomplete", "[terminal][UT02a][controller]" )
{
    Fixture fixture;
    fixture.deliver( "kept" );
    fixture.controller.fail( QStringLiteral( "resource_limit" ) );
    const auto state = fixture.controller.state();
    CHECK( state.lifecycle == Lifecycle::Failed );
    CHECK_FALSE( state.complete );
    CHECK( state.reason == QStringLiteral( "resource_limit" ) );
    CHECK( fixture.controller.accept( fixture.make( "late" ) ).status == Status::ResourceLimit );
    CHECK( fixture.row( 0 ).startsWith( "kept" ) );
    // Pages report the failure too, with the cells still readable.
    const auto page = fixture.controller.snapshot( 0, 60, 0 );
    CHECK( page.result.status == Status::ResourceLimit );
    CHECK( page.result.reason == QStringLiteral( "resource_limit" ) );
    CHECK_FALSE( page.cells.isEmpty() );
}

TEST_CASE( "A failure without a reason still reports one", "[terminal][UT02a][controller]" )
{
    Fixture fixture;
    fixture.deliver( "x" );
    fixture.controller.fail( {} );
    CHECK( fixture.controller.state().reason == QStringLiteral( "resource_limit" ) );
    const auto page = fixture.controller.snapshot( 0, 20, 0 );
    CHECK( page.result.status == Status::ResourceLimit );
    CHECK( page.result.reason == QStringLiteral( "resource_limit" ) );
}

TEST_CASE( "A failure reason is bounded and owned", "[terminal][UT02a][controller]" )
{
    Fixture fixture;
    QString storage( 1000, QLatin1Char( 'r' ) );
    fixture.controller.fail( QString::fromRawData( storage.constData(), storage.size() ) );
    storage.fill( QLatin1Char( 'x' ) );
    const auto reason = fixture.controller.state().reason;
    CHECK( reason.size() == TerminalController::MaxReasonLength );
    CHECK( reason == QString( TerminalController::MaxReasonLength, QLatin1Char( 'r' ) ) );
    CHECK( fixture.controller.snapshot( 0, 20, 0 ).result.reason == reason );
}

TEST_CASE( "A delivery dropped by fail or close still returns its credit once",
           "[terminal][UT02a][controller]" )
{
    for ( const bool viaClose : { false, true } ) {
        Fixture fixture;
        REQUIRE( fixture.controller.accept( fixture.make( QByteArray( 1000, 'x' ) ) ).status
                 == Status::Ok );
        // One quantum consumed, the rest still held between continuation turns.
        REQUIRE( fixture.controller.advance().needsContinuation );
        if ( viaClose )
            fixture.controller.close( epoch );
        else
            fixture.controller.fail( QStringLiteral( "resource_limit" ) );
        const auto step = fixture.controller.advance();
        REQUIRE( step.acknowledgedSequence );
        CHECK( *step.acknowledgedSequence == 1 );
        CHECK_FALSE( step.needsContinuation );
        CHECK_FALSE( fixture.controller.advance().acknowledgedSequence );
        CHECK_FALSE( fixture.controller.state().complete );
    }
}

TEST_CASE( "Close freezes the screen as history and refuses later bytes",
           "[terminal][UT02a][controller]" )
{
    Fixture fixture;
    fixture.deliver( "last line" );
    fixture.controller.close( { epoch.endpointId, epoch.generation + 1 } );
    CHECK( fixture.controller.state().lifecycle == Lifecycle::Attached );
    REQUIRE( fixture.controller.accept( fixture.make( "pending" ) ).status == Status::Ok );
    fixture.controller.close( epoch );
    const auto state = fixture.controller.state();
    CHECK( state.lifecycle == Lifecycle::Historical );
    // "pending" was admitted but never consumed: the history is not complete.
    CHECK_FALSE( state.complete );
    CHECK( state.reason == QStringLiteral( "closed_with_pending_bytes" ) );
    CHECK( state.admittedBytes > state.consumedBytes );
    // Pages of the incomplete history say so too.
    CHECK( fixture.controller.snapshot( 0, 20, 0 ).result.status == Status::ResourceLimit );
    CHECK( fixture.controller.snapshot( 0, 20, 0 ).result.reason
           == QStringLiteral( "closed_with_pending_bytes" ) );
    CHECK( state.retainedBytes == 0 );
    CHECK( state.retainedChunks == 0 );
    // The dropped delivery's credit comes back once, then nothing more.
    const auto credit = fixture.controller.advance().acknowledgedSequence;
    REQUIRE( credit );
    CHECK( *credit == fixture.sequence );
    CHECK_FALSE( fixture.controller.advance().acknowledgedSequence );
    CHECK( fixture.row( 0 ).startsWith( "last line" ) );
    ++fixture.sequence;
    fixture.offset += 7;
    CHECK( fixture.controller.accept( fixture.make( "after" ) ).status == Status::StaleGeneration );
    CHECK( fixture.controller.resize( { 40, 10 } ).status == Status::InvalidRequest );
    // A late overflow notice keeps the history but withdraws the completeness claim.
    fixture.controller.fail( QStringLiteral( "resource_limit" ) );
    CHECK( fixture.controller.state().lifecycle == Lifecycle::Historical );
    CHECK_FALSE( fixture.controller.state().complete );
    // The first recorded loss keeps its reason.
    CHECK( fixture.controller.state().reason == QStringLiteral( "closed_with_pending_bytes" ) );
    CHECK( fixture.row( 0 ).startsWith( "last line" ) );
}

TEST_CASE( "A reconnect starts a fresh controller with an empty screen",
           "[terminal][UT02a][controller]" )
{
    Fixture fixture;
    fixture.deliver( "old" );
    fixture.controller.close( epoch );
    // Everything admitted was consumed before the close: the history stays complete.
    CHECK( fixture.controller.state().complete );
    const Epoch next{ epoch.endpointId, epoch.generation + 1 };
    TerminalController fresh( next, QStringLiteral( "attachment-2" ), { 20, 3 } );
    REQUIRE( fresh.markAttached( next ).status == Status::Ok );
    CHECK( fresh.state().admittedBytes == 0 );
    auto page = fresh.snapshot( 0, 20, 0 );
    QString text;
    for ( const auto& cell : page.cells )
        text += cell.text;
    CHECK( text.trimmed().isEmpty() );
    // A delivery from the old connection never reaches the new one.
    CHECK( fresh.accept( fixture.make( "stale" ) ).status == Status::StaleGeneration );
}

TEST_CASE( "Snapshot pages are bound to a revision", "[terminal][UT02a][controller]" )
{
    Fixture fixture;
    fixture.deliver( "abc" );
    const auto first = fixture.controller.snapshot( 0, 20, 0 );
    REQUIRE( first.result.status == Status::Ok );
    CHECK( first.revision == fixture.controller.state().revision );
    CHECK( first.nextCell == 20 );
    CHECK( fixture.controller.snapshot( 20, 20, first.revision ).result.status == Status::Ok );
    fixture.deliver( "d" );
    CHECK( fixture.controller.snapshot( 20, 20, first.revision ).result.status
           == Status::StaleRevision );
    CHECK( fixture.controller.snapshot( 0, 16385, 0 ).result.status == Status::InvalidRequest );
    CHECK( fixture.controller.snapshot( -1, 1, 0 ).result.status == Status::InvalidRequest );
}

TEST_CASE( "Resize validates dimensions and bumps the revision", "[terminal][UT02a][controller]" )
{
    Fixture fixture;
    const auto before = fixture.controller.state().revision;
    CHECK( fixture.controller.resize( { 0, 3 } ).status == Status::InvalidRequest );
    CHECK( fixture.controller.resize( { 1001, 3 } ).status == Status::InvalidRequest );
    CHECK( fixture.controller.resize( { 20, 501 } ).status == Status::InvalidRequest );
    CHECK( fixture.controller.state().revision == before );
    REQUIRE( fixture.controller.resize( { 1000, 500 } ).status == Status::Ok );
    CHECK( fixture.controller.state().size.columns == 1000 );
    CHECK( fixture.controller.state().revision > before );
}

TEST_CASE( "Mutations from another thread are refused", "[terminal][UT02a][controller]" )
{
    Fixture fixture;
    Status accepted = Status::Ok;
    Status resized = Status::Ok;
    Status advanced = Status::Ok;
    auto delivery = fixture.make( "x" );
    std::thread other( [ & ] {
        accepted = fixture.controller.accept( delivery ).status;
        resized = fixture.controller.resize( { 10, 10 } ).status;
        advanced = fixture.controller.advance().result.status;
    } );
    other.join();
    CHECK( accepted == Status::WrongThread );
    CHECK( resized == Status::WrongThread );
    CHECK( advanced == Status::WrongThread );
    CHECK( fixture.controller.state().admittedBytes == 0 );
}

TEST_CASE( "Lifecycle edges are refused or recorded explicitly", "[terminal][UT02a][controller]" )
{
    SECTION( "deliveries before the attachment is acknowledged" )
    {
        TerminalController controller( epoch, attachment, { 20, 3 } );
        auto delivery = QSharedPointer<RxDelivery>::create();
        delivery->epoch = epoch;
        delivery->attachmentId = attachment;
        delivery->sequence = 1;
        delivery->bytes = "early";
        const auto refused = controller.accept( delivery );
        CHECK( refused.status == Status::InvalidRequest );
        CHECK( refused.reason == QStringLiteral( "not_attached" ) );
        CHECK( controller.state().admittedBytes == 0 );
    }
    SECTION( "a close while attaching keeps a complete empty history" )
    {
        TerminalController controller( epoch, attachment, { 20, 3 } );
        controller.close( epoch );
        CHECK( controller.state().lifecycle == Lifecycle::Historical );
        CHECK( controller.state().complete );
        CHECK( controller.markAttached( epoch ).status == Status::InvalidRequest );
        CHECK( controller.state().lifecycle == Lifecycle::Historical );
    }
    SECTION( "a failure while attaching" )
    {
        TerminalController controller( epoch, attachment, { 20, 3 } );
        controller.fail( QStringLiteral( "resource_limit" ) );
        CHECK( controller.state().lifecycle == Lifecycle::Failed );
        CHECK_FALSE( controller.state().complete );
        CHECK( controller.markAttached( epoch ).status == Status::InvalidRequest );
    }
    SECTION( "an invalid initial size reports no size" )
    {
        TerminalController controller( epoch, attachment, { 0, 3 } );
        CHECK( controller.state().lifecycle == Lifecycle::Failed );
        CHECK( controller.state().size.columns == 0 );
        CHECK( controller.state().size.rows == 0 );
        CHECK_FALSE( controller.state().reason.isEmpty() );
    }
}

TEST_CASE( "Close and fail from another thread change nothing", "[terminal][UT02a][controller]" )
{
    Fixture fixture;
    fixture.deliver( "kept" );
    std::thread other( [ & ] {
        fixture.controller.close( epoch );
        fixture.controller.fail( QStringLiteral( "resource_limit" ) );
    } );
    other.join();
    CHECK( fixture.controller.state().lifecycle == Lifecycle::Attached );
    CHECK( fixture.controller.state().complete );
}

TEST_CASE( "A bounded reason never splits a surrogate pair", "[terminal][UT02a][controller]" )
{
    Fixture fixture;
    // 63 ASCII characters, then a character outside the BMP across the 64-unit bound.
    QString reason( TerminalController::MaxReasonLength - 1, QLatin1Char( 'a' ) );
    reason += QString::fromUcs4( U"\U0001F600" );
    reason += QStringLiteral( "tail" );
    fixture.controller.fail( reason );
    const auto kept = fixture.controller.state().reason;
    CHECK( kept.size() == TerminalController::MaxReasonLength - 1 );
    CHECK_FALSE( kept.back().isHighSurrogate() );
}
