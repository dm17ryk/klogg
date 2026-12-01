// SPDX-License-Identifier: GPL-3.0-or-later
#include <catch2/catch.hpp>

#include <QColor>
#include <QCoreApplication>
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

    // The views are told, on the thread the notifier lives in, to paint again.
    REQUIRE( finished.wait( 5000 ) );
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

TEST_CASE( "Background highlighter compilations are coalesced (#246)", "[highlighter]" )
{
    // While one compilation runs, only the newest of the requests made meanwhile starts: quick
    // set toggles must not queue one (possibly multi-second) compilation each.
    auto& compilation = HighlighterCompilation::instance();
    auto job = [] { return std::make_shared<HighlighterCompileJob>(); };
    auto patterns = []( const char* text ) {
        return klogg::vector<RegularExpressionPattern>{ RegularExpressionPattern( QString::fromLatin1( text ) ) };
    };
    const auto first = job();
    const auto superseded = job();
    const auto newest = job();
    compilation.request( first, patterns( "first" ) );
    compilation.request( superseded, patterns( "second" ) );
    compilation.request( newest, patterns( "third" ) );

    // The superseded request is done at once, without a result (its owner compiles on demand).
    CHECK( superseded->finished );
    CHECK_FALSE( superseded->expression );

    for ( auto attempt = 0; attempt < 500 && !newest->finished; ++attempt ) {
        QCoreApplication::processEvents( QEventLoop::AllEvents, 10 );
    }
    REQUIRE( first->finished );
    REQUIRE( newest->finished );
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
    for ( const auto* text : { "other", "newer" } ) {
        compilation.request( std::make_shared<HighlighterCompileJob>(),
                             { RegularExpressionPattern( QString::fromLatin1( text ) ) } );
    }
    copy.waitForCompilation();
    CHECK( match( copy, "kept" ) == HighlighterMatchType::LineMatch );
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
