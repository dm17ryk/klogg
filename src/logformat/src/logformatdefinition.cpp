// Copyright (C) 2026 CILogg contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "logformatdefinition.h"

#include <QJsonDocument>
#include <QSet>
#include <QUuid>
#include <array>
#include <utility>

namespace cilogg::logformat {
namespace {
constexpr std::array<std::pair<ParserKind, const char*>, 7> parserNames{ {
    { ParserKind::PlainText, "plain_text" },
    { ParserKind::Json, "json" },
    { ParserKind::Regex, "regex" },
    { ParserKind::Logfmt, "logfmt" },
    { ParserKind::Delimited, "delimited" },
    { ParserKind::Syslog, "syslog" },
    { ParserKind::Xml, "xml" },
} };
constexpr std::array<std::pair<ProfileSource, const char*>, 4> sourceNames{ {
    { ProfileSource::Builtin, "builtin" },
    { ProfileSource::Plugin, "plugin" },
    { ProfileSource::Imported, "imported" },
    { ProfileSource::User, "user" },
} };

cilogg::DataStatus failure( const char* code, const QString& path, const QString& message = {} )
{
    return { false, DataError{ QString::fromLatin1( code ), message, path, std::nullopt } };
}
QString indexed( const char* member, std::size_t index )
{
    return QStringLiteral( "%1[%2]" ).arg( QLatin1String( member ) ).arg( index );
}
bool hasControl( QStringView text )
{
    for ( const auto unit : text )
        if ( unit.unicode() < 0x20 || unit.unicode() == 0x7f )
            return true;
    return false;
}
// Visible text: nonempty when required, bounded, no control characters.
bool boundedText( const QString& text, int maxUnits, bool allowEmpty )
{
    return ( allowEmpty || !text.isEmpty() ) && text.size() <= maxUnits && !hasControl( text );
}
bool validFieldId( const QString& id )
{
    if ( id.isEmpty() || id.size() > ProfileLimits::MaxFieldIdUnits )
        return false;
    for ( const auto unit : id ) {
        const auto c = unit.unicode();
        const bool ok = ( c >= 'a' && c <= 'z' ) || ( c >= 'A' && c <= 'Z' )
                        || ( c >= '0' && c <= '9' ) || c == '_' || c == '.' || c == '-';
        if ( !ok )
            return false;
    }
    return true;
}
bool declarableType( FieldType type )
{
    return type != FieldType::Missing && type != FieldType::Null && type != FieldType::Invalid;
}
cilogg::DataStatus checkStringList( const QVariant& value, const QString& path, int maxItems,
                                    int maxUnits )
{
    // A decoded profile holds a QVariantList; a definition built in code may hold a QStringList.
    if ( value.userType() != QMetaType::QVariantList && value.userType() != QMetaType::QStringList )
        return failure( "invalid_parser_options", path, QStringLiteral( "expected a list" ) );
    const auto list = value.toList();
    if ( list.size() > maxItems )
        return failure( "invalid_parser_options", path, QStringLiteral( "too many entries" ) );
    QSet<QString> seen;
    for ( int i = 0; i < list.size(); ++i ) {
        const auto item = list.at( i );
        const auto itemPath = QStringLiteral( "%1[%2]" ).arg( path ).arg( i );
        if ( item.userType() != QMetaType::QString
             || !boundedText( item.toString(), maxUnits, false ) )
            return failure( "invalid_parser_options", itemPath );
        if ( seen.contains( item.toString() ) )
            return failure( "invalid_parser_options", itemPath, QStringLiteral( "duplicate" ) );
        seen.insert( item.toString() );
    }
    return { true, {} };
}
cilogg::DataStatus onlyOptionKeys( const QVariantMap& options,
                                   std::initializer_list<const char*> allowed )
{
    for ( auto it = options.cbegin(); it != options.cend(); ++it ) {
        bool known = false;
        for ( const auto* key : allowed )
            known = known || it.key() == QLatin1String( key );
        if ( !known )
            return failure( "invalid_parser_options", QStringLiteral( "parser.options." ) + it.key(),
                            QStringLiteral( "unknown option" ) );
    }
    return { true, {} };
}
cilogg::DataStatus checkParserOptions( const LogFormatDefinition& definition )
{
    const auto& options = definition.parserOptions;
    const auto compact = QJsonDocument::fromVariant( options ).toJson( QJsonDocument::Compact );
    if ( compact.size() > ProfileLimits::MaxParserOptionBytes )
        return failure( "invalid_parser_options", QStringLiteral( "parser.options" ),
                        QStringLiteral( "options exceed 64 KiB" ) );
    switch ( definition.parser ) {
    case ParserKind::PlainText:
        return onlyOptionKeys( options, {} );
    case ParserKind::Json: {
        auto known = onlyOptionKeys( options, { "requiredKeys" } );
        if ( !known.ok || !options.contains( QStringLiteral( "requiredKeys" ) ) )
            return known;
        return checkStringList( options.value( QStringLiteral( "requiredKeys" ) ),
                                QStringLiteral( "parser.options.requiredKeys" ),
                                ProfileLimits::MaxRequiredKeys, ProfileLimits::MaxPathUnits );
    }
    case ParserKind::Regex: {
        auto known = onlyOptionKeys( options, { "pattern" } );
        if ( !known.ok )
            return known;
        // Stored, never compiled here: arbitrary patterns run only in the supervised worker.
        const auto pattern = options.value( QStringLiteral( "pattern" ) );
        if ( pattern.userType() != QMetaType::QString || pattern.toString().isEmpty()
             || pattern.toString().size() > ProfileLimits::MaxPatternUnits )
            return failure( "invalid_parser_options", QStringLiteral( "parser.options.pattern" ),
                            QStringLiteral( "a regex profile needs a pattern of 1..65536 units" ) );
        return { true, {} };
    }
    case ParserKind::Logfmt:
    case ParserKind::Delimited:
    case ParserKind::Syslog:
    case ParserKind::Xml:
        // Their option sets belong to the F03 parsers; until then they are retained as given.
        return { true, {} };
    }
    return failure( "invalid_parser_options", QStringLiteral( "parser.kind" ) );
}
} // namespace

QString parserKindName( ParserKind kind )
{
    for ( const auto& [ value, name ] : parserNames )
        if ( value == kind )
            return QString::fromLatin1( name );
    return {};
}
std::optional<ParserKind> parserKindFromName( QStringView name )
{
    for ( const auto& [ value, text ] : parserNames )
        if ( name == QLatin1String( text ) )
            return value;
    return std::nullopt;
}
QString profileSourceName( ProfileSource source )
{
    for ( const auto& [ value, name ] : sourceNames )
        if ( value == source )
            return QString::fromLatin1( name );
    return {};
}
std::optional<ProfileSource> profileSourceFromName( QStringView name )
{
    for ( const auto& [ value, text ] : sourceNames )
        if ( name == QLatin1String( text ) )
            return value;
    return std::nullopt;
}
QString multilineModeName( MultilineMode )
{
    return QStringLiteral( "single_line" );
}
std::optional<MultilineMode> multilineModeFromName( QStringView name )
{
    if ( name == QLatin1String( "single_line" ) )
        return MultilineMode::SingleLine;
    return std::nullopt;
}

cilogg::DataStatus validateFormatDefinition( const LogFormatDefinition& definition )
{
    const QUuid uuid( definition.id );
    if ( uuid.isNull() || uuid.toString( QUuid::WithoutBraces ) != definition.id )
        return failure( "invalid_profile_id", QStringLiteral( "id" ),
                        QStringLiteral( "expected a lowercase UUID without braces" ) );
    if ( !boundedText( definition.name, ProfileLimits::MaxNameUnits, false ) )
        return failure( "invalid_name", QStringLiteral( "name" ) );
    if ( !boundedText( definition.description, ProfileLimits::MaxDescriptionUnits, true ) )
        return failure( "invalid_name", QStringLiteral( "description" ) );
    if ( definition.fields.size() > static_cast<std::size_t>( ProfileLimits::MaxFields ) )
        return failure( "field_limit", QStringLiteral( "fields" ) );
    QSet<QString> fieldIds;
    for ( std::size_t i = 0; i < definition.fields.size(); ++i ) {
        const auto& field = definition.fields[ i ];
        const auto path = indexed( "fields", i );
        if ( !validFieldId( field.fieldId ) )
            return failure( "invalid_field_id", path + QStringLiteral( ".fieldId" ) );
        if ( fieldIds.contains( field.fieldId ) )
            return failure( "duplicate_field_id", path + QStringLiteral( ".fieldId" ) );
        fieldIds.insert( field.fieldId );
        if ( !boundedText( field.name, ProfileLimits::MaxNameUnits, false ) )
            return failure( "invalid_field_name", path + QStringLiteral( ".name" ) );
        if ( !boundedText( field.path, ProfileLimits::MaxPathUnits, true ) )
            return failure( "invalid_field_path", path + QStringLiteral( ".path" ) );
        if ( !boundedText( field.unit, ProfileLimits::MaxUnitUnits, true ) )
            return failure( "invalid_field_unit", path + QStringLiteral( ".unit" ) );
        if ( !declarableType( field.type ) )
            return failure( "unsupported_field_type", path + QStringLiteral( ".type" ) );
    }
    const std::array<std::pair<const QString*, const char*>, 3> roles{ {
        { &definition.roles.timestampField, "roles.timestamp" },
        { &definition.roles.severityField, "roles.severity" },
        { &definition.roles.bodyField, "roles.body" },
    } };
    for ( const auto& [ field, path ] : roles )
        if ( !field->isEmpty() && !fieldIds.contains( *field ) )
            return failure( "unknown_role_field", QString::fromLatin1( path ) );
    auto options = checkParserOptions( definition );
    if ( !options.ok )
        return options;
    if ( definition.samples.size() > static_cast<std::size_t>( ProfileLimits::MaxSamples ) )
        return failure( "sample_limit", QStringLiteral( "samples" ) );
    for ( std::size_t i = 0; i < definition.samples.size(); ++i )
        if ( definition.samples[ i ].text.size() > ProfileLimits::MaxSampleUnits )
            return failure( "invalid_sample", indexed( "samples", i ) + QStringLiteral( ".text" ) );
    if ( definition.filenameHints.size() > ProfileLimits::MaxFilenameHints )
        return failure( "hint_limit", QStringLiteral( "filenameHints" ) );
    for ( int i = 0; i < definition.filenameHints.size(); ++i ) {
        const auto& hint = definition.filenameHints.at( i );
        if ( !boundedText( hint, ProfileLimits::MaxHintUnits, false )
             || hint.contains( QLatin1Char( '/' ) ) || hint.contains( QLatin1Char( '\\' ) ) )
            return failure( "invalid_filename_hint",
                            indexed( "filenameHints", static_cast<std::size_t>( i ) ) );
    }
    if ( !boundedText( definition.provenance.origin, ProfileLimits::MaxOriginUnits, true ) )
        return failure( "invalid_origin", QStringLiteral( "provenance.origin" ) );
    return { true, {} };
}

bool matchesFilenameHint( QStringView fileName, QStringView glob )
{
    // Iterative wildcard match: on a mismatch, retry from the last '*' one character further.
    qsizetype name = 0;
    qsizetype pattern = 0;
    qsizetype star = -1;
    qsizetype resume = 0;
    while ( name < fileName.size() ) {
        if ( pattern < glob.size()
             && ( glob[ pattern ] == QLatin1Char( '?' )
                  || glob[ pattern ].toCaseFolded() == fileName[ name ].toCaseFolded() ) ) {
            ++name;
            ++pattern;
        }
        else if ( pattern < glob.size() && glob[ pattern ] == QLatin1Char( '*' ) ) {
            star = pattern++;
            resume = name;
        }
        else if ( star >= 0 ) {
            pattern = star + 1;
            name = ++resume;
        }
        else {
            return false;
        }
    }
    while ( pattern < glob.size() && glob[ pattern ] == QLatin1Char( '*' ) )
        ++pattern;
    return pattern == glob.size();
}

} // namespace cilogg::logformat
