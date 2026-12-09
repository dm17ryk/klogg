#include "actionsconfig.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <optional>

#include <QCryptographicHash>
#include <QDateTime>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QSet>

#include "actionexpression.h"
#include "log.h"
#include "previewdecodeutils.h"
#include "processstepsafety.h"

namespace {
ActionSequenceType parseSequenceType( const QString& text, bool* ok )
{
    if ( ok ) {
        *ok = true;
    }
    const auto normalized = text.trimmed().toLower();
    if ( normalized == "string" ) {
        return ActionSequenceType::String;
    }
    if ( normalized == "hexstring" ) {
        return ActionSequenceType::HexString;
    }
    if ( ok ) {
        *ok = false;
    }
    return ActionSequenceType::String;
}

ResponseMatchType parseMatchType( const QString& text, bool* ok )
{
    if ( ok ) {
        *ok = true;
    }
    const auto normalized = text.trimmed().toLower();
    if ( normalized == "string" ) {
        return ResponseMatchType::String;
    }
    if ( normalized == "hexstring" ) {
        return ResponseMatchType::HexString;
    }
    if ( normalized == "regex" ) {
        return ResponseMatchType::Regex;
    }
    if ( normalized == "wildcard" ) {
        return ResponseMatchType::Wildcard;
    }
    if ( ok ) {
        *ok = false;
    }
    return ResponseMatchType::String;
}

QStringList readStringListValue( const QVariant& value )
{
    if ( value.typeId() == QMetaType::QStringList ) {
        return value.toStringList();
    }

    QStringList values;
    const auto list = value.toList();
    for ( const auto& item : list ) {
        const auto text = item.toString().trimmed();
        if ( !text.isEmpty() ) {
            values.push_back( text );
        }
    }
    return values;
}

void setError( QString* errorMessage, const QString& message )
{
    if ( errorMessage != nullptr ) {
        *errorMessage = message;
    }
}

// A process step's fields (#259b), every one written, so equal steps serialize the same.
void processStepToVariantMap( const ResponseProcessStep& process, QVariantMap* map )
{
    map->insert( QStringLiteral( "program" ), process.program );
    map->insert( QStringLiteral( "arguments" ), process.arguments );
    map->insert( QStringLiteral( "working_directory" ), process.workingDirectory );
    map->insert( QStringLiteral( "wait" ), process.wait );
    map->insert( QStringLiteral( "timeout_ms" ), process.timeoutMs );
    map->insert( QStringLiteral( "capture" ), process.capture );
    map->insert( QStringLiteral( "capture_stderr" ), process.captureStderr );
    map->insert( QStringLiteral( "filter" ),
                 QVariantMap{ { QStringLiteral( "pattern" ), process.filter.pattern },
                              { QStringLiteral( "invert" ), process.filter.invert },
                              { QStringLiteral( "case_insensitive" ),
                                process.filter.caseInsensitive },
                              { QStringLiteral( "group" ), process.filter.group } } );
    map->insert( QStringLiteral( "stop_on_failure" ), process.stopOnFailure );
    // #259c: the output routing only when it is set, so a step without it reads in a CILogg from
    // before it (#259b) without a warning.
    if ( !process.outputTab.isEmpty() ) {
        map->insert( QStringLiteral( "output_tab" ), process.outputTab );
    }
    if ( process.outputMarker ) {
        map->insert( QStringLiteral( "output_marker" ), true );
    }
}

// A process step map, read by the actions file's own reader (#259b review round 7) on its JSON
// form, so a definition map decodes a step exactly as a file load does: the same fields, the
// same defaults and the same source. QJsonObject::fromVariantMap keeps the types a map holds (an
// int becomes a JSON number, which a timeout takes; a string stays a string, which a flag does
// not take). Each problem is added to `problems`.
ResponseProcessStep processStepFromVariantMap( const QVariantMap& map, QStringList* problems,
                                               const QString& context )
{
    ResponseProcessStep process;
    readResponseProcessStep( QJsonObject::fromVariantMap( map ), &process, problems, context );
    return process;
}

void normalizeResponseAction( ResponseActionDefinition* responseAction )
{
    if ( responseAction == nullptr ) {
        return;
    }

    // A step that names a pack action stays while no enabled pack has it (E16c3); an inline or a
    // process step runs no action, so it has no action id to lose.
    responseAction->steps.erase(
        std::remove_if( responseAction->steps.begin(), responseAction->steps.end(),
                        []( const ResponseActionStep& step ) {
                            return step.runsAction() && step.actionId < 0
                                   && step.packAction.isEmpty();
                        } ),
        responseAction->steps.end() );

    const auto hasActionStep
        = std::any_of( responseAction->steps.cbegin(), responseAction->steps.cend(),
                       []( const ResponseActionStep& step ) { return step.runsAction(); } );
    if ( !hasActionStep && responseAction->hasActionId && responseAction->actionId >= 0 ) {
        responseAction->steps.push_back( { responseAction->actionId, 0 } );
    }

    // The legacy inline action was sent first, at once, before the steps (#259): it becomes the
    // first step, so the order is the same.
    responseAction->steps = effectiveResponseSteps( *responseAction );
    responseAction->hasInlineAction = false;
    responseAction->inlineAction = {};

    // Each kind keeps only what it uses, so two equal responses compare and serialize the same.
    for ( auto& step : responseAction->steps ) {
        if ( !step.runsAction() ) {
            step.actionId = -1;
            step.parameters.clear();
            step.packAction.clear();
        }
        if ( !step.isInline() ) {
            step.inlineAction = {};
        }
        if ( !step.isProcess() ) {
            step.process = {};
        }
        if ( !step.isUnknown() ) {
            step.unknownSource.clear();
        }
    }

    syncResponseActionId( responseAction );
}

QString bytesToHexString( const QByteArray& bytes )
{
    QStringList parts;
    parts.reserve( bytes.size() );
    for ( const auto byte : bytes ) {
        parts.push_back( QStringLiteral( "%1" )
                             .arg( static_cast<quint8>( byte ), 2, 16, QLatin1Char( '0' ) )
                             .toUpper() );
    }
    return parts.join( QLatin1Char( ' ' ) );
}

QByteArray applyChecksum( const ActionDefinition& action,
                          const QByteArray& baseBytes,
                          QString* errorMessage )
{
    if ( !action.checksum.enabled ) {
        return baseBytes;
    }

    QByteArray checksumBytes;
    const auto algorithm = action.checksum.algorithm.trimmed().toLower();
    if ( algorithm == QStringLiteral( "sum8" ) ) {
        quint8 sum = 0;
        for ( const auto byte : baseBytes ) {
            sum = static_cast<quint8>( sum + static_cast<quint8>( byte ) );
        }
        checksumBytes.append( static_cast<char>( sum ) );
    }
    else if ( algorithm == QStringLiteral( "crc16_ccitt" ) ) {
        quint16 crc = 0xFFFF;
        for ( const auto byte : baseBytes ) {
            crc ^= static_cast<quint8>( byte ) << 8;
            for ( int i = 0; i < 8; ++i ) {
                if ( ( crc & 0x8000 ) != 0u ) {
                    crc = static_cast<quint16>( static_cast<quint16>( crc << 1 )
                                                ^ static_cast<quint16>( 0x1021u ) );
                }
                else {
                    crc = static_cast<quint16>( crc << 1 );
                }
            }
        }
        checksumBytes.append( static_cast<char>( ( crc >> 8 ) & 0xFF ) );
        checksumBytes.append( static_cast<char>( crc & 0xFF ) );
    }
    else {
        setError( errorMessage, QStringLiteral( "Unsupported checksum algorithm." ) );
        return {};
    }

    if ( action.sequence.type == ActionSequenceType::HexString ) {
        return bytesToHexString( checksumBytes ).toLatin1();
    }

    return checksumBytes.toHex().toUpper();
}

bool isValidActionChecksumAlgorithm( const QString& algorithm )
{
    const auto normalized = algorithm.trimmed().toLower();
    return normalized == QStringLiteral( "sum8" )
           || normalized == QStringLiteral( "crc16_ccitt" );
}

void normalizeActionOrderValues( QVector<ActionDefinition>* actions )
{
    if ( actions == nullptr ) {
        return;
    }

    std::stable_sort( actions->begin(), actions->end(), []( const auto& lhs, const auto& rhs ) {
        return lhs.order < rhs.order;
    } );

    for ( int index = 0; index < actions->size(); ++index ) {
        ( *actions )[ index ].order = index;
    }
}

void normalizeResponseOrderValues( QVector<ResponseDefinition>* responses )
{
    if ( responses == nullptr ) {
        return;
    }

    std::stable_sort( responses->begin(), responses->end(), []( const auto& lhs, const auto& rhs ) {
        return lhs.order < rhs.order;
    } );

    for ( int index = 0; index < responses->size(); ++index ) {
        ( *responses )[ index ].order = index;
    }
}
} // namespace

QString actionSequenceTypeToString( ActionSequenceType type )
{
    switch ( type ) {
    case ActionSequenceType::HexString:
        return "hexString";
    case ActionSequenceType::String:
    default:
        return "string";
    }
}

ActionSequenceType actionSequenceTypeFromString( const QString& text, bool* ok )
{
    return parseSequenceType( text, ok );
}

QString actionParameterTypeToString( ActionParameterType type )
{
    switch ( type ) {
    case ActionParameterType::Integer:
        return QStringLiteral( "integer" );
    case ActionParameterType::Decimal:
        return QStringLiteral( "decimal" );
    case ActionParameterType::Boolean:
        return QStringLiteral( "boolean" );
    case ActionParameterType::Choice:
        return QStringLiteral( "choice" );
    case ActionParameterType::MultiChoice:
        return QStringLiteral( "multi_choice" );
    case ActionParameterType::Date:
        return QStringLiteral( "date" );
    case ActionParameterType::Time:
        return QStringLiteral( "time" );
    case ActionParameterType::DateTime:
        return QStringLiteral( "datetime" );
    case ActionParameterType::IpAddress:
        return QStringLiteral( "ip" );
    case ActionParameterType::MacAddress:
        return QStringLiteral( "mac" );
    case ActionParameterType::PhoneNumber:
        return QStringLiteral( "phone" );
    case ActionParameterType::HexBytes:
        return QStringLiteral( "hex_bytes" );
    case ActionParameterType::Text:
    default:
        return QStringLiteral( "text" );
    }
}

ActionParameterType actionParameterTypeFromString( const QString& text, bool* ok )
{
    if ( ok ) {
        *ok = true;
    }
    const auto normalized = text.trimmed().toLower();
    if ( normalized == QLatin1String( "text" ) )
        return ActionParameterType::Text;
    if ( normalized == QLatin1String( "integer" ) )
        return ActionParameterType::Integer;
    if ( normalized == QLatin1String( "decimal" ) )
        return ActionParameterType::Decimal;
    if ( normalized == QLatin1String( "boolean" ) )
        return ActionParameterType::Boolean;
    if ( normalized == QLatin1String( "choice" ) )
        return ActionParameterType::Choice;
    if ( normalized == QLatin1String( "multi_choice" ) )
        return ActionParameterType::MultiChoice;
    if ( normalized == QLatin1String( "date" ) )
        return ActionParameterType::Date;
    if ( normalized == QLatin1String( "time" ) )
        return ActionParameterType::Time;
    if ( normalized == QLatin1String( "datetime" ) || normalized == QLatin1String( "date_time" ) ) {
        return ActionParameterType::DateTime;
    }
    if ( normalized == QLatin1String( "ip" ) || normalized == QLatin1String( "ip_address" ) ) {
        return ActionParameterType::IpAddress;
    }
    if ( normalized == QLatin1String( "mac" ) || normalized == QLatin1String( "mac_address" ) ) {
        return ActionParameterType::MacAddress;
    }
    if ( normalized == QLatin1String( "phone" ) || normalized == QLatin1String( "phone_number" ) ) {
        return ActionParameterType::PhoneNumber;
    }
    if ( normalized == QLatin1String( "hex_bytes" ) )
        return ActionParameterType::HexBytes;
    if ( ok ) {
        *ok = false;
    }
    return ActionParameterType::Text;
}

QString actionParameterPresentationToString( ActionParameterPresentation presentation )
{
    switch ( presentation ) {
    case ActionParameterPresentation::TextBox:
        return QStringLiteral( "text_box" );
    case ActionParameterPresentation::ComboBox:
        return QStringLiteral( "combo_box" );
    case ActionParameterPresentation::RadioButtons:
        return QStringLiteral( "radio_buttons" );
    case ActionParameterPresentation::CheckBoxes:
        return QStringLiteral( "check_boxes" );
    case ActionParameterPresentation::Automatic:
    default:
        return QStringLiteral( "auto" );
    }
}

ActionParameterPresentation actionParameterPresentationFromString( const QString& text, bool* ok )
{
    if ( ok ) {
        *ok = true;
    }
    const auto normalized = text.trimmed().toLower();
    if ( normalized == QLatin1String( "auto" ) )
        return ActionParameterPresentation::Automatic;
    if ( normalized == QLatin1String( "text" ) || normalized == QLatin1String( "text_box" ) ) {
        return ActionParameterPresentation::TextBox;
    }
    if ( normalized == QLatin1String( "combo" ) || normalized == QLatin1String( "combobox" )
         || normalized == QLatin1String( "combo_box" ) ) {
        return ActionParameterPresentation::ComboBox;
    }
    if ( normalized == QLatin1String( "radio" ) || normalized == QLatin1String( "radiobutton" )
         || normalized == QLatin1String( "radio_buttons" ) ) {
        return ActionParameterPresentation::RadioButtons;
    }
    if ( normalized == QLatin1String( "checkboxes" )
         || normalized == QLatin1String( "check_boxes" ) ) {
        return ActionParameterPresentation::CheckBoxes;
    }
    if ( ok ) {
        *ok = false;
    }
    return ActionParameterPresentation::Automatic;
}

QString actionMultiValueModeToString( ActionMultiValueMode mode )
{
    switch ( mode ) {
    case ActionMultiValueMode::BitwiseOr:
        return QStringLiteral( "bitwise_or" );
    case ActionMultiValueMode::CustomSeparator:
        return QStringLiteral( "custom_separator" );
    case ActionMultiValueMode::CommaSeparated:
    default:
        return QStringLiteral( "comma_separated" );
    }
}

ActionMultiValueMode actionMultiValueModeFromString( const QString& text, bool* ok )
{
    if ( ok ) {
        *ok = true;
    }
    const auto normalized = text.trimmed().toLower();
    if ( normalized == QLatin1String( "bitwise_or" ) )
        return ActionMultiValueMode::BitwiseOr;
    if ( normalized == QLatin1String( "comma_separated" ) ) {
        return ActionMultiValueMode::CommaSeparated;
    }
    if ( normalized == QLatin1String( "separator" )
         || normalized == QLatin1String( "custom_separator" ) ) {
        return ActionMultiValueMode::CustomSeparator;
    }
    if ( ok ) {
        *ok = false;
    }
    return ActionMultiValueMode::CommaSeparated;
}

QString responseMatchTypeToString( ResponseMatchType type )
{
    switch ( type ) {
    case ResponseMatchType::HexString:
        return "hexString";
    case ResponseMatchType::Regex:
        return "regex";
    case ResponseMatchType::Wildcard:
        return "wildcard";
    case ResponseMatchType::String:
    default:
        return "string";
    }
}

ResponseMatchType responseMatchTypeFromString( const QString& text, bool* ok )
{
    return parseMatchType( text, ok );
}

QString responseParameterBindingSourceToString( ResponseParameterBindingSource source )
{
    switch ( source ) {
    case ResponseParameterBindingSource::Literal:
        return QStringLiteral( "literal" );
    case ResponseParameterBindingSource::Capture:
        return QStringLiteral( "capture" );
    case ResponseParameterBindingSource::Expression:
        return QStringLiteral( "expression" );
    case ResponseParameterBindingSource::Legacy:
    default:
        return QStringLiteral( "legacy" );
    }
}

ResponseParameterBindingSource responseParameterBindingSourceFromString( const QString& text,
                                                                          bool* ok )
{
    if ( ok ) {
        *ok = true;
    }
    const auto normalized = text.trimmed().toLower();
    if ( normalized == QLatin1String( "literal" ) ) {
        return ResponseParameterBindingSource::Literal;
    }
    if ( normalized == QLatin1String( "capture" ) ) {
        return ResponseParameterBindingSource::Capture;
    }
    if ( normalized == QLatin1String( "expression" ) ) {
        return ResponseParameterBindingSource::Expression;
    }
    if ( normalized == QLatin1String( "legacy" ) ) {
        return ResponseParameterBindingSource::Legacy;
    }
    if ( ok ) {
        *ok = false;
    }
    return ResponseParameterBindingSource::Legacy;
}

ResponseParameterBinding responseParameterBindingFromVariant( const QVariant& value,
                                                               QString* errorMessage )
{
    ResponseParameterBinding binding;
    if ( value.typeId() != QMetaType::QVariantMap ) {
        binding.value = value;
        return binding;
    }

    const auto map = value.toMap();
    if ( !map.contains( QStringLiteral( "source" ) ) ) {
        binding.value = value;
        return binding;
    }

    bool sourceOk = false;
    binding.source = responseParameterBindingSourceFromString(
        map.value( QStringLiteral( "source" ) ).toString(), &sourceOk );
    if ( !sourceOk || binding.source == ResponseParameterBindingSource::Legacy ) {
        if ( errorMessage ) {
            *errorMessage = QStringLiteral( "Response parameter binding has an invalid source." );
        }
        LOG_WARNING << "Invalid response parameter binding source";
        binding.source = ResponseParameterBindingSource::Legacy;
        binding.value = value;
        return binding;
    }

    if ( !map.contains( QStringLiteral( "value" ) ) ) {
        if ( errorMessage ) {
            *errorMessage = QStringLiteral( "Response parameter binding is missing its value." );
        }
        LOG_WARNING << "Response parameter binding is missing value";
        binding.source = ResponseParameterBindingSource::Legacy;
        binding.value = value;
        return binding;
    }

    binding.value = map.value( QStringLiteral( "value" ) );
    return binding;
}

QVariant responseParameterBindingToVariant( const ResponseParameterBinding& binding )
{
    if ( binding.source == ResponseParameterBindingSource::Legacy ) {
        return binding.value;
    }

    QVariantMap map;
    map.insert( QStringLiteral( "source" ),
                responseParameterBindingSourceToString( binding.source ) );
    map.insert( QStringLiteral( "value" ), binding.value );
    return map;
}

namespace {
ActionExpressionResult normalizeParameterValue( const ActionParameterDefinition& field,
                                                const QVariant& input,
                                                const QVariantMap& currentValues )
{
    QVariant value = input;
    if ( field.type == ActionParameterType::MultiChoice ) {
        auto selected = value.toList();
        if ( value.typeId() != QMetaType::QVariantList
             && value.typeId() != QMetaType::QStringList ) {
            selected = { value };
        }
        if ( field.multiValueMode == ActionMultiValueMode::BitwiseOr ) {
            qlonglong combined = 0;
            for ( const auto& item : selected ) {
                bool ok = false;
                const auto number = item.toLongLong( &ok );
                if ( !ok ) {
                    return { false,
                             {},
                             QStringLiteral(
                                 "Parameter '%1' contains a non-integer bitmask value." )
                                 .arg( field.name ) };
                }
                combined |= number;
            }
            value = combined;
        }
        else {
            QStringList parts;
            for ( const auto& item : selected ) {
                parts.push_back( item.toString() );
            }
            value = parts.join( field.multiValueMode == ActionMultiValueMode::CommaSeparated
                                    ? QStringLiteral( "," )
                                    : field.separator );
        }
    }
    else if ( field.type == ActionParameterType::Integer ) {
        bool ok = false;
        const auto number = value.toLongLong( &ok );
        if ( !ok ) {
            return { false,
                     {},
                     QStringLiteral( "Parameter '%1' must be an integer." ).arg( field.name ) };
        }
        value = number;
    }
    else if ( field.type == ActionParameterType::Decimal ) {
        bool ok = false;
        const auto number = value.toDouble( &ok );
        if ( !ok || !std::isfinite( number ) ) {
            return {
                false,
                {},
                QStringLiteral( "Parameter '%1' must be a finite decimal." ).arg( field.name )
            };
        }
        value = number;
    }
    else if ( field.type == ActionParameterType::Boolean ) {
        if ( value.typeId() == QMetaType::QString ) {
            const auto normalized = value.toString().trimmed().toLower();
            if ( normalized == QLatin1String( "true" ) || normalized == QLatin1String( "1" )
                 || normalized == QLatin1String( "yes" ) || normalized == QLatin1String( "on" ) ) {
                value = true;
            }
            else if ( normalized == QLatin1String( "false" ) || normalized == QLatin1String( "0" )
                      || normalized == QLatin1String( "no" )
                      || normalized == QLatin1String( "off" ) ) {
                value = false;
            }
            else {
                return { false,
                         {},
                         QStringLiteral( "Parameter '%1' must be boolean." ).arg( field.name ) };
            }
        }
        else {
            value = value.toBool();
        }
    }
    else if ( field.type == ActionParameterType::Date ) {
        const auto date = value.canConvert<QDate>()
                              ? value.toDate()
                              : QDate::fromString( value.toString(), Qt::ISODate );
        if ( !date.isValid() ) {
            return { false,
                     {},
                     QStringLiteral( "Parameter '%1' must be an ISO date." ).arg( field.name ) };
        }
        value
            = field.format.isEmpty() ? date.toString( Qt::ISODate ) : date.toString( field.format );
    }
    else if ( field.type == ActionParameterType::Time ) {
        const auto time = value.canConvert<QTime>()
                              ? value.toTime()
                              : QTime::fromString( value.toString(), Qt::ISODate );
        if ( !time.isValid() ) {
            return { false,
                     {},
                     QStringLiteral( "Parameter '%1' must be an ISO time." ).arg( field.name ) };
        }
        value
            = field.format.isEmpty() ? time.toString( Qt::ISODate ) : time.toString( field.format );
    }
    else if ( field.type == ActionParameterType::DateTime ) {
        const auto dateTime = value.canConvert<QDateTime>()
                                  ? value.toDateTime()
                                  : QDateTime::fromString( value.toString(), Qt::ISODate );
        if ( !dateTime.isValid() ) {
            return {
                false,
                {},
                QStringLiteral( "Parameter '%1' must be an ISO date-time." ).arg( field.name )
            };
        }
        value = field.format.isEmpty() ? dateTime.toString( Qt::ISODate )
                                       : dateTime.toString( field.format );
    }

    const auto text = value.toString();
    if ( field.type == ActionParameterType::HexBytes
         && !QRegularExpression( QStringLiteral( "^(?:[0-9A-Fa-f]{2}[\\s,:;_-]*)*$" ) )
                 .match( text.trimmed() )
                 .hasMatch() ) {
        return {
            false,
            {},
            QStringLiteral( "Parameter '%1' must contain hexadecimal bytes." ).arg( field.name )
        };
    }
    if ( field.type == ActionParameterType::MacAddress
         && !QRegularExpression( QStringLiteral( "^(?:[0-9A-Fa-f]{2}[:-]){5}[0-9A-Fa-f]{2}$" ) )
                 .match( text.trimmed() )
                 .hasMatch() ) {
        return { false,
                 {},
                 QStringLiteral( "Parameter '%1' must be a MAC address." ).arg( field.name ) };
    }
    if ( field.type == ActionParameterType::PhoneNumber
         && !QRegularExpression( QStringLiteral( "^\\+?[0-9 ()-]{3,32}$" ) )
                 .match( text.trimmed() )
                 .hasMatch() ) {
        return { false,
                 {},
                 QStringLiteral( "Parameter '%1' must be a phone number." ).arg( field.name ) };
    }
    if ( field.type == ActionParameterType::IpAddress
         && !QRegularExpression( QStringLiteral( "^[0-9A-Fa-f:.]+$" ) )
                 .match( text.trimmed() )
                 .hasMatch() ) {
        return { false,
                 {},
                 QStringLiteral( "Parameter '%1' must be an IP address." ).arg( field.name ) };
    }
    if ( !field.validationPattern.isEmpty() ) {
        const QRegularExpression validation( field.validationPattern );
        if ( !validation.isValid() ) {
            return { false,
                     {},
                     QStringLiteral( "Parameter '%1' has an invalid validation pattern: %2" )
                         .arg( field.name, validation.errorString() ) };
        }
        if ( !validation.match( text ).hasMatch() ) {
            return { false,
                     {},
                     QStringLiteral( "Parameter '%1' does not match its validation pattern." )
                         .arg( field.name ) };
        }
    }
    if ( field.type == ActionParameterType::Choice && !field.choices.isEmpty() ) {
        const auto found = std::any_of(
            field.choices.cbegin(), field.choices.cend(),
            [ &value ]( const ActionParameterChoice& choice ) { return choice.value == value; } );
        if ( !found ) {
            return { false,
                     {},
                     QStringLiteral( "Parameter '%1' is not one of the configured choices." )
                         .arg( field.name ) };
        }
    }
    if ( field.minimum.isValid() || field.maximum.isValid() ) {
        bool valueOk = false;
        const auto number = value.toDouble( &valueOk );
        if ( !valueOk ) {
            return { false,
                     {},
                     QStringLiteral( "Parameter '%1' has numeric bounds but is not numeric." )
                         .arg( field.name ) };
        }
        if ( field.minimum.isValid() && number < field.minimum.toDouble() ) {
            return { false,
                     {},
                     QStringLiteral( "Parameter '%1' is below its minimum." ).arg( field.name ) };
        }
        if ( field.maximum.isValid() && number > field.maximum.toDouble() ) {
            return { false,
                     {},
                     QStringLiteral( "Parameter '%1' is above its maximum." ).arg( field.name ) };
        }
    }
    if ( !field.expression.trimmed().isEmpty() ) {
        auto variables = currentValues;
        variables.insert( QStringLiteral( "value" ), value );
        const auto transformed = evaluateActionExpression( field.expression, variables );
        if ( !transformed.ok ) {
            return { false,
                     {},
                     QStringLiteral( "Parameter '%1' expression failed: %2" )
                         .arg( field.name, transformed.error ) };
        }
        value = transformed.value;
    }
    return { true, value, {} };
}

QString variantForLegacyTemplate( const QVariant& value )
{
    if ( value.typeId() == QMetaType::QByteArray ) {
        return QString::fromLatin1( value.toByteArray().toHex().toUpper() );
    }
    if ( value.typeId() == QMetaType::Bool ) {
        return value.toBool() ? QStringLiteral( "1" ) : QStringLiteral( "0" );
    }
    return value.toString();
}
} // namespace

ActionSequenceResult actionSequenceToBytes( const ActionSequence& sequence,
                                            const QMap<QString, QString>& substitutions,
                                            QStringList* missing )
{
    ActionSequenceResult result;
    const QString resolved
        = substitutions.isEmpty()
              ? sequence.value
              : resolveTemplateString( sequence.value, substitutions, missing );

    if ( sequence.type == ActionSequenceType::String ) {
        result.ok = true;
        result.bytes = resolved.toLatin1();
        return result;
    }

    const auto decoded = decodeHexStringToBytes( resolved );
    if ( !decoded.ok ) {
        result.error = decoded.error;
        return result;
    }
    result.ok = true;
    result.bytes = decoded.bytes;
    return result;
}

ActionSequenceResult actionDefinitionToBytes( const ActionDefinition& action,
                                              const QMap<QString, QString>& substitutions,
                                              QStringList* missing )
{
    ActionSequenceResult result;
    const QString resolved
        = substitutions.isEmpty()
              ? action.sequence.value
              : resolveTemplateString( action.sequence.value, substitutions, missing );

    QString checksumError;
    if ( action.sequence.type == ActionSequenceType::String ) {
        auto bytes = resolved.toLatin1();
        if ( action.checksum.enabled ) {
            const auto checksum = applyChecksum( action, bytes, &checksumError );
            if ( checksum.isEmpty() && !checksumError.isEmpty() ) {
                result.error = checksumError;
                return result;
            }

            if ( action.checksum.placeholder.isEmpty() ) {
                bytes.append( checksum );
            }
            else {
                auto encoded = resolved;
                encoded.replace( action.checksum.placeholder, QString::fromLatin1( checksum ) );
                bytes = encoded.toLatin1();
            }
        }
        result.ok = true;
        result.bytes = bytes;
        return result;
    }

    auto resolvedHex = resolved;
    if ( action.checksum.enabled ) {
        auto payloadSource = resolvedHex;
        if ( !action.checksum.placeholder.isEmpty()
             && payloadSource.contains( action.checksum.placeholder ) ) {
            payloadSource.replace( action.checksum.placeholder, QString{} );
        }
        const auto payload = decodeHexStringToBytes( payloadSource );
        if ( !payload.ok ) {
            result.error = payload.error;
            return result;
        }

        const auto checksum = applyChecksum( action, payload.bytes, &checksumError );
        if ( checksum.isEmpty() && !checksumError.isEmpty() ) {
            result.error = checksumError;
            return result;
        }

        if ( action.checksum.placeholder.isEmpty() ) {
            if ( !resolvedHex.trimmed().isEmpty() ) {
                resolvedHex.append( QLatin1Char( ' ' ) );
            }
            resolvedHex.append( QString::fromLatin1( checksum ) );
        }
        else {
            resolvedHex.replace( action.checksum.placeholder, QString::fromLatin1( checksum ) );
        }
    }

    const auto decoded = decodeHexStringToBytes( resolvedHex );
    if ( !decoded.ok ) {
        result.error = decoded.error;
        return result;
    }

    result.ok = true;
    result.bytes = decoded.bytes;
    return result;
}

ActionSequenceResult actionDefinitionToBytesWithParameters( const ActionDefinition& action,
                                                            const QVariantMap& values,
                                                            QStringList* missing )
{
    LOG_DEBUG << "Encoding typed action id=" << action.id
              << " field_count=" << action.parameters.fields.size()
              << " supplied_count=" << values.size();
    if ( action.parameters.fields.isEmpty() && action.expression.trimmed().isEmpty() ) {
        QMap<QString, QString> substitutions;
        for ( auto iterator = values.constBegin(); iterator != values.constEnd(); ++iterator ) {
            substitutions.insert( iterator.key(), variantForLegacyTemplate( iterator.value() ) );
        }
        LOG_DEBUG << "Typed action id=" << action.id
                  << " has no typed fields or expression; using legacy template encoder";
        return actionDefinitionToBytes( action, substitutions, missing );
    }

    QVariantMap normalizedValues;
    QSet<QString> knownNames;
    for ( const auto& field : action.parameters.fields ) {
        const auto name = field.name.trimmed();
        if ( name.isEmpty() ) {
            LOG_WARNING << "Typed action id=" << action.id << " contains an unnamed field";
            return { false, {}, QStringLiteral( "Action contains an unnamed parameter." ) };
        }
        knownNames.insert( name );
        const auto hasInput = values.contains( name );
        const auto hasDefault = field.defaultValue.isValid() && !field.defaultValue.isNull();
        if ( !hasInput && !hasDefault ) {
            if ( field.required ) {
                if ( missing != nullptr ) {
                    missing->push_back( name );
                }
                LOG_WARNING << "Typed action id=" << action.id << " is missing required field "
                            << name.toStdString();
                return { false,
                         {},
                         QStringLiteral( "Missing required parameter '%1'." ).arg( name ) };
            }
            LOG_DEBUG << "Typed action id=" << action.id << " uses null for optional field "
                      << name.toStdString();
            normalizedValues.insert( name, {} );
            continue;
        }

        LOG_DEBUG << "Typed action id=" << action.id
                  << ( hasInput ? " normalizing supplied field " : " applying default for field " )
                  << name.toStdString() << ( field.sensitive ? " [sensitive]" : "" );
        const auto normalized = normalizeParameterValue(
            field, hasInput ? values.value( name ) : field.defaultValue, normalizedValues );
        if ( !normalized.ok ) {
            LOG_WARNING << "Typed action id=" << action.id << " rejected field "
                        << name.toStdString() << ": " << normalized.error.toStdString();
            return { false, {}, normalized.error };
        }
        normalizedValues.insert( name, normalized.value );
    }

    for ( auto iterator = values.constBegin(); iterator != values.constEnd(); ++iterator ) {
        if ( !knownNames.contains( iterator.key() )
             && !action.parameters.variableNames.contains( iterator.key() ) ) {
            LOG_WARNING << "Typed action id=" << action.id << " rejected unknown field "
                        << iterator.key().toStdString();
            return { false, {}, QStringLiteral( "Unknown parameter '%1'." ).arg( iterator.key() ) };
        }
        if ( !normalizedValues.contains( iterator.key() ) ) {
            normalizedValues.insert( iterator.key(), iterator.value() );
        }
    }

    if ( action.expression.trimmed().isEmpty() ) {
        QMap<QString, QString> substitutions;
        for ( auto iterator = normalizedValues.constBegin();
              iterator != normalizedValues.constEnd(); ++iterator ) {
            substitutions.insert( iterator.key(), variantForLegacyTemplate( iterator.value() ) );
        }
        LOG_DEBUG << "Typed action id=" << action.id
                  << " has no expression; using legacy template encoder";
        return actionDefinitionToBytes( action, substitutions, missing );
    }

    const auto evaluated = evaluateActionExpression( action.expression, normalizedValues );
    if ( !evaluated.ok ) {
        LOG_WARNING << "Typed action id=" << action.id
                    << " expression failed: " << evaluated.error.toStdString();
        return { false, {}, evaluated.error };
    }

    if ( evaluated.value.typeId() != QMetaType::QByteArray ) {
        ActionDefinition evaluatedAction = action;
        evaluatedAction.expression.clear();
        evaluatedAction.sequence.value = evaluated.value.toString();
        LOG_DEBUG << "Typed action id=" << action.id
                  << " expression returned text; using configured sequence encoder";
        return actionDefinitionToBytes( evaluatedAction, {}, missing );
    }

    auto converted = actionExpressionValueToBytes( evaluated.value );
    if ( !converted.ok ) {
        return { false, {}, converted.error };
    }
    auto bytes = converted.value.toByteArray();
    if ( action.checksum.enabled ) {
        QString checksumError;
        const auto checksum = applyChecksum( action, bytes, &checksumError );
        if ( !checksumError.isEmpty() ) {
            LOG_WARNING << "Typed action id=" << action.id
                        << " checksum failed: " << checksumError.toStdString();
            return { false, {}, checksumError };
        }
        if ( !action.checksum.placeholder.isEmpty() ) {
            return { false,
                     {},
                     QStringLiteral( "Checksum placeholders require a text expression result." ) };
        }
        bytes.append( checksum );
    }
    LOG_DEBUG << "Typed action id=" << action.id << " encoded " << bytes.size() << " byte(s)";
    return { true, bytes, {} };
}

bool validateActionDefinition( const ActionDefinition& action, QString* errorMessage )
{
    if ( action.name.trimmed().isEmpty() ) {
        setError( errorMessage, QStringLiteral( "Action name is required." ) );
        return false;
    }
    if ( action.sequence.value.trimmed().isEmpty() && action.expression.trimmed().isEmpty() ) {
        setError( errorMessage, QStringLiteral( "Action sequence or expression is required." ) );
        return false;
    }
    if ( action.parameters.delay < 0 || action.parameters.repeatCount < 1
         || action.parameters.repeatInterval < 0 ) {
        setError( errorMessage, QStringLiteral( "Action timing values must be non-negative." ) );
        return false;
    }
    QSet<QString> fieldNames;
    QVariantMap validationValues;
    for ( const auto& field : action.parameters.fields ) {
        const auto name = field.name.trimmed();
        if ( !QRegularExpression( QStringLiteral( "^[A-Za-z_][A-Za-z0-9_]*$" ) )
                  .match( name )
                  .hasMatch() ) {
            setError( errorMessage,
                      QStringLiteral( "Invalid parameter name '%1'." ).arg( field.name ) );
            return false;
        }
        if ( fieldNames.contains( name ) ) {
            setError( errorMessage,
                      QStringLiteral( "Duplicate parameter name '%1'." ).arg( name ) );
            return false;
        }
        fieldNames.insert( name );
        if ( ( field.type == ActionParameterType::Choice
               || field.type == ActionParameterType::MultiChoice )
             && field.choices.isEmpty() ) {
            setError(
                errorMessage,
                QStringLiteral( "Parameter '%1' requires at least one choice." ).arg( name ) );
            return false;
        }
        if ( field.type != ActionParameterType::MultiChoice
             && field.presentation == ActionParameterPresentation::CheckBoxes ) {
            setError(
                errorMessage,
                QStringLiteral( "Checkbox presentation requires a multi-choice parameter." ) );
            return false;
        }
        if ( !field.validationPattern.isEmpty() ) {
            const QRegularExpression pattern( field.validationPattern );
            if ( !pattern.isValid() ) {
                setError( errorMessage, QStringLiteral( "Invalid validation pattern for '%1': %2" )
                                            .arg( name, pattern.errorString() ) );
                return false;
            }
        }
        QVariant sample = field.defaultValue;
        // An empty multi-choice default is a valid stored value, but it is not
        // a useful type sample for expressions such as hex(value, 2).  Use the
        // same representative reduced value as runtime validation in that
        // case instead of passing QVariantList{} to the expression evaluator.
        const bool needsTypeSample
            = !sample.isValid()
              || ( field.type == ActionParameterType::MultiChoice && sample.toList().isEmpty() );
        if ( needsTypeSample ) {
            switch ( field.type ) {
            case ActionParameterType::Integer:
                sample = 0;
                break;
            case ActionParameterType::Decimal:
                sample = 0.0;
                break;
            case ActionParameterType::Boolean:
                sample = false;
                break;
            case ActionParameterType::Choice:
                sample = field.choices.isEmpty() ? QVariant( 0 ) : field.choices.front().value;
                break;
            case ActionParameterType::MultiChoice:
                // Expressions are evaluated after multi-choice values have
                // been reduced by their configured mode.  Use a representative
                // bitmask/string here as well so validation exercises the same
                // type as the runtime encoder (e.g. hex(value, 2)).
                if ( field.multiValueMode == ActionMultiValueMode::BitwiseOr ) {
                    qlonglong combined = 0;
                    for ( const auto& choice : field.choices ) {
                        bool ok = false;
                        const auto number = choice.value.toLongLong( &ok );
                        if ( ok ) {
                            combined |= number;
                        }
                    }
                    sample = combined;
                }
                else if ( !field.choices.isEmpty() ) {
                    QStringList values;
                    for ( const auto& choice : field.choices ) {
                        values.push_back( choice.value.toString() );
                    }
                    sample = values.join( field.multiValueMode == ActionMultiValueMode::CommaSeparated
                                              ? QStringLiteral( "," )
                                              : field.separator );
                }
                else {
                    sample = QString();
                }
                break;
            case ActionParameterType::Date:
                sample = QStringLiteral( "1970-01-01" );
                break;
            case ActionParameterType::Time:
                sample = QStringLiteral( "00:00:00" );
                break;
            case ActionParameterType::DateTime:
                sample = QStringLiteral( "1970-01-01T00:00:00Z" );
                break;
            case ActionParameterType::IpAddress:
                sample = QStringLiteral( "127.0.0.1" );
                break;
            case ActionParameterType::MacAddress:
                sample = QStringLiteral( "00:00:00:00:00:00" );
                break;
            case ActionParameterType::PhoneNumber:
                sample = QStringLiteral( "+1000" );
                break;
            case ActionParameterType::HexBytes:
                sample = QStringLiteral( "00" );
                break;
            case ActionParameterType::Text:
            default:
                sample = QStringLiteral( "value" );
                break;
            }
        }
        if ( !field.expression.trimmed().isEmpty() ) {
            auto fieldVariables = validationValues;
            fieldVariables.insert( QStringLiteral( "value" ), sample );
            const auto fieldResult = evaluateActionExpression( field.expression, fieldVariables );
            if ( !fieldResult.ok ) {
                setError( errorMessage,
                          QStringLiteral( "Invalid expression for parameter '%1': %2" )
                              .arg( name, fieldResult.error ) );
                return false;
            }
            sample = fieldResult.value;
        }
        validationValues.insert( name, sample );
    }
    if ( action.checksum.enabled ) {
        if ( !isValidActionChecksumAlgorithm( action.checksum.algorithm ) ) {
            setError( errorMessage, QStringLiteral( "Unsupported checksum algorithm." ) );
            return false;
        }
        if ( action.checksum.placeholder.trimmed().isEmpty() ) {
            setError( errorMessage, QStringLiteral( "Checksum placeholder cannot be empty." ) );
            return false;
        }
    }

    QStringList missing;
    const auto result
        = action.expression.trimmed().isEmpty()
              ? actionDefinitionToBytes( action, {}, &missing )
              : [ &action, &validationValues ] {
                    const auto evaluated
                        = evaluateActionExpression( action.expression, validationValues );
                    if ( !evaluated.ok ) {
                        return ActionSequenceResult{ false, {}, evaluated.error };
                    }
                    if ( evaluated.value.typeId() == QMetaType::QByteArray ) {
                        const auto bytes = actionExpressionValueToBytes( evaluated.value );
                        return bytes.ok
                                   ? ActionSequenceResult{ true, bytes.value.toByteArray(), {} }
                                   : ActionSequenceResult{ false, {}, bytes.error };
                    }
                    ActionSequence sequence = action.sequence;
                    sequence.value = evaluated.value.toString();
                    return actionSequenceToBytes( sequence );
                }();
    if ( !result.ok ) {
        setError( errorMessage,
                  result.error.isEmpty() ? QStringLiteral( "Invalid action sequence." )
                                         : result.error );
        return false;
    }

    return true;
}

bool validateResponseInlineStep( const QString& name, const ActionSequence& sequence,
                                 QString* errorMessage )
{
    // An inline step is checked as the inline action always was: an action of its own. The
    // match's captures (${1}, ${name}, {name}) are substituted when it is sent, so a hex payload
    // is checked with each placeholder as one byte, not taken for bad hex (Codex review of #277).
    ActionDefinition inlineAction;
    inlineAction.name = name;
    inlineAction.sequence = sequence;
    if ( inlineAction.sequence.type == ActionSequenceType::HexString ) {
        static const QRegularExpression placeholder(
            QStringLiteral( R"(\$\{[^}]+\}|\{[A-Za-z0-9_]+\})" ) );
        inlineAction.sequence.value.replace( placeholder, QStringLiteral( "00" ) );
    }
    return validateActionDefinition( inlineAction, errorMessage );
}

bool validateResponseProcessStep( const ResponseProcessStep& process, QString* errorMessage )
{
    if ( process.program.trimmed().isEmpty() ) {
        setError( errorMessage, QStringLiteral( "Response process step needs a program." ) );
        return false;
    }
    if ( process.timeoutMs < 0 ) {
        setError( errorMessage,
                  QStringLiteral( "Response process step timeout must be non-negative." ) );
        return false;
    }
    if ( const auto refusal = responseProcessStepRefusal( process ); !refusal.isEmpty() ) {
        setError( errorMessage, refusal );
        return false;
    }
    if ( !process.filter.pattern.isEmpty() ) {
        const QRegularExpression regex( process.filter.pattern );
        if ( !regex.isValid() ) {
            setError( errorMessage,
                      QStringLiteral( "Response process step filter is not a valid regular "
                                      "expression: %1" )
                          .arg( regex.errorString() ) );
            return false;
        }
    }
    if ( const auto refusal = responseProcessOutputTabRefusal( process.outputTab );
         !refusal.isEmpty() ) {
        setError( errorMessage, refusal );
        return false;
    }
    return true;
}

QString responseProcessDefaultOutputTab()
{
    return QStringLiteral( "Process output" );
}

QString responseProcessOutputTabRefusal( const QString& name )
{
    if ( cilogg::plugins::processstep::validOutputTabName( name ) ) {
        return {};
    }
    return QStringLiteral( "Response process step output tab must be a name of at most %1 "
                           "characters, not only spaces, without a control or invisible format "
                           "character." )
        .arg( cilogg::plugins::processstep::MaxOutputTabNameChars );
}

bool responseProcessTextHasPlaceholder( const QString& text )
{
    return cilogg::plugins::processstep::hasPlaceholder( text );
}

bool responseProcessProgramParsesOwnArguments( const QString& program )
{
    return cilogg::plugins::processstep::parsesOwnArguments( program );
}

QString responseProcessStepRefusal( const ResponseProcessStep& process )
{
    // Independent review of #259b (rounds 1 and 2): the approval covers the step as written, so
    // what runs must not come from the log. One rule, shared with the pack check.
    using cilogg::plugins::processstep::Refusal;
    // Review round 6: a step without a program (the parser keeps one) runs nothing at all.
    if ( process.program.trimmed().isEmpty() ) {
        return QStringLiteral( "Response process step needs a program." );
    }
    switch ( cilogg::plugins::processstep::refusal( process.program, process.workingDirectory,
                                                    process.arguments ) ) {
    case Refusal::None:
        return {};
    case Refusal::ProgramPlaceholder:
        return QStringLiteral( "Response process step program may not hold a placeholder (${...})." );
    case Refusal::ProgramControlCharacter:
        // Review round 4: Windows ends the program at a tab as at a space (and the command line
        // at a NUL), so "run.bat<TAB>x" would run run.bat.
        return QStringLiteral( "Response process step program may not hold a control character, an "
                               "invisible format character or whitespace other than a plain space "
                               "(a tab, a line break, a non-breaking space, ...)." );
    case Refusal::ProgramQuoted:
        return QStringLiteral( "Response process step program may not hold quotes: remove the "
                               "quotes around the program path (CILogg quotes it itself)." );
    case Refusal::ProgramColon:
        // Review round 3: "notes.txt:run.bat" names an NTFS stream, not the file notes.txt.
        return QStringLiteral( "Response process step program may hold a colon only after its "
                               "drive letter (C:\\...): a file stream (file.txt:run.bat) is not a "
                               "program." );
    case Refusal::ProgramShape:
        // Review round 5: Windows drops trailing dots and spaces and folds "." and "..", so
        // "C:\x\run.bat\." would run run.bat while its file name reads as empty.
        return QStringLiteral( "Response process step program must be a plain path: it may not end "
                               "in \\, / or a \".\" or \"..\" part, hold an empty part, or a part "
                               "that ends in a dot or a space other than a \".\" or \"..\" folder "
                               "(Windows changes such a path before it runs it)." );
    case Refusal::WorkingDirectoryPlaceholder:
        return QStringLiteral(
            "Response process step working directory may not hold a placeholder (${...})." );
    case Refusal::WorkingDirectoryControlCharacter:
        return QStringLiteral( "Response process step working directory may not hold a control "
                               "character, an invisible format character or whitespace other "
                               "than a plain space (a tab, a line break, a non-breaking space, "
                               "...)." );
    case Refusal::InterpreterArgumentPlaceholder:
        // cmd.exe reads its command line by rules of its own that QProcess does not quote for: a
        // placeholder's text (" & calc & ", %VAR%) could run other commands.
        return QStringLiteral( "Response process step runs cmd.exe or a batch file (.bat or .cmd), "
                               "whose arguments may not hold a placeholder (${...})." );
    }
    return {};
}

QString responseProcessRefusal( const ResponseDefinition& response )
{
    const auto steps = effectiveResponseSteps( response.response );
    for ( qsizetype index = 0; index < steps.size(); ++index ) {
        const auto& step = steps.at( index );
        // #322: a step of a kind this CILogg does not know may be the guard the others depend on.
        if ( step.isUnknown() ) {
            return QStringLiteral( "step %1: unknown kind '%2'" )
                .arg( QString::number( index + 1 ), step.unknownKindText() );
        }
        if ( !step.isProcess() ) {
            continue;
        }
        if ( const auto refusal = responseProcessStepRefusal( step.process ); !refusal.isEmpty() ) {
            return QStringLiteral( "step %1 (%2): %3" )
                .arg( QString::number( index + 1 ), responseProcessShownPath( step.process.program ),
                      refusal );
        }
    }
    return {};
}

void keepResponseProcessStepSource( ResponseProcessStep* process, const QVariantMap& source )
{
    process->source = source;
    process->sourceFields.clear();
    processStepToVariantMap( *process, &process->sourceFields );
}

void carryResponseProcessStepSource( ResponseProcessStep* edited,
                                     const ResponseProcessStep& original )
{
    if ( original.source.isEmpty() ) {
        return;
    }
    QVariantMap fields;
    processStepToVariantMap( *edited, &fields );
    if ( fields == original.sourceFields ) {
        edited->source = original.source;
        edited->sourceFields = original.sourceFields;
    }
}

QRegularExpression responseProcessFilterRegex( const ResponseProcessFilter& filter )
{
    return QRegularExpression( filter.pattern, filter.caseInsensitive
                                                   ? QRegularExpression::CaseInsensitiveOption
                                                   : QRegularExpression::NoPatternOption );
}

bool responseProcessFilterKeeps( const ResponseProcessFilter& filter, const QString& line,
                                 QString* kept )
{
    return responseProcessFilterKeeps( filter, responseProcessFilterRegex( filter ), line, kept );
}

bool responseProcessFilterKeeps( const ResponseProcessFilter& filter,
                                 const QRegularExpression& regex, const QString& line,
                                 QString* kept )
{
    if ( filter.pattern.isEmpty() ) {
        if ( kept != nullptr ) {
            *kept = line;
        }
        return true;
    }
    const auto match = regex.match( line );
    // An inverted filter keeps the lines it does not match, so there is no group to take.
    if ( filter.invert ) {
        if ( match.hasMatch() ) {
            return false;
        }
        if ( kept != nullptr ) {
            *kept = line;
        }
        return true;
    }
    if ( !match.hasMatch() ) {
        return false;
    }
    if ( kept != nullptr ) {
        const auto group = filter.group.trimmed();
        bool numbered = false;
        const auto number = group.toInt( &numbered );
        *kept = group.isEmpty() ? line
                : numbered      ? match.captured( number )
                                : match.captured( group );
    }
    return true;
}

QString resolveResponseProcessText( const QString& text, const QMap<QString, QString>& values,
                                    QStringList* missing )
{
    static const QRegularExpression placeholder( QStringLiteral( R"(\$\{([^}]+)\})" ) );
    QString result;
    qsizetype cursor = 0;
    auto match = placeholder.match( text );
    while ( match.hasMatch() ) {
        result += text.mid( cursor, match.capturedStart() - cursor );
        const auto key = match.captured( 1 ).trimmed();
        const auto value = values.constFind( key );
        if ( value == values.constEnd() ) {
            if ( missing != nullptr && !missing->contains( key ) ) {
                missing->push_back( key );
            }
            result += match.captured( 0 );
        }
        else {
            result += value.value();
        }
        cursor = match.capturedEnd();
        match = placeholder.match( text, cursor );
    }
    result += text.mid( cursor );
    return result;
}

bool validateResponseDefinition( const ResponseDefinition& response, QString* errorMessage )
{
    if ( response.name.trimmed().isEmpty() ) {
        setError( errorMessage, QStringLiteral( "Response name is required." ) );
        return false;
    }
    if ( response.match.value.trimmed().isEmpty() ) {
        setError( errorMessage, QStringLiteral( "Response match value is required." ) );
        return false;
    }
    if ( response.match.type == ResponseMatchType::Regex ) {
        const auto regex = response.match.compiled.isValid()
                               ? response.match.compiled
                               : QRegularExpression( response.match.value );
        if ( !regex.isValid() ) {
            setError( errorMessage, regex.errorString() );
            return false;
        }
    }

    const auto steps = effectiveResponseSteps( response.response );
    for ( const auto& step : steps ) {
        // #322: a step of a kind this CILogg does not know is kept from the actions file, but an
        // edit is not saved with it: delete it, or edit the response in a CILogg that knows it.
        if ( step.isUnknown() ) {
            setError( errorMessage,
                      QStringLiteral( "Response step kind '%1' is unknown to this CILogg." )
                          .arg( step.unknownKindText() ) );
            return false;
        }
        // A step that names a configuration pack's action no enabled pack has runs nothing
        // (E16c3); the actions manager says which.
        if ( step.runsAction() && step.actionId < 0 && step.packAction.isEmpty() ) {
            setError( errorMessage, QStringLiteral( "Response linked action id is invalid." ) );
            return false;
        }
        if ( step.delayMs < 0 ) {
            setError( errorMessage,
                      QStringLiteral( "Response linked action delay must be non-negative." ) );
            return false;
        }
        if ( step.isInline() ) {
            if ( !validateResponseInlineStep( response.name, step.inlineAction, errorMessage ) ) {
                return false;
            }
        }
        if ( step.isProcess() && !validateResponseProcessStep( step.process, errorMessage ) ) {
            return false;
        }
    }

    const auto hasSteps = !steps.isEmpty()
                          || ( response.response.hasActionId && response.response.actionId >= 0 );
    const auto hasSideEffects = !response.response.comment.isEmpty()
                                || response.response.linebreak
                                || response.response.timestamp
                                || response.response.snapshot
                                || response.response.stopCommunication;
    if ( !hasSteps && !hasSideEffects ) {
        setError( errorMessage,
                  QStringLiteral( "Response must perform at least one action or side effect." ) );
        return false;
    }

    return true;
}

void normalizeActionDefinitions( QVector<ActionDefinition>* actions )
{
    normalizeActionOrderValues( actions );
}

void normalizeResponseDefinitions( QVector<ResponseDefinition>* responses )
{
    if ( responses != nullptr ) {
        for ( auto& response : *responses ) {
            normalizeResponseAction( &response.response );
        }
    }
    normalizeResponseOrderValues( responses );
}

QString responseStepKindToString( ResponseStepKind kind )
{
    switch ( kind ) {
    case ResponseStepKind::Inline:
        return QStringLiteral( "inline" );
    case ResponseStepKind::Process:
        return QStringLiteral( "process" );
    case ResponseStepKind::Unknown:
        return QStringLiteral( "unknown" );
    case ResponseStepKind::Action:
        break;
    }
    return QStringLiteral( "action" );
}

QString ResponseActionStep::unknownKindText() const
{
    const auto value = unknownSource.value( QStringLiteral( "kind" ) );
    // Not a string (a number, an object): shown as the JSON it was.
    auto text = value.typeId() == QMetaType::QString
                    ? value.toString()
                    : QString::fromUtf8(
                          QJsonDocument( QJsonArray{ QJsonValue::fromVariant( value ) } )
                              .toJson( QJsonDocument::Compact ) )
                          .mid( 1 )
                          .chopped( 1 );
    // The kind is the file's text: it goes into the load warning, the journal, the tooltip and
    // the dialogs, so a long one is cut and a line break or a direction override shows escaped.
    constexpr qsizetype ShownKindLength = 64;
    if ( text.size() > ShownKindLength ) {
        auto cut = ShownKindLength;
        if ( text.at( cut - 1 ).isHighSurrogate() ) {
            --cut;
        }
        text = text.left( cut ) + QStringLiteral( "..." );
    }
    return responseProcessShownPath( text );
}

ResponseStepKind responseStepKindFromString( const QString& text, bool* ok )
{
    const auto normalized = text.trimmed().toLower();
    if ( ok != nullptr ) {
        *ok = true;
    }
    if ( normalized == QLatin1String( "inline" ) ) {
        return ResponseStepKind::Inline;
    }
    if ( normalized == QLatin1String( "process" ) ) {
        return ResponseStepKind::Process;
    }
    if ( ok != nullptr ) {
        *ok = normalized == QLatin1String( "action" );
    }
    return ResponseStepKind::Action;
}

bool readResponseStepDelay( const QJsonValue& value, int* delayMs )
{
    int delay = 0;
    bool ok = value.isUndefined();
    if ( value.isDouble() ) {
        const auto number = value.toDouble();
        ok = number >= 0 && number <= std::numeric_limits<int>::max()
             && number == std::floor( number );
        if ( ok ) {
            delay = static_cast<int>( number );
        }
    }
    if ( delayMs != nullptr ) {
        *delayMs = delay;
    }
    return ok;
}

QVector<ResponseActionStep> effectiveResponseSteps( const ResponseActionDefinition& response )
{
    if ( !response.hasInlineAction ) {
        return response.steps;
    }
    QVector<ResponseActionStep> steps;
    steps.reserve( response.steps.size() + 1 );
    ResponseActionStep inlineStep;
    inlineStep.kind = ResponseStepKind::Inline;
    inlineStep.inlineAction = response.inlineAction;
    steps.push_back( inlineStep );
    steps.append( response.steps );
    return steps;
}

void syncResponseActionId( ResponseActionDefinition* response )
{
    if ( response == nullptr ) {
        return;
    }
    const auto first
        = std::find_if( response->steps.cbegin(), response->steps.cend(),
                        []( const ResponseActionStep& step ) { return step.runsAction(); } );
    response->hasActionId = first != response->steps.cend();
    response->actionId = response->hasActionId ? first->actionId : -1;
}

bool responseNeedsStepKinds( const ResponseDefinition& response )
{
    if ( response.response.skipIfRunning ) {
        return true;
    }
    const auto steps = effectiveResponseSteps( response.response );
    for ( qsizetype index = 0; index < steps.size(); ++index ) {
        const auto& step = steps.at( index );
        if ( step.isProcess() || step.isUnknown()
             || ( step.isInline() && ( index != 0 || step.delayMs != 0 ) ) ) {
            return true;
        }
    }
    return false;
}

QStringList responseProcessPrograms( const ResponseDefinition& response )
{
    QStringList programs;
    for ( const auto& step : effectiveResponseSteps( response.response ) ) {
        if ( step.isProcess() ) {
            programs.append( step.process.program );
        }
    }
    return programs;
}

namespace {
// A code point a question shows escaped: a control or formatting character (a line break, a tab,
// a right-to-left override, a tag character such as U+E0041), a line or paragraph separator, or
// half of a surrogate pair without its other half.
bool shownEscaped( char32_t codePoint )
{
    switch ( QChar::category( codePoint ) ) {
    case QChar::Other_Control:
    case QChar::Other_Format:
    case QChar::Other_Surrogate:
    case QChar::Separator_Line:
    case QChar::Separator_Paragraph:
        return true;
    default:
        return false;
    }
}

// Calls `visit( codePoint, units )` for each code point of `text`, a surrogate pair decoded into
// one (#259b review round 5, as processstep::holdsControlCharacter reads it), with the UTF-16
// units it spans; a lone surrogate is a code point of its own.
template <typename Visit>
void forEachCodePoint( const QString& text, Visit&& visit )
{
    for ( qsizetype index = 0; index < text.size(); ++index ) {
        const auto unit = text.at( index );
        if ( unit.isHighSurrogate() && index + 1 < text.size()
             && text.at( index + 1 ).isLowSurrogate() ) {
            visit( QChar::surrogateToUcs4( unit, text.at( index + 1 ) ),
                   QStringView( text ).mid( index, 2 ) );
            ++index;
        }
        else {
            visit( static_cast<char32_t>( unit.unicode() ), QStringView( text ).mid( index, 1 ) );
        }
    }
}

// `codePoint` spelled out: \xHH up to U+00FF, \uHHHH in the BMP, \UHHHHHHHH above it.
QString escapedCodePoint( char32_t codePoint )
{
    const auto code = static_cast<uint>( codePoint );
    const auto digits = QString::number( code, 16 ).toUpper();
    if ( code <= 0xFFu ) {
        return QStringLiteral( "\\x" ) + digits.rightJustified( 2, QLatin1Char( '0' ) );
    }
    if ( code <= 0xFFFFu ) {
        return QStringLiteral( "\\u" ) + digits.rightJustified( 4, QLatin1Char( '0' ) );
    }
    return QStringLiteral( "\\U" ) + digits.rightJustified( 8, QLatin1Char( '0' ) );
}
} // namespace

QString responseProcessQuotedText( const QString& text )
{
    QString shown;
    shown.reserve( text.size() + 2 );
    shown += QLatin1Char( '"' );
    forEachCodePoint( text, [ &shown ]( char32_t codePoint, QStringView units ) {
        if ( codePoint == U'\\' || codePoint == U'"' ) {
            shown += QLatin1Char( '\\' );
            shown += units;
        }
        else if ( codePoint == U'\n' ) {
            shown += QLatin1String( "\\n" );
        }
        else if ( codePoint == U'\r' ) {
            shown += QLatin1String( "\\r" );
        }
        else if ( codePoint == U'\t' ) {
            shown += QLatin1String( "\\t" );
        }
        else if ( shownEscaped( codePoint ) ) {
            shown += escapedCodePoint( codePoint );
        }
        else {
            shown += units;
        }
    } );
    shown += QLatin1Char( '"' );
    return shown;
}

QString responseProcessShownPath( const QString& path )
{
    bool plain = true;
    forEachCodePoint( path, [ &plain ]( char32_t codePoint, QStringView ) {
        if ( codePoint == U'"' || shownEscaped( codePoint ) ) {
            plain = false;
        }
    } );
    return plain ? path : responseProcessQuotedText( path );
}

QStringList responseProcessCommands( const ResponseDefinition& response )
{
    QStringList commands;
    for ( const auto& step : effectiveResponseSteps( response.response ) ) {
        if ( !step.isProcess() ) {
            continue;
        }
        // Each argument quoted and escaped (#259b review round 3), so the user sees where one
        // ends and the next starts, and a line break or a quote in one cannot pass for another
        // argument or another line of the question.
        auto command = responseProcessShownPath( step.process.program );
        for ( const auto& argument : step.process.arguments ) {
            command += QLatin1Char( ' ' ) + responseProcessQuotedText( argument );
        }
        if ( !step.process.workingDirectory.isEmpty() ) {
            command += QStringLiteral( " (in %1)" )
                           .arg( responseProcessShownPath( step.process.workingDirectory ) );
        }
        commands.append( command );
    }
    return commands;
}

QString responseProcessFingerprint( const ResponseDefinition& response )
{
    // Each part is length-prefixed, so no two different step lists hash the same text.
    QByteArray text;
    const auto add = [ &text ]( const QString& part ) {
        const auto bytes = part.toUtf8();
        text += QByteArray::number( bytes.size() ) + ':' + bytes;
    };
    bool any = false;
    for ( const auto& step : effectiveResponseSteps( response.response ) ) {
        if ( !step.isProcess() ) {
            continue;
        }
        any = true;
        add( QStringLiteral( "step" ) );
        add( step.process.program );
        add( QString::number( step.process.arguments.size() ) );
        for ( const auto& argument : step.process.arguments ) {
            add( argument );
        }
        add( step.process.workingDirectory );
    }
    return any ? QString::fromLatin1(
                     QCryptographicHash::hash( text, QCryptographicHash::Sha256 ).toHex() )
               : QString{};
}

int actionsFileVersionFor( const QVector<ResponseDefinition>& responses )
{
    return std::any_of( responses.cbegin(), responses.cend(), responseNeedsStepKinds ) ? 5 : 4;
}

QVariantMap actionDefinitionToVariantMap( const ActionDefinition& action )
{
    QVariantMap parameters;
    parameters.insert( QStringLiteral( "repeat" ), action.parameters.repeat );
    parameters.insert( QStringLiteral( "delay" ), action.parameters.delay );
    parameters.insert( QStringLiteral( "repeat_count" ), action.parameters.repeatCount );
    parameters.insert( QStringLiteral( "repeat_interval" ), action.parameters.repeatInterval );
    parameters.insert( QStringLiteral( "variable_names" ), action.parameters.variableNames );
    QVariantList fields;
    for ( const auto& field : action.parameters.fields ) {
        QVariantMap fieldMap;
        fieldMap.insert( QStringLiteral( "name" ), field.name );
        fieldMap.insert( QStringLiteral( "label" ), field.label );
        fieldMap.insert( QStringLiteral( "description" ), field.description );
        fieldMap.insert( QStringLiteral( "type" ), actionParameterTypeToString( field.type ) );
        fieldMap.insert( QStringLiteral( "presentation" ),
                         actionParameterPresentationToString( field.presentation ) );
        fieldMap.insert( QStringLiteral( "multi_value_mode" ),
                         actionMultiValueModeToString( field.multiValueMode ) );
        fieldMap.insert( QStringLiteral( "required" ), field.required );
        fieldMap.insert( QStringLiteral( "sensitive" ), field.sensitive );
        fieldMap.insert( QStringLiteral( "remember" ), field.remember );
        if ( field.defaultValue.isValid() ) {
            fieldMap.insert( QStringLiteral( "default" ), field.defaultValue );
        }
        if ( field.minimum.isValid() ) {
            fieldMap.insert( QStringLiteral( "minimum" ), field.minimum );
        }
        if ( field.maximum.isValid() ) {
            fieldMap.insert( QStringLiteral( "maximum" ), field.maximum );
        }
        if ( field.step.isValid() ) {
            fieldMap.insert( QStringLiteral( "step" ), field.step );
        }
        fieldMap.insert( QStringLiteral( "validation_pattern" ), field.validationPattern );
        fieldMap.insert( QStringLiteral( "format" ), field.format );
        fieldMap.insert( QStringLiteral( "separator" ), field.separator );
        fieldMap.insert( QStringLiteral( "expression" ), field.expression );
        QVariantList choices;
        for ( const auto& choice : field.choices ) {
            QVariantMap choiceMap;
            choiceMap.insert( QStringLiteral( "label" ), choice.label );
            choiceMap.insert( QStringLiteral( "value" ), choice.value );
            choices.push_back( choiceMap );
        }
        fieldMap.insert( QStringLiteral( "choices" ), choices );
        fields.push_back( fieldMap );
    }
    parameters.insert( QStringLiteral( "fields" ), fields );

    QVariantMap checksum;
    checksum.insert( QStringLiteral( "enabled" ), action.checksum.enabled );
    checksum.insert( QStringLiteral( "algorithm" ), action.checksum.algorithm );
    checksum.insert( QStringLiteral( "placeholder" ), action.checksum.placeholder );

    QVariantMap map;
    map.insert( QStringLiteral( "id" ), action.id );
    map.insert( QStringLiteral( "order" ), action.order );
    map.insert( QStringLiteral( "enabled" ), action.enabled );
    map.insert( QStringLiteral( "hidden" ), action.hidden );
    map.insert( QStringLiteral( "name" ), action.name );
    map.insert( QStringLiteral( "description" ), action.description );
    if ( !action.sequence.value.isEmpty() ) {
        QVariantMap sequence;
        sequence.insert( QStringLiteral( "type" ), actionSequenceTypeToString( action.sequence.type ) );
        sequence.insert( QStringLiteral( "value" ), action.sequence.value );
        map.insert( QStringLiteral( "sequence" ), sequence );
    }
    if ( !action.expression.trimmed().isEmpty() ) {
        map.insert( QStringLiteral( "expression" ), action.expression );
    }
    map.insert( QStringLiteral( "parameters" ), parameters );
    map.insert( QStringLiteral( "checksum" ), checksum );
    return map;
}

QVariantMap responseDefinitionToVariantMap( const ResponseDefinition& response )
{
    QVariantMap match;
    match.insert( QStringLiteral( "type" ), responseMatchTypeToString( response.match.type ) );
    match.insert( QStringLiteral( "value" ), response.match.value );

    const auto sequenceMap = []( const ActionSequence& sequence ) {
        QVariantMap map;
        map.insert( QStringLiteral( "type" ), actionSequenceTypeToString( sequence.type ) );
        map.insert( QStringLiteral( "value" ), sequence.value );
        return map;
    };

    // A response older CILogg can read is written as it reads it (#259): its only inline step,
    // if any, first and without a delay, as "action", and steps without a kind. Any other is
    // written with each step's kind (an actions file of version 5).
    auto allSteps = effectiveResponseSteps( response.response );
    const bool withKinds = responseNeedsStepKinds( response );
    // A value with a flag, not std::optional: GCC 12 and 14 report maybe-uninitialized when such
    // an optional of a struct is copied (-Werror).
    bool hasLegacyInline = false;
    ActionSequence legacyInline;
    if ( !withKinds && !allSteps.isEmpty() && allSteps.front().isInline() ) {
        hasLegacyInline = true;
        legacyInline = allSteps.front().inlineAction;
        allSteps.removeFirst();
    }
    const bool hasOtherStep
        = hasLegacyInline
          || std::any_of( allSteps.cbegin(), allSteps.cend(),
                          []( const ResponseActionStep& step ) { return !step.runsAction(); } );

    QVariantMap responseAction;
    if ( response.response.hasActionId && !hasOtherStep ) {
        responseAction.insert( QStringLiteral( "action_id" ), response.response.actionId );
    }
    QVariantList steps;
    for ( const auto& step : allSteps ) {
        // #322: a step of a kind this CILogg does not know is written back exactly as it was read.
        if ( step.isUnknown() ) {
            steps.push_back( step.unknownSource );
            continue;
        }
        QVariantMap stepMap;
        if ( withKinds ) {
            stepMap.insert( QStringLiteral( "kind" ), responseStepKindToString( step.kind ) );
        }
        stepMap.insert( QStringLiteral( "delay_ms" ), step.delayMs );
        if ( step.isInline() ) {
            stepMap.insert( QStringLiteral( "action" ), sequenceMap( step.inlineAction ) );
            steps.push_back( stepMap );
            continue;
        }
        if ( step.isProcess() ) {
            // Review round 6: a step kept as it was read (refused, without a program, or with
            // fields this CILogg does not know) is written back as it was while it is unchanged.
            QVariantMap fields;
            processStepToVariantMap( step.process, &fields );
            if ( !step.process.source.isEmpty() && fields == step.process.sourceFields ) {
                auto kept = step.process.source;
                // #323: the kept delay is read as a load reads it, so an unchanged step (a bad
                // delay, read as 0, included) is written back as it was, and a changed one is
                // written as it is now.
                int keptDelay = 0;
                if ( kept.contains( QStringLiteral( "delay_ms" ) ) ) {
                    readResponseStepDelay(
                        QJsonValue::fromVariant( kept.value( QStringLiteral( "delay_ms" ) ) ),
                        &keptDelay );
                }
                if ( keptDelay != step.delayMs ) {
                    kept.insert( QStringLiteral( "delay_ms" ), step.delayMs );
                }
                steps.push_back( kept );
                continue;
            }
            stepMap.insert( fields );
            steps.push_back( stepMap );
            continue;
        }
        stepMap.insert( QStringLiteral( "action_id" ), step.actionId );
        if ( !step.packAction.isEmpty() ) {
            stepMap.insert( QStringLiteral( "pack_action" ), step.packAction );
        }
        if ( !step.parameters.isEmpty() ) {
            stepMap.insert( QStringLiteral( "parameters" ), step.parameters );
        }
        steps.push_back( stepMap );
    }
    responseAction.insert( QStringLiteral( "steps" ), steps );
    responseAction.insert( QStringLiteral( "comment" ), response.response.comment );
    responseAction.insert( QStringLiteral( "linebreak" ), response.response.linebreak );
    responseAction.insert( QStringLiteral( "timestamp" ), response.response.timestamp );
    responseAction.insert( QStringLiteral( "snapshot" ), response.response.snapshot );
    responseAction.insert( QStringLiteral( "stop_communication" ),
                           response.response.stopCommunication );
    // Only when set: older CILogg warns about a key it does not know (a pack takes that as an
    // error), and a response without it is written as before.
    if ( response.response.skipIfRunning ) {
        responseAction.insert( QStringLiteral( "skip_if_running" ), true );
    }
    if ( hasLegacyInline ) {
        responseAction.insert( QStringLiteral( "action" ), sequenceMap( legacyInline ) );
    }

    QVariantMap map;
    map.insert( QStringLiteral( "id" ), response.id );
    map.insert( QStringLiteral( "order" ), response.order );
    map.insert( QStringLiteral( "enabled" ), response.enabled );
    map.insert( QStringLiteral( "hidden" ), response.hidden );
    map.insert( QStringLiteral( "name" ), response.name );
    map.insert( QStringLiteral( "description" ), response.description );
    map.insert( QStringLiteral( "match" ), match );
    map.insert( QStringLiteral( "response" ), responseAction );
    return map;
}

ActionDefinition actionDefinitionFromVariantMap( const QVariantMap& map, QString* errorMessage )
{
    ActionDefinition action;
    action.id = map.value( QStringLiteral( "id" ), -1 ).toInt();
    action.order = map.value( QStringLiteral( "order" ), 0 ).toInt();
    action.enabled = map.value( QStringLiteral( "enabled" ), true ).toBool();
    action.hidden = map.value( QStringLiteral( "hidden" ), false ).toBool();
    action.name = map.value( QStringLiteral( "name" ) ).toString();
    action.description = map.value( QStringLiteral( "description" ) ).toString();
    action.expression = map.value( QStringLiteral( "expression" ) ).toString();

    const auto sequenceMap = map.value( QStringLiteral( "sequence" ) ).toMap();
    if ( !sequenceMap.isEmpty() ) {
        bool sequenceTypeOk = false;
        action.sequence.type = actionSequenceTypeFromString(
            sequenceMap.value( QStringLiteral( "type" ) ).toString(), &sequenceTypeOk );
        action.sequence.value = sequenceMap.value( QStringLiteral( "value" ) ).toString();
        if ( !sequenceTypeOk ) {
            setError( errorMessage, QStringLiteral( "Invalid action sequence type." ) );
        }
    }

    const auto parametersMap = map.value( QStringLiteral( "parameters" ) ).toMap();
    action.parameters.repeat = parametersMap.value( QStringLiteral( "repeat" ), false ).toBool();
    action.parameters.delay = parametersMap.value( QStringLiteral( "delay" ), 0 ).toInt();
    action.parameters.repeatCount
        = parametersMap.value( QStringLiteral( "repeat_count" ), 1 ).toInt();
    action.parameters.repeatInterval
        = parametersMap.value( QStringLiteral( "repeat_interval" ), 0 ).toInt();
    action.parameters.variableNames
        = readStringListValue( parametersMap.value( QStringLiteral( "variable_names" ) ) );
    const auto fieldList = parametersMap.value( QStringLiteral( "fields" ) ).toList();
    for ( const auto& fieldValue : fieldList ) {
        const auto fieldMap = fieldValue.toMap();
        ActionParameterDefinition field;
        field.name = fieldMap.value( QStringLiteral( "name" ) ).toString();
        field.label = fieldMap.value( QStringLiteral( "label" ) ).toString();
        field.description = fieldMap.value( QStringLiteral( "description" ) ).toString();
        bool typeOk = false;
        field.type = actionParameterTypeFromString(
            fieldMap.value( QStringLiteral( "type" ), QStringLiteral( "text" ) ).toString(),
            &typeOk );
        bool presentationOk = false;
        field.presentation = actionParameterPresentationFromString(
            fieldMap.value( QStringLiteral( "presentation" ), QStringLiteral( "auto" ) ).toString(),
            &presentationOk );
        bool multiValueModeOk = false;
        field.multiValueMode = actionMultiValueModeFromString(
            fieldMap
                .value( QStringLiteral( "multi_value_mode" ), QStringLiteral( "comma_separated" ) )
                .toString(),
            &multiValueModeOk );
        if ( !typeOk || !presentationOk || !multiValueModeOk ) {
            setError( errorMessage,
                      QStringLiteral( "Invalid typed parameter configuration for '%1'." )
                          .arg( field.name ) );
        }
        field.required = fieldMap.value( QStringLiteral( "required" ), false ).toBool();
        field.sensitive = fieldMap.value( QStringLiteral( "sensitive" ), false ).toBool();
        field.remember = fieldMap.value( QStringLiteral( "remember" ), true ).toBool();
        if ( fieldMap.contains( QStringLiteral( "default" ) ) ) {
            field.defaultValue = fieldMap.value( QStringLiteral( "default" ) );
        }
        if ( fieldMap.contains( QStringLiteral( "minimum" ) ) ) {
            field.minimum = fieldMap.value( QStringLiteral( "minimum" ) );
        }
        if ( fieldMap.contains( QStringLiteral( "maximum" ) ) ) {
            field.maximum = fieldMap.value( QStringLiteral( "maximum" ) );
        }
        if ( fieldMap.contains( QStringLiteral( "step" ) ) ) {
            field.step = fieldMap.value( QStringLiteral( "step" ) );
        }
        field.validationPattern
            = fieldMap.value( QStringLiteral( "validation_pattern" ) ).toString();
        field.format = fieldMap.value( QStringLiteral( "format" ) ).toString();
        field.separator
            = fieldMap.value( QStringLiteral( "separator" ), QStringLiteral( "," ) ).toString();
        field.expression = fieldMap.value( QStringLiteral( "expression" ) ).toString();
        const auto choiceList = fieldMap.value( QStringLiteral( "choices" ) ).toList();
        for ( const auto& choiceValue : choiceList ) {
            const auto choiceMap = choiceValue.toMap();
            field.choices.push_back( { choiceMap.value( QStringLiteral( "label" ) ).toString(),
                                       choiceMap.value( QStringLiteral( "value" ) ) } );
        }
        action.parameters.fields.push_back( field );
    }

    const auto checksumMap = map.value( QStringLiteral( "checksum" ) ).toMap();
    action.checksum.enabled = checksumMap.value( QStringLiteral( "enabled" ), false ).toBool();
    action.checksum.algorithm
        = checksumMap.value( QStringLiteral( "algorithm" ), QStringLiteral( "sum8" ) ).toString();
    action.checksum.placeholder = checksumMap
                                      .value( QStringLiteral( "placeholder" ),
                                              QStringLiteral( "${CHECKSUM}" ) )
                                      .toString();

    QString validationError;
    if ( !validateActionDefinition( action, &validationError ) ) {
        setError( errorMessage, validationError );
    }

    return action;
}

ResponseDefinition responseDefinitionFromVariantMap( const QVariantMap& map,
                                                     QString* errorMessage )
{
    ResponseDefinition response;
    response.id = map.value( QStringLiteral( "id" ), -1 ).toInt();
    response.order = map.value( QStringLiteral( "order" ), 0 ).toInt();
    response.enabled = map.value( QStringLiteral( "enabled" ), true ).toBool();
    response.hidden = map.value( QStringLiteral( "hidden" ), false ).toBool();
    response.name = map.value( QStringLiteral( "name" ) ).toString();
    response.description = map.value( QStringLiteral( "description" ) ).toString();

    const auto matchMap = map.value( QStringLiteral( "match" ) ).toMap();
    bool matchTypeOk = false;
    response.match.type = responseMatchTypeFromString(
        matchMap.value( QStringLiteral( "type" ) ).toString(), &matchTypeOk );
    response.match.value = matchMap.value( QStringLiteral( "value" ) ).toString();
    if ( response.match.type == ResponseMatchType::Regex ) {
        response.match.compiled = QRegularExpression( response.match.value );
    }
    else if ( response.match.type == ResponseMatchType::Wildcard ) {
        response.match.compiled = QRegularExpression(
            QRegularExpression::wildcardToRegularExpression( response.match.value ),
            QRegularExpression::CaseInsensitiveOption );
    }
    if ( !matchTypeOk ) {
        setError( errorMessage, QStringLiteral( "Invalid response match type." ) );
    }

    const auto responseAction = map.value( QStringLiteral( "response" ) ).toMap();
    response.response.hasActionId
        = responseAction.value( QStringLiteral( "has_action_id" ),
                                responseAction.contains( QStringLiteral( "action_id" ) ) )
              .toBool();
    response.response.actionId = responseAction.value( QStringLiteral( "action_id" ), -1 ).toInt();
    const auto stepsList = responseAction.value( QStringLiteral( "steps" ) ).toList();
    // Review round 7: a process step's problems (a property this CILogg does not know, one of
    // the wrong type) refuse the definition, each named: an interactive input is not saved with
    // content the fields would drop or change.
    QStringList stepProblems;
    for ( qsizetype stepIndex = 0; stepIndex < stepsList.size(); ++stepIndex ) {
        const auto stepMap = stepsList.at( stepIndex ).toMap();
        ResponseActionStep step;
        // A step without a kind runs a saved action, as before step kinds (#259).
        bool kindOk = true;
        if ( stepMap.contains( QStringLiteral( "kind" ) ) ) {
            step.kind = responseStepKindFromString(
                stepMap.value( QStringLiteral( "kind" ) ).toString(), &kindOk );
        }
        if ( !kindOk ) {
            setError( errorMessage, QStringLiteral( "Invalid response step kind." ) );
        }
        // #323: one reader for every step kind, the one the actions file uses; "500" is not 500.
        if ( stepMap.contains( QStringLiteral( "delay_ms" ) )
             && !readResponseStepDelay(
                 QJsonValue::fromVariant( stepMap.value( QStringLiteral( "delay_ms" ) ) ),
                 &step.delayMs ) ) {
            stepProblems.push_back(
                QStringLiteral( "Invalid delay_ms in step %1 (it must be a whole number of "
                                "milliseconds from 0)." )
                    .arg( QString::number( stepIndex + 1 ) ) );
        }
        if ( step.isInline() ) {
            const auto sequenceMap = stepMap.value( QStringLiteral( "action" ) ).toMap();
            bool typeOk = false;
            step.inlineAction.type = actionSequenceTypeFromString(
                sequenceMap.value( QStringLiteral( "type" ) ).toString(), &typeOk );
            step.inlineAction.value = sequenceMap.value( QStringLiteral( "value" ) ).toString();
            if ( !typeOk ) {
                setError( errorMessage,
                          QStringLiteral( "Invalid response inline step action type." ) );
            }
        }
        else if ( step.isProcess() ) {
            step.process = processStepFromVariantMap(
                stepMap, &stepProblems,
                QStringLiteral( "step %1" ).arg( QString::number( stepIndex + 1 ) ) );
        }
        else {
            step.actionId = stepMap.value( QStringLiteral( "action_id" ), -1 ).toInt();
            step.parameters = stepMap.value( QStringLiteral( "parameters" ) ).toMap();
            step.packAction = stepMap.value( QStringLiteral( "pack_action" ) ).toString();
        }
        response.response.steps.push_back( step );
    }
    response.response.hasInlineAction
        = responseAction.value( QStringLiteral( "has_inline_action" ),
                                responseAction.contains( QStringLiteral( "action" ) ) )
              .toBool();
    response.response.comment = responseAction.value( QStringLiteral( "comment" ) ).toString();
    response.response.linebreak = responseAction.value( QStringLiteral( "linebreak" ), false ).toBool();
    response.response.timestamp = responseAction.value( QStringLiteral( "timestamp" ), false ).toBool();
    response.response.snapshot = responseAction.value( QStringLiteral( "snapshot" ), false ).toBool();
    response.response.stopCommunication
        = responseAction.value( QStringLiteral( "stop_communication" ), false ).toBool();
    // Review round 8: skip_if_running is taken only as true or false, as the actions file and the
    // pack check take it; anything else is refused, not coerced.
    if ( responseAction.contains( QStringLiteral( "skip_if_running" ) ) ) {
        const auto skipValue = responseAction.value( QStringLiteral( "skip_if_running" ) );
        if ( skipValue.typeId() == QMetaType::Bool ) {
            response.response.skipIfRunning = skipValue.toBool();
        }
        else {
            stepProblems.push_back(
                QStringLiteral( "Invalid skip_if_running (it must be true or false)." ) );
        }
    }

    const auto inlineActionMap = responseAction.value( QStringLiteral( "action" ) ).toMap();
    if ( !inlineActionMap.isEmpty() ) {
        bool inlineTypeOk = false;
        response.response.inlineAction.type = actionSequenceTypeFromString(
            inlineActionMap.value( QStringLiteral( "type" ) ).toString(), &inlineTypeOk );
        response.response.inlineAction.value
            = inlineActionMap.value( QStringLiteral( "value" ) ).toString();
        if ( !inlineTypeOk ) {
            setError( errorMessage, QStringLiteral( "Invalid response inline action type." ) );
        }
    }

    normalizeResponseAction( &response.response );

    QString validationError;
    if ( !validateResponseDefinition( response, &validationError ) ) {
        setError( errorMessage, validationError );
    }
    // Last, so the field that is wrong is what the caller reports.
    if ( !stepProblems.isEmpty() ) {
        setError( errorMessage, stepProblems.join( QLatin1Char( ' ' ) ) );
    }

    return response;
}
