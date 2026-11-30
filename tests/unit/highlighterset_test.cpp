// SPDX-License-Identifier: GPL-3.0-or-later
#include <catch2/catch.hpp>

#include <QColor>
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
    // Until the compilation is done a line is not highlighted, and nothing compiles here.
    for ( auto pending = true; pending; ) {
        // The compilation can finish between the two calls: only a match while it was still
        // running before the call would mean a compilation on this thread.
        const auto wasPending = set.isCompilePending();
        const auto result = match( set, "alpha" );
        if ( wasPending && result != HighlighterMatchType::NoMatch ) {
            CHECK_FALSE( set.isCompilePending() );
        }
        pending = result == HighlighterMatchType::NoMatch;
        QThread::msleep( 1 );
    }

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
