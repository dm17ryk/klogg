// Copyright (C) 2026 CILogg contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// A test-only validator for the subset of JSON Schema 2020-12 that CILogg's wire schemas use
// (schemas/cilogg-dataset-v1.schema.json, schemas/cilogg-formats-v1.schema.json). It implements only
// the keywords listed in implementedKeywords(); an unknown keyword fails the test, so a schema cannot
// silently grow beyond what is checked. Shared by the schema tests (F01f, F02b).

#include <QJsonArray>
#include <QJsonObject>
#include <QJsonValue>
#include <QRegularExpression>
#include <QSet>
#include <QStringList>

#include <catch2/catch.hpp>

#include <cmath>

namespace cilogg_test {

// PCRE2 (behind QRegularExpression) can stop at its default heap limit on a long subject, for
// example the base64 pattern's repeated 4-character group on a value near 1 MiB, and Qt then
// reports a plain no-match without any warning or error. A "rejected" result for such a subject
// could not be trusted, so the validator refuses to search one this long and fails the test
// instead. The boundary test shows the base64 pattern still matches a valid value of exactly this
// length (49152 bytes), so the guard is below the engine's match limits (JIT stack or heap).
constexpr int MaxPatternSubjectUnits = 65536;

// A validator for the subset of JSON Schema 2020-12 the dataset schema uses.
class Validator {
public:
    explicit Validator( QJsonObject root )
        : root_( std::move( root ) )
    {
    }

    // Errors of `instance` against the definition `$defs/<name>`; empty when valid.
    QStringList validate( const QJsonValue& instance, const QString& definition ) const
    {
        QStringList errors;
        check( instance, def( definition ), QStringLiteral( "$" ), errors );
        return errors;
    }

    QJsonObject def( const QString& name ) const
    {
        const auto defs = root_.value( QStringLiteral( "$defs" ) ).toObject();
        REQUIRE( defs.contains( name ) );
        return defs.value( name ).toObject();
    }

    // The keywords `check` implements (annotations and identifiers included).
    static const QSet<QString>& implementedKeywords()
    {
        static const QSet<QString> keywords{
            QStringLiteral( "$schema" ),    QStringLiteral( "$id" ),
            QStringLiteral( "$defs" ),      QStringLiteral( "$ref" ),
            QStringLiteral( "title" ),      QStringLiteral( "description" ),
            QStringLiteral( "type" ),       QStringLiteral( "const" ),
            QStringLiteral( "enum" ),       QStringLiteral( "pattern" ),
            QStringLiteral( "minLength" ),  QStringLiteral( "maxLength" ),
            QStringLiteral( "minimum" ),    QStringLiteral( "maximum" ),
            QStringLiteral( "properties" ), QStringLiteral( "required" ),
            QStringLiteral( "additionalProperties" ), QStringLiteral( "items" ),
            QStringLiteral( "maxItems" ),   QStringLiteral( "oneOf" ),
            QStringLiteral( "anyOf" ),      QStringLiteral( "allOf" ),
            QStringLiteral( "if" ),         QStringLiteral( "then" ),
            QStringLiteral( "else" ),       QStringLiteral( "not" ) };
        return keywords;
    }

    // Every keyword of the whole schema (the root, every `$defs` entry and every subschema,
    // whether a test reaches it or not) that the validator does not implement, as JSON pointers.
    QStringList unimplementedKeywords() const
    {
        QStringList unknown;
        audit( root_, QString{}, unknown );
        return unknown;
    }

private:
    static void audit( const QJsonObject& schema, const QString& pointer, QStringList& unknown )
    {
        const auto auditSchema = [ & ]( const QJsonValue& value, const QString& at ) {
            if ( value.isObject() )
                audit( value.toObject(), at, unknown );
            else if ( !value.isBool() )
                unknown << at + QStringLiteral( " (not a schema)" );
        };
        for ( auto it = schema.begin(); it != schema.end(); ++it ) {
            const auto& keyword = it.key();
            const auto at = pointer + QLatin1Char( '/' ) + keyword;
            if ( !implementedKeywords().contains( keyword ) ) {
                unknown << at;
                continue;
            }
            const auto rule = it.value();
            if ( keyword == QLatin1String( "$defs" ) || keyword == QLatin1String( "properties" ) ) {
                const auto members = rule.toObject();
                for ( auto member = members.begin(); member != members.end(); ++member )
                    auditSchema( member.value(), at + QLatin1Char( '/' ) + member.key() );
            }
            else if ( keyword == QLatin1String( "oneOf" ) || keyword == QLatin1String( "anyOf" )
                      || keyword == QLatin1String( "allOf" ) ) {
                const auto branches = rule.toArray();
                for ( qsizetype index = 0; index < branches.size(); ++index )
                    auditSchema( branches.at( index ),
                                 at + QLatin1Char( '/' ) + QString::number( index ) );
            }
            else if ( keyword == QLatin1String( "items" )
                      || keyword == QLatin1String( "additionalProperties" )
                      || keyword == QLatin1String( "not" ) || keyword == QLatin1String( "if" )
                      || keyword == QLatin1String( "then" ) || keyword == QLatin1String( "else" ) ) {
                auditSchema( rule, at );
            }
        }
    }

    static int codePoints( const QString& text )
    {
        return static_cast<int>( text.toUcs4().size() );
    }

    static bool isInteger( const QJsonValue& value )
    {
        if ( !value.isDouble() )
            return false;
        // Every integer in the schema fits easily in +-2^53; anything larger is not one here.
        const auto number = value.toDouble();
        return std::abs( number ) <= 9007199254740992.0 && std::floor( number ) == number;
    }

    static bool typeMatches( const QJsonValue& value, const QString& type )
    {
        if ( type == QLatin1String( "object" ) )
            return value.isObject();
        if ( type == QLatin1String( "array" ) )
            return value.isArray();
        if ( type == QLatin1String( "string" ) )
            return value.isString();
        if ( type == QLatin1String( "boolean" ) )
            return value.isBool();
        if ( type == QLatin1String( "integer" ) )
            return isInteger( value );
        FAIL( "unsupported schema type " << type.toStdString() );
        return false;
    }

    void check( const QJsonValue& value, const QJsonObject& schema, const QString& path,
                QStringList& errors ) const
    {
        static const QSet<QString> annotations{ QStringLiteral( "description" ),
                                                QStringLiteral( "title" ) };
        for ( auto it = schema.begin(); it != schema.end(); ++it ) {
            // Probing a branch only needs to know whether it fails; like real validators, stop at
            // the first error (so the base64 pattern never runs on a value whose type is not bytes).
            if ( probing_ > 0 && !errors.isEmpty() )
                return;
            const auto& keyword = it.key();
            const auto rule = it.value();
            REQUIRE( implementedKeywords().contains( keyword ) );
            if ( annotations.contains( keyword ) ) {
                continue;
            }
            if ( keyword == QLatin1String( "$ref" ) ) {
                const auto target = rule.toString();
                REQUIRE( target.startsWith( QLatin1String( "#/$defs/" ) ) );
                check( value, def( target.mid( 8 ) ), path, errors );
            }
            else if ( keyword == QLatin1String( "type" ) ) {
                if ( !typeMatches( value, rule.toString() ) )
                    errors << path + QStringLiteral( ": not a " ) + rule.toString();
            }
            else if ( keyword == QLatin1String( "const" ) ) {
                if ( value != rule )
                    errors << path + QStringLiteral( ": not the constant" );
            }
            else if ( keyword == QLatin1String( "enum" ) ) {
                if ( !rule.toArray().contains( value ) )
                    errors << path + QStringLiteral( ": not in the enumeration" );
            }
            else if ( keyword == QLatin1String( "pattern" ) ) {
                // The schema's patterns are used as shipped, searched like the JSON Schema
                // "pattern" keyword. Each starts with ^ and ends with (?![\s\S]) instead of $:
                // $ also matches before a final newline in PCRE and Python, so "7\n" would pass.
                const auto source = rule.toString();
                REQUIRE( source.startsWith( QLatin1Char( '^' ) ) );
                REQUIRE( source.endsWith( QStringLiteral( "(?![\\s\\S])" ) ) );
                const QRegularExpression pattern( source );
                REQUIRE( pattern.isValid() );
                if ( value.isString() ) {
                    INFO( path.toStdString() << ": " << source.left( 80 ).toStdString() );
                    REQUIRE( value.toString().size() <= MaxPatternSubjectUnits );
                    if ( !pattern.match( value.toString() ).hasMatch() )
                        errors << path + QStringLiteral( ": does not match " ) + source;
                }
            }
            else if ( keyword == QLatin1String( "minLength" ) ) {
                // JSON Schema lengths count code points (UTF-16 surrogate pairs count once).
                if ( value.isString() && codePoints( value.toString() ) < rule.toInt() )
                    errors << path + QStringLiteral( ": too short" );
            }
            else if ( keyword == QLatin1String( "maxLength" ) ) {
                if ( value.isString() && codePoints( value.toString() ) > rule.toInt() )
                    errors << path + QStringLiteral( ": too long" );
            }
            else if ( keyword == QLatin1String( "minimum" ) ) {
                if ( value.isDouble() && value.toDouble() < rule.toDouble() )
                    errors << path + QStringLiteral( ": below the minimum" );
            }
            else if ( keyword == QLatin1String( "maximum" ) ) {
                if ( value.isDouble() && value.toDouble() > rule.toDouble() )
                    errors << path + QStringLiteral( ": above the maximum" );
            }
            else if ( keyword == QLatin1String( "properties" ) ) {
                if ( !value.isObject() )
                    continue;
                const auto object = value.toObject();
                const auto properties = rule.toObject();
                for ( auto property = properties.begin(); property != properties.end();
                      ++property ) {
                    if ( probing_ > 0 && !errors.isEmpty() )
                        break;
                    if ( object.contains( property.key() ) )
                        check( object.value( property.key() ), property.value().toObject(),
                               path + QLatin1Char( '.' ) + property.key(), errors );
                }
            }
            else if ( keyword == QLatin1String( "required" ) ) {
                if ( !value.isObject() )
                    continue;
                const auto object = value.toObject();
                for ( const auto& name : rule.toArray() ) {
                    if ( !object.contains( name.toString() ) )
                        errors << path + QStringLiteral( ": lacks " ) + name.toString();
                }
            }
            else if ( keyword == QLatin1String( "additionalProperties" ) ) {
                REQUIRE( rule == QJsonValue( false ) );
                if ( !value.isObject() )
                    continue;
                const auto allowed = schema.value( QStringLiteral( "properties" ) ).toObject();
                const auto object = value.toObject();
                for ( auto member = object.begin(); member != object.end(); ++member ) {
                    if ( !allowed.contains( member.key() ) )
                        errors << path + QStringLiteral( ": unexpected " ) + member.key();
                }
            }
            else if ( keyword == QLatin1String( "items" ) ) {
                if ( !value.isArray() )
                    continue;
                const auto array = value.toArray();
                for ( int i = 0; i < array.size(); ++i )
                    check( array.at( i ), rule.toObject(),
                           path + QStringLiteral( "[%1]" ).arg( i ), errors );
            }
            else if ( keyword == QLatin1String( "oneOf" ) || keyword == QLatin1String( "anyOf" ) ) {
                int matches = 0;
                for ( const auto& branch : rule.toArray() ) {
                    QStringList branchErrors;
                    probe( value, branch.toObject(), path, branchErrors );
                    matches += branchErrors.isEmpty() ? 1 : 0;
                }
                const bool ok = keyword == QLatin1String( "oneOf" ) ? matches == 1 : matches >= 1;
                if ( !ok )
                    errors << path + QStringLiteral( ": %1 matched %2 branches" )
                                         .arg( keyword )
                                         .arg( matches );
            }
            else if ( keyword == QLatin1String( "maxItems" ) ) {
                if ( value.isArray() && value.toArray().size() > rule.toInt() )
                    errors << path + QStringLiteral( ": too many items" );
            }
            else if ( keyword == QLatin1String( "allOf" ) ) {
                for ( const auto& branch : rule.toArray() )
                    check( value, branch.toObject(), path, errors );
            }
            else if ( keyword == QLatin1String( "if" ) ) {
                // if/then/else: the condition only selects which branch applies.
                QStringList conditionErrors;
                probe( value, rule.toObject(), path, conditionErrors );
                const auto branch = conditionErrors.isEmpty() ? QStringLiteral( "then" )
                                                              : QStringLiteral( "else" );
                if ( schema.contains( branch ) )
                    check( value, schema.value( branch ).toObject(), path, errors );
            }
            else if ( keyword == QLatin1String( "then" ) || keyword == QLatin1String( "else" ) ) {
                REQUIRE( schema.contains( QStringLiteral( "if" ) ) );
            }
            else if ( keyword == QLatin1String( "not" ) ) {
                QStringList branchErrors;
                probe( value, rule.toObject(), path, branchErrors );
                if ( branchErrors.isEmpty() )
                    errors << path + QStringLiteral( ": matched a forbidden form" );
            }
            else if ( keyword == QLatin1String( "$schema" ) || keyword == QLatin1String( "$id" )
                      || keyword == QLatin1String( "$defs" ) ) {
                continue;
            }
            else {
                FAIL( "the test validator does not implement keyword " << keyword.toStdString() );
            }
        }
    }

    // Evaluates a branch only to learn whether it holds (oneOf, anyOf, not, if).
    void probe( const QJsonValue& value, const QJsonObject& schema, const QString& path,
                QStringList& errors ) const
    {
        ++probing_;
        check( value, schema, path, errors );
        --probing_;
    }

    QJsonObject root_;
    mutable int probing_ = 0;
};

} // namespace cilogg_test
