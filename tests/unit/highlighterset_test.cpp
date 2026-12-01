// SPDX-License-Identifier: GPL-3.0-or-later
#include <catch2/catch.hpp>

#include <QColor>
#include <QCoreApplication>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QSettings>
#include <QSignalSpy>
#include <QStringList>
#include <QTemporaryDir>
#include <QThread>
#include <QVariant>

#include <limits>
#include <utility>
#include <vector>

#include "containers.h"
#include "highlightedmatch.h"
#include "highlighterset.h"

TEST_CASE( "A highlighter's color variance is clamped when it is read (#170)", "[highlighter]" )
{
    // An imported or hand-edited highlighters file can carry any value; the editor offers only
    // 5 to 99. A negative one put the colour distribution's bounds in the wrong order and a huge
    // one overflowed them: undefined behaviour once "Variate colors" and "Match only" are on.
    const std::vector<std::pair<QVariant, int>> cases{
        { -5, 0 },
        { std::numeric_limits<int>::min(), 0 },
        { std::numeric_limits<int>::max(), Highlighter::MaxColorVariance },
        { 101, Highlighter::MaxColorVariance },
        { 0, 0 },
        { 40, 40 },
        { Highlighter::MaxColorVariance, Highlighter::MaxColorVariance },
    };
    QTemporaryDir temp;
    REQUIRE( temp.isValid() );
    QSettings settings( temp.filePath( "highlighters.ini" ), QSettings::IniFormat );
    for ( const auto& [ stored, expected ] : cases ) {
        INFO( "stored color_variance " << stored.toString().toStdString() );
        settings.setValue( "regexp", "match" );
        settings.setValue( "match_only", true );
        settings.setValue( "variate_colors", true );
        settings.setValue( "color_variance", stored );
        settings.setValue( "fore_colour", "#ff102030" );
        settings.setValue( "back_colour", "#ffc0d0e0" );
        Highlighter highlighter;
        highlighter.retrieveFromStorage( settings );
        CHECK( highlighter.colorVariance() == expected );

        // Highlighting a match varies its colours within the clamped range.
        klogg::vector<HighlightedMatch> matches;
        REQUIRE( highlighter.matchLine( "a match here", matches ) );
        REQUIRE( matches.size() == 1 );
        CHECK( matches.front().foreColor().isValid() );
        CHECK( matches.front().backColor().isValid() );
    }
}

namespace {
HighlighterSet makeSet( const QStringList& patterns )
{
    auto set = HighlighterSet::createNewSet( QStringLiteral( "background" ) );
    for ( const auto& pattern : patterns ) {
        set.highlighters().append(
            Highlighter( pattern, false, false, QColor( "#ff102030" ), QColor( "#ffc0d0e0" ) ) );
    }
    return set;
}

HighlighterMatchType match( const HighlighterSet& set, const QString& line )
{
    HighlightedMatchRanges matches;
    return set.matchLine( line, matches );
}
} // namespace

TEST_CASE( "A highlighter set compiles in the background and then highlights (#246)",
           "[highlighter]" )
{
    const auto set = makeSet( { "alpha", "beta[0-9]+" } );
    QSignalSpy finished( &HighlighterCompilation::instance(), &HighlighterCompilation::finished );

    set.compileInBackground();
    // The result arrives through this thread's event loop: until then a line is not
    // highlighted, however long the worker took, and nothing compiles on this thread.
    QThread::msleep( 50 );
    CHECK( set.isCompilePending() );
    CHECK( match( set, "alpha" ) == HighlighterMatchType::NoMatch );

    // Once delivered, the views are told (on the notifier's thread) to paint again.
    set.waitForCompilation();
    CHECK( finished.count() >= 1 );
    CHECK( match( set, "alpha" ) == HighlighterMatchType::LineMatch );
    CHECK( match( set, "a beta42 line" ) == HighlighterMatchType::LineMatch );
    CHECK( match( set, "gamma" ) == HighlighterMatchType::NoMatch );
    CHECK_FALSE( set.isCompilePending() );
}

TEST_CASE( "Copies of a set share its background compilation (#246)", "[highlighter]" )
{
    const auto set = makeSet( { "one", "two" } );
    set.compileInBackground();
    const auto copy = set;
    set.waitForCompilation();
    copy.waitForCompilation();
    // Each copy takes the whole result: the match maps to the right highlighter in both.
    CHECK( match( set, "two" ) == HighlighterMatchType::LineMatch );
    CHECK( match( copy, "two" ) == HighlighterMatchType::LineMatch );
    CHECK( match( copy, "one" ) == HighlighterMatchType::LineMatch );
    CHECK( match( copy, "three" ) == HighlighterMatchType::NoMatch );
}

TEST_CASE( "A changed set drops a running compilation of its old patterns (#246)",
           "[highlighter]" )
{
    auto set = makeSet( { "old" } );
    set.compileInBackground();
    set.highlighters().clear();
    set.highlighters().append(
        Highlighter( "new", false, false, QColor( "#ff102030" ), QColor( "#ffc0d0e0" ) ) );
    set.invalidateCompiled();
    set.compileInBackground();
    set.waitForCompilation();
    CHECK( match( set, "new" ) == HighlighterMatchType::LineMatch );
    CHECK( match( set, "old" ) == HighlighterMatchType::NoMatch );
}

namespace {
klogg::vector<RegularExpressionPattern> patternsOf( const char* text )
{
    return { RegularExpressionPattern( QString::fromLatin1( text ) ) };
}

// Runs this thread's event loop (which delivers the results) until `job` is finished.
bool waitForJob( const std::shared_ptr<HighlighterCompileJob>& job )
{
    QElapsedTimer timer;
    timer.start();
    while ( !job->finished && timer.elapsed() < 60000 ) {
        QCoreApplication::processEvents( QEventLoop::AllEvents );
        QThread::msleep( 5 );
    }
    return job->finished;
}

// Waits until no compilation runs: a job requested now starts at once once it finishes.
void drainCompilations()
{
    const auto drain = std::make_shared<HighlighterCompileJob>();
    HighlighterCompilation::instance().request( drain, patternsOf( "drain" ) );
    REQUIRE( waitForJob( drain ) );
}
} // namespace

TEST_CASE( "Background highlighter compilations are coalesced (#246)", "[highlighter]" )
{
    // While one compilation runs, only the newest of the requests made meanwhile starts: quick
    // set toggles must not queue one (possibly multi-second) compilation each.
    drainCompilations();
    auto& compilation = HighlighterCompilation::instance();
    auto job = [] { return std::make_shared<HighlighterCompileJob>(); };
    const auto patterns = patternsOf;
    const auto first = job();
    const auto superseded = job();
    const auto newest = job();
    compilation.request( first, patterns( "first" ) );
    compilation.request( superseded, patterns( "second" ) );
    compilation.request( newest, patterns( "third" ) );

    // The superseded request is done at once, without a result (its owner compiles on demand).
    CHECK( superseded->finished );
    CHECK_FALSE( superseded->expression );

    REQUIRE( waitForJob( newest ) );
    REQUIRE( first->finished );
    CHECK( first->expression );
    CHECK( newest->expression );
}

TEST_CASE( "A set whose background compilation was superseded still highlights (#246)",
           "[highlighter]" )
{
    const auto set = makeSet( { "kept" } );
    set.compileInBackground();
    const auto copy = set; // shares the job
    // Two newer requests: the copy's job, if still waiting, is superseded by them.
    auto& compilation = HighlighterCompilation::instance();
    const auto other = std::make_shared<HighlighterCompileJob>();
    const auto newer = std::make_shared<HighlighterCompileJob>();
    compilation.request( other, patternsOf( "other" ) );
    compilation.request( newer, patternsOf( "newer" ) );
    copy.waitForCompilation();
    CHECK( match( copy, "kept" ) == HighlighterMatchType::LineMatch );
    // Leave no compilation running for the tests after this one.
    REQUIRE( waitForJob( newer ) );
}

TEST_CASE( "A highlighter's color variance set out of range is clamped (#170)", "[highlighter]" )
{
    Highlighter highlighter( "match", false, true, QColor( "#ff102030" ), QColor( "#ffc0d0e0" ) );
    highlighter.setVariateColors( true );
    highlighter.setColorVariance( -1 );
    CHECK( highlighter.colorVariance() == 0 );
    highlighter.setColorVariance( std::numeric_limits<int>::max() );
    CHECK( highlighter.colorVariance() == Highlighter::MaxColorVariance );
    highlighter.setColorVariance( 25 );
    CHECK( highlighter.colorVariance() == 25 );
    klogg::vector<HighlightedMatch> matches;
    REQUIRE( highlighter.matchLine( "one match", matches ) );
    REQUIRE( matches.size() == 1 );
    CHECK( matches.front().foreColor().isValid() );
    CHECK( matches.front().backColor().isValid() );
}
