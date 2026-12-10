// Copyright (C) 2021 Anton Filimonov and other contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef CILOGG_BOOLEAN_PARSER_H
#define CILOGG_BOOLEAN_PARSER_H
#include <string>

#include "containers.h"
#include "regularexpressionpattern.h"

// Replaces quoted leaves with stable evaluator variables, preserving search grammar.
klogg::vector<RegularExpressionPattern> parseBooleanExpressions( QString& expression,
                                                                 bool caseSensitive, bool plainText,
                                                                 MatchMode matchMode );

// The parsed expression as the evaluator (exprtk) compiles it: each negation (`!x`, `not x`,
// `!(x)`, `not(x)`) is written `not(x)`, the only negation exprtk knows (#341).
std::string booleanExpressionForEvaluator( const std::string& expression );

// The parsed expression as a Hyperscan logical combination (HS_FLAG_COMBINATION) over the
// positions of `leaves`, or an empty string when it cannot be written as one. Operators keep
// the evaluator's (exprtk) precedence and left-to-right grouping; xor, nand, nor and xnor are
// written with &, | and ! because Hyperscan has no other operators (#350).
std::string booleanExpressionForHsCombination(
    const QString& expression, const klogg::vector<RegularExpressionPattern>& leaves );

// The parsed expression with only `and`, `or` and exprtk's `not(...)`, with the same grouping,
// or an empty string when it does not parse. Our exprtk build registers no nand, nor, xor or
// xnor for nodes it synthesizes from variables, so "a" xor "b" xor "c" and "a" and "b" xor "c"
// failed to compile (#356); written with and, or and not they compile.
std::string booleanExpressionWithAndOrNot( const std::string& expression );
#endif
