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

#include "booleanevaluator.h"

#include <cctype>
#include <string>
#include <vector>

#include "booleanparser.h"
#include "log.h"

namespace {

static constexpr size_t MaxPrecomputedPatterns = 4;
static constexpr size_t PrecomputedCombinations[] = { 0, 2, 4, 8, 16 };

bool isBitSet( unsigned num, unsigned bit )
{
    return 1 == ( ( num >> bit ) & 1 );
}

uint32_t buildPatternCombination( std::string_view variables )
{
    uint32_t combination = 0;
    for ( auto bit = 0u; bit < variables.size(); ++bit ) {
        if ( variables[ bit ] ) {
            combination = combination | ( 1u << bit );
        }
    }

    return combination;
}

// The Boolean search syntax negates with `!x`, `not x`, `!(x)` and `not(x)`, and the
// parser accepts all four, but exprtk knows `not` only as a function, `not(x)`, and has no
// `!` at all: `p_0 & !p_1` failed to compile, and the search then matched no line (#341).
// Each negation is rewritten to `not(<operand>)`, its operand being the next term: a leaf
// (p_N), a parenthesised group or another negation. So a negation binds tighter than any
// binary operator, as in the Hyperscan combination built from the same expression.
// It is used only for an expression booleanExpressionWithAndOrNot cannot parse (#356), so
// exprtk sees what the user wrote and reports the error.
class ExprtkNegationRewriter {
  public:
    explicit ExprtkNegationRewriter( const std::string& expression )
    {
        for ( size_t index = 0; index < expression.size(); ) {
            const auto c = expression[ index ];
            if ( std::isspace( static_cast<unsigned char>( c ) ) ) {
                ++index;
            }
            else if ( isWordCharacter( c ) ) {
                auto end = index;
                while ( end < expression.size() && isWordCharacter( expression[ end ] ) ) {
                    ++end;
                }
                tokens_.push_back( expression.substr( index, end - index ) );
                index = end;
            }
            else {
                tokens_.emplace_back( 1, c );
                ++index;
            }
        }
    }

    std::string rewritten()
    {
        position_ = 0;
        return sequence( false );
    }

  private:
    static bool isWordCharacter( char c )
    {
        return std::isalnum( static_cast<unsigned char>( c ) ) || c == '_';
    }

    static bool isNegation( const std::string& token )
    {
        return token == "!" || token == "not";
    }

    // The tokens up to the end, or up to the `)` that closes the current group.
    std::string sequence( bool inGroup )
    {
        std::string out;
        while ( position_ < tokens_.size() ) {
            if ( inGroup && tokens_[ position_ ] == ")" ) {
                break;
            }
            append( &out, term() );
        }
        return out;
    }

    // One term: a negation with its operand, a parenthesised group, or a single token.
    std::string term()
    {
        const auto token = tokens_[ position_++ ];
        if ( isNegation( token ) ) {
            if ( position_ >= tokens_.size() || tokens_[ position_ ] == ")" ) {
                return token; // nothing to negate: left for exprtk to refuse
            }
            return "not(" + term() + ")";
        }
        if ( token == "(" ) {
            auto inner = sequence( true );
            if ( position_ < tokens_.size() ) {
                ++position_; // the closing ')'
                return "(" + inner + ")";
            }
            return "(" + inner; // unbalanced: left for exprtk to refuse
        }
        return token;
    }

    static void append( std::string* out, const std::string& part )
    {
        if ( !out->empty() ) {
            out->push_back( ' ' );
        }
        out->append( part );
    }

    std::vector<std::string> tokens_;
    size_t position_ = 0;
};

} // namespace

std::string booleanExpressionForEvaluator( const std::string& expression )
{
    // Written with and, or and not(...) only (#356). An expression that does not parse keeps
    // its own operators, with only the negations rewritten, so exprtk reports the error.
    const auto withAndOrNot = booleanExpressionWithAndOrNot( expression );
    return withAndOrNot.empty() ? ExprtkNegationRewriter( expression ).rewritten() : withAndOrNot;
}

BooleanExpressionEvaluator::BooleanExpressionEvaluator(
    const std::string& expression, const klogg::vector<RegularExpressionPattern>& patterns )
{
    variables_.reserve( patterns.size() );

    for ( const auto& p : patterns ) {
        if ( symbols_.create_variable( p.id() ) ) {
            variables_.push_back( &symbols_.get_variable( p.id() )->ref() );
        }
    }

    expression_.register_symbol_table( symbols_ );
    const auto evaluated = booleanExpressionForEvaluator( expression );
    isValid_ = parser_.compile( evaluated, expression_ );
    if ( !isValid_ && parser_.error_count() > 0 ) {
        auto error = parser_.get_error( 0 );
        exprtk::parser_error::update_error( error, evaluated );
        errorString_ = error.diagnostic + " at " + std::to_string( error.column_no );
    }
    else if ( patterns.size() <= MaxPrecomputedPatterns ) {
        const auto patternVariants = PrecomputedCombinations[ patterns.size() ];
        for ( auto patternCombination = 0u; patternCombination < patternVariants;
              ++patternCombination ) {
            for ( auto p = 0u; p < patterns.size(); ++p ) {
                *variables_[ p ] = isBitSet( patternCombination, p );
            }
            precomputedResults_[ patternCombination ] = expression_.value();
            LOG_INFO << "precomputed result for " << patternCombination << " is "
                     << ( precomputedResults_[ patternCombination ] > 0 );
        }
    }
}

bool BooleanExpressionEvaluator::evaluate( std::string_view variables )
{
    if ( !isValid() ) {
        return false;
    }

    if ( variables_.size() != variables.size() ) {
        LOG_ERROR << "Wrong number of matched patterns";
        return false;
    }

    if ( variables.size() <= MaxPrecomputedPatterns ) {
        const auto patternCombination = buildPatternCombination( variables );
        return precomputedResults_[ patternCombination ] > 0;
    }

    for ( auto index = 0u; index < variables_.size(); ++index ) {
        *variables_[ index ] = variables[ index ];
    }

    return expression_.value() > 0;
}
