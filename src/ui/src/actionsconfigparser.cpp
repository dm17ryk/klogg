#include "actionsconfigparser.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <utility>

#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSet>

#include "log.h"
#include "processstepsafety.h"

namespace {
QByteArray stripLineComments( const QByteArray& input )
{
    QByteArray output;
    output.reserve( input.size() );
    bool inString = false;
    bool escape = false;
    for ( int i = 0; i < input.size(); ++i ) {
        const char c = input.at( i );
        if ( inString ) {
            output.append( c );
            if ( escape ) {
                escape = false;
                continue;
            }
            if ( c == '\\' ) {
                escape = true;
            }
            else if ( c == '"' ) {
                inString = false;
            }
            continue;
        }

        if ( c == '"' ) {
            inString = true;
            output.append( c );
            continue;
        }

        if ( c == '/' && i + 1 < input.size() && input.at( i + 1 ) == '/' ) {
            while ( i < input.size() && input.at( i ) != '\n' ) {
                ++i;
            }
            if ( i < input.size() && input.at( i ) == '\n' ) {
                output.append( '\n' );
            }
            continue;
        }

        output.append( c );
    }
    return output;
}

QStringList unknownKeys( const QJsonObject& object, const QSet<QString>& knownKeys )
{
    QStringList unknown;
    for ( const auto& key : object.keys() ) {
        if ( !knownKeys.contains( key ) ) {
            unknown.push_back( key );
        }
    }
    return unknown;
}

bool parseSequence( const QJsonObject& object,
                    ActionSequence* out,
                    QStringList* errors,
                    QStringList* warnings,
                    const QString& context )
{
    if ( !out ) {
        return false;
    }

    const QSet<QString> knownKeys = { "type", "value" };
    const auto extraKeys = unknownKeys( object, knownKeys );
    for ( const auto& key : extraKeys ) {
        if ( warnings ) {
            warnings->push_back( QString( "Unknown sequence property '%1' at %2." )
                                     .arg( key, context ) );
        }
    }

    const auto typeValue = object.value( "type" );
    bool typeOk = true;
    if ( typeValue.isString() ) {
        out->type = actionSequenceTypeFromString( typeValue.toString(), &typeOk );
    }
    else {
        typeOk = false;
    }
    if ( !typeOk && warnings ) {
        warnings->push_back( QString( "Unknown sequence type at %1." ).arg( context ) );
    }

    const auto valueValue = object.value( "value" );
    if ( !valueValue.isString() || valueValue.toString().trimmed().isEmpty() ) {
        if ( errors ) {
            errors->push_back( QString( "Missing sequence value at %1." ).arg( context ) );
        }
        return false;
    }
    out->value = valueValue.toString();
    return true;
}

bool parseAction( const QJsonObject& object,
                  ActionDefinition* out,
                  QStringList* errors,
                  QStringList* warnings,
                  int index )
{
    if ( !out ) {
        return false;
    }

    const QSet<QString> knownKeys
        = { "id",          "order",    "enabled",    "hidden",     "hiden",   "name",
            "description", "sequence", "expression", "parameters", "checksum" };
    const auto extraKeys = unknownKeys( object, knownKeys );
    for ( const auto& key : extraKeys ) {
        if ( warnings ) {
            warnings->push_back(
                QString( "Unknown action property '%1' at index %2." ).arg( key ).arg( index ) );
        }
    }

    const auto nameValue = object.value( "name" );
    if ( !nameValue.isString() || nameValue.toString().trimmed().isEmpty() ) {
        if ( errors ) {
            errors->push_back( QString( "Missing action name at index %1." ).arg( index ) );
        }
        return false;
    }
    out->name = nameValue.toString();

    if ( object.contains( "id" ) ) {
        const auto idValue = object.value( "id" );
        if ( idValue.isDouble() ) {
            out->id = idValue.toInt();
        }
        else if ( warnings ) {
            warnings->push_back(
                QString( "Invalid action id for '%1'." ).arg( out->name ) );
        }
    }
    if ( object.contains( "order" ) ) {
        out->order = object.value( "order" ).toInt( index );
    }

    if ( object.contains( "enabled" ) ) {
        out->enabled = object.value( "enabled" ).toBool( true );
    }
    if ( object.contains( "hidden" ) ) {
        const auto hiddenValue = object.value( "hidden" );
        if ( hiddenValue.isBool() ) {
            out->hidden = hiddenValue.toBool();
        }
        else if ( warnings ) {
            warnings->push_back(
                QString( "Invalid action hidden flag for '%1'." ).arg( out->name ) );
        }
    }

    if ( object.contains( "description" ) ) {
        out->description = object.value( "description" ).toString();
    }
    if ( object.contains( "expression" ) ) {
        out->expression = object.value( "expression" ).toString();
    }

    const auto sequenceValue = object.value( "sequence" );
    if ( !sequenceValue.isObject() ) {
        if ( out->expression.trimmed().isEmpty() && errors ) {
            errors->push_back( QString( "Missing sequence for action '%1'." ).arg( out->name ) );
        }
        if ( out->expression.trimmed().isEmpty() ) {
            return false;
        }
        LOG_DEBUG << "Expression-only action '" << out->name.toStdString()
                  << "' has no legacy sequence";
    }
    else if ( !parseSequence( sequenceValue.toObject(), &out->sequence, errors, warnings,
                              QString( "action '%1' sequence" ).arg( out->name ) ) ) {
        return false;
    }

    const auto parametersValue = object.value( "parameters" );
    if ( parametersValue.isObject() ) {
        const auto paramsObj = parametersValue.toObject();
        const QSet<QString> parameterKeys
            = { "repeat", "delay", "repeat_count", "repeat_interval", "variable_names", "fields" };
        for ( const auto& key : unknownKeys( paramsObj, parameterKeys ) ) {
            if ( warnings ) {
                warnings->push_back( QString( "Unknown parameter property '%1' for action '%2'." )
                                         .arg( key, out->name ) );
            }
        }
        if ( paramsObj.contains( "repeat" ) ) {
            out->parameters.repeat = paramsObj.value( "repeat" ).toBool( false );
        }
        if ( paramsObj.contains( "delay" ) ) {
            out->parameters.delay = paramsObj.value( "delay" ).toInt();
        }
        if ( paramsObj.contains( "repeat_count" ) ) {
            out->parameters.repeatCount = paramsObj.value( "repeat_count" ).toInt( 1 );
        }
        if ( paramsObj.contains( "repeat_interval" ) ) {
            out->parameters.repeatInterval = paramsObj.value( "repeat_interval" ).toInt();
        }
        if ( paramsObj.contains( "variable_names" ) && paramsObj.value( "variable_names" ).isArray() ) {
            const auto variableArray = paramsObj.value( "variable_names" ).toArray();
            for ( const auto& item : variableArray ) {
                const auto value = item.toString().trimmed();
                if ( !value.isEmpty() ) {
                    out->parameters.variableNames.push_back( value );
                }
            }
        }
        if ( paramsObj.contains( "fields" ) ) {
            const auto fieldsValue = paramsObj.value( "fields" );
            if ( !fieldsValue.isArray() ) {
                if ( errors ) {
                    errors->push_back( QString( "Action '%1' parameter fields must be an array." )
                                           .arg( out->name ) );
                }
                return false;
            }
            const auto fieldsArray = fieldsValue.toArray();
            for ( qsizetype fieldIndex = 0; fieldIndex < fieldsArray.size(); ++fieldIndex ) {
                if ( !fieldsArray.at( fieldIndex ).isObject() ) {
                    if ( errors ) {
                        errors->push_back(
                            QString( "Action '%1' parameter field %2 must be an object." )
                                .arg( out->name )
                                .arg( fieldIndex ) );
                    }
                    return false;
                }
                const auto fieldObject = fieldsArray.at( fieldIndex ).toObject();
                const QSet<QString> fieldKeys = { "name",         "label",
                                                  "description",  "type",
                                                  "presentation", "multi_value_mode",
                                                  "required",     "sensitive",
                                                  "remember",     "default",
                                                  "minimum",      "maximum",
                                                  "step",         "validation_pattern",
                                                  "format",       "separator",
                                                  "expression",   "choices" };
                for ( const auto& key : unknownKeys( fieldObject, fieldKeys ) ) {
                    if ( warnings ) {
                        warnings->push_back(
                            QString( "Unknown property '%1' for action '%2' parameter field %3." )
                                .arg( key, out->name )
                                .arg( fieldIndex ) );
                    }
                }
                ActionParameterDefinition field;
                field.name = fieldObject.value( "name" ).toString().trimmed();
                if ( field.name.isEmpty() ) {
                    if ( errors ) {
                        errors->push_back( QString( "Action '%1' parameter field %2 has no name." )
                                               .arg( out->name )
                                               .arg( fieldIndex ) );
                    }
                    return false;
                }
                field.label = fieldObject.value( "label" ).toString( field.name );
                field.description = fieldObject.value( "description" ).toString();
                bool typeOk = false;
                field.type = actionParameterTypeFromString(
                    fieldObject.value( "type" ).toString( QStringLiteral( "text" ) ), &typeOk );
                bool presentationOk = false;
                field.presentation = actionParameterPresentationFromString(
                    fieldObject.value( "presentation" ).toString( QStringLiteral( "auto" ) ),
                    &presentationOk );
                bool multiModeOk = false;
                field.multiValueMode = actionMultiValueModeFromString(
                    fieldObject.value( "multi_value_mode" )
                        .toString( QStringLiteral( "comma_separated" ) ),
                    &multiModeOk );
                if ( !typeOk || !presentationOk || !multiModeOk ) {
                    if ( errors ) {
                        errors->push_back(
                            QString(
                                "Action '%1' parameter '%2' has an invalid type or presentation." )
                                .arg( out->name, field.name ) );
                    }
                    return false;
                }
                field.required = fieldObject.value( "required" ).toBool( false );
                field.sensitive = fieldObject.value( "sensitive" ).toBool( false );
                field.remember = fieldObject.value( "remember" ).toBool( true );
                if ( fieldObject.contains( "default" ) ) {
                    field.defaultValue = fieldObject.value( "default" ).toVariant();
                }
                if ( fieldObject.contains( "minimum" ) ) {
                    field.minimum = fieldObject.value( "minimum" ).toVariant();
                }
                if ( fieldObject.contains( "maximum" ) ) {
                    field.maximum = fieldObject.value( "maximum" ).toVariant();
                }
                if ( fieldObject.contains( "step" ) ) {
                    field.step = fieldObject.value( "step" ).toVariant();
                }
                field.validationPattern = fieldObject.value( "validation_pattern" ).toString();
                field.format = fieldObject.value( "format" ).toString();
                field.separator
                    = fieldObject.value( "separator" ).toString( QStringLiteral( "," ) );
                field.expression = fieldObject.value( "expression" ).toString();
                if ( fieldObject.contains( "choices" ) ) {
                    const auto choicesValue = fieldObject.value( "choices" );
                    if ( !choicesValue.isArray() ) {
                        if ( errors ) {
                            errors->push_back(
                                QString( "Action '%1' parameter '%2' choices must be an array." )
                                    .arg( out->name, field.name ) );
                        }
                        return false;
                    }
                    for ( const auto& choiceValue : choicesValue.toArray() ) {
                        if ( !choiceValue.isObject() ) {
                            if ( errors ) {
                                errors->push_back(
                                    QString(
                                        "Action '%1' parameter '%2' contains an invalid choice." )
                                        .arg( out->name, field.name ) );
                            }
                            return false;
                        }
                        const auto choiceObject = choiceValue.toObject();
                        field.choices.push_back( {
                            choiceObject.value( "label" ).toString(),
                            choiceObject.value( "value" ).toVariant(),
                        } );
                    }
                }
                out->parameters.fields.push_back( field );
            }
        }
    }

    const auto checksumValue = object.value( "checksum" );
    if ( checksumValue.isObject() ) {
        const auto checksumObj = checksumValue.toObject();
        out->checksum.enabled = checksumObj.value( "enabled" ).toBool( false );
        out->checksum.algorithm
            = checksumObj.value( "algorithm" ).toString( out->checksum.algorithm );
        out->checksum.placeholder
            = checksumObj.value( "placeholder" ).toString( out->checksum.placeholder );
    }

    return true;
}

} // namespace

// A process step (#259b). Every field but the program has a default; a property this CILogg does
// not know, or one of the wrong type, is a problem (a warning in a file, which a pack takes as an
// error; an error for an interactive input) and keeps its default. Review round 6: the step is
// always kept. One the fields do not carry whole (a property this CILogg does not know or could not
// read) or that the safety rules refuse (no program among them) keeps its object as it was read
// (source), so a save writes it back unchanged. Review round 7: the definition map reader
// (responseDefinitionFromVariantMap) uses this same reader.
void readResponseProcessStep( const QJsonObject& object, ResponseProcessStep* out,
                              QStringList* problems, const QString& context )
{
    bool lossy = false;
    const auto warn = [ problems, &context, &lossy ]( const QString& what ) {
        lossy = true;
        if ( problems ) {
            problems->push_back( QString( "%1 for %2." ).arg( what, context ) );
        }
    };
    const QSet<QString> knownKeys = { "kind",           "delay_ms", "program",
                                      "arguments",      "working_directory",
                                      "wait",           "timeout_ms",
                                      "capture",        "capture_stderr",
                                      "filter",         "stop_on_failure",
                                      "output_tab",     "output_marker" };
    for ( const auto& key : unknownKeys( object, knownKeys ) ) {
        warn( QString( "Unknown process step property '%1'" ).arg( key ) );
    }
    // Review round 8: the delay must be a whole number of milliseconds from 0, as the pack check
    // requires. The caller reads the delay for every step kind, so a file keeps reading a bad one
    // as 0. This is only a problem, not a loss of the step's own fields; an interactive input is
    // refused on it.
    if ( object.contains( "delay_ms" ) ) {
        const auto delay = object.value( "delay_ms" );
        if ( !delay.isDouble() || delay.toDouble() < 0
             || delay.toDouble() != std::floor( delay.toDouble() )
             || delay.toDouble() > std::numeric_limits<int>::max() ) {
            if ( problems ) {
                problems->push_back(
                    QString( "Invalid process step delay_ms (it must be a whole number of "
                             "milliseconds from 0) for %1." )
                        .arg( context ) );
            }
        }
    }
    if ( object.contains( "program" ) ) {
        const auto program = object.value( "program" );
        if ( program.isString() ) {
            out->program = program.toString();
        }
        else {
            warn( QStringLiteral( "Invalid process step program (it must be text)" ) );
        }
    }
    if ( object.contains( "arguments" ) ) {
        const auto arguments = object.value( "arguments" );
        bool allText = arguments.isArray();
        for ( const auto& argument : arguments.toArray() ) {
            allText = allText && argument.isString();
            out->arguments.append( argument.toString() );
        }
        if ( !allText ) {
            out->arguments.clear();
            warn( QStringLiteral( "Process step arguments must be a list of strings" ) );
        }
    }
    const auto text = [ & ]( const char* key, QString* value ) {
        if ( object.contains( key ) ) {
            if ( object.value( key ).isString() ) {
                *value = object.value( key ).toString();
            }
            else {
                warn( QString( "Invalid process step %1 (it must be text)" )
                          .arg( QLatin1String( key ) ) );
            }
        }
    };
    const auto flag = [ & ]( const QJsonObject& from, const char* prefix, const char* key,
                             bool* value ) {
        if ( from.contains( key ) ) {
            if ( from.value( key ).isBool() ) {
                *value = from.value( key ).toBool();
            }
            else {
                warn( QString( "Invalid process step %1%2 (it must be true or false)" )
                          .arg( QLatin1String( prefix ), QLatin1String( key ) ) );
            }
        }
    };
    text( "working_directory", &out->workingDirectory );
    flag( object, "", "wait", &out->wait );
    flag( object, "", "capture", &out->capture );
    flag( object, "", "capture_stderr", &out->captureStderr );
    flag( object, "", "stop_on_failure", &out->stopOnFailure );
    // #259c: where the kept output goes. A tab name CILogg does not take keeps no tab.
    flag( object, "", "output_marker", &out->outputMarker );
    text( "output_tab", &out->outputTab );
    if ( !responseProcessOutputTabRefusal( out->outputTab ).isEmpty() ) {
        out->outputTab.clear();
        warn( QString( "Invalid process step output_tab (a name of at most %1 characters, not only "
                       "spaces, without a control character)" )
                  .arg( cilogg::plugins::processstep::MaxOutputTabNameChars ) );
    }
    if ( object.contains( "timeout_ms" ) ) {
        const auto timeout = object.value( "timeout_ms" );
        if ( timeout.isDouble() && timeout.toDouble() >= 0
             && timeout.toDouble() == std::floor( timeout.toDouble() )
             && timeout.toDouble() <= std::numeric_limits<int>::max() ) {
            out->timeoutMs = timeout.toInt();
        }
        else {
            warn( QStringLiteral( "Invalid process step timeout_ms (it must be a whole number of "
                                  "milliseconds from 0)" ) );
        }
    }
    if ( object.contains( "filter" ) && !object.value( "filter" ).isObject() ) {
        warn( QStringLiteral( "Invalid process step filter (it must be an object)" ) );
    }
    else if ( object.contains( "filter" ) ) {
        const auto filter = object.value( "filter" ).toObject();
        const QSet<QString> filterKeys = { "pattern", "invert", "case_insensitive", "group" };
        for ( const auto& key : unknownKeys( filter, filterKeys ) ) {
            warn( QString( "Unknown process step filter property '%1'" ).arg( key ) );
        }
        if ( filter.contains( "pattern" ) ) {
            if ( filter.value( "pattern" ).isString() ) {
                out->filter.pattern = filter.value( "pattern" ).toString();
            }
            else {
                warn( QStringLiteral( "Invalid process step filter.pattern (it must be text)" ) );
            }
        }
        flag( filter, "filter.", "invert", &out->filter.invert );
        flag( filter, "filter.", "case_insensitive", &out->filter.caseInsensitive );
        // The group by its number or its name.
        if ( filter.contains( "group" ) ) {
            const auto group = filter.value( "group" );
            if ( group.isString() ) {
                out->filter.group = group.toString();
            }
            // A whole number from 0 that fits an int, as the pack check takes it.
            else if ( group.isDouble() && group.toDouble() >= 0
                      && group.toDouble() <= std::numeric_limits<int>::max()
                      && group.toDouble() == std::floor( group.toDouble() ) ) {
                out->filter.group = QString::number( group.toInt() );
            }
            else {
                warn( QStringLiteral( "Invalid process step filter.group (it must be a name or a "
                                      "whole number from 0)" ) );
            }
        }
    }
    // A step that may not run as written keeps its object too; the caller says why.
    if ( lossy || !responseProcessStepRefusal( *out ).isEmpty() ) {
        keepResponseProcessStepSource( out, object.toVariantMap() );
    }
}

namespace {
// A process step in the actions file: kept whatever it holds (review round 6), with a warning for
// each problem. One that may not run as written (no program, a placeholder in its program or
// working directory, a quoted program, a shape Windows rewrites, or cmd.exe / a batch file with a
// placeholder in its arguments) also makes its whole response refuse to run
// (responseProcessRefusal), with a warning: dropping it would let the response's other steps run
// without the step that guarded them.
void parseProcessStep( const QJsonObject& object, ResponseProcessStep* out, QStringList* warnings,
                       const QString& context )
{
    QStringList problems;
    readResponseProcessStep( object, out, &problems, context );
    if ( warnings == nullptr ) {
        return;
    }
    for ( const auto& problem : std::as_const( problems ) ) {
        warnings->push_back( problem + QStringLiteral( " The step is kept as it is." ) );
    }
    if ( const auto refusal = responseProcessStepRefusal( *out ); !refusal.isEmpty() ) {
        warnings->push_back( QString( "%1 The step is kept, and the response runs none of its "
                                      "steps until it is fixed, for %2." )
                                 .arg( refusal, context ) );
    }
}

bool parseResponse( const QJsonObject& object,
                    ResponseDefinition* out,
                    QStringList* errors,
                    QStringList* warnings,
                    int index )
{
    if ( !out ) {
        return false;
    }

    const QSet<QString> knownKeys = { "id",       "order",      "enabled", "hidden",
                                      "hiden",    "name",       "description",
                                      "match",    "response" };
    const auto extraKeys = unknownKeys( object, knownKeys );
    for ( const auto& key : extraKeys ) {
        if ( warnings ) {
            warnings->push_back( QString( "Unknown response property '%1' at index %2." )
                                     .arg( key )
                                     .arg( index ) );
        }
    }

    const auto nameValue = object.value( "name" );
    if ( !nameValue.isString() || nameValue.toString().trimmed().isEmpty() ) {
        if ( errors ) {
            errors->push_back( QString( "Missing response name at index %1." ).arg( index ) );
        }
        return false;
    }
    out->name = nameValue.toString();

    if ( object.contains( "id" ) ) {
        const auto idValue = object.value( "id" );
        if ( idValue.isDouble() ) {
            out->id = idValue.toInt();
        }
        else if ( warnings ) {
            warnings->push_back(
                QString( "Invalid response id for '%1'." ).arg( out->name ) );
        }
    }
    if ( object.contains( "order" ) ) {
        out->order = object.value( "order" ).toInt( index );
    }

    if ( object.contains( "enabled" ) ) {
        out->enabled = object.value( "enabled" ).toBool( true );
    }
    if ( object.contains( "hidden" ) ) {
        const auto hiddenValue = object.value( "hidden" );
        if ( hiddenValue.isBool() ) {
            out->hidden = hiddenValue.toBool();
        }
        else if ( warnings ) {
            warnings->push_back(
                QString( "Invalid response hidden flag for '%1'." ).arg( out->name ) );
        }
    }

    if ( object.contains( "description" ) ) {
        out->description = object.value( "description" ).toString();
    }

    const auto matchValue = object.value( "match" );
    if ( !matchValue.isObject() ) {
        if ( errors ) {
            errors->push_back( QString( "Missing match for response '%1'." ).arg( out->name ) );
        }
        return false;
    }
    const auto matchObj = matchValue.toObject();
    const auto matchTypeValue = matchObj.value( "type" );
    bool matchTypeOk = true;
    if ( matchTypeValue.isString() ) {
        out->match.type = responseMatchTypeFromString( matchTypeValue.toString(), &matchTypeOk );
    }
    else {
        matchTypeOk = false;
    }
    if ( !matchTypeOk && warnings ) {
        warnings->push_back(
            QString( "Unknown match type for response '%1'." ).arg( out->name ) );
    }
    const auto matchPatternValue = matchObj.value( "value" );
    if ( !matchPatternValue.isString() || matchPatternValue.toString().trimmed().isEmpty() ) {
        if ( errors ) {
            errors->push_back(
                QString( "Missing match value for response '%1'." ).arg( out->name ) );
        }
        return false;
    }
    out->match.value = matchPatternValue.toString();
    if ( out->match.type == ResponseMatchType::Regex ) {
        out->match.compiled = QRegularExpression( out->match.value );
        if ( !out->match.compiled.isValid() ) {
            if ( errors ) {
                errors->push_back(
                    QString( "Invalid response regex for '%1': %2" )
                        .arg( out->name, out->match.compiled.errorString() ) );
            }
            return false;
        }
    }
    else if ( out->match.type == ResponseMatchType::Wildcard ) {
        out->match.compiled = QRegularExpression(
            QRegularExpression::wildcardToRegularExpression( out->match.value ),
            QRegularExpression::CaseInsensitiveOption );
    }

    const auto responseValue = object.value( "response" );
    if ( !responseValue.isObject() ) {
        if ( errors ) {
            errors->push_back( QString( "Missing response action for '%1'." ).arg( out->name ) );
        }
        return false;
    }
    const auto responseObj = responseValue.toObject();
    const QSet<QString> responseKeys = { "action_id", "action", "comment", "linebreak",
                                         "timestamp", "snapshot", "stop_communication",
                                         "steps", "skip_if_running" };
    const auto responseExtraKeys = unknownKeys( responseObj, responseKeys );
    for ( const auto& key : responseExtraKeys ) {
        if ( warnings ) {
            warnings->push_back( QString( "Unknown response action property '%1' for '%2'." )
                                     .arg( key, out->name ) );
        }
    }

    if ( responseObj.contains( "action_id" ) ) {
        const auto actionIdValue = responseObj.value( "action_id" );
        if ( actionIdValue.isDouble() ) {
            out->response.hasActionId = true;
            out->response.actionId = actionIdValue.toInt();
        }
        else if ( warnings ) {
            warnings->push_back(
                QString( "Invalid action_id for response '%1'." ).arg( out->name ) );
        }
    }

    if ( responseObj.contains( "steps" ) ) {
        const auto stepsValue = responseObj.value( "steps" );
        if ( !stepsValue.isArray() ) {
            if ( warnings ) {
                warnings->push_back(
                    QString( "Invalid steps array for response '%1'." ).arg( out->name ) );
            }
        }
        else {
            const auto stepsArray = stepsValue.toArray();
            for ( qsizetype stepIndex = 0; stepIndex < stepsArray.size(); ++stepIndex ) {
                const auto stepValue = stepsArray.at( stepIndex );
                if ( !stepValue.isObject() ) {
                    if ( warnings ) {
                        warnings->push_back(
                            QString( "Invalid response step %1 for '%2'." )
                                .arg( stepIndex )
                                .arg( out->name ) );
                    }
                    continue;
                }

                const auto stepObj = stepValue.toObject();
                ResponseActionStep step;
                step.delayMs = stepObj.value( "delay_ms" ).toInt( 0 );
                // A step without a kind runs a saved action, as before step kinds (#259).
                if ( stepObj.contains( "kind" ) ) {
                    bool kindOk = false;
                    if ( stepObj.value( "kind" ).isString() ) {
                        step.kind
                            = responseStepKindFromString( stepObj.value( "kind" ).toString(), &kindOk );
                    }
                    if ( !kindOk ) {
                        // #322: kept as written, not dropped: dropping it would let the other
                        // steps run without the one that may guard them, and the next save would
                        // remove it for good. Its response runs none of its steps
                        // (responseProcessRefusal) until it is fixed.
                        step.kind = ResponseStepKind::Unknown;
                        step.unknownSource = stepObj.toVariantMap();
                        if ( warnings ) {
                            warnings->push_back(
                                QString( "Unknown kind '%1' in response step %2 for '%3'. The step "
                                         "is kept, and the response runs none of its steps until "
                                         "it is fixed." )
                                    .arg( step.unknownKindText() )
                                    .arg( stepIndex )
                                    .arg( out->name ) );
                        }
                        out->response.steps.push_back( step );
                        continue;
                    }
                }
                if ( step.isInline() ) {
                    const auto actionValue = stepObj.value( "action" );
                    ActionSequence actionSequence;
                    if ( !actionValue.isObject() ) {
                        if ( warnings ) {
                            warnings->push_back(
                                QString( "Invalid action in inline response step %1 for '%2'." )
                                    .arg( stepIndex )
                                    .arg( out->name ) );
                        }
                        continue;
                    }
                    if ( !parseSequence( actionValue.toObject(), &actionSequence, errors, warnings,
                                         QString( "response '%1' step %2 action" )
                                             .arg( out->name )
                                             .arg( stepIndex ) ) ) {
                        continue;
                    }
                    step.inlineAction = std::move( actionSequence );
                    out->response.steps.push_back( step );
                    continue;
                }
                if ( step.isProcess() ) {
                    parseProcessStep( stepObj, &step.process, warnings,
                                      QString( "response '%1' step %2" )
                                          .arg( out->name )
                                          .arg( stepIndex ) );
                    out->response.steps.push_back( step );
                    continue;
                }
                if ( stepObj.value( "action_id" ).isDouble() ) {
                    step.actionId = stepObj.value( "action_id" ).toInt();
                }
                else if ( warnings ) {
                    warnings->push_back(
                        QString( "Invalid action_id in response step %1 for '%2'." )
                            .arg( stepIndex )
                            .arg( out->name ) );
                    continue;
                }
                step.packAction = stepObj.value( "pack_action" ).toString();
                if ( stepObj.value( "parameters" ).isObject() ) {
                    step.parameters = stepObj.value( "parameters" ).toObject().toVariantMap();
                    for ( auto parameter = step.parameters.constBegin();
                          parameter != step.parameters.constEnd(); ++parameter ) {
                        QString bindingError;
                        responseParameterBindingFromVariant( parameter.value(), &bindingError );
                        if ( !bindingError.isEmpty() && warnings ) {
                            warnings->push_back(
                                QString( "Invalid response parameter binding '%1' in step %2 for '%3': %4" )
                                    .arg( parameter.key() )
                                    .arg( stepIndex )
                                    .arg( out->name )
                                    .arg( bindingError ) );
                        }
                    }
                }
                else if ( stepObj.contains( "parameters" ) && warnings ) {
                    warnings->push_back(
                        QString( "Invalid parameters object in response step %1 for '%2'." )
                            .arg( stepIndex )
                            .arg( out->name ) );
                }
                out->response.steps.push_back( step );
            }
        }
    }

    if ( responseObj.contains( "action" ) ) {
        const auto actionValue = responseObj.value( "action" );
        if ( actionValue.isObject() ) {
            ActionSequence actionSequence;
            if ( parseSequence( actionValue.toObject(), &actionSequence, errors, warnings,
                                QString( "response '%1' action" ).arg( out->name ) ) ) {
                out->response.inlineAction = std::move( actionSequence );
                out->response.hasInlineAction = true;
            }
        }
        else if ( warnings ) {
            warnings->push_back(
                QString( "Invalid response action for '%1'." ).arg( out->name ) );
        }
    }

    if ( responseObj.contains( "comment" ) ) {
        out->response.comment = responseObj.value( "comment" ).toString();
    }
    if ( responseObj.contains( "linebreak" ) ) {
        out->response.linebreak = responseObj.value( "linebreak" ).toBool( false );
    }
    if ( responseObj.contains( "timestamp" ) ) {
        out->response.timestamp = responseObj.value( "timestamp" ).toBool( false );
    }
    if ( responseObj.contains( "snapshot" ) ) {
        out->response.snapshot = responseObj.value( "snapshot" ).toBool( false );
    }
    if ( responseObj.contains( "stop_communication" ) ) {
        out->response.stopCommunication
            = responseObj.value( "stop_communication" ).toBool( false );
    }
    if ( responseObj.contains( "skip_if_running" ) ) {
        if ( responseObj.value( "skip_if_running" ).isBool() ) {
            out->response.skipIfRunning = responseObj.value( "skip_if_running" ).toBool();
        }
        else if ( warnings ) {
            warnings->push_back(
                QString( "Invalid skip_if_running for response '%1'." ).arg( out->name ) );
        }
    }

    // normalizeResponseDefinitions (at the end of parseJson) turns a legacy "action_id" without
    // action steps into a step, and the legacy inline "action" into the first step (#259).
    return true;
}
} // namespace

ActionsParseResult ActionsConfigParser::parseFile( const QString& path ) const
{
    ActionsParseResult result;
    QFile file( path );
    if ( !file.open( QIODevice::ReadOnly ) ) {
        result.errors.push_back( QString( "Failed to open %1." ).arg( path ) );
        return result;
    }
    return parseJson( file.readAll() );
}

ActionsParseResult ActionsConfigParser::parseJson( const QByteArray& jsonBytes ) const
{
    ActionsParseResult result;
    QJsonParseError parseError;
    const auto document = QJsonDocument::fromJson( stripLineComments( jsonBytes ), &parseError );
    if ( parseError.error != QJsonParseError::NoError ) {
        result.errors.push_back(
            QString( "Invalid JSON: %1 at offset %2." )
                .arg( parseError.errorString() )
                .arg( parseError.offset ) );
        return result;
    }

    if ( !document.isObject() ) {
        result.errors.push_back( "Unsupported JSON root format." );
        return result;
    }

    const auto root = document.object();
    const auto versionValue = root.value( "version" );
    // A file that says it is of an older version may not use step kinds: version 5 is what tells
    // an older CILogg it cannot read the file, instead of it skipping the inline steps (Codex
    // review of #277). A file without a version (and Commander's definitions) is read as current.
    bool olderVersion = false;
    if ( versionValue.isDouble() ) {
        const auto versionNumber = versionValue.toDouble();
        if ( !std::isfinite( versionNumber ) || versionNumber != std::floor( versionNumber ) ) {
            result.errors.push_back( "Actions configuration version must be an integer." );
            return result;
        }
        const auto version = static_cast<int>( versionNumber );
        // Version 5 adds response step kinds (#259); a file without them is written as 4.
        if ( version != 1 && version != 3 && version != 4 && version != 5 ) {
            result.errors.push_back( QString( "Unsupported actions configuration version %1; "
                                              "supported versions are 1, 3, 4, and 5." )
                                         .arg( version ) );
            return result;
        }
        olderVersion = version < 5;
    }
    else if ( !versionValue.isUndefined() ) {
        result.errors.push_back( "Actions configuration version must be an integer." );
        return result;
    }
    const auto actionsValue = root.value( "actions" );
    if ( !actionsValue.isArray() ) {
        result.errors.push_back( "Missing 'actions' array in JSON." );
        return result;
    }
    const auto responsesValue = root.value( "responses" );
    if ( !responsesValue.isArray() ) {
        result.errors.push_back( "Missing 'responses' array in JSON." );
        return result;
    }

    const auto actionArray = actionsValue.toArray();
    result.actions.reserve( actionArray.size() );
    int actionIndex = 0;
    for ( const auto& item : actionArray ) {
        if ( !item.isObject() ) {
            result.errors.push_back(
                QString( "Action entry %1 is not an object." ).arg( actionIndex ) );
            ++actionIndex;
            continue;
        }
        ActionDefinition action;
        if ( parseAction( item.toObject(), &action, &result.errors, &result.warnings,
                          actionIndex ) ) {
            result.actions.push_back( std::move( action ) );
        }
        ++actionIndex;
    }

    const auto responseArray = responsesValue.toArray();
    // Process steps and "skip_if_running" (#259b) need version 5 too, as the pack check says.
    if ( olderVersion ) {
        for ( int index = 0; index < responseArray.size(); ++index ) {
            const auto run = responseArray.at( index ).toObject().value( "response" ).toObject();
            const auto steps = run.value( "steps" ).toArray();
            const bool needsVersion5
                = run.contains( "skip_if_running" )
                  || std::any_of( steps.begin(), steps.end(), []( const QJsonValue& step ) {
                         const auto kind
                             = step.toObject().value( "kind" ).toString().trimmed().toLower();
                         return kind == QLatin1String( "inline" )
                                || kind == QLatin1String( "process" );
                     } );
            if ( needsVersion5 ) {
                result.errors.push_back(
                    QString( "Response entry %1 has an inline or process step or "
                             "skip_if_running, which needs actions configuration version 5." )
                        .arg( index ) );
                return result;
            }
        }
    }
    result.responses.reserve( responseArray.size() );
    int responseIndex = 0;
    for ( const auto& item : responseArray ) {
        if ( !item.isObject() ) {
            result.errors.push_back(
                QString( "Response entry %1 is not an object." ).arg( responseIndex ) );
            ++responseIndex;
            continue;
        }
        ResponseDefinition response;
        if ( parseResponse( item.toObject(), &response, &result.errors, &result.warnings,
                            responseIndex ) ) {
            result.responses.push_back( std::move( response ) );
        }
        ++responseIndex;
    }

    normalizeActionDefinitions( &result.actions );
    normalizeResponseDefinitions( &result.responses );

    return result;
}
