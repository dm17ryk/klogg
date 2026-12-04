// Copyright (C) 2026 CILogg contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// F01: the formal JSON Schema of the version-1 dataset wire contract
// (schemas/cilogg-dataset-v1.schema.json) is checked against the real codecs: every encoder's
// output is valid under its definition, the schema's names are exactly the codec's names, and
// malformed envelopes are rejected by both. The validator below implements only the JSON Schema
// keywords that file uses; an unknown keyword fails the test, so the schema cannot silently grow
// beyond what is checked here.

#include "datasetreference.h"
#include "datasetschema.h"
#include "eventrecord.h"
#include "fieldvalue.h"

#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QSet>

#include <catch2/catch.hpp>

#include <cmath>
#include <functional>
#include <limits>
#include <vector>

namespace {

QJsonObject loadSchema()
{
    QFile file( QString::fromUtf8( DATASET_WIRE_SCHEMA_PATH ) );
    REQUIRE( file.open( QIODevice::ReadOnly ) );
    QJsonParseError error{};
    const auto document = QJsonDocument::fromJson( file.readAll(), &error );
    REQUIRE( error.error == QJsonParseError::NoError );
    REQUIRE( document.isObject() );
    return document.object();
}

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

// The wire as a JSON transport carries it.
QJsonObject toJson( const QVariantMap& wire )
{
    return QJsonDocument::fromJson( QJsonDocument( QJsonObject::fromVariantMap( wire ) ).toJson() )
        .object();
}

void requireValid( const Validator& validator, const QVariantMap& wire, const QString& definition )
{
    const auto errors = validator.validate( toJson( wire ), definition );
    INFO( definition.toStdString() << ": " << errors.join( QStringLiteral( "; " ) ).toStdString()
                                   << " in " << QJsonDocument( toJson( wire ) ).toJson().toStdString() );
    CHECK( errors.isEmpty() );
}

std::vector<FieldValue> sampleValues()
{
    std::vector<FieldValue> values;
    const auto add = [ & ]( ValuePayload payload, std::optional<QString> raw = {} ) {
        auto value = makeFieldValue( std::move( payload ), std::move( raw ) );
        REQUIRE( value.value );
        values.push_back( *value.value );
    };
    add( MissingValue{} );
    add( NullValue{} );
    add( false );
    add( true );
    add( qint64{ 0 } );
    add( std::numeric_limits<qint64>::min() );
    add( std::numeric_limits<quint64>::max(), QStringLiteral( "18446744073709551615" ) );
    add( DecimalValue{ QStringLiteral( "1234567890123456789000100" ), 5 },
         QStringLiteral( "12345678901234567890.00100" ) );
    add( DecimalValue{ QStringLiteral( "-15" ), -2 } );
    add( 1.5 );
    add( -0.0 );
    add( QString{} );
    add( QStringLiteral( "EHCP é" ) );
    add( QByteArray( "\x00\x01\x02\xff", 4 ) );
    add( QByteArray{} );
    add( InvalidValue{ QStringLiteral( "not_a_number" ) }, QStringLiteral( "12x" ) );
    return values;
}

const EventIdentityPolicy policy{ QStringLiteral( "ehci" ), 2, 3, 0 };

SourceSnapshot snapshot( const std::shared_ptr<SourceLifetime>& life )
{
    SourceSnapshot source;
    source.sourceId = QUuid( "813d99f8-c241-450f-9023-e891f2414c83" );
    source.generation = 7;
    source.revision = 9;
    source.indexedBytes = 20;
    source.lineCount = 3_lcount;
    source.completeLineCount = 2_lcount;
    source.provisionalLineStart = 16;
    source.available = true;
    source.lifetime = life;
    return source;
}

std::vector<EventRef> sampleEvents()
{
    std::vector<EventRef> events;
    const auto add = [ & ]( DataResult<EventRef> ref ) {
        REQUIRE( ref.value );
        events.push_back( *ref.value );
    };
    const auto life = std::make_shared<SourceLifetime>();
    const auto source = snapshot( life );
    add( makeEventRef( source, 0_lnum, 1_lnum, RawByteRange{ 0, 16 }, policy ) );
    add( makeEventRef( source, 0_lnum, 2_lnum, {}, policy ) );
    add( makeInlineEventRef( { QStringLiteral( "text-job" ), 0, 2 }, policy ) );
    const SourceManifestEntry entry{ QStringLiteral( "manifest" ),
                                     QStringLiteral( "member" ),
                                     4,
                                     5,
                                     { QStringLiteral( "/logs/member.log" ), QByteArray( "file-id" ),
                                       20, 20, 2, 16, QByteArray( 32, 'x' ),
                                       QStringLiteral( "UTF-16LE" ), 8 } };
    add( makeDeferredEventRef( { QStringLiteral( "manifest" ), QStringLiteral( "member" ), 4, 5, 0,
                                 2, RawByteRange{ 0, 20 } },
                               entry, policy ) );

    // The optional members left out: a fully complete source (no provisionalLineStart), and a
    // deferred origin without bytes whose verification has no provisional line either.
    auto complete = snapshot( life );
    complete.completeLineCount = 3_lcount;
    complete.provisionalLineStart.reset();
    add( makeEventRef( complete, 0_lnum, 2_lnum, {}, policy ) );
    const SourceManifestEntry settled{ QStringLiteral( "manifest" ),
                                       QStringLiteral( "member" ),
                                       4,
                                       5,
                                       { QStringLiteral( "/logs/member.log" ), QByteArray{}, 20,
                                         20, 3, std::nullopt, QByteArray( 32, 'x' ),
                                         QStringLiteral( "UTF-8" ), 8 } };
    add( makeDeferredEventRef( { QStringLiteral( "manifest" ), QStringLiteral( "member" ), 4, 5, 0,
                                 2, std::nullopt },
                               settled, policy ) );
    add( makeManagedByteEventRef( { QStringLiteral( "communication" ), QStringLiteral( "recording" ),
                                    QStringLiteral( "segment" ),
                                    std::numeric_limits<quint64>::max(),
                                    { 9007199254740993ULL, 18446744073709551615ULL } },
                                  policy ) );
    return events;
}

// Every value of an enum the codec names, read from the codec rather than copied here: the enums
// count up from zero, and the codec's name function answers "unsupported" past the last value.
// A type or role added to the codec therefore appears here, and the names test fails until the
// schema lists it too.
template <class Enum, class Namer>
QVector<Enum> codecValues( Namer name )
{
    QVector<Enum> values;
    for ( int i = 0; i < 256; ++i ) {
        const auto value = static_cast<Enum>( i );
        if ( name( value ) == QLatin1String( "unsupported" ) )
            break;
        values.push_back( value );
    }
    REQUIRE( !values.isEmpty() );
    return values;
}

const QVector<DatasetRole>& allRoles()
{
    static const auto roles = codecValues<DatasetRole>( &datasetRoleName );
    return roles;
}

const QVector<FieldType>& allTypes()
{
    static const auto types = codecValues<FieldType>( &fieldTypeName );
    return types;
}

DatasetSchema sampleSchema()
{
    QVector<DatasetColumn> columns;
    // A time column is a timestamp bound to a clock domain (makeDatasetSchema checks both).
    columns.push_back( { QStringLiteral( "time" ), QStringLiteral( "Time" ), FieldType::Timestamp,
                         {}, DatasetRole::Time, QStringLiteral( "device" ), false, false } );
    columns.push_back( { QStringLiteral( "count" ), QStringLiteral( "Count" ), FieldType::UInt64,
                         {}, DatasetRole::Count, {}, true, false } );
    columns.push_back( { QStringLiteral( "tags" ), QStringLiteral( "Tags" ), FieldType::String, {},
                         DatasetRole::Dimension, {}, true, true } );
    auto schema = makeDatasetSchema( columns );
    REQUIRE( schema.value );
    return *schema.value;
}

DatasetRevisionStamp sampleRevision( const QString& schemaId )
{
    auto revision = makeDatasetRevisionStamp( QStringLiteral( "job-1" ),
                                              std::numeric_limits<quint64>::max(), 2, 3, schemaId );
    REQUIRE( revision.value );
    return *revision.value;
}

QStringList enumNames( const QJsonObject& definition )
{
    QStringList names;
    for ( const auto& value : definition.value( QStringLiteral( "enum" ) ).toArray() )
        names << value.toString();
    names.sort();
    return names;
}

} // namespace

TEST_CASE( "F01 wire schema uses only keywords the test validator implements",
           "[data][F01][wireschema]" )
{
    // The whole schema is audited, not only the definitions the other cases validate against, so
    // a new definition or root keyword cannot escape the tests.
    const auto schema = loadSchema();
    const Validator validator( schema );
    const auto unknown = validator.unimplementedKeywords();
    INFO( unknown.join( QStringLiteral( ", " ) ).toStdString() );
    CHECK( unknown.isEmpty() );

    // The audit reaches definitions no test uses, nested subschemas and root keywords.
    auto probe = schema;
    auto defs = probe.value( QStringLiteral( "$defs" ) ).toObject();
    defs.insert( QStringLiteral( "unusedProbe" ),
                 QJsonObject{ { QStringLiteral( "anyOf" ),
                                QJsonArray{ QJsonObject{ { QStringLiteral( "format" ),
                                                           QStringLiteral( "date" ) } } } } } );
    probe.insert( QStringLiteral( "$defs" ), defs );
    probe.insert( QStringLiteral( "$comment" ), QStringLiteral( "probe" ) );
    const auto found = Validator( probe ).unimplementedKeywords();
    INFO( found.join( QStringLiteral( ", " ) ).toStdString() );
    CHECK( found.contains( QStringLiteral( "/$defs/unusedProbe/anyOf/0/format" ) ) );
    CHECK( found.contains( QStringLiteral( "/$comment" ) ) );
    CHECK( found.size() == 2 );
}

TEST_CASE( "F01 wire schema accepts every encoder's envelopes", "[data][F01][wireschema]" )
{
    const Validator validator( loadSchema() );

    for ( const auto& value : sampleValues() ) {
        const auto wire = encodeFieldValue( value );
        requireValid( validator, wire, QStringLiteral( "fieldValue" ) );
        const auto decoded = decodeFieldValue( toJson( wire ).toVariantMap() );
        REQUIRE( decoded.value );
        CHECK( encodeFieldValue( *decoded.value ) == wire );
    }

    const auto events = sampleEvents();
    for ( const auto& event : events ) {
        const auto wire = encodeEventRef( event );
        requireValid( validator, wire, QStringLiteral( "eventRef" ) );
        const auto decoded = decodeEventRef( toJson( wire ).toVariantMap() );
        REQUIRE( decoded.value );
        CHECK( encodeEventRef( *decoded.value ) == wire );
    }
    // The samples cover the optional members absent as well as present, so making one of them
    // required in the schema fails this case.
    const auto completeOrigin = encodeEventRef( events.at( 4 ) ).value( "origin" ).toMap();
    CHECK_FALSE( completeOrigin.contains( QStringLiteral( "provisionalLineStart" ) ) );
    CHECK_FALSE( completeOrigin.contains( QStringLiteral( "bytes" ) ) );
    const auto settledOrigin = encodeEventRef( events.at( 5 ) ).value( "origin" ).toMap();
    CHECK_FALSE( settledOrigin.contains( QStringLiteral( "bytes" ) ) );
    CHECK_FALSE( settledOrigin.value( QStringLiteral( "verification" ) )
                     .toMap()
                     .contains( QStringLiteral( "provisionalLineStart" ) ) );

    const auto schema = sampleSchema();
    const auto schemaWire = encodeDatasetSchema( schema );
    requireValid( validator, schemaWire, QStringLiteral( "datasetSchema" ) );
    const auto decodedSchema = decodeDatasetSchema( toJson( schemaWire ).toVariantMap() );
    REQUIRE( decodedSchema.value );
    CHECK( encodeDatasetSchema( *decodedSchema.value ) == schemaWire );

    const auto revision = sampleRevision( schema.schemaId() );
    const auto revisionWire = encodeDatasetRevision( revision );
    requireValid( validator, revisionWire, QStringLiteral( "datasetRevision" ) );
    const auto decodedRevision = decodeDatasetRevision( toJson( revisionWire ).toVariantMap() );
    REQUIRE( decodedRevision.value );
    CHECK( encodeDatasetRevision( *decodedRevision.value ) == revisionWire );
    for ( const auto kind : { DatasetReferenceKind::Cursor, DatasetReferenceKind::Lineage } ) {
        const auto reference = makeDatasetReference( kind, revision, QStringLiteral( "token-1" ) );
        REQUIRE( reference.value );
        const auto wire = encodeDatasetReference( *reference.value );
        requireValid( validator, wire, QStringLiteral( "datasetReference" ) );
        const auto decoded = decodeDatasetReference( toJson( wire ).toVariantMap() );
        REQUIRE( decoded.value );
        CHECK( encodeDatasetReference( *decoded.value ) == wire );
    }
}

TEST_CASE( "F01 wire schema names are exactly the codec's names", "[data][F01][wireschema]" )
{
    const Validator validator( loadSchema() );

    QStringList types;
    for ( const auto type : allTypes() )
        types << fieldTypeName( type );
    types.sort();
    CHECK( enumNames( validator.def( QStringLiteral( "fieldType" ) ) ) == types );

    QStringList roles;
    for ( const auto role : allRoles() )
        roles << datasetRoleName( role );
    roles.sort();
    CHECK( enumNames( validator.def( QStringLiteral( "datasetRole" ) ) ) == roles );

    // Every role and every type the schema lists is one a real column can carry through the
    // codec. A time column must be a timestamp, and a timestamp needs a clock domain.
    QVector<DatasetColumn> columns;
    int index = 0;
    const auto addColumn = [ & ]( FieldType type, DatasetRole role ) {
        const auto clock = type == FieldType::Timestamp ? QStringLiteral( "device" ) : QString{};
        columns.push_back( { QStringLiteral( "f%1" ).arg( index ),
                             QStringLiteral( "F%1" ).arg( index ), type, {}, role, clock, true,
                             false } );
        ++index;
    };
    for ( const auto role : allRoles() )
        addColumn( role == DatasetRole::Time ? FieldType::Timestamp : FieldType::String, role );
    for ( const auto type : allTypes() )
        addColumn( type, DatasetRole::Unspecified );
    const auto schema = makeDatasetSchema( columns );
    REQUIRE( schema.value );
    const auto wire = encodeDatasetSchema( *schema.value );
    requireValid( validator, wire, QStringLiteral( "datasetSchema" ) );
    const auto decoded = decodeDatasetSchema( toJson( wire ).toVariantMap() );
    REQUIRE( decoded.value );
    CHECK( encodeDatasetSchema( *decoded.value ) == wire );
}

TEST_CASE( "F01 wire schema and decoders reject the same malformed envelopes",
           "[data][F01][wireschema]" )
{
    const Validator validator( loadSchema() );
    const auto reject = [ & ]( const QVariantMap& wire, const QString& definition,
                               const std::function<bool( const QVariantMap& )>& decodes ) {
        INFO( definition.toStdString() << " "
                                       << QJsonDocument( toJson( wire ) ).toJson().toStdString() );
        CHECK_FALSE( validator.validate( toJson( wire ), definition ).isEmpty() );
        CHECK_FALSE( decodes( toJson( wire ).toVariantMap() ) );
    };
    const auto value = []( const QVariantMap& wire ) {
        return decodeFieldValue( wire ).value.has_value();
    };

    const auto uint64Wire = encodeFieldValue( *makeFieldValue( quint64{ 7 } ).value );
    auto wire = uint64Wire;
    wire.insert( QStringLiteral( "extra" ), 1 );
    reject( wire, QStringLiteral( "fieldValue" ), value );
    wire = uint64Wire;
    wire.insert( QStringLiteral( "value" ), QStringLiteral( "07" ) );
    reject( wire, QStringLiteral( "fieldValue" ), value );
    wire = uint64Wire;
    wire.insert( QStringLiteral( "value" ), QStringLiteral( "-7" ) );
    reject( wire, QStringLiteral( "fieldValue" ), value );
    wire = uint64Wire;
    wire.insert( QStringLiteral( "schemaVersion" ), 2 );
    reject( wire, QStringLiteral( "fieldValue" ), value );
    wire = uint64Wire;
    wire.insert( QStringLiteral( "type" ), QStringLiteral( "uint128" ) );
    reject( wire, QStringLiteral( "fieldValue" ), value );

    // Integers just outside the native ranges: the right digit count, but too large.
    for ( const auto* outside : { "18446744073709551616", "99999999999999999999" } ) {
        wire = uint64Wire;
        wire.insert( QStringLiteral( "value" ), QString::fromLatin1( outside ) );
        reject( wire, QStringLiteral( "fieldValue" ), value );
    }
    const auto int64Wire = encodeFieldValue( *makeFieldValue( qint64{ -7 } ).value );
    for ( const auto* outside :
          { "9223372036854775808", "-9223372036854775809", "9999999999999999999", "-0" } ) {
        wire = int64Wire;
        wire.insert( QStringLiteral( "value" ), QString::fromLatin1( outside ) );
        reject( wire, QStringLiteral( "fieldValue" ), value );
    }

    const auto floatWire = encodeFieldValue( *makeFieldValue( 1.5 ).value );
    // Uppercase digits, and the non-finite patterns (infinity, quiet NaN, negative infinity).
    for ( const auto* bits :
          { "3FF8000000000000", "7ff0000000000000", "7ff8000000000000", "fff0000000000000" } ) {
        wire = floatWire;
        wire.insert( QStringLiteral( "bits" ), QString::fromLatin1( bits ) );
        reject( wire, QStringLiteral( "fieldValue" ), value );
    }

    const auto decimalWire
        = encodeFieldValue( *makeFieldValue( DecimalValue{ QStringLiteral( "15" ), 1 } ).value );
    wire = decimalWire;
    wire.insert( QStringLiteral( "value" ),
                 QVariantMap{ { QStringLiteral( "coefficient" ), QStringLiteral( "-0" ) },
                              { QStringLiteral( "scale" ), 0 } } );
    reject( wire, QStringLiteral( "fieldValue" ), value );

    // Base64 whose padding bits are not zero: it decodes, but re-encodes differently.
    const auto bytesWire = encodeFieldValue( *makeFieldValue( QByteArray( "\x00", 1 ) ).value );
    for ( const auto* text : { "AB==", "AAB=" } ) {
        wire = bytesWire;
        wire.insert( QStringLiteral( "value" ), QString::fromLatin1( text ) );
        reject( wire, QStringLiteral( "fieldValue" ), value );
    }

    const auto invalidWire = encodeFieldValue(
        *makeFieldValue( InvalidValue{ QStringLiteral( "bad" ) }, QStringLiteral( "x" ) ).value );
    wire = invalidWire;
    wire.remove( QStringLiteral( "rawLexeme" ) );
    reject( wire, QStringLiteral( "fieldValue" ), value );

    const auto nullWire = encodeFieldValue( *makeFieldValue( NullValue{} ).value );
    wire = nullWire;
    wire.insert( QStringLiteral( "value" ), QStringLiteral( "x" ) );
    reject( wire, QStringLiteral( "fieldValue" ), value );

    const auto event = []( const QVariantMap& map ) {
        return decodeEventRef( map ).value.has_value();
    };
    const auto inlineWire = encodeEventRef( sampleEvents().at( 2 ) );
    wire = inlineWire;
    auto origin = wire.value( QStringLiteral( "origin" ) ).toMap();
    origin.insert( QStringLiteral( "bytes" ),
                   QVariantMap{ { QStringLiteral( "begin" ), QStringLiteral( "0" ) },
                                { QStringLiteral( "endExclusive" ), QStringLiteral( "1" ) } } );
    wire.insert( QStringLiteral( "origin" ), origin );
    reject( wire, QStringLiteral( "eventRef" ), event );
    wire = inlineWire;
    origin = wire.value( QStringLiteral( "origin" ) ).toMap();
    origin.insert( QStringLiteral( "kind" ), QStringLiteral( "remote" ) );
    wire.insert( QStringLiteral( "origin" ), origin );
    reject( wire, QStringLiteral( "eventRef" ), event );
    wire = inlineWire;
    origin = wire.value( QStringLiteral( "origin" ) ).toMap();
    origin.insert( QStringLiteral( "firstLineNumber" ), QStringLiteral( "0" ) );
    wire.insert( QStringLiteral( "origin" ), origin );
    reject( wire, QStringLiteral( "eventRef" ), event );

    const auto schemaWire = encodeDatasetSchema( sampleSchema() );
    wire = schemaWire;
    wire.insert( QStringLiteral( "shape" ), QStringLiteral( "tree" ) );
    reject( wire, QStringLiteral( "datasetSchema" ), []( const QVariantMap& map ) {
        return decodeDatasetSchema( map ).value.has_value();
    } );

    const auto reference = makeDatasetReference( DatasetReferenceKind::Cursor,
                                                 sampleRevision( sampleSchema().schemaId() ),
                                                 QStringLiteral( "token-1" ) );
    REQUIRE( reference.value );
    wire = encodeDatasetReference( *reference.value );
    wire.insert( QStringLiteral( "kind" ), QStringLiteral( "bookmark" ) );
    reject( wire, QStringLiteral( "datasetReference" ), []( const QVariantMap& map ) {
        return decodeDatasetReference( map ).value.has_value();
    } );

    // A revision counter past the quint64 range, and identifiers past their limits.
    const auto revision = []( const QVariantMap& map ) {
        return decodeDatasetRevision( map ).value.has_value();
    };
    const auto revisionWire = encodeDatasetRevision( sampleRevision( sampleSchema().schemaId() ) );
    wire = revisionWire;
    wire.insert( QStringLiteral( "datasetRevision" ), QStringLiteral( "18446744073709551616" ) );
    reject( wire, QStringLiteral( "datasetRevision" ), revision );
    wire = revisionWire;
    wire.insert( QStringLiteral( "jobId" ), QString( 300, QLatin1Char( 'j' ) ) );
    reject( wire, QStringLiteral( "datasetRevision" ), revision );
    wire = revisionWire;
    wire.insert( QStringLiteral( "jobId" ), QString{} );
    reject( wire, QStringLiteral( "datasetRevision" ), revision );

    // A trailing newline after a canonical number: PCRE2's $ alone would accept it.
    wire = uint64Wire;
    wire.insert( QStringLiteral( "value" ), QStringLiteral( "7\n" ) );
    reject( wire, QStringLiteral( "fieldValue" ), value );

    // Text identifiers: empty, a control character, too long.
    const auto withControl = QStringLiteral( "a" ) + QChar( 0x01 ) + QStringLiteral( "b" );
    for ( const auto& id : { QString{}, withControl, QString( 257, QLatin1Char( 'i' ) ) } ) {
        wire = inlineWire;
        origin = wire.value( QStringLiteral( "origin" ) ).toMap();
        origin.insert( QStringLiteral( "inlineSourceId" ), id );
        wire.insert( QStringLiteral( "origin" ), origin );
        reject( wire, QStringLiteral( "eventRef" ), event );
    }

    // A physical origin: the nil UUID, and an indexed byte count past the qint64 range.
    const auto physicalWire = encodeEventRef( sampleEvents().at( 0 ) );
    wire = physicalWire;
    origin = wire.value( QStringLiteral( "origin" ) ).toMap();
    origin.insert( QStringLiteral( "sourceId" ),
                   QStringLiteral( "00000000-0000-0000-0000-000000000000" ) );
    wire.insert( QStringLiteral( "origin" ), origin );
    reject( wire, QStringLiteral( "eventRef" ), event );
    wire = physicalWire;
    origin = wire.value( QStringLiteral( "origin" ) ).toMap();
    origin.insert( QStringLiteral( "indexedBytes" ), QStringLiteral( "9223372036854775808" ) );
    wire.insert( QStringLiteral( "origin" ), origin );
    reject( wire, QStringLiteral( "eventRef" ), event );

    // A deferred origin whose platform file identity is longer than 1024 bytes.
    const auto deferredWire = encodeEventRef( sampleEvents().at( 3 ) );
    wire = deferredWire;
    origin = wire.value( QStringLiteral( "origin" ) ).toMap();
    auto verification = origin.value( QStringLiteral( "verification" ) ).toMap();
    verification.insert( QStringLiteral( "platformFileId" ),
                         QString::fromLatin1( QByteArray( 1025, 'a' ).toHex() ) );
    origin.insert( QStringLiteral( "verification" ), verification );
    wire.insert( QStringLiteral( "origin" ), origin );
    reject( wire, QStringLiteral( "eventRef" ), event );

    // Dataset schema columns: an empty field ID, a time role without the timestamp type, a
    // timestamp without a clock domain, and more columns than allowed.
    const auto schemaDecodes = []( const QVariantMap& map ) {
        return decodeDatasetSchema( map ).value.has_value();
    };
    const auto withColumn = [ & ]( const std::function<void( QVariantMap& )>& change ) {
        auto changed = schemaWire;
        auto columns = changed.value( QStringLiteral( "columns" ) ).toList();
        auto first = columns.at( 0 ).toMap();
        change( first );
        columns[ 0 ] = first;
        changed.insert( QStringLiteral( "columns" ), columns );
        return changed;
    };
    reject( withColumn( []( QVariantMap& column ) {
                column.insert( QStringLiteral( "fieldId" ), QString{} );
            } ),
            QStringLiteral( "datasetSchema" ), schemaDecodes );
    reject( withColumn( []( QVariantMap& column ) {
                column.insert( QStringLiteral( "type" ), QStringLiteral( "string" ) );
            } ),
            QStringLiteral( "datasetSchema" ), schemaDecodes );
    reject( withColumn( []( QVariantMap& column ) {
                column.insert( QStringLiteral( "semanticRole" ), QStringLiteral( "dimension" ) );
                column.insert( QStringLiteral( "clockDomain" ), QString{} );
            } ),
            QStringLiteral( "datasetSchema" ), schemaDecodes );
    wire = schemaWire;
    auto columns = wire.value( QStringLiteral( "columns" ) ).toList();
    const auto extra = columns.at( 1 ).toMap();
    for ( auto i = columns.size(); i <= DatasetSchemaLimits::MaxColumns; ++i ) {
        auto column = extra;
        column.insert( QStringLiteral( "fieldId" ), QStringLiteral( "extra%1" ).arg( i ) );
        columns.push_back( column );
    }
    REQUIRE( columns.size() == DatasetSchemaLimits::MaxColumns + 1 );
    wire.insert( QStringLiteral( "columns" ), columns );
    reject( wire, QStringLiteral( "datasetSchema" ), schemaDecodes );

    // Every control character the class excludes, at its edges, and a newline at the end.
    for ( const auto control : { 0x00, 0x1f, 0x7f, 0x0a } ) {
        wire = inlineWire;
        origin = wire.value( QStringLiteral( "origin" ) ).toMap();
        origin.insert( QStringLiteral( "inlineSourceId" ),
                       QStringLiteral( "job" ) + QChar( control ) );
        wire.insert( QStringLiteral( "origin" ), origin );
        reject( wire, QStringLiteral( "eventRef" ), event );
    }

    // Decimal bounds: scale, coefficient digits and a leading zero.
    const auto decimalWith = [ & ]( const QString& coefficient, int scale ) {
        auto changed = decimalWire;
        changed.insert( QStringLiteral( "value" ),
                        QVariantMap{ { QStringLiteral( "coefficient" ), coefficient },
                                     { QStringLiteral( "scale" ), scale } } );
        return changed;
    };
    reject( decimalWith( QStringLiteral( "15" ), 6145 ), QStringLiteral( "fieldValue" ), value );
    reject( decimalWith( QStringLiteral( "15" ), -6145 ), QStringLiteral( "fieldValue" ), value );
    reject( decimalWith( QStringLiteral( "1" ) + QString( 256, QLatin1Char( '0' ) ), 0 ),
            QStringLiteral( "fieldValue" ), value );
    reject( decimalWith( QStringLiteral( "015" ), 0 ), QStringLiteral( "fieldValue" ), value );

    // Invalid reasons of 0 and 257 units; a raw lexeme and a string past 1048576 units.
    for ( const auto& reason : { QString{}, QString( 257, QLatin1Char( 'r' ) ) } ) {
        wire = invalidWire;
        wire.insert( QStringLiteral( "value" ), QVariantMap{ { QStringLiteral( "reason" ), reason } } );
        reject( wire, QStringLiteral( "fieldValue" ), value );
    }
    const auto overlong = QString( FieldValueLimits::MaxTextUnits + 1, QLatin1Char( 's' ) );
    wire = uint64Wire;
    wire.insert( QStringLiteral( "rawLexeme" ), overlong );
    reject( wire, QStringLiteral( "fieldValue" ), value );
    wire = encodeFieldValue( *makeFieldValue( QStringLiteral( "s" ) ).value );
    wire.insert( QStringLiteral( "value" ), overlong );
    reject( wire, QStringLiteral( "fieldValue" ), value );

    // The value/bits branches: bits on a bool, a number as a string value, an extra decimal member.
    wire = encodeFieldValue( *makeFieldValue( true ).value );
    wire.insert( QStringLiteral( "bits" ), QStringLiteral( "3ff8000000000000" ) );
    reject( wire, QStringLiteral( "fieldValue" ), value );
    wire = encodeFieldValue( *makeFieldValue( QStringLiteral( "s" ) ).value );
    wire.insert( QStringLiteral( "value" ), 5 );
    reject( wire, QStringLiteral( "fieldValue" ), value );
    wire = decimalWith( QStringLiteral( "15" ), 1 );
    auto decimal = wire.value( QStringLiteral( "value" ) ).toMap();
    decimal.insert( QStringLiteral( "extra" ), 1 );
    wire.insert( QStringLiteral( "value" ), decimal );
    reject( wire, QStringLiteral( "fieldValue" ), value );

    // Bytes at the length limit: 1048576 bytes encode to 1398104 characters ending "==", and are
    // valid; a string of that length ending otherwise holds more than 1 MiB.
    // The whole base64 pattern cannot run on a 1.4 million character subject here: PCRE2 backtracks
    // the repeated 4-character group with a heap frame per repetition and stops at its default
    // heap limit, which QRegularExpression reports as a plain no-match (ECMA engines have no such
    // limit).
    // So this boundary is checked with the schema's own values directly: the length cap, the
    // if/then length and the then-pattern, which is a plain character class and runs linearly.
    const auto maximal
        = encodeFieldValue( *makeFieldValue( QByteArray( FieldValueLimits::MaxBytes, 'b' ) ).value );
    const auto maximalText = maximal.value( QStringLiteral( "value" ) ).toString();
    REQUIRE( maximalText.size() == 1398104 );
    REQUIRE( decodeFieldValue( toJson( maximal ).toVariantMap() ).value );
    QJsonObject bytesValue;
    for ( const auto& branch : validator.def( QStringLiteral( "fieldValue" ) )
                                   .value( QStringLiteral( "oneOf" ) )
                                   .toArray() ) {
        const auto properties = branch.toObject().value( QStringLiteral( "properties" ) ).toObject();
        if ( properties.value( QStringLiteral( "type" ) ).toObject().value( QStringLiteral( "const" ) )
             == QJsonValue( QStringLiteral( "bytes" ) ) )
            bytesValue = properties.value( QStringLiteral( "value" ) ).toObject();
    }
    REQUIRE( bytesValue.value( QStringLiteral( "maxLength" ) ).toInt() == 1398104 );
    REQUIRE( bytesValue.value( QStringLiteral( "if" ) ).toObject().value( QStringLiteral( "minLength" ) ).toInt()
             == 1398104 );
    const QRegularExpression atLimit( bytesValue.value( QStringLiteral( "then" ) )
                                          .toObject()
                                          .value( QStringLiteral( "pattern" ) )
                                          .toString() );
    REQUIRE( atLimit.isValid() );
    CHECK( atLimit.match( maximalText ).hasMatch() );
    // The full base64 pattern is not run on this value (see MaxPatternSubjectUnits).
    // One and two bytes past the limit encode to the same length, ending "=" or with no padding:
    // only the "==" rule tells them apart.
    for ( const auto overBy : { 1, 2 } ) {
        const auto pastLimit = QString::fromLatin1(
            QByteArray( FieldValueLimits::MaxBytes + overBy, 'b' ).toBase64() );
        REQUIRE( pastLimit.size() == 1398104 );
        CHECK_FALSE( atLimit.match( pastLimit ).hasMatch() );
        wire = maximal;
        wire.insert( QStringLiteral( "value" ), pastLimit );
        CHECK_FALSE( decodeFieldValue( toJson( wire ).toVariantMap() ).value );
    }

    // Event identities and source IDs in the wrong form; a byte range with an extra member; a
    // managed origin without its bytes.
    wire = physicalWire;
    wire.insert( QStringLiteral( "eventKey" ), QStringLiteral( "evt1:" ) + QString( 64, QLatin1Char( 'G' ) ) );
    reject( wire, QStringLiteral( "eventRef" ), event );
    wire = physicalWire;
    origin = wire.value( QStringLiteral( "origin" ) ).toMap();
    origin.insert( QStringLiteral( "sourceId" ), QStringLiteral( "813D99F8-C241-450F-9023-E891F2414C83" ) );
    wire.insert( QStringLiteral( "origin" ), origin );
    reject( wire, QStringLiteral( "eventRef" ), event );
    wire = physicalWire;
    origin = wire.value( QStringLiteral( "origin" ) ).toMap();
    auto range = origin.value( QStringLiteral( "bytes" ) ).toMap();
    range.insert( QStringLiteral( "length" ), QStringLiteral( "16" ) );
    origin.insert( QStringLiteral( "bytes" ), range );
    wire.insert( QStringLiteral( "origin" ), origin );
    reject( wire, QStringLiteral( "eventRef" ), event );
    wire = encodeEventRef( sampleEvents().back() );
    origin = wire.value( QStringLiteral( "origin" ) ).toMap();
    REQUIRE( origin.value( QStringLiteral( "kind" ) ).toString() == QLatin1String( "managed_bytes" ) );
    origin.remove( QStringLiteral( "bytes" ) );
    wire.insert( QStringLiteral( "origin" ), origin );
    reject( wire, QStringLiteral( "eventRef" ), event );

    // Dataset schemas: a malformed identity and a shape metadata version 2.
    wire = schemaWire;
    wire.insert( QStringLiteral( "schemaId" ), QStringLiteral( "schema1:" ) + QString( 63, QLatin1Char( 'a' ) ) );
    reject( wire, QStringLiteral( "datasetSchema" ), schemaDecodes );
    wire = schemaWire;
    wire.insert( QStringLiteral( "shapeMetadata" ), QVariantMap{ { QStringLiteral( "schemaVersion" ), 2 } } );
    reject( wire, QStringLiteral( "datasetSchema" ), schemaDecodes );
}

TEST_CASE( "F01 wire schema documents its code-point gap", "[data][F01][wireschema]" )
{
    // JSON Schema maxLength counts code points; the codecs bound UTF-16 code units. A field ID of
    // 100 astral characters (200 units) is within the schema's 128 but past the codec's 128
    // units: the documented direction of the gap, schema-valid yet refused by the decoder.
    const Validator validator( loadSchema() );
    QString astral;
    for ( int i = 0; i < 100; ++i )
        astral += QString::fromUcs4( U"\U0001F600", 1 );
    REQUIRE( astral.size() == 200 );
    auto wire = encodeDatasetSchema( sampleSchema() );
    auto columns = wire.value( QStringLiteral( "columns" ) ).toList();
    auto column = columns.at( 1 ).toMap();
    column.insert( QStringLiteral( "fieldId" ), astral );
    columns[ 1 ] = column;
    wire.insert( QStringLiteral( "columns" ), columns );
    CHECK( validator.validate( toJson( wire ), QStringLiteral( "datasetSchema" ) ).isEmpty() );
    // The codec refuses it for the length itself, not for a changed schema identity.
    const auto made = makeDatasetSchema( { DatasetColumn{ astral, QStringLiteral( "Astral" ),
                                                          FieldType::String, {},
                                                          DatasetRole::Dimension, {}, true,
                                                          false } } );
    CHECK_FALSE( made.value );
    CHECK( made.error.code == QLatin1String( "invalid_field_id" ) );
}

TEST_CASE( "F01 wire schema limits match the codecs at the boundary", "[data][F01][wireschema]" )
{
    // Each text limit: exactly at it, the envelope is schema-valid and round-trips; one past it,
    // the schema and the codec's factory both refuse it. (The factories, not the decoders, show
    // the codec side for event and schema identities: a mutated envelope would also fail on its
    // identity hash, which proves nothing about the limit.)
    const Validator validator( loadSchema() );
    const auto text = []( int size, char fill ) { return QString( size, QLatin1Char( fill ) ); };
    const auto schemaRejects = [ & ]( QVariantMap wire, const QString& definition ) {
        return !validator.validate( toJson( wire ), definition ).isEmpty();
    };
    const auto acceptEvent = [ & ]( const DataResult<EventRef>& made ) {
        REQUIRE( made.value );
        const auto wire = encodeEventRef( *made.value );
        requireValid( validator, wire, QStringLiteral( "eventRef" ) );
        const auto decoded = decodeEventRef( toJson( wire ).toVariantMap() );
        REQUIRE( decoded.value );
        CHECK( encodeEventRef( *decoded.value ) == wire );
        return wire;
    };
    const auto setOrigin = []( QVariantMap wire, const QString& key, const QVariant& value ) {
        auto origin = wire.value( QStringLiteral( "origin" ) ).toMap();
        origin.insert( key, value );
        wire.insert( QStringLiteral( "origin" ), origin );
        return wire;
    };

    // Identifiers: 256 units (inline source ID and format ID).
    auto wire = acceptEvent( makeInlineEventRef( { text( 256, 'i' ), 0, 2 }, policy ) );
    CHECK( schemaRejects( setOrigin( wire, QStringLiteral( "inlineSourceId" ), text( 257, 'i' ) ),
                          QStringLiteral( "eventRef" ) ) );
    CHECK_FALSE( makeInlineEventRef( { text( 257, 'i' ), 0, 2 }, policy ).value );
    const EventIdentityPolicy longPolicy{ text( 256, 'f' ), 2, 3, 0 };
    wire = acceptEvent( makeInlineEventRef( { QStringLiteral( "job" ), 0, 2 }, longPolicy ) );
    auto policyMap = wire.value( QStringLiteral( "policy" ) ).toMap();
    policyMap.insert( QStringLiteral( "formatId" ), text( 257, 'f' ) );
    wire.insert( QStringLiteral( "policy" ), policyMap );
    CHECK( schemaRejects( wire, QStringLiteral( "eventRef" ) ) );
    CHECK_FALSE( makeInlineEventRef( { QStringLiteral( "job" ), 0, 2 },
                                     EventIdentityPolicy{ text( 257, 'f' ), 2, 3, 0 } )
                     .value );

    // A deferred source: a 4096-unit path, a 128-unit encoding and a 1024-byte file identity.
    const auto deferredAt = [ & ]( int path, int encoding, int fileId, int digest ) {
        const SourceManifestEntry entry{ QStringLiteral( "manifest" ),
                                         QStringLiteral( "member" ),
                                         4,
                                         5,
                                         { text( path, 'p' ), QByteArray( fileId, 'x' ), 20, 20,
                                           3, std::nullopt, QByteArray( digest, 'd' ),
                                           text( encoding, 'e' ), 8 } };
        return makeDeferredEventRef(
            { QStringLiteral( "manifest" ), QStringLiteral( "member" ), 4, 5, 0, 2, std::nullopt },
            entry, policy );
    };
    wire = acceptEvent( deferredAt( 4096, 128, 1024, 32 ) );
    const auto setVerification = [ & ]( const QString& key, const QVariant& value ) {
        auto origin = wire.value( QStringLiteral( "origin" ) ).toMap();
        auto verification = origin.value( QStringLiteral( "verification" ) ).toMap();
        verification.insert( key, value );
        origin.insert( QStringLiteral( "verification" ), verification );
        auto changed = wire;
        changed.insert( QStringLiteral( "origin" ), origin );
        return changed;
    };
    CHECK( schemaRejects( setVerification( QStringLiteral( "canonicalOrigin" ), text( 4097, 'p' ) ),
                          QStringLiteral( "eventRef" ) ) );
    CHECK_FALSE( deferredAt( 4097, 128, 1024, 32 ).value );
    CHECK( schemaRejects( setVerification( QStringLiteral( "encoding" ), text( 129, 'e' ) ),
                          QStringLiteral( "eventRef" ) ) );
    CHECK_FALSE( deferredAt( 4096, 129, 1024, 32 ).value );
    CHECK( schemaRejects( setVerification( QStringLiteral( "platformFileId" ),
                                           QString::fromLatin1( QByteArray( 1025, 'x' ).toHex() ) ),
                          QStringLiteral( "eventRef" ) ) );
    CHECK_FALSE( deferredAt( 4096, 128, 1025, 32 ).value );
    // Empty texts where the codec requires one: the path and the encoding.
    CHECK( schemaRejects( setVerification( QStringLiteral( "canonicalOrigin" ), QString{} ),
                          QStringLiteral( "eventRef" ) ) );
    CHECK_FALSE( deferredAt( 0, 128, 1024, 32 ).value );
    CHECK( schemaRejects( setVerification( QStringLiteral( "encoding" ), QString{} ),
                          QStringLiteral( "eventRef" ) ) );
    CHECK_FALSE( deferredAt( 4096, 0, 1024, 32 ).value );
    // Hex is lowercase and whole bytes: uppercase or an odd length is refused by both.
    const auto upperDigest = QString( 64, QLatin1Char( 'A' ) );
    for ( const auto& [ key, hex ] :
          { std::pair{ QStringLiteral( "sha256Prefix" ), upperDigest },
            std::pair{ QStringLiteral( "platformFileId" ),
                       QStringLiteral( "ABCD" ) },
            std::pair{ QStringLiteral( "platformFileId" ), QStringLiteral( "abc" ) } } ) {
        const auto changed = setVerification( key, hex );
        INFO( key.toStdString() << "=" << hex.toStdString() );
        CHECK( schemaRejects( changed, QStringLiteral( "eventRef" ) ) );
        CHECK_FALSE( decodeEventRef( toJson( changed ).toVariantMap() ).value );
    }
    auto upperKey = wire;
    upperKey.insert( QStringLiteral( "eventKey" ),
                     QStringLiteral( "evt1:" ) + QString( 64, QLatin1Char( 'A' ) ) );
    CHECK( schemaRejects( upperKey, QStringLiteral( "eventRef" ) ) );
    CHECK_FALSE( decodeEventRef( toJson( upperKey ).toVariantMap() ).value );
    // The digest is exactly 32 bytes (64 hex digits).
    for ( const auto digest : { 31, 33 } ) {
        CHECK( schemaRejects( setVerification( QStringLiteral( "sha256Prefix" ),
                                               QString::fromLatin1( QByteArray( digest, 'd' ).toHex() ) ),
                              QStringLiteral( "eventRef" ) ) );
        CHECK_FALSE( deferredAt( 4096, 128, 1024, digest ).value );
    }

    // Dataset columns: field ID 128, name 256, unit 64, clock domain 256.
    const auto columnAt = [ & ]( int fieldId, int name, int unit, int clock ) {
        return makeDatasetSchema( { DatasetColumn{ text( fieldId, 'f' ), text( name, 'n' ),
                                                   FieldType::Timestamp, text( unit, 'u' ),
                                                   DatasetRole::Time, text( clock, 'c' ), false,
                                                   false } } );
    };
    const auto atLimit = columnAt( 128, 256, 64, 256 );
    REQUIRE( atLimit.value );
    const auto schemaWire = encodeDatasetSchema( *atLimit.value );
    requireValid( validator, schemaWire, QStringLiteral( "datasetSchema" ) );
    const auto decodedSchema = decodeDatasetSchema( toJson( schemaWire ).toVariantMap() );
    REQUIRE( decodedSchema.value );
    CHECK( encodeDatasetSchema( *decodedSchema.value ) == schemaWire );
    const auto columnPast = [ & ]( const QString& key, const QString& value ) {
        auto changed = schemaWire;
        auto columns = changed.value( QStringLiteral( "columns" ) ).toList();
        auto column = columns.at( 0 ).toMap();
        column.insert( key, value );
        columns[ 0 ] = column;
        changed.insert( QStringLiteral( "columns" ), columns );
        return schemaRejects( changed, QStringLiteral( "datasetSchema" ) );
    };
    CHECK( columnPast( QStringLiteral( "fieldId" ), text( 129, 'f' ) ) );
    CHECK_FALSE( columnAt( 129, 256, 64, 256 ).value );
    CHECK( columnPast( QStringLiteral( "name" ), text( 257, 'n' ) ) );
    CHECK_FALSE( columnAt( 128, 257, 64, 256 ).value );
    CHECK( columnPast( QStringLiteral( "name" ), QString{} ) );
    CHECK_FALSE( columnAt( 128, 0, 64, 256 ).value );
    // A schema identity in uppercase hex.
    auto upperSchema = schemaWire;
    upperSchema.insert( QStringLiteral( "schemaId" ),
                        upperSchema.value( QStringLiteral( "schemaId" ) ).toString().toUpper().replace(
                            QStringLiteral( "SCHEMA1:" ), QStringLiteral( "schema1:" ) ) );
    CHECK( schemaRejects( upperSchema, QStringLiteral( "datasetSchema" ) ) );
    CHECK_FALSE( decodeDatasetSchema( toJson( upperSchema ).toVariantMap() ).value );
    CHECK( columnPast( QStringLiteral( "unit" ), text( 65, 'u' ) ) );
    CHECK_FALSE( columnAt( 128, 256, 65, 256 ).value );
    CHECK( columnPast( QStringLiteral( "clockDomain" ), text( 257, 'c' ) ) );
    CHECK_FALSE( columnAt( 128, 256, 64, 257 ).value );

    // Revisions and references: job ID, schema ID and token of 256 units. These carry no identity
    // hash, so the decoders show the codec side directly.
    const auto revision
        = makeDatasetRevisionStamp( text( 256, 'j' ), 1, 2, 3, text( 256, 's' ) );
    REQUIRE( revision.value );
    const auto reference
        = makeDatasetReference( DatasetReferenceKind::Cursor, *revision.value, text( 256, 't' ) );
    REQUIRE( reference.value );
    const auto referenceWire = encodeDatasetReference( *reference.value );
    requireValid( validator, referenceWire, QStringLiteral( "datasetReference" ) );
    const auto decodedReference = decodeDatasetReference( toJson( referenceWire ).toVariantMap() );
    REQUIRE( decodedReference.value );
    CHECK( encodeDatasetReference( *decodedReference.value ) == referenceWire );
    auto pastWire = referenceWire;
    pastWire.insert( QStringLiteral( "token" ), text( 257, 't' ) );
    CHECK( schemaRejects( pastWire, QStringLiteral( "datasetReference" ) ) );
    CHECK_FALSE( decodeDatasetReference( toJson( pastWire ).toVariantMap() ).value );
    for ( const auto* key : { "jobId", "schemaId" } ) {
        auto revisionWire = encodeDatasetRevision( *revision.value );
        revisionWire.insert( QString::fromLatin1( key ), text( 257, 'x' ) );
        CHECK( schemaRejects( revisionWire, QStringLiteral( "datasetRevision" ) ) );
        CHECK_FALSE( decodeDatasetRevision( toJson( revisionWire ).toVariantMap() ).value );
    }

    // A raw lexeme of exactly 1048576 units is kept; the overlong case is in the rejection test.
    const auto rawAtLimit
        = makeFieldValue( QStringLiteral( "s" ), text( FieldValueLimits::MaxTextUnits, 'r' ) );
    REQUIRE( rawAtLimit.value );
    const auto valueWire = encodeFieldValue( *rawAtLimit.value );
    requireValid( validator, valueWire, QStringLiteral( "fieldValue" ) );
    const auto rawDecoded = decodeFieldValue( toJson( valueWire ).toVariantMap() );
    REQUIRE( rawDecoded.value );
    CHECK( encodeFieldValue( *rawDecoded.value ) == valueWire );

    // Exactly at the remaining value limits: an Invalid reason of 256 units, a string of 1048576
    // units, a decimal coefficient of 256 digits (signed or not) and a scale of +-6144.
    const auto acceptValue = [ & ]( ValuePayload payload, std::optional<QString> raw = {} ) {
        const auto made = makeFieldValue( std::move( payload ), std::move( raw ) );
        REQUIRE( made.value );
        const auto envelope = encodeFieldValue( *made.value );
        requireValid( validator, envelope, QStringLiteral( "fieldValue" ) );
        const auto decoded = decodeFieldValue( toJson( envelope ).toVariantMap() );
        REQUIRE( decoded.value );
        CHECK( encodeFieldValue( *decoded.value ) == envelope );
    };
    acceptValue( InvalidValue{ text( FieldValueLimits::MaxReasonUnits, 'r' ) }, QStringLiteral( "x" ) );
    acceptValue( text( FieldValueLimits::MaxTextUnits, 's' ) );
    const auto digits = QStringLiteral( "1" ) + text( FieldValueLimits::MaxCoefficientDigits - 1, '0' );
    acceptValue( DecimalValue{ digits, 0 } );
    acceptValue( DecimalValue{ QStringLiteral( "-" ) + digits, 0 } );
    acceptValue( DecimalValue{ QStringLiteral( "15" ), FieldValueLimits::MaxDecimalScale } );
    acceptValue( DecimalValue{ QStringLiteral( "15" ), -FieldValueLimits::MaxDecimalScale } );

    // The base64 pattern runs on a valid value of exactly the validator's subject limit (49152
    // bytes encode to 65536 characters), so the guard is below the engine's match limits.
    const auto atGuard = QByteArray( 49152, 'g' );
    REQUIRE( atGuard.toBase64().size() == 65536 );
    acceptValue( atGuard );

    // A schema of exactly 64 columns.
    QVector<DatasetColumn> columns;
    for ( int i = 0; i < DatasetSchemaLimits::MaxColumns; ++i )
        columns.push_back( { QStringLiteral( "c%1" ).arg( i ), QStringLiteral( "C%1" ).arg( i ),
                             FieldType::String, {}, DatasetRole::Dimension, {}, true, false } );
    const auto wide = makeDatasetSchema( columns );
    REQUIRE( wide.value );
    const auto wideWire = encodeDatasetSchema( *wide.value );
    requireValid( validator, wideWire, QStringLiteral( "datasetSchema" ) );
    const auto decodedWide = decodeDatasetSchema( toJson( wideWire ).toVariantMap() );
    REQUIRE( decodedWide.value );
    CHECK( encodeDatasetSchema( *decodedWide.value ) == wideWire );

    // A deferred source with a provisional line: its complete line count stays below the quint64
    // maximum (the codec counts one more line for the provisional one).
    const auto provisionalAt = [ & ]( quint64 complete ) {
        const SourceManifestEntry entry{ QStringLiteral( "manifest" ),
                                         QStringLiteral( "member" ),
                                         4,
                                         5,
                                         { QStringLiteral( "/logs/member.log" ), QByteArray{}, 20,
                                           20, complete, 16, QByteArray( 32, 'd' ),
                                           QStringLiteral( "UTF-8" ), 8 } };
        return makeDeferredEventRef(
            { QStringLiteral( "manifest" ), QStringLiteral( "member" ), 4, 5, 0, 2, std::nullopt },
            entry, policy );
    };
    const auto maxU64 = std::numeric_limits<quint64>::max();
    wire = acceptEvent( provisionalAt( maxU64 - 1 ) );
    auto origin = wire.value( QStringLiteral( "origin" ) ).toMap();
    auto verification = origin.value( QStringLiteral( "verification" ) ).toMap();
    verification.insert( QStringLiteral( "completeLineCount" ), QString::number( maxU64 ) );
    origin.insert( QStringLiteral( "verification" ), verification );
    wire.insert( QStringLiteral( "origin" ), origin );
    CHECK( schemaRejects( wire, QStringLiteral( "eventRef" ) ) );
    CHECK_FALSE( provisionalAt( maxU64 ).value );
}

TEST_CASE( "F01 wire schema integer ranges match exact arithmetic", "[data][F01][wireschema]" )
{
    // Every digit of every range bound changed to every other digit: the pattern's answer must be
    // the exact arithmetic answer, so a typo in any branch of a generated range pattern fails here.
    // For uint64 and int64 field values, the decoder must agree too.
    const Validator validator( loadSchema() );
    struct Range {
        QString definition;
        QString minimum; // as a decimal string, may be negative
        QString maximum;
    };
    const QVector<Range> ranges{
        { QStringLiteral( "uint64String" ), QStringLiteral( "0" ), QStringLiteral( "18446744073709551615" ) },
        { QStringLiteral( "lineNumberString" ), QStringLiteral( "1" ), QStringLiteral( "18446744073709551615" ) },
        { QStringLiteral( "nonNegativeInt64String" ), QStringLiteral( "0" ), QStringLiteral( "9223372036854775807" ) },
        { QStringLiteral( "int64String" ), QStringLiteral( "-9223372036854775808" ),
          QStringLiteral( "9223372036854775807" ) } };
    // Compares two canonical decimal strings exactly (no overflow: by length, then digit by digit).
    const auto compare = []( const QString& a, const QString& b ) {
        const bool negA = a.startsWith( QLatin1Char( '-' ) ), negB = b.startsWith( QLatin1Char( '-' ) );
        if ( negA != negB )
            return negA ? -1 : 1;
        const auto magA = negA ? a.mid( 1 ) : a, magB = negB ? b.mid( 1 ) : b;
        int order = magA.size() != magB.size() ? ( magA.size() < magB.size() ? -1 : 1 )
                                               : magA.compare( magB );
        order = order < 0 ? -1 : ( order > 0 ? 1 : 0 );
        return negA ? -order : order;
    };
    const auto canonical = []( const QString& value ) {
        const auto magnitude = value.startsWith( QLatin1Char( '-' ) ) ? value.mid( 1 ) : value;
        if ( magnitude.isEmpty() || ( magnitude.size() > 1 && magnitude.at( 0 ) == QLatin1Char( '0' ) ) )
            return false;
        for ( const auto ch : magnitude )
            if ( ch < QLatin1Char( '0' ) || ch > QLatin1Char( '9' ) )
                return false;
        return value != QLatin1String( "-0" );
    };
    int checked = 0;
    for ( const auto& range : ranges ) {
        const QRegularExpression pattern(
            validator.def( range.definition ).value( QStringLiteral( "pattern" ) ).toString() );
        REQUIRE( pattern.isValid() );
        QStringList candidates;
        for ( const auto& bound : { range.minimum, range.maximum } ) {
            const auto start = bound.startsWith( QLatin1Char( '-' ) ) ? 1 : 0;
            for ( int i = start; i < bound.size(); ++i ) {
                for ( char digit = '0'; digit <= '9'; ++digit ) {
                    auto changed = bound;
                    changed[ i ] = QLatin1Char( digit );
                    candidates << changed;
                }
            }
            candidates << bound + QLatin1Char( '0' ) << bound.left( bound.size() - 1 );
        }
        // Every length from one digit up: 10...0 and 99...9, with both signs where the range is
        // signed, so a pattern that rejects short values (such as "-7") fails too.
        const bool signedRange = range.minimum.startsWith( QLatin1Char( '-' ) );
        const auto longest = range.maximum.size() + 1;
        for ( int length = 1; length <= longest; ++length ) {
            for ( const auto& magnitude :
                  { QStringLiteral( "1" ) + QString( length - 1, QLatin1Char( '0' ) ),
                    QString( length, QLatin1Char( '9' ) ) } ) {
                candidates << magnitude;
                if ( signedRange )
                    candidates << QStringLiteral( "-" ) + magnitude;
            }
        }
        for ( const auto& candidate : candidates ) {
            const bool expected = canonical( candidate ) && compare( candidate, range.minimum ) >= 0
                                  && compare( candidate, range.maximum ) <= 0;
            INFO( range.definition.toStdString() << " " << candidate.toStdString() );
            CHECK( pattern.match( candidate ).hasMatch() == expected );
            ++checked;
            if ( range.definition == QLatin1String( "uint64String" )
                 || range.definition == QLatin1String( "int64String" ) ) {
                const auto type = range.definition == QLatin1String( "uint64String" )
                                      ? QStringLiteral( "uint64" )
                                      : QStringLiteral( "int64" );
                const QVariantMap wire{ { QStringLiteral( "schemaVersion" ), 1 },
                                        { QStringLiteral( "type" ), type },
                                        { QStringLiteral( "value" ), candidate } };
                CHECK( decodeFieldValue( wire ).value.has_value() == expected );
            }
        }
    }
    CHECK( checked > 500 );
}

TEST_CASE( "F01 typed-values fixture is valid and round-trips exactly", "[data][F01][wireschema]" )
{
    const Validator validator( loadSchema() );
    QFile file( QString::fromUtf8( TYPED_VALUES_FIXTURE_PATH ) );
    REQUIRE( file.open( QIODevice::ReadOnly ) );
    int lines = 0;
    while ( !file.atEnd() ) {
        const auto line = file.readLine().trimmed();
        if ( line.isEmpty() )
            continue;
        ++lines;
        INFO( "fixture line " << lines << ": " << line.toStdString() );
        QJsonParseError error{};
        const auto document = QJsonDocument::fromJson( line, &error );
        REQUIRE( error.error == QJsonParseError::NoError );
        const auto json = document.object();
        CHECK( validator.validate( json, QStringLiteral( "fieldValue" ) ).isEmpty() );
        const auto decoded = decodeFieldValue( json.toVariantMap() );
        REQUIRE( decoded.value );
        CHECK( toJson( encodeFieldValue( *decoded.value ) ) == json );
    }
    CHECK( lines == 17 );
}
