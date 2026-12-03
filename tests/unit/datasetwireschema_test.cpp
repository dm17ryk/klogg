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

private:
    static bool isInteger( const QJsonValue& value )
    {
        if ( !value.isDouble() )
            return false;
        const auto number = value.toDouble();
        return number == static_cast<double>( static_cast<qint64>( number ) );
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
            const auto& keyword = it.key();
            const auto rule = it.value();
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
                const QRegularExpression pattern( rule.toString() );
                REQUIRE( pattern.isValid() );
                if ( value.isString() && !pattern.match( value.toString() ).hasMatch() )
                    errors << path + QStringLiteral( ": does not match " ) + rule.toString();
            }
            else if ( keyword == QLatin1String( "minLength" ) ) {
                if ( value.isString() && value.toString().size() < rule.toInt() )
                    errors << path + QStringLiteral( ": too short" );
            }
            else if ( keyword == QLatin1String( "maxLength" ) ) {
                if ( value.isString() && value.toString().size() > rule.toInt() )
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
                    check( value, branch.toObject(), path, branchErrors );
                    matches += branchErrors.isEmpty() ? 1 : 0;
                }
                const bool ok = keyword == QLatin1String( "oneOf" ) ? matches == 1 : matches >= 1;
                if ( !ok )
                    errors << path + QStringLiteral( ": %1 matched %2 branches" )
                                         .arg( keyword )
                                         .arg( matches );
            }
            else if ( keyword == QLatin1String( "not" ) ) {
                QStringList branchErrors;
                check( value, rule.toObject(), path, branchErrors );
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

    QJsonObject root_;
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
    add( makeManagedByteEventRef( { QStringLiteral( "communication" ), QStringLiteral( "recording" ),
                                    QStringLiteral( "segment" ),
                                    std::numeric_limits<quint64>::max(),
                                    { 9007199254740993ULL, 18446744073709551615ULL } },
                                  policy ) );
    return events;
}

const QVector<DatasetRole>& allRoles()
{
    static const QVector<DatasetRole> roles{
        DatasetRole::Unspecified, DatasetRole::Dimension,     DatasetRole::Measure,
        DatasetRole::Time,        DatasetRole::Source,        DatasetRole::Event,
        DatasetRole::LowerBound,  DatasetRole::UpperBound,    DatasetRole::Count,
        DatasetRole::Numerator,   DatasetRole::Denominator,   DatasetRole::Duration,
        DatasetRole::HierarchyPath, DatasetRole::EdgeSource,  DatasetRole::EdgeTarget,
        DatasetRole::Lineage };
    return roles;
}

const QVector<FieldType>& allTypes()
{
    static const QVector<FieldType> types{
        FieldType::Missing, FieldType::Null,      FieldType::Bool,     FieldType::Int64,
        FieldType::UInt64,  FieldType::Decimal,   FieldType::Float64,  FieldType::String,
        FieldType::Bytes,   FieldType::Timestamp, FieldType::Duration, FieldType::Array,
        FieldType::Object,  FieldType::Invalid };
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

    for ( const auto& event : sampleEvents() ) {
        const auto wire = encodeEventRef( event );
        requireValid( validator, wire, QStringLiteral( "eventRef" ) );
        const auto decoded = decodeEventRef( toJson( wire ).toVariantMap() );
        REQUIRE( decoded.value );
        CHECK( encodeEventRef( *decoded.value ) == wire );
    }

    const auto schema = sampleSchema();
    const auto schemaWire = encodeDatasetSchema( schema );
    requireValid( validator, schemaWire, QStringLiteral( "datasetSchema" ) );
    const auto decodedSchema = decodeDatasetSchema( toJson( schemaWire ).toVariantMap() );
    REQUIRE( decodedSchema.value );
    CHECK( encodeDatasetSchema( *decodedSchema.value ) == schemaWire );

    const auto revision = sampleRevision( schema.schemaId() );
    requireValid( validator, encodeDatasetRevision( revision ), QStringLiteral( "datasetRevision" ) );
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
    requireValid( validator, encodeDatasetSchema( *schema.value ),
                  QStringLiteral( "datasetSchema" ) );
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

    // A revision counter past the quint64 range.
    wire = encodeDatasetRevision( sampleRevision( sampleSchema().schemaId() ) );
    wire.insert( QStringLiteral( "datasetRevision" ), QStringLiteral( "18446744073709551616" ) );
    reject( wire, QStringLiteral( "datasetRevision" ), []( const QVariantMap& map ) {
        return decodeDatasetRevision( map ).value.has_value();
    } );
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
