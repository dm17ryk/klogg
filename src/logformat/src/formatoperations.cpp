// Copyright (C) 2026 CILogg contributors
// SPDX-License-Identifier: GPL-3.0-or-later
#include "formatoperations.h"

#include "formatprofilecodec.h"
#include "formatrecognition.h"
#include <QJsonObject>
#include <initializer_list>
#include <limits>

namespace cilogg::logformat {
FormatCommandResult formatCommandFailure( const QString& reason, const QString& fieldId,
                                          const QString& message )
{
    QVariantMap payload{ { QStringLiteral( "reason" ), reason } };
    if ( !fieldId.isEmpty() )
        payload.insert( QStringLiteral( "fieldId" ), fieldId );
    if ( !message.isEmpty() )
        payload.insert( QStringLiteral( "message" ), message );
    return { false, payload };
}

std::optional<quint64> parseRevisionArgument( const QVariant& value )
{
    if ( value.userType() != QMetaType::QString )
        return std::nullopt;
    const auto text = value.toString();
    if ( text.isEmpty() || text.size() > 20 || text.at( 0 ) == QLatin1Char( '0' ) )
        return std::nullopt;
    quint64 revision = 0;
    for ( const auto unit : text ) {
        if ( unit < QLatin1Char( '0' ) || unit > QLatin1Char( '9' ) )
            return std::nullopt;
        const auto digit = static_cast<quint64>( unit.unicode() - '0' );
        if ( revision > ( std::numeric_limits<quint64>::max() - digit ) / 10 )
            return std::nullopt;
        revision = revision * 10 + digit;
    }
    return revision;
}

namespace {
FormatCommandResult fail( const QString& reason, const QString& fieldId = {}, const QString& message = {} )
{
    return formatCommandFailure( reason, fieldId, message );
}
FormatCommandResult fail( const DataError& error )
{
    return fail( error.code, error.fieldId, error.message );
}
QVariantMap errorMap( const DataError& error )
{
    QVariantMap map{ { QStringLiteral( "code" ), error.code } };
    if ( !error.fieldId.isEmpty() )
        map.insert( QStringLiteral( "fieldId" ), error.fieldId );
    if ( !error.message.isEmpty() )
        map.insert( QStringLiteral( "message" ), error.message );
    return map;
}

// The first argument not in `allowed`, as a failed result.
std::optional<FormatCommandResult> unknownArgument( const QVariantMap& arguments,
                                                    std::initializer_list<const char*> allowed )
{
    for ( auto it = arguments.cbegin(); it != arguments.cend(); ++it ) {
        bool known = false;
        for ( const auto* name : allowed )
            known = known || it.key() == QLatin1String( name );
        if ( !known )
            return fail( QStringLiteral( "invalid_request" ), it.key(),
                         QStringLiteral( "unknown argument" ) );
    }
    return std::nullopt;
}

std::optional<quint64> revisionArgument( const QVariant& value )
{
    return parseRevisionArgument( value );
}

QVariantMap profileMap( const LogFormatDefinition& definition )
{
    return encodeFormatProfile( definition ).toVariantMap();
}

QVariantMap summary( const LogFormatDefinition& definition )
{
    return { { QStringLiteral( "id" ), definition.id },
             { QStringLiteral( "revision" ), QString::number( definition.revision ) },
             { QStringLiteral( "name" ), definition.name },
             { QStringLiteral( "description" ), definition.description },
             { QStringLiteral( "parser" ), parserKindName( definition.parser ) },
             { QStringLiteral( "source" ), profileSourceName( definition.provenance.source ) } };
}

// The profile argument, decoded with the strict codec; error paths are under "format".
DataResult<LogFormatDefinition> formatArgument( const QVariantMap& arguments )
{
    const auto value = arguments.value( QStringLiteral( "format" ) );
    if ( value.userType() != QMetaType::QVariantMap )
        return { std::nullopt, DataError{ QStringLiteral( "invalid_request" ),
                                          QStringLiteral( "format must be a profile object" ),
                                          QStringLiteral( "format" ), std::nullopt } };
    auto decoded = decodeFormatProfile( QJsonObject::fromVariantMap( value.toMap() ) );
    if ( !decoded.value )
        decoded.error.fieldId = decoded.error.fieldId.isEmpty()
                                    ? QStringLiteral( "format" )
                                    : QStringLiteral( "format." ) + decoded.error.fieldId;
    return decoded;
}

// Every sample assertion, judged the way detection judges a line. Kinds that detection cannot
// judge in-process are reported as not evaluated; they neither pass nor fail.
QVariantList judgeSamples( const LogFormatDefinition& definition, std::optional<DataError>& failure )
{
    const auto requiredKeys
        = definition.parserOptions.value( QStringLiteral( "requiredKeys" ) ).toStringList();
    QVariantList samples;
    for ( std::size_t i = 0; i < definition.samples.size(); ++i ) {
        const auto& sample = definition.samples[ i ];
        QVariantMap entry{ { QStringLiteral( "index" ), static_cast<qulonglong>( i ) },
                           { QStringLiteral( "expected" ),
                             sample.matches ? QStringLiteral( "match" ) : QStringLiteral( "no_match" ) } };
        std::optional<bool> accepted;
        QString reason;
        switch ( definition.parser ) {
        case ParserKind::Json:
            reason = judgeJsonLine( sample.text, requiredKeys );
            accepted = reason.isEmpty();
            break;
        case ParserKind::PlainText:
            accepted = true; // plain text takes every line
            break;
        case ParserKind::Regex:
            reason = QStringLiteral( "requires_supervised_worker" );
            break;
        case ParserKind::Logfmt:
        case ParserKind::Delimited:
        case ParserKind::Syslog:
        case ParserKind::Xml:
            reason = QStringLiteral( "parser_unavailable" );
            break;
        }
        if ( !accepted ) {
            entry.insert( QStringLiteral( "result" ), QStringLiteral( "not_evaluated" ) );
            entry.insert( QStringLiteral( "reason" ), reason );
        }
        else {
            const bool held = *accepted == sample.matches;
            entry.insert( QStringLiteral( "result" ),
                          *accepted ? QStringLiteral( "matched" ) : QStringLiteral( "failed" ) );
            if ( !reason.isEmpty() )
                entry.insert( QStringLiteral( "reason" ), reason );
            entry.insert( QStringLiteral( "held" ), held );
            if ( !held && !failure )
                failure = DataError{ QStringLiteral( "sample_assertion_failed" ),
                                     sample.matches ? QStringLiteral( "the profile rejects a sample it must accept" )
                                                    : QStringLiteral( "the profile accepts a sample it must reject" ),
                                     QStringLiteral( "format.samples[%1]" ).arg( i ), std::nullopt };
        }
        samples.push_back( entry );
    }
    return samples;
}

FormatCommandResult listFormats( const LogFormatRegistry& registry, const QVariantMap& arguments )
{
    if ( auto unknown = unknownArgument( arguments, {} ) )
        return *unknown;
    QVariantList formats;
    for ( const auto& definition : registry.list() )
        formats.push_back( summary( *definition ) );
    return { true, { { QStringLiteral( "formats" ), formats } } };
}

FormatCommandResult getFormat( const LogFormatRegistry& registry, const QVariantMap& arguments )
{
    if ( auto unknown = unknownArgument( arguments, { "id", "revision" } ) )
        return *unknown;
    const auto id = arguments.value( QStringLiteral( "id" ) );
    if ( id.userType() != QMetaType::QString || id.toString().isEmpty() )
        return fail( QStringLiteral( "invalid_request" ), QStringLiteral( "id" ) );
    const auto latest = registry.latest( id.toString() );
    if ( !latest )
        return fail( QStringLiteral( "unknown_format" ), QStringLiteral( "id" ) );
    if ( !arguments.contains( QStringLiteral( "revision" ) ) )
        return { true, { { QStringLiteral( "format" ), profileMap( *latest ) } } };
    const auto revision = revisionArgument( arguments.value( QStringLiteral( "revision" ) ) );
    if ( !revision )
        return fail( QStringLiteral( "invalid_request" ), QStringLiteral( "revision" ),
                     QStringLiteral( "a positive decimal string" ) );
    const auto found = registry.find( id.toString(), *revision );
    if ( !found )
        return fail( QStringLiteral( "unknown_revision" ), QStringLiteral( "revision" ) );
    return { true, { { QStringLiteral( "format" ), profileMap( *found ) } } };
}

FormatCommandResult validateFormat( const QVariantMap& arguments )
{
    if ( auto unknown = unknownArgument( arguments, { "format" } ) )
        return *unknown;
    const auto decoded = formatArgument( arguments );
    if ( !decoded.value ) {
        if ( decoded.error.code == QLatin1String( "invalid_request" ) )
            return fail( decoded.error );
        // An invalid profile is the answer, not a failed request.
        return { true, { { QStringLiteral( "valid" ), false },
                         { QStringLiteral( "error" ), errorMap( decoded.error ) },
                         { QStringLiteral( "samples" ), QVariantList{} } } };
    }
    std::optional<DataError> failure;
    const auto samples = judgeSamples( *decoded.value, failure );
    QVariantMap payload{ { QStringLiteral( "valid" ), !failure },
                         { QStringLiteral( "format" ), profileMap( *decoded.value ) },
                         { QStringLiteral( "samples" ), samples } };
    if ( failure )
        payload.insert( QStringLiteral( "error" ), errorMap( *failure ) );
    return { true, payload };
}

FormatCommandResult putFormat( LogFormatRegistry& registry, const QVariantMap& arguments,
                               const PersistFormats& persist )
{
    if ( auto unknown = unknownArgument( arguments, { "format", "expectedRevision" } ) )
        return *unknown;
    std::optional<quint64> expected;
    if ( arguments.contains( QStringLiteral( "expectedRevision" ) ) ) {
        expected = revisionArgument( arguments.value( QStringLiteral( "expectedRevision" ) ) );
        if ( !expected )
            return fail( QStringLiteral( "invalid_request" ), QStringLiteral( "expectedRevision" ),
                         QStringLiteral( "a positive decimal string" ) );
    }
    const auto decoded = formatArgument( arguments );
    if ( !decoded.value )
        return fail( decoded.error );
    // Builtin and plugin profiles come with the application or a plugin, never through put_format.
    const auto source = decoded.value->provenance.source;
    if ( source != ProfileSource::User && source != ProfileSource::Imported )
        return fail( QStringLiteral( "invalid_member" ), QStringLiteral( "format.provenance.source" ),
                     QStringLiteral( "put_format stores user or imported profiles" ) );
    std::optional<DataError> failure;
    judgeSamples( *decoded.value, failure );
    if ( failure )
        return fail( *failure );
    const auto published = registry.put( *decoded.value, expected );
    if ( !published.value ) {
        auto error = published.error;
        // Conflicts and the revision limit are about the request's expectedRevision; other registry
        // paths name profile members, which the request carries under "format".
        if ( error.code == QLatin1String( "revision_conflict" ) || error.code == QLatin1String( "revision_limit" ) )
            error.fieldId = QStringLiteral( "expectedRevision" );
        else
            error.fieldId = error.fieldId.isEmpty() ? QStringLiteral( "format" )
                                                    : QStringLiteral( "format." ) + error.fieldId;
        return fail( error );
    }
    const bool changed = !expected || published.value->revision != *expected;
    QVariantMap payload{ { QStringLiteral( "id" ), published.value->id },
                         { QStringLiteral( "revision" ), QString::number( published.value->revision ) },
                         { QStringLiteral( "published" ), changed },
                         { QStringLiteral( "persisted" ), false } };
    // Stored after every successful put, unchanged ones included, so a put repeated after a failed
    // save writes the store and "persisted" always says what is on disk.
    if ( persist ) {
        const auto stored = persist();
        payload.insert( QStringLiteral( "persisted" ), stored.ok );
        if ( !stored.ok )
            payload.insert( QStringLiteral( "persistError" ), stored.error.message.isEmpty()
                                                                  ? stored.error.code
                                                                  : stored.error.message );
    }
    return { true, payload };
}
} // namespace

bool isFormatOperation( const QString& operation )
{
    return operation == QLatin1String( "list_formats" ) || operation == QLatin1String( "get_format" )
           || operation == QLatin1String( "validate_format" )
           || operation == QLatin1String( "put_format" );
}

FormatCommandResult executeFormatOperation( LogFormatRegistry& registry, const QString& operation,
                                            const QVariantMap& arguments, const PersistFormats& persist )
{
    if ( operation == QLatin1String( "list_formats" ) )
        return listFormats( registry, arguments );
    if ( operation == QLatin1String( "get_format" ) )
        return getFormat( registry, arguments );
    if ( operation == QLatin1String( "validate_format" ) )
        return validateFormat( arguments );
    if ( operation == QLatin1String( "put_format" ) )
        return putFormat( registry, arguments, persist );
    return fail( QStringLiteral( "invalid_request" ), {},
                 QStringLiteral( "unknown format operation %1" ).arg( operation ) );
}

} // namespace cilogg::logformat
