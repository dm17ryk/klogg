/*
 * Copyright (C) 2021 Anton Filimonov and other contributors
 *
 * This file is part of klogg.
 *
 * klogg is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 *
 * klogg is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with klogg.  If not, see <http://www.gnu.org/licenses/>.
 */

#include <catch2/catch.hpp>

#include "booleanparser.h"
#include "hsregularexpression.h"
#include "regularexpression.h"

SCENARIO( "Pattern matcher in boolean mode", "[patternmatcher]" )
{
    std::string_view matchLine = "\"This\" is matching pattern";

    WHEN( "Using single pattern" )
    {
        RegularExpression expression(
            RegularExpressionPattern( "\"matching\"", false, false, true, true ) );
        const auto matcher = expression.createMatcher();
        REQUIRE( matcher->hasMatch( matchLine ) );
    }

    WHEN( "Using complex pattern" )
    {
        RegularExpression expression(
            RegularExpressionPattern( "\"not_match\" | \"match\"", false, false, true, true ) );
        const auto matcher = expression.createMatcher();
        REQUIRE( matcher->hasMatch( matchLine ) );
    }

    WHEN( "Using complex pattern with ()" )
    {
        RegularExpression expression( RegularExpressionPattern(
            "(\"not_match\" | \"match\") & !(\"pattern\")", false, false, true, false ) );
        REQUIRE( expression.isValid() );
        const auto matcher = expression.createMatcher();
        REQUIRE_FALSE( matcher->hasMatch( matchLine ) );
        // And it matches a line without the negated part (#341), so the check above is not
        // passed by an expression that matches nothing.
        REQUIRE( matcher->hasMatch( "\"This\" is matching text" ) );
    }

    WHEN( "Using pattern with escaped quotes" )
    {
        RegularExpression expression(
            RegularExpressionPattern( "\"\\\"This\\\"\"", false, false, true, false ) );
        const auto matcher = expression.createMatcher();
        REQUIRE( matcher->hasMatch( matchLine ) );
    }

    WHEN( "Using pattern with not matched quotes" )
    {
        RegularExpression expression(
            RegularExpressionPattern( "\"not_match\" | \"match", false, false, true, false ) );

        REQUIRE_FALSE( expression.isValid() );
    }
}

SCENARIO( "Boolean combinations still work with multi-pattern matching", "[patternmatcher]" )
{
    std::string_view lineMatchAnd = "foo ... bar";
    std::string_view lineNoAnd = "foo only";
    std::string_view lineNot = "keep this line";

    GIVEN( "A boolean AND expression with two subpatterns" )
    {
        RegularExpression expression(
            RegularExpressionPattern( "\"foo\" & \"bar\"", false, false, true, false ) );
        REQUIRE( expression.isValid() );

        const auto matcher = expression.createMatcher();
        THEN( "Both tokens must be present" )
        {
            REQUIRE( matcher->hasMatch( lineMatchAnd ) );
            REQUIRE_FALSE( matcher->hasMatch( lineNoAnd ) );
        }
    }

    GIVEN( "A boolean OR expression" )
    {
        RegularExpression expression(
            RegularExpressionPattern( "\"foo\" | \"bar\"", false, false, true, false ) );
        REQUIRE( expression.isValid() );

        const auto matcher = expression.createMatcher();
        THEN( "Either token is sufficient" )
        {
            REQUIRE( matcher->hasMatch( lineMatchAnd ) );
            REQUIRE( matcher->hasMatch( lineNoAnd ) );
            REQUIRE_FALSE( matcher->hasMatch( lineNot ) );
        }
    }

    GIVEN( "A boolean XOR expression" )
    {
        RegularExpression expression(
            RegularExpressionPattern( "\"foo\" xor \"bar\"", false, false, true, false ) );
        REQUIRE( expression.isValid() );

        const auto matcher = expression.createMatcher();
        THEN( "Exactly one token present matches" )
        {
            REQUIRE( matcher->hasMatch( lineNoAnd ) );          // only foo
            REQUIRE_FALSE( matcher->hasMatch( lineMatchAnd ) ); // foo and bar
            REQUIRE_FALSE( matcher->hasMatch( lineNot ) );      // none
        }
    }
}

SCENARIO( "Boolean negation with ! or a bare not matches, combined with & and | (#341)",
          "[patternmatcher]" )
{
    // exprtk has no ! and takes not only as not(x): "socket" & !"peer" compiled as a Hyperscan
    // combination, reported itself valid, and matched no line at all.
    struct Case {
        const char* expression;
        const char* line;
        bool matches;
    };
    const Case cases[] = {
        { R"("socket" & !"peer")", "socket 3 closed", true },
        { R"("socket" & !"peer")", "socket 3 peer reset", false },
        { R"("socket" & !"peer")", "nothing here", false },
        { R"(!"peer" & "socket")", "socket 3 closed", true },
        { R"("socket" and not "peer")", "socket 3 closed", true },
        { R"("socket" and not "peer")", "socket 3 peer reset", false },
        { R"("socket" & not("peer"))", "socket 3 closed", true },
        { R"("socket" & not("peer"))", "socket 3 peer reset", false },
        { R"("socket" & !("peer" | "reset"))", "socket 3 closed", true },
        { R"("socket" & !("peer" | "reset"))", "socket 3 reset", false },
        { R"(!"peer" | "reset")", "socket 3 closed", true },
        { R"(!"peer" | "reset")", "peer reset", true },
        { R"(!"peer" | "reset")", "peer gone", false },
        { R"(!!"socket" & "closed")", "socket 3 closed", true },
        { R"(!!"socket" & "closed")", "port 3 closed", false },
        { R"(!"peer")", "socket 3 closed", true },
        { R"(!"peer")", "peer gone", false },
        { R"(("not_match" | "match") & !("pattern"))", R"("This" is matching pattern)", false },
        { R"(("not_match" | "match") & !("pattern"))", R"("This" is matching text)", true },
    };
    for ( const auto& c : cases ) {
        INFO( c.expression << " on " << c.line );
        const RegularExpression expression(
            RegularExpressionPattern( c.expression, false, false, true, false ) );
        INFO( expression.errorString().toStdString() );
        REQUIRE( expression.isValid() );
        CHECK( expression.createMatcher()->hasMatch( c.line ) == c.matches );
    }
}

SCENARIO( "A Boolean expression the evaluator cannot compile is invalid, even with a Hyperscan "
          "combination (#341)",
          "[patternmatcher]" )
{
    // A negation with nothing to negate: the search says so instead of matching no line.
    const RegularExpression expression(
        RegularExpressionPattern( R"("socket" & !)", false, false, true, false ) );
    CHECK_FALSE( expression.isValid() );
    CHECK_FALSE( expression.errorString().isEmpty() );
}

TEST_CASE( "Each negation is written as exprtk's not(...) (#341)", "[patternmatcher]" )
{
    CHECK( booleanExpressionForEvaluator( "p_0 & !p_1" ) == "(p_0 and not(p_1))" );
    CHECK( booleanExpressionForEvaluator( "not p_0 and p_1" ) == "(not(p_0) and p_1)" );
    CHECK( booleanExpressionForEvaluator( "!(p_0 | p_1)&p_2" ) == "(not((p_0 or p_1)) and p_2)" );
    CHECK( booleanExpressionForEvaluator( "not(p_0)" ) == "not(p_0)" );
    CHECK( booleanExpressionForEvaluator( "!!p_0" ) == "not(not(p_0))" );
    // An expression that does not parse keeps its operators, so exprtk reports the error.
    CHECK( booleanExpressionForEvaluator( "p_0 & !" ) == "p_0 & !" );
}

TEST_CASE( "xor, nand, nor and xnor reach the evaluator as and, or and not (#356)",
           "[patternmatcher]" )
{
    CHECK( booleanExpressionForEvaluator( "p_0 nand p_1" ) == "not((p_0 and p_1))" );
    CHECK( booleanExpressionForEvaluator( "p_0 nor p_1" ) == "not((p_0 or p_1))" );
    CHECK( booleanExpressionForEvaluator( "p_0 xor p_1" )
           == "((p_0 or p_1) and not((p_0 and p_1)))" );
    CHECK( booleanExpressionForEvaluator( "p_0 xnor p_1" )
           == "not(((p_0 or p_1) and not((p_0 and p_1))))" );
    // exprtk's grouping: and binds tighter than xor.
    CHECK( booleanExpressionForEvaluator( "p_0 and p_1 xor p_2" )
           == "(((p_0 and p_1) or p_2) and not((p_0 and p_1 and p_2)))" );
    // A run of one operator stays flat, so a long chain does not nest once per term.
    CHECK( booleanExpressionForEvaluator( "p_0 or p_1 | p_2 or p_3" )
           == "(p_0 or p_1 or p_2 or p_3)" );
    CHECK( booleanExpressionForEvaluator( "p_0 xor" ) == "p_0 xor" );
    // Nesting past the writer's limit is left as typed, for exprtk to accept or refuse.
    const std::string deep = std::string( 150, '(' ) + "p_0" + std::string( 150, ')' );
    CHECK( booleanExpressionWithAndOrNot( deep ).empty() );
}

SCENARIO( "A long flat or chain still compiles (#356)", "[patternmatcher]" )
{
    // One pair of parentheses per term would nest 200 deep, past exprtk's stack-depth limit.
    QString search;
    for ( int term = 0; term < 200; ++term ) {
        const auto separator = term == 0 ? QString() : QStringLiteral( " or " );
        search += QStringLiteral( "%1\"t%2x\"" ).arg( separator ).arg( term );
    }
    const RegularExpression expression(
        RegularExpressionPattern( search, false, false, true, false ) );
    INFO( expression.errorString().toStdString() );
    REQUIRE( expression.isValid() );
    const auto matcher = expression.createMatcher();
    CHECK( matcher->hasMatch( "line with t199x" ) );
    CHECK_FALSE( matcher->hasMatch( "line with t200x" ) );
}

SCENARIO( "Chained and mixed xor, nand, nor and xnor searches compile and match (#356)",
          "[patternmatcher]" )
{
    // Our exprtk build rejected these with "ERR015 - General parsing error at token: 'xor'".
    struct Case {
        const char* expression;
        const char* line;
        bool matches;
    };
    const Case cases[] = {
        { R"("foo" xor "bar" xor "baz")", "foo and bar and baz", true },
        { R"("foo" xor "bar" xor "baz")", "foo and bar", false },
        { R"("foo" xor "bar" xor "baz")", "baz only", true },
        { R"("foo" xor "bar" xor "baz")", "neither", false },
        { R"(("foo" xor "bar") xor "baz")", "foo and bar and baz", true },
        { R"(("foo" xor "bar") xor "baz")", "foo and bar", false },
        { R"("foo" and "bar" xor "baz")", "foo and bar", true },
        { R"("foo" and "bar" xor "baz")", "foo and bar and baz", false },
        { R"("foo" and "bar" xor "baz")", "baz only", true },
        { R"("foo" and "bar" xor "baz")", "foo only", false },
        { R"("foo" nand "bar" or "baz")", "foo and bar", false },
        { R"("foo" nand "bar" or "baz")", "foo and bar and baz", true },
        { R"("foo" nand "bar" or "baz")", "neither", true },
        { R"("foo" nor "bar" nor "baz")", "neither", false },
        { R"("foo" nor "bar" nor "baz")", "baz only", false },
        { R"("foo" nor "bar" nor "baz")", "foo only", true },
        { R"("foo" xnor "bar" xnor "baz")", "neither", false },
        { R"("foo" xnor "bar" xnor "baz")", "foo only", true },
        { R"("foo" xnor "bar" xnor "baz")", "foo and bar and baz", true },
        // More than four leaves: the evaluator is asked per line instead of precomputed.
        { R"("a1" xor "a2" xor "a3" xor "a4" xor "a5")", "a1 a3 a5", true },
        { R"("a1" xor "a2" xor "a3" xor "a4" xor "a5")", "a1 a2", false },
    };
    for ( const auto& c : cases ) {
        INFO( c.expression << " on " << c.line );
        const RegularExpression expression(
            RegularExpressionPattern( c.expression, false, false, true, false ) );
        INFO( expression.errorString().toStdString() );
        REQUIRE( expression.isValid() );
#ifdef KLOGG_HAS_HS
        CHECK( expression.hasHsCombination() );
#endif
        CHECK( expression.createMatcher()->hasMatch( c.line ) == c.matches );
    }
}

TEST_CASE( "Boolean operators become a Hyperscan combination with exprtk's grouping (#350)",
           "[patternmatcher]" )
{
    const auto combinationOf = []( const char* search ) {
        QString expression = QString::fromUtf8( search );
        const auto leaves
            = parseBooleanExpressions( expression, false, false, MatchMode::Contains );
        return booleanExpressionForHsCombination( expression, leaves );
    };

    CHECK( combinationOf( R"("a" & "b")" ) == "(0&1)" );
    CHECK( combinationOf( R"("a" or "b")" ) == "(0|1)" );
    // Blanket text replaces made these n&, n|, x| and xn|, which Hyperscan rejects.
    CHECK( combinationOf( R"("a" nand "b")" ) == "(!(0&1))" );
    CHECK( combinationOf( R"("a" nor "b")" ) == "(!(0|1))" );
    CHECK( combinationOf( R"("a" xor "b")" ) == "((0|1)&(!(0&1)))" );
    CHECK( combinationOf( R"("a" xnor "b")" ) == "(!((0|1)&(!(0&1))))" );
    // exprtk binds and, & and nand tighter than or, |, nor, xor and xnor, left to right.
    CHECK( combinationOf( R"("a" and "b" or "c")" ) == "((0&1)|2)" );
    CHECK( combinationOf( R"("a" or "b" and "c")" ) == "(0|(1&2))" );
    // A run of one operator stays flat (#356): (0&1)&2 is written 0&1&2.
    CHECK( combinationOf( R"("a" & "b" xor "c")" ) == "(((0&1)|2)&(!(0&1&2)))" );
    CHECK( combinationOf( R"("a" | "b" | "c" | "d")" ) == "(0|1|2|3)" );
    // A grouped xor chain.
    CHECK( combinationOf( R"(("a" xor "b") xor "c")" )
           == "((((0|1)&(!(0&1)))|2)&(!((0|1)&(!(0&1))&2)))" );
    CHECK( combinationOf( R"(!"a" & ("b" | not "c"))" ) == "((!0)&(1|(!2)))" );
    CHECK( combinationOf( R"(not("a") and "b")" ) == "((!0)&1)" );
    // Every negation sits in its own parentheses: Hyperscan misreads two ! in a row.
    CHECK( combinationOf( R"(not not "a" and "b")" ) == "((!(!0))&1)" );
    CHECK( combinationOf( R"("a" and !!"b")" ) == "(0&(!(!1)))" );
    CHECK( combinationOf( R"(!("a" nand "b") | "c")" ) == "((!(!(0&1)))|2)" );
    // No combination for an expression the evaluator rejects as well.
    CHECK( combinationOf( R"("a" & !)" ).empty() );
    CHECK( combinationOf( R"(("a" & "b")" ).empty() );
}

SCENARIO( "xor, nand, nor and xnor searches get a Hyperscan combination and keep their results "
          "(#350)",
          "[patternmatcher]" )
{
    struct Case {
        const char* expression;
        const char* line;
        bool matches;
    };
    const Case cases[] = {
        { R"("foo" xor "bar")", "foo only", true },
        { R"("foo" xor "bar")", "bar only", true },
        { R"("foo" xor "bar")", "foo and bar", false },
        { R"("foo" xor "bar")", "neither", false },
        { R"("foo" nand "bar")", "foo and bar", false },
        { R"("foo" nand "bar")", "foo only", true },
        { R"("foo" nand "bar")", "neither", true },
        { R"("foo" nor "bar")", "neither", true },
        { R"("foo" nor "bar")", "foo only", false },
        { R"("foo" nor "bar")", "bar only", false },
        { R"("foo" xnor "bar")", "foo and bar", true },
        { R"("foo" xnor "bar")", "neither", true },
        { R"("foo" xnor "bar")", "foo only", false },
        { R"("foo" & "bar" xor "baz")", "foo and bar", true },
        { R"("foo" & "bar" xor "baz")", "foo and bar and baz", false },
        { R"("foo" & "bar" xor "baz")", "foo and baz", true },
        { R"("foo" & "bar" xor "baz")", "foo only", false },
        { R"("foo" and not not "bar")", "foo and bar", true },
        { R"("foo" and not not "bar")", "foo only", false },
        { R"(!("foo" nand "bar") | "baz")", "foo and bar", true },
        { R"(!("foo" nand "bar") | "baz")", "foo only", false },
        { R"(!("foo" nand "bar") | "baz")", "baz only", true },
    };
    for ( const auto& c : cases ) {
        INFO( c.expression << " on " << c.line );
        const RegularExpression expression(
            RegularExpressionPattern( c.expression, false, false, true, false ) );
        INFO( expression.errorString().toStdString() );
        REQUIRE( expression.isValid() );
#ifdef KLOGG_HAS_HS
        CHECK( expression.hasHsCombination() );
#endif
        CHECK( expression.createMatcher()->hasMatch( c.line ) == c.matches );
    }
}

SCENARIO( "Pattern matcher splits top level alternation", "[patternmatcher]" )
{
    std::string_view matchLine = "this line contains baz token";
    std::string_view noMatchLine = "nothing interesting here";

    RegularExpression expression(
        RegularExpressionPattern( "foo|bar|baz", false, false, false, false ) );
    REQUIRE( expression.isValid() );

    WHEN( "Line matches one of the later alternatives" )
    {
        const auto matcher = expression.createMatcher();
        REQUIRE( matcher->hasMatch( matchLine ) );
    }

    WHEN( "Line does not match any alternative" )
    {
        const auto matcher = expression.createMatcher();
        REQUIRE_FALSE( matcher->hasMatch( noMatchLine ) );
    }
}

SCENARIO( "Pattern matcher supports whole word mode", "[patternmatcher]" )
{
    const RegularExpressionPattern pattern( "INFO", true, false, false, true,
                                            MatchMode::WholeWord );
    const RegularExpression expression( pattern );
    REQUIRE( expression.isValid() );

    const auto matcher = expression.createMatcher();
    CHECK( matcher->hasMatch( "INFO connected" ) );
    CHECK( matcher->hasMatch( "[INFO] connected" ) );
    CHECK_FALSE( matcher->hasMatch( "INFORMATION connected" ) );
    CHECK_FALSE( matcher->hasMatch( "MY_INFO connected" ) );

    const auto qtPattern = static_cast<QRegularExpression>( pattern );
    CHECK( qtPattern.match( QString::fromUtf8( "INFO connected" ) ).hasMatch() );
    CHECK_FALSE( qtPattern.match( QString::fromUtf8( "INFORMATION connected" ) ).hasMatch() );

#ifdef KLOGG_HAS_HS
    const HsRegularExpression hsExpression( pattern );
    const auto acceleratedMatcher = hsExpression.createMatcher();
    CHECK_FALSE( std::holds_alternative<DefaultRegularExpressionMatcher>( acceleratedMatcher ) );
#endif
}

SCENARIO( "Whole word mode is applied to each boolean term", "[patternmatcher]" )
{
    const RegularExpressionPattern pattern( "\"foo\" & \"bar\"", true, false, true, true,
                                            MatchMode::WholeWord );
    const RegularExpression expression( pattern );
    REQUIRE( expression.isValid() );

    const auto matcher = expression.createMatcher();
    CHECK( matcher->hasMatch( "foo and bar" ) );
    CHECK_FALSE( matcher->hasMatch( "foobar and bar" ) );
    CHECK_FALSE( matcher->hasMatch( "foo and bartender" ) );
}

SCENARIO( "Pattern matcher supports visible whole line mode", "[patternmatcher]" )
{
    const RegularExpressionPattern pattern( "Connected", true, false, false, true,
                                            MatchMode::WholeLine );
    const RegularExpression expression( pattern );
    REQUIRE( expression.isValid() );

    const auto matcher = expression.createMatcher();
    CHECK( matcher->hasMatch( "Connected" ) );
    CHECK( matcher->hasMatch( "Connected\r" ) );
    CHECK_FALSE( matcher->hasMatch( "prefix Connected" ) );
    CHECK_FALSE( matcher->hasMatch( "Connected suffix" ) );

#ifdef KLOGG_HAS_HS
    const HsRegularExpression hsExpression( pattern );
    const auto acceleratedMatcher = hsExpression.createMatcher();
    CHECK_FALSE( std::holds_alternative<DefaultRegularExpressionMatcher>( acceleratedMatcher ) );
#endif
}

SCENARIO( "Whole line mode rejects boolean search", "[patternmatcher]" )
{
    const RegularExpression expression( RegularExpressionPattern(
        "\"foo\" | \"bar\"", true, false, true, true, MatchMode::WholeLine ) );

    CHECK_FALSE( expression.isValid() );
    CHECK( expression.errorString().contains( "Whole line" ) );
}

SCENARIO( "Regular expression pattern equality includes all search options", "[patternmatcher]" )
{
    RegularExpressionPattern lhs( "token", true, false, false, true, MatchMode::Contains );
    auto rhs = lhs;
    CHECK( lhs == rhs );

    rhs.isExclude = true;
    CHECK_FALSE( lhs == rhs );
    rhs = lhs;
    rhs.isBoolean = true;
    CHECK_FALSE( lhs == rhs );
    rhs = lhs;
    rhs.isPlainText = false;
    CHECK_FALSE( lhs == rhs );
    rhs = lhs;
    rhs.isPrefilter = true;
    CHECK_FALSE( lhs == rhs );
    rhs = lhs;
    rhs.matchMode = MatchMode::WholeWord;
    CHECK_FALSE( lhs == rhs );
}
