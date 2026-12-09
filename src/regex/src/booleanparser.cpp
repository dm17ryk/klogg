// Copyright (C) 2021 Anton Filimonov and other contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "booleanparser.h"
#include "log.h"
#include <algorithm>
#include <initializer_list>
#include <optional>
#include <stdexcept>
#include <unordered_map>
#include <type_safe/narrow_cast.hpp>

namespace {

// xor and xnor repeat both operands, so a long chain of them doubles the text each time.
// Past this length the expression gets no combination and the evaluator answers alone.
constexpr qsizetype MaxHsCombinationLength = 4096;

// Recursive descent over the parsed expression with exprtk's precedence: or, |, nor, xor and
// xnor bind loosest, then and, & and nand, then the negations ! and not. Every binary result
// is wrapped in parentheses, so Hyperscan's own precedence never decides the grouping.
class HsCombinationBuilder {
  public:
    HsCombinationBuilder( const QString& expression,
                          const klogg::vector<RegularExpressionPattern>& leaves )
    {
        for ( size_t index = 0; index < leaves.size(); ++index ) {
            leafIndex_.emplace( QString::fromStdString( leaves[ index ].id() ), index );
        }

        const auto isWordChar
            = []( QChar ch ) { return ch.isLetterOrNumber() || ch == QChar( '_' ); };
        for ( qsizetype pos = 0; pos < expression.size(); ) {
            const auto ch = expression[ pos ];
            if ( ch.isSpace() ) {
                ++pos;
            }
            else if ( isWordChar( ch ) ) {
                const auto start = pos;
                while ( pos < expression.size() && isWordChar( expression[ pos ] ) ) {
                    ++pos;
                }
                tokens_.push_back( expression.mid( start, pos - start ) );
            }
            else {
                tokens_.push_back( QString( ch ) );
                ++pos;
            }
        }
    }

    std::string build()
    {
        const auto combination = orLevel();
        if ( !combination || position_ != tokens_.size() ) {
            return {};
        }
        return combination->toStdString();
    }

  private:
    using Part = std::optional<QString>;

    bool nextIs( std::initializer_list<const char*> operators ) const
    {
        if ( position_ >= tokens_.size() ) {
            return false;
        }
        const auto& token = tokens_[ position_ ];
        return std::any_of( operators.begin(), operators.end(),
                            [ &token ]( const char* op ) { return token == QLatin1String( op ); } );
    }

    Part orLevel()
    {
        auto left = andLevel();
        while ( left && nextIs( { "or", "|", "nor", "xor", "xnor" } ) ) {
            const auto op = tokens_[ position_++ ];
            const auto right = andLevel();
            left = right ? combine( op, *left, *right ) : Part{};
        }
        return left;
    }

    Part andLevel()
    {
        auto left = unary();
        while ( left && nextIs( { "and", "&", "nand" } ) ) {
            const auto op = tokens_[ position_++ ];
            const auto right = unary();
            left = right ? combine( op, *left, *right ) : Part{};
        }
        return left;
    }

    Part unary()
    {
        if ( nextIs( { "!", "not" } ) ) {
            ++position_;
            const auto operand = unary();
            return operand ? limited( negated( *operand ) ) : Part{};
        }
        return primary();
    }

    Part primary()
    {
        if ( position_ >= tokens_.size() ) {
            return {};
        }

        const auto token = tokens_[ position_++ ];
        if ( token == QLatin1String( "(" ) ) {
            const auto inner = orLevel();
            if ( !inner || !nextIs( { ")" } ) ) {
                return {};
            }
            ++position_;
            return inner;
        }

        const auto leaf = leafIndex_.find( token );
        if ( leaf == leafIndex_.end() ) {
            return {};
        }
        return QString::number( leaf->second );
    }

    static Part combine( const QString& op, const QString& a, const QString& b )
    {
        const auto both = QStringLiteral( "(%1&%2)" ).arg( a, b );
        const auto either = QStringLiteral( "(%1|%2)" ).arg( a, b );

        if ( op == QLatin1String( "and" ) || op == QLatin1String( "&" ) ) {
            return limited( both );
        }
        if ( op == QLatin1String( "or" ) || op == QLatin1String( "|" ) ) {
            return limited( either );
        }
        if ( op == QLatin1String( "nand" ) ) {
            return limited( negated( both ) );
        }
        if ( op == QLatin1String( "nor" ) ) {
            return limited( negated( either ) );
        }

        const auto exactlyOne = QStringLiteral( "(%1&%2)" ).arg( either, negated( both ) );
        if ( op == QLatin1String( "xor" ) ) {
            return limited( exactlyOne );
        }
        return limited( negated( exactlyOne ) ); // xnor
    }

    // Hyperscan gives two ! in a row the same priority and pops the first before its operand
    // is read, so `!!0` is rejected and `0&!!1` compiles as `!0&!1`. A negation in its own
    // parentheses is never followed by another !.
    static QString negated( const QString& operand )
    {
        return QStringLiteral( "(!%1)" ).arg( operand );
    }

    static Part limited( const QString& part )
    {
        return part.size() <= MaxHsCombinationLength ? Part{ part } : Part{};
    }

    std::unordered_map<QString, size_t> leafIndex_;
    klogg::vector<QString> tokens_;
    size_t position_ = 0;
};

} // namespace

std::string booleanExpressionForHsCombination(
    const QString& expression, const klogg::vector<RegularExpressionPattern>& leaves )
{
    return HsCombinationBuilder{ expression, leaves }.build();
}

klogg::vector<RegularExpressionPattern> parseBooleanExpressions( QString& pattern,
                                                                 bool isCaseSensitive,
                                                                 bool isPlainText,
                                                                 MatchMode matchMode )
{
    if ( !pattern.contains( '"' ) ) {
        throw std::runtime_error( "Patterns must be enclosed in quotes" );
    }

    klogg::vector<RegularExpressionPattern> subPatterns;
    subPatterns.reserve( static_cast<size_t>( pattern.size() ) );

    int currentIndex = 0;
    int leftQuote = -1;
    int rightQuote = -1;

    while ( currentIndex < pattern.size() ) {
        leftQuote = type_safe::narrow_cast<int>( pattern.indexOf( QChar( '"' ), currentIndex ) );
        if ( leftQuote < 0 ) {
            break;
        }

        currentIndex = leftQuote + 1;
        if ( leftQuote > 0 && pattern[ leftQuote - 1 ] == QChar( '\\' ) ) {
            leftQuote = -1;
            continue;
        }

        while ( currentIndex < pattern.size() ) {
            rightQuote
                = type_safe::narrow_cast<int>( pattern.indexOf( QChar( '"' ), currentIndex ) );
            if ( rightQuote < 0 ) {
                break;
            }

            currentIndex = rightQuote + 1;
            if ( rightQuote > 0 && pattern[ rightQuote - 1 ] == QChar( '\\' ) ) {
                rightQuote = -1;
                continue;
            }

            break;
        }

        if ( rightQuote < 0 ) {
            break;
        }

        const auto subPatternLength = rightQuote - leftQuote - 1;
        auto subPattern = pattern.mid( leftQuote + 1, subPatternLength );
        subPattern.replace( "\\\"", "\"" );

        subPatterns.emplace_back( subPattern, isCaseSensitive, false, false, isPlainText,
                                  matchMode );

        pattern.replace( leftQuote, subPatternLength + 2,
                         QString::fromStdString( subPatterns.back().id() ) );

        currentIndex = 0;
        leftQuote = -1;
        rightQuote = -1;
    }

    if ( pattern.contains( '"' ) ) {
        throw std::runtime_error( "Pattern has unmatched quotes" );
    }

    pattern = pattern.toLower();
    LOG_DEBUG << "Parsed Boolean subpatterns=" << subPatterns.size();
    QRegularExpression finalPatternCheck( "^(and|nand|or|nor|xor|xnor|not|[ ()!|&]|p_[0-9]+)+$" );
    if ( !finalPatternCheck.match( pattern ).hasMatch() ) {
        throw std::runtime_error( "Sub-patterns must be enclosed in quotes" );
    }

    return subPatterns;
}
