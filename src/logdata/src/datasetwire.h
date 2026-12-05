// Copyright (C) 2026 CILogg contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Private strict-codec helpers shared by the F01g query and page codecs. They follow the rules of
// the existing F01 codecs: exact member sets, schema version 1 as a JSON number, canonical
// decimal-string 64-bit counters, bounded UTF-16 text without control characters or unpaired
// surrogates. Not installed and not part of any public contract.
#include "dataresult.h"
#include <QMetaType>
#include <QVariantList>
#include <QVariantMap>
#include <cstring>
#include <initializer_list>
#include <utility>

namespace cilogg {
namespace datasetwire {
inline DataError error( const char* code, QString path = {} )
{
    const auto reason = QString::fromLatin1( code );
    return { reason, reason, std::move( path ), {} };
}
// Prefixes a nested error path, e.g. "stages[2]" + "parameters.count".
inline DataError nested( DataError inner, const QString& prefix )
{
    inner.fieldId = inner.fieldId.isEmpty() ? prefix : prefix + QLatin1Char( '.' ) + inner.fieldId;
    return inner;
}
// Places an error from a reused F01 codec (revision, reference, schema, field value) at the
// nested object. Those codecs may put caller data, such as a column's field ID, in fieldId;
// only the code and message are kept.
inline DataError at( DataError inner, QString path )
{
    inner.fieldId = std::move( path );
    return inner;
}
inline QString indexed( const char* member, qint64 index )
{
    return QString::fromLatin1( member ) + QLatin1Char( '[' ) + QString::number( index )
           + QLatin1Char( ']' );
}
inline bool boundedText( const QString& value, int maximum, bool emptyAllowed )
{
    if ( value.size() > maximum || ( !emptyAllowed && value.isEmpty() ) )
        return false;
    for ( int i = 0; i < value.size(); ++i ) {
        const auto ch = value.at( i );
        if ( ch.unicode() < 32 || ch.unicode() == 127 )
            return false;
        if ( ch.isHighSurrogate() ) {
            if ( ++i >= value.size() || !value.at( i ).isLowSurrogate() )
                return false;
        }
        else if ( ch.isLowSurrogate() )
            return false;
    }
    return true;
}
// Every required member present, nothing beyond the required and optional members. A missing
// member is reported at its own path; an unknown member at the path of the object holding it
// (empty, relative to that object), so caller-chosen key text never enters an error path.
inline bool checkMembers( const QVariantMap& map, std::initializer_list<const char*> required,
                          std::initializer_list<const char*> optional, const char* shapeCode,
                          DataError& failure )
{
    qint64 known = 0;
    for ( const auto* key : required ) {
        if ( !map.contains( QString::fromLatin1( key ) ) ) {
            failure = error( shapeCode, QString::fromLatin1( key ) );
            return false;
        }
        ++known;
    }
    for ( const auto* key : optional )
        if ( map.contains( QString::fromLatin1( key ) ) )
            ++known;
    if ( static_cast<qint64>( map.size() ) != known ) {
        failure = error( shapeCode );
        return false;
    }
    return true;
}
inline bool stringMember( const QVariantMap& map, const char* key, QString& result )
{
    const auto value = map.value( QString::fromLatin1( key ) );
    if ( value.userType() != QMetaType::QString )
        return false;
    result = value.toString();
    return true;
}
inline bool boolMember( const QVariantMap& map, const char* key, bool& result )
{
    const auto value = map.value( QString::fromLatin1( key ) );
    if ( value.userType() != QMetaType::Bool )
        return false;
    result = value.toBool();
    return true;
}
inline bool mapMember( const QVariantMap& map, const char* key, QVariantMap& result )
{
    const auto value = map.value( QString::fromLatin1( key ) );
    if ( value.userType() != QMetaType::QVariantMap )
        return false;
    result = value.toMap();
    return true;
}
inline bool listMember( const QVariantMap& map, const char* key, QVariantList& result )
{
    const auto value = map.value( QString::fromLatin1( key ) );
    if ( value.userType() != QMetaType::QVariantList )
        return false;
    result = value.toList();
    return true;
}
// Canonical unsigned decimal: no sign, no leading zero, no spaces, at most 20 digits, in range.
inline bool canonicalU64( const QString& token, quint64& result )
{
    if ( token.isEmpty() || token.size() > 20
         || ( token.size() > 1 && token.front() == QLatin1Char( '0' ) ) )
        return false;
    for ( const auto ch : token )
        if ( ch < QLatin1Char( '0' ) || ch > QLatin1Char( '9' ) )
            return false;
    bool ok = false;
    result = token.toULongLong( &ok, 10 );
    return ok;
}
inline bool u64Member( const QVariantMap& map, const char* key, quint64& result )
{
    QString token;
    return stringMember( map, key, token ) && canonicalU64( token, result );
}
inline bool versionOne( const QVariant& value )
{
    switch ( value.userType() ) {
    case QMetaType::Int:
    case QMetaType::UInt:
    case QMetaType::LongLong:
    case QMetaType::ULongLong:
        return value.toString() == QStringLiteral( "1" );
    case QMetaType::Double: {
        const auto number = value.toDouble();
        quint64 bits = 0;
        static_assert( sizeof( bits ) == sizeof( number ), "64-bit JSON double required" );
        std::memcpy( &bits, &number, sizeof( bits ) );
        return bits == 0x3ff0000000000000ULL;
    }
    default:
        return false;
    }
}
// The version is checked before the member set so that a newer document reports its version,
// not the members that version added. A missing version is a shape error (shapeCode).
inline bool checkVersion( const QVariantMap& map, const char* shapeCode, DataError& failure )
{
    const auto key = QStringLiteral( "schemaVersion" );
    if ( !map.contains( key ) ) {
        failure = error( shapeCode, key );
        return false;
    }
    if ( !versionOne( map.value( key ) ) ) {
        failure = error( "unsupported_schema_version", key );
        return false;
    }
    return true;
}
} // namespace datasetwire
} // namespace cilogg
