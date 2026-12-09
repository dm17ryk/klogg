// Copyright (C) 2026 CILogg contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// MD03c1 (issue #61): the decoded-message result contract. Exact integers, absent versus empty
// fields, the four independent states and strict refusal of a malformed result.
#include "decoderresult.h"

#include <QJsonDocument>
#include <catch2/catch.hpp>
#include <limits>

using namespace cilogg::logformat;

namespace {

FieldValue valueOf( ValuePayload payload )
{
    auto made = makeFieldValue( std::move( payload ) );
    REQUIRE( made.value );
    return *made.value;
}

DecodedMessage sampleMessage()
{
    DecodedField leaf;
    leaf.name = QStringLiteral( "counter" );
    leaf.display = QStringLiteral( "0xffffffffffffffff" );
    leaf.raw = QStringLiteral( "FFFFFFFFFFFFFFFF" );
    leaf.offset = std::numeric_limits<qint64>::max();
    leaf.width = 0;
    leaf.value = valueOf( std::numeric_limits<quint64>::max() );

    DecodedField skipped;
    skipped.name = QStringLiteral( "later" );
    skipped.display = QStringLiteral( "Skipped: missing size" );
    skipped.detail = QStringLiteral( "Field: frame.later" );
    skipped.status = DecodedFieldStatus::Skipped;

    DecodedField group;
    group.name = QStringLiteral( "frame" );
    group.display = QStringLiteral( "9 bytes" );
    group.offset = 0;
    group.width = 9;
    group.children = { leaf, skipped };

    DecodedField error;
    error.name = QStringLiteral( "Error" );
    error.display = QStringLiteral( "Missing block: body_x" );
    error.status = DecodedFieldStatus::Error;

    DecodedMessage message;
    message.decoder = QStringLiteral( "Synthetic frame" );
    message.backend = QStringLiteral( "json_preview" );
    message.offsetSpace = QStringLiteral( "legacy_preview_buffer" );
    message.completeness = DecodeCompleteness::Truncated;
    message.integrity = DecodeIntegrity::Invalid;
    message.assembly = DecodeAssembly::Reassembled;
    message.fidelity = DecodeFidelity::Lossy;
    message.reason = QStringLiteral( "result_limit" );
    message.fields = { group, error };
    return message;
}

DecodedMessage roundTrip( const QVariantMap& wire )
{
    auto decoded = decodeDecodedMessage( wire );
    INFO( decoded.error.code.toStdString() );
    REQUIRE( decoded.value );
    return *decoded.value;
}

QString refusal( const QVariantMap& wire )
{
    const auto decoded = decodeDecodedMessage( wire );
    CHECK_FALSE( decoded.value );
    return decoded.error.code;
}

QVariantMap firstField( const QVariantMap& wire )
{
    return wire.value( "fields" ).toList().first().toMap();
}

QVariantMap withFirstField( QVariantMap wire, const QVariantMap& field )
{
    auto fields = wire.value( "fields" ).toList();
    fields[ 0 ] = field;
    wire.insert( "fields", fields );
    return wire;
}

} // namespace

TEST_CASE( "MD03c1 decoded message round-trips exactly", "[decoderresult][MD03c]" )
{
    const auto wire = encodeDecodedMessage( sampleMessage() );
    CHECK( wire.value( "version" ).toInt() == DecodedMessageVersion );

    const auto back = roundTrip( wire );
    CHECK( encodeDecodedMessage( back ) == wire );
    CHECK( back.completeness == DecodeCompleteness::Truncated );
    CHECK( back.integrity == DecodeIntegrity::Invalid );
    CHECK( back.assembly == DecodeAssembly::Reassembled );
    CHECK( back.fidelity == DecodeFidelity::Lossy );
    REQUIRE( back.fields.size() == 2 );

    const auto& group = back.fields.at( 0 );
    REQUIRE( group.children.size() == 2 );
    const auto& leaf = group.children.at( 0 );
    CHECK( leaf.offset == std::numeric_limits<qint64>::max() );
    // Zero is a width, not "no width".
    CHECK( leaf.width == qint64{ 0 } );
    REQUIRE( leaf.value );
    CHECK( std::get<quint64>( leaf.value->payload() ) == std::numeric_limits<quint64>::max() );

    const auto& skipped = group.children.at( 1 );
    CHECK_FALSE( skipped.offset );
    CHECK_FALSE( skipped.width );
    CHECK_FALSE( skipped.value );
    CHECK( skipped.raw.isEmpty() );
    CHECK( skipped.status == DecodedFieldStatus::Skipped );
    CHECK( back.fields.at( 1 ).status == DecodedFieldStatus::Error );
}

TEST_CASE( "MD03c1 decoded message states are independent", "[decoderresult][MD03c]" )
{
    for ( const auto completeness : { DecodeCompleteness::Complete, DecodeCompleteness::Truncated,
                                      DecodeCompleteness::Failed } ) {
        for ( const auto integrity :
              { DecodeIntegrity::Unchecked, DecodeIntegrity::Valid, DecodeIntegrity::Invalid } ) {
            for ( const auto assembly : { DecodeAssembly::Single, DecodeAssembly::Reassembled,
                                          DecodeAssembly::Partial } ) {
                for ( const auto fidelity : { DecodeFidelity::Exact, DecodeFidelity::Lossy } ) {
                    DecodedMessage message;
                    message.completeness = completeness;
                    message.integrity = integrity;
                    message.assembly = assembly;
                    message.fidelity = fidelity;
                    const auto back = roundTrip( encodeDecodedMessage( message ) );
                    CHECK( back.completeness == completeness );
                    CHECK( back.integrity == integrity );
                    CHECK( back.assembly == assembly );
                    CHECK( back.fidelity == fidelity );
                }
            }
        }
    }
}

TEST_CASE( "MD03c1 decoded message survives JSON", "[decoderresult][MD03c]" )
{
    auto message = sampleMessage();
    // JSON numbers are doubles: offsets below 2^53 stay exact.
    constexpr qint64 LargestExact = ( qint64{ 1 } << 53 ) - 1;
    message.fields.at( 0 ).children.at( 0 ).offset = LargestExact;
    const auto wire = encodeDecodedMessage( message );
    const auto json = QJsonDocument::fromVariant( wire ).toJson( QJsonDocument::Compact );
    const auto back = roundTrip( QJsonDocument::fromJson( json ).toVariant().toMap() );
    CHECK( back.fields.at( 0 ).children.at( 0 ).offset == LargestExact );
    CHECK( back.fields.at( 0 ).width == qint64{ 9 } );
    REQUIRE( back.fields.at( 0 ).children.at( 0 ).value );
    CHECK( std::get<quint64>( back.fields.at( 0 ).children.at( 0 ).value->payload() )
           == std::numeric_limits<quint64>::max() );
}

TEST_CASE( "MD03c1 decoded message refuses a malformed result", "[decoderresult][MD03c]" )
{
    const auto wire = encodeDecodedMessage( sampleMessage() );

    auto changed = wire;
    changed.insert( "version", 2 );
    CHECK( refusal( changed ) == "decoded_message.version" );
    changed = wire;
    changed.remove( "version" );
    CHECK( refusal( changed ) == "decoded_message.version" );

    changed = wire;
    changed.insert( "integrity", "checked" );
    CHECK( refusal( changed ) == "decoded_message.state" );
    changed = wire;
    changed.insert( "decoder", 7 );
    CHECK( refusal( changed ) == "decoded_message.text" );

    auto field = firstField( wire );
    field.insert( "status", "fine" );
    CHECK( refusal( withFirstField( wire, field ) ) == "decoded_message.field_status" );

    // 2^53 as a double is refused: 2^53 + 1 in JSON reads back as the same double.
    for ( const auto& bad : { QVariant( 1.5 ), QVariant( QStringLiteral( "3" ) ),
                              QVariant( 9007199254740992.0 ), QVariant( qint64{ -1 } ),
                              QVariant( -2.0 ),
                              QVariant( std::numeric_limits<quint64>::max() ) } ) {
        field = firstField( wire );
        field.insert( "offset", bad );
        CHECK( refusal( withFirstField( wire, field ) ) == "decoded_message.field_integer" );
    }

    field = firstField( wire );
    field.insert( "value", QVariantMap{ { "type", "nonsense" } } );
    CHECK_FALSE( refusal( withFirstField( wire, field ) ).isEmpty() );

    field = firstField( wire );
    field.insert( "children", QStringLiteral( "none" ) );
    CHECK( refusal( withFirstField( wire, field ) ) == "decoded_message.fields_not_list" );
}

TEST_CASE( "MD03c1 decoded message bounds depth and size", "[decoderresult][MD03c]" )
{
    DecodedField deepest;
    for ( int depth = 1; depth < MaxDecodedFieldDepth; ++depth ) {
        DecodedField parent;
        parent.children.push_back( std::move( deepest ) );
        deepest = std::move( parent );
    }
    DecodedMessage message;
    message.fields.push_back( deepest );
    // MaxDecodedFieldDepth levels are accepted, one more is refused.
    roundTrip( encodeDecodedMessage( message ) );

    DecodedField tooDeep;
    tooDeep.children.push_back( deepest );
    message.fields = { tooDeep };
    CHECK( refusal( encodeDecodedMessage( message ) ) == "decoded_message.too_deep" );

    message.fields.assign( MaxDecodedFields + 1, DecodedField{} );
    CHECK( refusal( encodeDecodedMessage( message ) ) == "decoded_message.too_many_fields" );
}
