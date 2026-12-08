#include "actionruntime.h"

#include <functional>
#include <memory>

#include <QDateTime>
#include <QDir>
#include <QFileInfo>
#include <QPointer>
#include <QProcess>
#include <QRegularExpression>
#include <QSet>
#include <QTimer>

#include <algorithm>

#include "actionexpression.h"
#include "actionsmanager.h"
#include "diagnostics.h"
#include "log.h"
#include "previewdecodeutils.h"
#include "processstepsafety.h"
#include "responseslog.h"
#include "streamsession.h"

namespace {
int effectiveRepeatCount( const ActionDefinition& action )
{
    return qMax( action.parameters.repeat ? 2 : 1, action.parameters.repeatCount );
}
} // namespace

int initialSendDelayMs( const ActionDefinition& action, ActionSendOrigin origin )
{
    return origin == ActionSendOrigin::Automatic ? qMax( 0, action.parameters.delay ) : 0;
}

namespace {

void setError( QString* errorMessage, const QString& message )
{
    if ( errorMessage != nullptr ) {
        *errorMessage = message;
    }
}

// The activity journal of diagnostic reports (task R06) records each send as it happens, or why
// it did not happen, never the bytes: payloads may hold credentials. Repeats fold into one entry.
void journalActionSend( const QString& sessionName, int actionId, const QString& actionName,
                        bool automatic, qsizetype byteCount, const QString& outcome,
                        const QStringList& parameterNames )
{
    cilogg::diagnostics::ActivityJournal::record(
        QStringLiteral( "action" ),
        QStringLiteral( "%1 action %2 \"%3\" %4 %5 (%6 bytes)" )
            .arg( automatic ? QStringLiteral( "Automatic" ) : QStringLiteral( "Manual" ),
                  QString::number( actionId ), actionName,
                  outcome == QLatin1String( "sent" ) ? QStringLiteral( "sent to" )
                  : outcome == QLatin1String( "rejected" )
                      ? QStringLiteral( "rejected by the serial writer on" )
                      : QStringLiteral( "cancelled (its session changed) on" ),
                  sessionName, QString::number( byteCount ) ),
        { { QStringLiteral( "actionId" ), actionId },
          { QStringLiteral( "automatic" ), automatic },
          { QStringLiteral( "outcome" ), outcome },
          { QStringLiteral( "parameterNames" ), parameterNames } } );
}

QVariantMap capturesToParameters( const QMap<QString, QString>& captures )
{
    QVariantMap parameters;
    for ( auto iterator = captures.constBegin(); iterator != captures.constEnd(); ++iterator ) {
        parameters.insert( iterator.key(), iterator.value() );
    }
    return parameters;
}

QVariant resolveCaptureReferences( const QVariant& value, const QMap<QString, QString>& captures,
                                   QStringList* missing )
{
    if ( value.metaType().id() == QMetaType::QString ) {
        return resolveTemplateString( value.toString(), captures, missing );
    }
    if ( value.metaType().id() == QMetaType::QVariantList ) {
        QVariantList resolved;
        for ( const auto& item : value.toList() ) {
            resolved.push_back( resolveCaptureReferences( item, captures, missing ) );
        }
        return resolved;
    }
    if ( value.metaType().id() == QMetaType::QVariantMap ) {
        QVariantMap resolved;
        const auto source = value.toMap();
        for ( auto iterator = source.constBegin(); iterator != source.constEnd(); ++iterator ) {
            resolved.insert( iterator.key(),
                             resolveCaptureReferences( iterator.value(), captures, missing ) );
        }
        return resolved;
    }
    return value;
}

QString expressionWithCaptureTemplates( const QString& expression,
                                        const QMap<QString, QString>& captures,
                                        QStringList* missing )
{
    static const QRegularExpression reference( QStringLiteral( R"(\$\{([^}]+)\})" ) );
    QString result;
    qsizetype cursor = 0;
    auto match = reference.match( expression );
    while ( match.hasMatch() ) {
        result += expression.mid( cursor, match.capturedStart() - cursor );
        const auto key = match.captured( 1 );
        const auto capture = captures.constFind( key );
        if ( capture == captures.constEnd() ) {
            if ( missing ) {
                missing->push_back( key );
            }
            result += QStringLiteral( "null" );
        }
        else {
            auto literal = capture.value();
            literal.replace( QLatin1Char( '\\' ), QStringLiteral( "\\\\" ) );
            literal.replace( QLatin1Char( '"' ), QStringLiteral( "\\\"" ) );
            result += QStringLiteral( "\"%1\"" ).arg( literal );
        }
        cursor = match.capturedEnd();
        match = reference.match( expression, cursor );
    }
    result += expression.mid( cursor );
    return result;
}

// Whether a binding's value (a string, or a list or map of them) matches `pattern` anywhere.
bool bindingTextMatches( const QVariant& value, const QRegularExpression& pattern )
{
    if ( value.metaType().id() == QMetaType::QString ) {
        return pattern.match( value.toString() ).hasMatch();
    }
    if ( value.metaType().id() == QMetaType::QVariantList ) {
        const auto items = value.toList();
        return std::any_of( items.cbegin(), items.cend(), [ &pattern ]( const QVariant& item ) {
            return bindingTextMatches( item, pattern );
        } );
    }
    if ( value.metaType().id() == QMetaType::QVariantMap ) {
        const auto items = value.toMap();
        return std::any_of( items.cbegin(), items.cend(), [ &pattern ]( const QVariant& item ) {
            return bindingTextMatches( item, pattern );
        } );
    }
    return false;
}

// #259c: the placeholders a waiting process step gives only once it ran: ${output} and
// ${exit_code}, less each one a named capture of the match (`captures`) supplies. A capture keeps
// its own value over the step's (withOutputValues), so a binding that uses it is known, and
// evaluated, when the response fires (#259c review round 3).
QStringList lateProcessOutputNames( const QMap<QString, QString>& captures )
{
    QStringList names;
    for ( const auto& name : { QStringLiteral( "output" ), QStringLiteral( "exit_code" ) } ) {
        if ( !captures.contains( name ) ) {
            names.append( name );
        }
    }
    return names;
}

// #259c review round 2: whether a binding uses one of the placeholders `names` (${name}), the
// values a waiting process step gives only once it ran.
bool bindingUsesProcessOutput( const QVariant& value, const QStringList& names )
{
    return std::any_of( names.cbegin(), names.cend(), [ &value ]( const QString& name ) {
        const QRegularExpression reference(
            QStringLiteral( "\\$\\{%1\\}" ).arg( QRegularExpression::escape( name ) ) );
        return bindingTextMatches( value, reference );
    } );
}

// Whether an expression binding names one of the parameters `names` (as a whole word), whose
// value it then reads.
bool bindingNamesAny( const QVariant& value, const QStringList& names )
{
    return std::any_of( names.cbegin(), names.cend(), [ &value ]( const QString& name ) {
        const QRegularExpression word( QStringLiteral( "(?<![A-Za-z0-9_])%1(?![A-Za-z0-9_])" )
                                           .arg( QRegularExpression::escape( name ) ) );
        return bindingTextMatches( value, word );
    } );
}

// A saved action step's parameters, into `out`. Without bindings of its own it takes the match's
// `captures` (all of them for an action without typed fields, else those named as its fields);
// its bindings resolve their references (${name}) against `bindingValues`: the captures, and
// after a waiting process step ${output} and ${exit_code} too (#259c), which are no capture of
// the match and so never become parameters on their own. Without `evaluateExpressions` (a step
// resolved again when it runs, #259c review) an expression binding that uses ${output} or
// ${exit_code} (when no named capture of the match supplies it: then its value is known now), or a
// parameter that does, is only checked for references without a value, and is
// evaluated when the step runs, with the real values; every other expression is evaluated now, so
// a response whose expression cannot evaluate is refused before anything runs (#259c review
// round 2).
bool responseStepParameters( const ResponseActionStep& step, const ActionDefinition& action,
                             const QMap<QString, QString>& captures,
                             const QMap<QString, QString>& bindingValues, QVariantMap* out,
                             QString* errorMessage, bool evaluateExpressions = true )
{
    QVariantMap parameters;
    if ( step.parameters.isEmpty() ) {
        if ( action.parameters.fields.isEmpty() ) {
            parameters = capturesToParameters( captures );
            LOG_DEBUG << "Response step action_id=" << action.id
                      << " uses legacy implicit capture bindings, capture_count="
                      << captures.size();
        }
        else {
            for ( const auto& field : action.parameters.fields ) {
                const auto capture = captures.constFind( field.name );
                if ( capture != captures.constEnd() ) {
                    parameters.insert( field.name, capture.value() );
                }
            }
            LOG_DEBUG << "Response step action_id=" << action.id
                      << " matched named captures to declared typed fields, parameter_count="
                      << parameters.size();
        }
    }
    else {
        LOG_DEBUG << "Response step action_id=" << action.id
                  << " uses explicit parameter bindings, binding_count=" << step.parameters.size();
    }
    QStringList missing;
    auto expressionVariables = capturesToParameters( captures );
    QSet<QString> processed;
    // The parameters whose value is known only once the waiting process step ran.
    QStringList lateNames;
    // ${output} and ${exit_code}, less those a named capture of the match supplies.
    const auto outputNames = lateProcessOutputNames( captures );
    const auto resolveBinding = [ & ]( const QString& name, const QVariant& rawValue ) -> bool {
        QString bindingError;
        const auto binding = responseParameterBindingFromVariant( rawValue, &bindingError );
        if ( !bindingError.isEmpty() ) {
            setError( errorMessage,
                      QObject::tr( "Response action parameter '%1' has an invalid binding: %2" )
                          .arg( name, bindingError ) );
            return false;
        }
        const bool isExpression = binding.source == ResponseParameterBindingSource::Expression;
        // A capture binding may name its capture without "${...}".
        const auto captureName = binding.source == ResponseParameterBindingSource::Capture
                                     ? binding.value.toString().trimmed()
                                     : QString{};
        // A literal binding is taken as written, never resolved.
        const bool usesOutput
            = binding.source != ResponseParameterBindingSource::Literal
              && ( bindingUsesProcessOutput( binding.value, outputNames )
                   || ( !captureName.isEmpty() && outputNames.contains( captureName ) ) );
        const bool late
            = !evaluateExpressions
              && ( usesOutput || ( isExpression && bindingNamesAny( binding.value, lateNames ) ) );

        QVariant resolved;
        switch ( binding.source ) {
        case ResponseParameterBindingSource::Literal:
            LOG_DEBUG << "Response step action_id=" << action.id << " parameter "
                      << name.toStdString() << " uses literal binding";
            resolved = binding.value;
            break;
        case ResponseParameterBindingSource::Capture: {
            auto reference = binding.value.toString().trimmed();
            if ( !reference.startsWith( QLatin1String( "${" ) ) ) {
                reference = QStringLiteral( "${%1}" ).arg( reference );
            }
            LOG_DEBUG << "Response step action_id=" << action.id << " parameter "
                      << name.toStdString() << " resolves capture " << reference.toStdString();
            resolved = resolveCaptureReferences( reference, bindingValues, &missing );
            break;
        }
        case ResponseParameterBindingSource::Expression: {
            LOG_DEBUG << "Response step action_id=" << action.id << " evaluates expression for "
                      << name.toStdString();
            const auto missingBefore = missing.size();
            const auto expression = expressionWithCaptureTemplates( binding.value.toString(),
                                                                    bindingValues, &missing );
            if ( missing.size() > missingBefore ) {
                // A reference without a value: the step is refused below, naming it.
                break;
            }
            if ( late ) {
                LOG_DEBUG << "Response step action_id=" << action.id << " evaluates "
                          << name.toStdString() << " when the step runs";
                break; // `resolved` stays empty until then
            }
            const auto evaluated = evaluateActionExpression( expression, expressionVariables );
            if ( !evaluated.ok ) {
                setError( errorMessage,
                          QObject::tr( "Response action parameter '%1' expression failed: %2" )
                              .arg( name, evaluated.error ) );
                LOG_WARNING << "Response step action_id=" << action.id << " expression failed for "
                            << name.toStdString();
                return false;
            }
            resolved = evaluated.value;
            break;
        }
        case ResponseParameterBindingSource::Legacy:
        default:
            LOG_DEBUG << "Response step action_id=" << action.id << " parameter "
                      << name.toStdString() << " uses legacy binding";
            resolved = resolveCaptureReferences( binding.value, bindingValues, &missing );
            break;
        }
        if ( late ) {
            lateNames.append( name );
        }
        parameters.insert( name, resolved );
        expressionVariables.insert( name, resolved );
        processed.insert( name );
        return true;
    };

    // Process declared fields first, giving expressions a deterministic order and allowing
    // later fields to reference already-resolved values.
    for ( const auto& field : action.parameters.fields ) {
        if ( step.parameters.contains( field.name )
             && !resolveBinding( field.name, step.parameters.value( field.name ) ) ) {
            return false;
        }
    }
    for ( auto iterator = step.parameters.constBegin(); iterator != step.parameters.constEnd();
          ++iterator ) {
        if ( !processed.contains( iterator.key() )
             && !resolveBinding( iterator.key(), iterator.value() ) ) {
            return false;
        }
    }
    if ( !missing.isEmpty() ) {
        missing.removeDuplicates();
        setError( errorMessage, QObject::tr( "Response action step is missing capture(s): %1." )
                                    .arg( missing.join( QStringLiteral( ", " ) ) ) );
        return false;
    }
    *out = parameters;
    return true;
}

bool actionPayloadIsSensitive( const ActionDefinition& action, const QVariantMap& parameters )
{
    return std::any_of(
        action.parameters.fields.cbegin(), action.parameters.fields.cend(),
        [ &parameters ]( const ActionParameterDefinition& field ) {
            const bool hasDefault = field.defaultValue.isValid() && !field.defaultValue.isNull();
            return field.sensitive && ( parameters.contains( field.name ) || hasDefault );
        } );
}

bool actionContextIsCurrent( const QPointer<StreamSession>& session, quint64 generation,
                             bool automatic )
{
    if ( !session ) {
        LOG_DEBUG << "Scheduled action skipped: target session was destroyed";
        return false;
    }
    if ( !session->isConnectionOpen() ) {
        LOG_DEBUG << "Scheduled action skipped: target connection is closed";
        return false;
    }
    const auto currentGeneration
        = automatic ? session->autoResponsesGeneration() : session->actionsGeneration();
    if ( currentGeneration != generation ) {
        LOG_DEBUG << "Scheduled action skipped: stale generation=" << generation
                  << ", currentGeneration=" << currentGeneration;
        return false;
    }
    if ( automatic
         && ( !session->actionsEnabled() || !session->autoResponsesEnabled()
              || !ActionsManager::instance().autoResponsesEnabled() ) ) {
        LOG_DEBUG << "Automatic action skipped: tabEnabled=" << session->actionsEnabled()
                  << ", autoResponsesEnabled=" << session->autoResponsesEnabled()
                  << ", globalEnabled=" << ActionsManager::instance().autoResponsesEnabled();
        return false;
    }
    return true;
}
} // namespace

ResponseMatchResult matchResponseDefinition( const ResponseDefinition& response,
                                             const QByteArray& lineBytes,
                                             const QString& providedLineText )
{
    ResponseMatchResult result;
    result.lineText
        = providedLineText.isEmpty() ? QString::fromLatin1( lineBytes ) : providedLineText;

    switch ( response.match.type ) {
    case ResponseMatchType::String:
        result.matched = result.lineText.contains( response.match.value, Qt::CaseInsensitive );
        break;
    case ResponseMatchType::HexString: {
        const auto decoded = decodeHexStringToBytes( response.match.value );
        if ( decoded.ok ) {
            result.matched = lineBytes.contains( decoded.bytes );
        }
        break;
    }
    case ResponseMatchType::Regex: {
        const auto regex = response.match.compiled.isValid()
                               ? response.match.compiled
                               : QRegularExpression( response.match.value );
        const auto match = regex.match( result.lineText );
        if ( match.hasMatch() ) {
            result.matched = true;
            const auto names = regex.namedCaptureGroups();
            for ( const auto& name : names ) {
                if ( !name.isEmpty() ) {
                    result.captures.insert( name, match.captured( name ) );
                }
            }
            const auto texts = match.capturedTexts();
            for ( qsizetype i = 0; i < texts.size(); ++i ) {
                result.captures.insert( QString::number( i ), texts.at( i ) );
            }
        }
        break;
    }
    case ResponseMatchType::Wildcard: {
        const auto regex
            = response.match.compiled.isValid()
                  ? response.match.compiled
                  : QRegularExpression(
                        QRegularExpression::wildcardToRegularExpression( response.match.value ),
                        QRegularExpression::CaseInsensitiveOption );
        const auto match = regex.match( result.lineText );
        if ( match.hasMatch() ) {
            result.matched = true;
            const auto texts = match.capturedTexts();
            for ( qsizetype i = 0; i < texts.size(); ++i ) {
                result.captures.insert( QString::number( i ), texts.at( i ) );
            }
        }
        break;
    }
    }

    return result;
}

bool sendActionDefinition( StreamSession* session, const ActionDefinition& requestedAction,
                           ActionSendOrigin origin, const QVariantMap& parameters, int stepIndex,
                           QString* errorMessage )
{
    bool deferred = false;
    return sendActionDefinition( session, requestedAction, origin, parameters, stepIndex,
                                 errorMessage, &deferred, {} );
}

bool sendActionDefinition( StreamSession* session, const ActionDefinition& requestedAction,
                           ActionSendOrigin origin, const QVariantMap& parameters, int stepIndex,
                           QString* errorMessage, bool* lastSendDeferred,
                           std::function<void()> afterLastSend,
                           std::function<bool()> stillWanted )
{
    if ( lastSendDeferred != nullptr ) {
        *lastSendDeferred = false;
    }
    // Observers may edit the repository synchronously while an action is sent.
    const auto action = requestedAction;
    const bool automatic = origin == ActionSendOrigin::Automatic;
    if ( session == nullptr || !session->isConnectionOpen() ) {
        LOG_WARNING << "Action id=" << action.id << " rejected because no COM port is active";
        setError( errorMessage, QObject::tr( "No active COM port." ) );
        return false;
    }

    const QPointer<StreamSession> safeSession = session;
    const auto generation
        = automatic ? session->autoResponsesGeneration() : session->actionsGeneration();
    if ( !actionContextIsCurrent( safeSession, generation, automatic ) ) {
        setError( errorMessage,
                  QObject::tr( "Automatic actions are disabled for this COM session." ) );
        return false;
    }

    QStringList missing;
    const auto encoded = actionDefinitionToBytesWithParameters( action, parameters, &missing );
    if ( !encoded.ok ) {
        LOG_WARNING << "Action id=" << action.id
                    << " encoding failed; parameter_count=" << parameters.size()
                    << ", missing_count=" << missing.size();
        setError( errorMessage, encoded.error.isEmpty() ? QObject::tr( "Failed to encode action." )
                                                        : encoded.error );
        return false;
    }

    const bool sensitive = actionPayloadIsSensitive( action, parameters );
#ifdef KLOGG_SHARED_SERIAL_WRITER
    const cilogg::communication::ActionWriteStamp writeStamp{ automatic,
                                                              session->actionsGeneration(),
                                                              session->autoResponsesGeneration() };
#endif
    const auto observableBytes = sensitive ? QByteArrayLiteral( "<redacted>" ) : encoded.bytes;
    const auto repeatCount = effectiveRepeatCount( action );
    // A manual send (the Send button, a menu, the parameter dialog, Commander) goes out the
    // moment it is asked for (issue #142): the action's initial delay only postpones automatic
    // sends, which responses schedule. Repeats keep their interval either way.
    const auto firstDelay = initialSendDelayMs( action, origin );
    const auto repeatInterval = qMax( 0, action.parameters.repeatInterval );
    const auto sessionName = session->sourceDisplayName();
    const auto parameterNames = QStringList( parameters.keys() );
    // A configuration pack's action (E16c3): its later sends (the initial delay, the repeats) go
    // out only while the packs are as they were, so disabling, updating or removing the pack
    // stops them.
    const bool packAction = action.id >= PackItemIdBase;
    const auto packGeneration = ActionsManager::instance().packGeneration();
    LOG_DEBUG << "Scheduling action id=" << action.id << ", repeats=" << repeatCount
              << ", encoded_bytes=" << encoded.bytes.size() << ", automatic=" << automatic
              << ", generation=" << generation << ( sensitive ? ", sensitive payload" : "" );

    // The timed sends still to run: `afterLastSend` runs once all of them have, whichever timer
    // fires last (local Codex review of #277).
    int timedSends = 0;
    for ( int index = 0; index < repeatCount; ++index ) {
        timedSends += firstDelay + ( index * repeatInterval ) > 0 ? 1 : 0;
    }
    const auto remaining = std::make_shared<int>( timedSends );
    // A timed send the serial writer refused (queue full, resource limit): the caller's sequence
    // does not go on without it, as when an immediate send is refused (local Codex review of
    // #277).
    const auto refused = std::make_shared<bool>( false );
    if ( timedSends > 0 && lastSendDeferred != nullptr ) {
        *lastSendDeferred = true;
    }
    for ( int index = 0; index < repeatCount; ++index ) {
        const auto delayMs = firstDelay + ( index * repeatInterval );
        if ( !actionContextIsCurrent( safeSession, generation, automatic ) ) {
            journalActionSend( sessionName, action.id, action.name, automatic,
                               encoded.bytes.size(), QStringLiteral( "cancelled" ), parameterNames );
            setError( errorMessage, QObject::tr( "Action cancelled after its session changed." ) );
            return false;
        }
        if ( delayMs <= 0 ) {
            // The response's run may be cancelled (packs changed), also by a send observer: it is
            // checked before and after the observers run (local Codex review of #277).
            const auto runCancelled = [ & ]() {
                return ( stillWanted && !stillWanted() )
                       || ( packAction
                            && ActionsManager::instance().packGeneration() != packGeneration );
            };
            if ( runCancelled() ) {
                journalActionSend( sessionName, action.id, action.name, automatic,
                                   encoded.bytes.size(), QStringLiteral( "cancelled" ),
                                   parameterNames );
                setError( errorMessage, QObject::tr( "Action cancelled after the packs changed." ) );
                return false;
            }
            LOG_DEBUG << "Sending action id=" << action.id
                      << " immediately; repeat_index=" << index;
#ifdef KLOGG_SHARED_SERIAL_WRITER
            // Observers hear of the send only once the writer admitted it (UT03a).
            const auto admitted
                = safeSession->submitActionWrite( encoded.bytes, sensitive, writeStamp, false );
            if ( !admitted.value ) {
                journalActionSend( sessionName, action.id, action.name, automatic,
                                   encoded.bytes.size(), QStringLiteral( "rejected" ),
                                   parameterNames );
                setError( errorMessage,
                          QObject::tr( "Serial write rejected: %1" ).arg( admitted.error.code ) );
                return false;
            }
            safeSession->notifyActionSend( action.id, action.name, stepIndex, observableBytes );
            if ( !actionContextIsCurrent( safeSession, generation, automatic ) || runCancelled() ) {
                // The observer cancelled this send after the writer admitted it: withdraw it
                // unless an observer's own send already dispatched it (then it is on its way).
                const bool withdrawn
                    = safeSession
                      && safeSession->cancelActionWrite( admitted.value->receipt.requestId() );
                journalActionSend( sessionName, action.id, action.name, automatic,
                                   encoded.bytes.size(),
                                   withdrawn || !safeSession ? QStringLiteral( "cancelled" )
                                                             : QStringLiteral( "sent" ),
                                   parameterNames );
                setError( errorMessage, QObject::tr( "Action cancelled by its send observer." ) );
                return false;
            }
            // An observer may also have made the writer cancel it (for example by arming input).
            if ( !safeSession->actionWriteLive( admitted.value->receipt.requestId() ) ) {
                journalActionSend( sessionName, action.id, action.name, automatic,
                                   encoded.bytes.size(), QStringLiteral( "cancelled" ),
                                   parameterNames );
                setError( errorMessage, QObject::tr( "Action cancelled by its send observer." ) );
                return false;
            }
            safeSession->dispatchActionWrites();
#else
            safeSession->notifyActionSend( action.id, action.name, stepIndex, observableBytes );
            if ( !actionContextIsCurrent( safeSession, generation, automatic ) || runCancelled() ) {
                journalActionSend( sessionName, action.id, action.name, automatic,
                                   encoded.bytes.size(), QStringLiteral( "cancelled" ),
                                   parameterNames );
                setError( errorMessage, QObject::tr( "Action cancelled by its send observer." ) );
                return false;
            }
            safeSession->sendBytes( encoded.bytes, sensitive );
#endif
            journalActionSend( sessionName, action.id, action.name, automatic, encoded.bytes.size(),
                               QStringLiteral( "sent" ), parameterNames );
            continue;
        }

        // A precise timer: a coarse one (Qt's default from 2 s) may fire early, before an earlier
        // repeat's (local Codex review of #277).
        QTimer::singleShot(
            delayMs, Qt::PreciseTimer, safeSession.data(),
            [ safeSession, actionId = action.id, actionName = action.name, stepIndex,
              bytes = encoded.bytes, observableBytes, sensitive, repeatIndex = index, generation,
              automatic, sessionName, parameterNames, packAction, packGeneration, remaining,
              refused, afterLastSend, stillWanted
#ifdef KLOGG_SHARED_SERIAL_WRITER
              ,
              writeStamp
#endif
        ]() {
                // Whatever this send's outcome, the last of the action's timed sends to run
                // continues the caller's sequence, after this send's own work (not from a
                // destructor: the continuation runs the response's next steps and scripts).
                const auto finish = [ remaining, refused, afterLastSend ]() {
                    if ( --*remaining == 0 && afterLastSend && !*refused ) {
                        afterLastSend();
                    }
                };
                const auto send = [ & ]() {
                    const auto journal = [ & ]( const QString& outcome ) {
                        journalActionSend( sessionName, actionId, actionName, automatic, bytes.size(),
                                           outcome, parameterNames );
                    };
                    const auto cancelled = [ & ]() {
                        return !actionContextIsCurrent( safeSession, generation, automatic )
                               || ( stillWanted && !stillWanted() )
                               || ( packAction
                                    && ActionsManager::instance().packGeneration() != packGeneration );
                    };
                    if ( cancelled() ) {
                        LOG_WARNING << "Skipping delayed action id=" << actionId
                                    << " because its execution context changed";
                        journal( QStringLiteral( "cancelled" ) );
                        return;
                    }
                    LOG_DEBUG << "Sending delayed action id=" << actionId
                              << "; repeat_index=" << repeatIndex;
#ifdef KLOGG_SHARED_SERIAL_WRITER
                    // Observers hear of the send only once the writer admitted it (UT03a).
                    const auto admitted
                        = safeSession->submitActionWrite( bytes, sensitive, writeStamp, false );
                    if ( !admitted.value ) {
                        LOG_WARNING << "Delayed serial Action rejected reason=" << admitted.error.code;
                        *refused = true;
                        journal( QStringLiteral( "rejected" ) );
                        return;
                    }
                    safeSession->notifyActionSend( actionId, actionName, stepIndex, observableBytes );
                    // A send observer may change the packs, cancelling the response's run: the
                    // writer admitted this send already, so it is withdrawn.
                    if ( cancelled() ) {
                        const bool withdrawn
                            = safeSession
                              && safeSession->cancelActionWrite( admitted.value->receipt.requestId() );
                        journal( withdrawn || !safeSession ? QStringLiteral( "cancelled" )
                                                           : QStringLiteral( "sent" ) );
                        return;
                    }
                    // An observer may also have made the writer cancel it (arming input).
                    if ( !safeSession->actionWriteLive( admitted.value->receipt.requestId() ) ) {
                        *refused = true;
                        journal( QStringLiteral( "cancelled" ) );
                        return;
                    }
                    safeSession->dispatchActionWrites();
#else
                    safeSession->notifyActionSend( actionId, actionName, stepIndex, observableBytes );
                    // A send observer may change the packs, cancelling the response's run.
                    if ( cancelled() ) {
                        journal( QStringLiteral( "cancelled" ) );
                        return;
                    }
                    safeSession->sendBytes( bytes, sensitive );
#endif
                    journal( QStringLiteral( "sent" ) );
                };
                send();
                finish();
            } );
    }

    return true;
}

qsizetype responseProcessCommandLineBound( const QString& program, const QStringList& arguments )
{
    qsizetype length = 2 * program.size() + 2;
    for ( const auto& argument : arguments ) {
        length += 1 + 2 * argument.size() + 2;
    }
    return length;
}

QString responseProcessOutputText( const QStringList& keptLines )
{
    const auto text = keptLines.join( QLatin1Char( '\n' ) );
    if ( text.size() <= MaxProcessOutputPlaceholderChars ) {
        return text;
    }
    const auto tail = text.right( MaxProcessOutputPlaceholderChars );
    if ( text.at( text.size() - MaxProcessOutputPlaceholderChars - 1 ) == QLatin1Char( '\n' ) ) {
        return tail; // it starts with a whole line
    }
    // Else a line starts after a line break in the tail.
    const auto lineStart = tail.indexOf( QLatin1Char( '\n' ) );
    return lineStart >= 0 ? tail.mid( lineStart + 1 ) : tail;
}

namespace {
// What a process step (#259b) of a run kept: the output lines its filter kept and how it ended.
// #259c routes them on as they come (the Responses log, a tab, a marker), and gives the steps
// after a waiting one ${output} and ${exit_code}. It keeps the last MaxKeptProcessLines lines and
// counts the ones it dropped before them.
struct ResponseProcessResult {
    int stepIndex = -1;
    QString program;
    // The file the program resolved to and started as (#259b review round 6: the approval covers
    // the command as written, so the step's journal summary says which file ran).
    QString resolvedProgram;
    bool finished = false;
    bool failed = false;
    // The program ran and exited by itself (no failed start, timeout or crash): its exitCode is
    // the one it exited with (#259c: else ${exit_code} is -1).
    bool exited = false;
    int exitCode = -1;
    QStringList keptLines;
    qint64 droppedLines = 0;
};

// One step of a run, resolved before anything runs: a send (a saved or an inline action) or a
// program to start (#259b). A step after a waiting process step is resolved again just before it
// runs, with that step's ${output} and ${exit_code} (#259c).
struct ResponseRunStep {
    int delay = 0;
    bool process = false;
    ActionDefinition action;
    QVariantMap parameters;
    // The step number scripts see (the action's send event).
    int number = -1;
    // The program and working directory as written, the arguments with the match's placeholders
    // resolved.
    ResponseProcessStep spec;
    // Why the step may not run as written (responseProcessStepRefusal), checked again here
    // before it starts: it then fails without starting anything.
    QString refusal;
    // Whether an argument, as written, held a placeholder (#259b review round 5): the file the
    // program resolves to is checked for an interpreter just before it starts.
    bool placeholderArguments = false;
    // #259c: the step as written, and the index of the waiting process step whose ${output} and
    // ${exit_code} it gets (-1: none, when no process step comes before it or the last one before
    // it does not wait; there they are unknown placeholders, as any other).
    ResponseActionStep source;
    int outputStep = -1;
};

// What the steps of a run resolve their placeholders against (#259c keeps them for the steps
// resolved again later): the match's captures, and for process arguments the captures with the
// built-in placeholders (responseProcessPlaceholders).
struct ResponseStepValues {
    QMap<QString, QString> captures;
    QMap<QString, QString> placeholders;
};

// One firing of a response whose steps all resolved (#259): its steps, in order.
struct ResponseRun {
    QPointer<StreamSession> session;
    quint64 generation = 0;
    int responseId = -1;
    QString responseName;
    bool packResponse = false;
    std::function<bool()> packsUnchanged;
    // A pack's response, or one that runs a pack action: the packs must stay as they were.
    bool packWork = false;
    QVector<ResponseRunStep> steps;
    ResponseStepValues values;
    QVector<ResponseProcessResult> processResults;
    std::function<void()> finalize;
    // #259b review round 4: the response as it fired, the fingerprint of the programs its approval
    // covered then, and whether it was one of the listed responses (the user's or a pack's). Each
    // process step checks again, just before its program starts, that the approval still holds:
    // a delete or a revoke during a step's delay starts nothing.
    ResponseDefinition firedResponse;
    QString processFingerprint;
    bool listedResponse = false;

    // The tab's context changed (automatic responses off, a new connection) or, for pack work,
    // the packs did: the run starts no further step.
    bool stale() const
    {
        return !actionContextIsCurrent( session, generation, true )
               || ( packWork && !packsUnchanged() );
    }
};

// The response a process belongs to, for "skip if still running" (#259b).
constexpr char ResponseIdProperty[] = "ciloggResponseId";
// The kept output lines a run holds per process step: the last ones, the earlier ones counted.
constexpr qsizetype MaxKeptProcessLines = 1000;
// An output "line" longer than this without a line break is taken as one line as it is.
constexpr qsizetype MaxProcessLineBytes = 1024 * 1024;
// How many kept lines a process step's program has had so far, on its QProcess (the kept lines
// themselves stay in the run's results).
constexpr char ResponseKeptLineCountProperty[] = "ciloggKeptLineCount";
// #259b review round 2: the activity journal (the crash-diagnostics history) gets one summary
// entry per process step, not one per output line. It carries the last few kept lines, each cut
// to a bounded length. (#259c: every kept line goes to the Responses log, which logs it at debug
// level, cut to ResponsesLog::MaxEntryChars.)
constexpr qsizetype MaxJournaledProcessLines = 5;
constexpr qsizetype MaxJournaledProcessLineChars = 200;
// #259c: a marker (output_marker) holds a waiting step's kept lines when there are at most
// MaxMarkerLines of them in at most MaxMarkerChars characters, else a summary with the last
// MaxMarkerSummaryLines; a step that does not wait marks its first MaxMarkerLines lines as they
// come, then its end. Each marker line is cut to MaxMarkerLineChars.
constexpr qsizetype MaxMarkerLines = 20;
constexpr qsizetype MaxMarkerChars = 2000;
constexpr qsizetype MaxMarkerSummaryLines = 5;
constexpr qsizetype MaxMarkerLineChars = 500;

// `line` cut to `limit` characters, marked when it was cut.
QString truncatedProcessLine( const QString& line, qsizetype limit )
{
    if ( line.size() <= limit ) {
        return line;
    }
    return line.left( limit ) + QStringLiteral( "... (%1 characters)" ).arg( line.size() );
}

// The last kept lines a step's summary entry carries, each cut.
QStringList journaledProcessLines( const QStringList& keptLines )
{
    QStringList lines;
    const auto first = std::max<qsizetype>( 0, keptLines.size() - MaxJournaledProcessLines );
    for ( auto line = first; line < keptLines.size(); ++line ) {
        lines.append( truncatedProcessLine( keptLines.at( line ), MaxJournaledProcessLineChars ) );
    }
    return lines;
}

void journalProcess( const ResponseRun& run, const QString& outcome, const QString& text,
                     QVariantMap data )
{
    data.insert( QStringLiteral( "responseId" ), run.responseId );
    data.insert( QStringLiteral( "outcome" ), outcome );
    cilogg::diagnostics::ActivityJournal::record(
        QStringLiteral( "response" ),
        QStringLiteral( "Response %1 \"%2\" %3" )
            .arg( QString::number( run.responseId ), run.responseName, text ),
        data );
}

// #259c: an entry of the run in the Responses log.
void logRun( const ResponseRun& run, const QString& text )
{
    ResponsesLog::instance().append( run.responseId, run.responseName, text );
}

void logResponse( const ResponseDefinition& response, const QString& text )
{
    ResponsesLog::instance().append( response.id, response.name, text );
}

// A step's number as the Responses log and the markers show it: from 1.
QString stepNumber( int index )
{
    return QString::number( index + 1 );
}

// `values` with ${output} and ${exit_code} (`output`) where they have no value of that name: a
// named capture of the match keeps its own, as it does over the built-in placeholders.
QMap<QString, QString> withOutputValues( QMap<QString, QString> values,
                                         const QMap<QString, QString>& output )
{
    for ( auto value = output.constBegin(); value != output.constEnd(); ++value ) {
        if ( !values.contains( value.key() ) ) {
            values.insert( value.key(), value.value() );
        }
    }
    return values;
}

// ${output} and ${exit_code} of a process step's result (#259c): -1 when it did not exit by
// itself (it was refused, did not start, timed out or crashed).
QMap<QString, QString> processOutputValues( const ResponseProcessResult& result )
{
    return { { QStringLiteral( "output" ), responseProcessOutputText( result.keptLines ) },
             { QStringLiteral( "exit_code" ),
               QString::number( result.exited ? result.exitCode : -1 ) } };
}

// What the steps after a waiting process step are checked with when the response fires, before
// that step ran: a value for each, so only the placeholders that have none refuse the response.
// Nothing is evaluated with them (an expression binding waits for the real values).
QMap<QString, QString> pendingOutputValues()
{
    return { { QStringLiteral( "output" ), QString{} },
             { QStringLiteral( "exit_code" ), QStringLiteral( "0" ) } };
}

// The result of the run's process step `stepIndex`, or none.
const ResponseProcessResult* processResultOf( const ResponseRun& run, int stepIndex )
{
    for ( auto result = run.processResults.crbegin(); result != run.processResults.crend();
          ++result ) {
        if ( result->stepIndex == stepIndex ) {
            return &*result;
        }
    }
    return nullptr;
}

// A process step's program, working directory and flags as written, its arguments with
// `placeholders` resolved, each staying one argument. False with `errorMessage` when a
// placeholder has no value: the step runs nothing.
bool resolveProcessRunStep( int responseId, const QMap<QString, QString>& placeholders,
                            ResponseRunStep* runStep, QString* errorMessage )
{
    const auto& process = runStep->source.process;
    // The program and the working directory are taken as written, never resolved: the log may
    // not choose what runs (independent review of #259b). A step that may not run as written (it
    // was not validated, or is cmd.exe / a batch file with placeholder arguments) fails when it
    // is reached, starting nothing.
    runStep->process = true;
    runStep->spec = process;
    runStep->refusal = responseProcessStepRefusal( process );
    runStep->placeholderArguments = std::any_of( process.arguments.cbegin(),
                                                 process.arguments.cend(),
                                                 responseProcessTextHasPlaceholder );
    runStep->spec.arguments.clear();
    QStringList missing;
    for ( const auto& argument : process.arguments ) {
        runStep->spec.arguments.append(
            resolveResponseProcessText( argument, placeholders, &missing ) );
    }
    if ( !missing.isEmpty() ) {
        LOG_WARNING << "Response id=" << responseId << " process step has unknown placeholder(s): "
                    << missing.join( ", " ).toStdString();
        setError( errorMessage, QObject::tr( "Response process step is missing placeholder(s): %1." )
                                    .arg( missing.join( QStringLiteral( ", " ) ) ) );
        return false;
    }
    return true;
}

// Resolves a run step's values from its source step (its action, for a saved action step, is
// already set): a process step's arguments, an inline step's substitutions, a saved action's
// parameters. `output` holds ${output} and ${exit_code} after a waiting process step (#259c),
// else nothing. False with `errorMessage` when the step cannot run as resolved. `finalValues`:
// the values are the ones the step runs with; else (the check when the response fires, with
// stand-ins for ${output} and ${exit_code}) a saved action's expression bindings that use them are
// only checked for references without a value, since only the real values can tell whether they
// evaluate; the others are evaluated as always.
bool resolveRunStepValues( int responseId, const ResponseStepValues& values,
                           const QMap<QString, QString>& output, ResponseRunStep* runStep,
                           QString* errorMessage, bool finalValues = true )
{
    const auto& step = runStep->source;
    if ( step.isProcess() ) {
        return resolveProcessRunStep( responseId, withOutputValues( values.placeholders, output ),
                                      runStep, errorMessage );
    }
    const auto captures = withOutputValues( values.captures, output );
    if ( step.isInline() ) {
        runStep->parameters = capturesToParameters( captures );
        return true;
    }
    if ( !responseStepParameters( step, runStep->action, values.captures, captures,
                                  &runStep->parameters, errorMessage, finalValues ) ) {
        LOG_WARNING << "Response id=" << responseId
                    << " failed to resolve response-step parameter bindings";
        return false;
    }
    return true;
}

// #259c: a step after a waiting process step is resolved again just before it runs, with that
// step's ${output} and ${exit_code}. False (logged; the run stops) when it cannot run so.
bool resolveLateStep( const std::shared_ptr<ResponseRun>& run, int index, QString* errorMessage )
{
    auto& runStep = run->steps[ index ];
    if ( runStep.outputStep < 0 ) {
        return true;
    }
    const auto* result = processResultOf( *run, runStep.outputStep );
    const auto output = result != nullptr ? processOutputValues( *result )
                                          : QMap<QString, QString>{};
    QString error;
    if ( resolveRunStepValues( run->responseId, run->values, output, &runStep, &error ) ) {
        return true;
    }
    LOG_WARNING << "Response id=" << run->responseId << " step index=" << index
                << " not run: " << error.toStdString();
    logRun( *run, QStringLiteral( "step %1 not run: %2; the run stops" )
                      .arg( stepNumber( index ), error ) );
    setError( errorMessage, error );
    return false;
}

// #259c: where a process step's kept lines go besides the run's results, as they come: the
// Responses log (always), its output tab and a marker in the tab whose line fired (each only when
// the step captures its output and asks for it).
class ProcessOutputRoute {
  public:
    ProcessOutputRoute( const ResponseRun& run, int index, const ResponseProcessStep& spec )
        : session_( run.session )
        , responseId_( run.responseId )
        , responseName_( run.responseName )
        , number_( stepNumber( index ) )
        , program_( spec.program )
        , tab_( spec.capture ? spec.outputTab : QString{} )
        , sourceFilePath_( run.session ? run.session->filePath() : QString{} )
        , marker_( spec.capture && spec.outputMarker )
        , streamMarker_( marker_ && !spec.wait )
    {
    }

    void started()
    {
        appendToTab( QStringLiteral( "--- %1 response \"%2\" step %3: %4 started ---" )
                         .arg( QDateTime::currentDateTime().toString( Qt::ISODateWithMs ),
                               responseName_, number_, program_ ) );
    }

    void line( const QString& kept )
    {
        ResponsesLog::instance().append( responseId_, responseName_,
                                         QStringLiteral( "step %1: %2" ).arg( number_, kept ),
                                         true );
        appendToTab( kept );
        // A step that does not wait streams its first lines to the marker.
        if ( streamMarker_ && streamedLines_ < MaxMarkerLines ) {
            appendMarker( { kept } );
        }
        ++streamedLines_;
    }

    // `outcome`: how the program ended ("exited with code 0", "failed: ...").
    void finished( const ResponseProcessResult& result, const QString& outcome )
    {
        appendToTab( QStringLiteral( "--- step %1: %2 %3; %4 line(s) kept ---" )
                         .arg( number_, program_, outcome,
                               QString::number( result.keptLines.size() + result.droppedLines ) ) );
        if ( !marker_ ) {
            return;
        }
        if ( streamMarker_ ) {
            auto end = outcome;
            if ( streamedLines_ > MaxMarkerLines ) {
                end += QStringLiteral( "; %1 more line(s) not shown here" )
                           .arg( streamedLines_ - MaxMarkerLines );
            }
            appendMarker( { end } );
            return;
        }
        appendMarker( waitingMarkerLines( result, outcome ) );
    }

  private:
    // To the tab's file for the source tab's capture file as it is now: a reconnect, which
    // starts a new capture file, starts a new tab file beside it, which its window opens.
    void appendToTab( const QString& text ) const
    {
        if ( tab_.isEmpty() ) {
            return;
        }
        const auto current = session_.isNull() ? QString{} : session_->filePath();
        const auto source = current.isEmpty() ? sourceFilePath_ : current;
        ResponseOutputTabs::instance().append( tab_, { text }, source, responseId_,
                                               responseName_ );
    }

    // Each line as one line of the capture file, after the response's name and the step.
    void appendMarker( const QStringList& lines ) const
    {
        if ( session_.isNull() || lines.isEmpty() ) {
            return;
        }
        const auto prefix = QStringLiteral( "[%1 step %2] " ).arg( responseName_, number_ );
        QStringList marked;
        for ( const auto& text : lines ) {
            marked.append( prefix + truncatedProcessLine( text, MaxMarkerLineChars ) );
        }
        session_->appendToFile( ( marked.join( QStringLiteral( "\r\n" ) )
                                  + QStringLiteral( "\r\n" ) )
                                    .toUtf8() );
    }

    // A waiting step's marker: its kept lines and how it ended, or when they are many or long, a
    // summary with the last of them.
    static QStringList waitingMarkerLines( const ResponseProcessResult& result,
                                           const QString& outcome )
    {
        const auto total = result.keptLines.size() + result.droppedLines;
        qsizetype characters = 0;
        for ( const auto& kept : result.keptLines ) {
            characters += kept.size();
        }
        if ( total <= MaxMarkerLines && characters <= MaxMarkerChars ) {
            auto lines = result.keptLines;
            lines.append( outcome );
            return lines;
        }
        QStringList lines{ QStringLiteral( "%1; %2 line(s) kept, the last %3:" )
                               .arg( outcome, QString::number( total ),
                                     QString::number( MaxMarkerSummaryLines ) ) };
        const auto first
            = std::max<qsizetype>( 0, result.keptLines.size() - MaxMarkerSummaryLines );
        for ( auto index = first; index < result.keptLines.size(); ++index ) {
            lines.append( result.keptLines.at( index ) );
        }
        return lines;
    }

    QPointer<StreamSession> session_;
    int responseId_ = -1;
    QString responseName_;
    QString number_;
    QString program_;
    QString tab_;
    QString sourceFilePath_;
    bool marker_ = false;
    bool streamMarker_ = false;
    qint64 streamedLines_ = 0;
};

bool runResponseSteps( const std::shared_ptr<ResponseRun>& run, int index, QString* errorMessage );

// Starts step `index` after its own delay, counted from now: the moment the previous step's last
// send went out (or its program exited).
void continueResponseSteps( const std::shared_ptr<ResponseRun>& run, int index )
{
    // A session that is gone (or going: its programs end as it is destroyed) continues nothing.
    if ( run->session.isNull() ) {
        LOG_DEBUG << "Response id=" << run->responseId << " not continued: its session is gone";
        return;
    }
    const auto delay = index < run->steps.size() ? run->steps.at( index ).delay : 0;
    if ( delay > 0 ) {
        QTimer::singleShot( delay, Qt::PreciseTimer, run->session.data(),
                            [ run, index ]() { runResponseSteps( run, index, nullptr ); } );
        return;
    }
    runResponseSteps( run, index, nullptr );
}

enum class StepProgress { Failed, Continue, Deferred };

// A process step that may not run as written (#259b review): it fails at once, starting nothing,
// and ends the run only with "stop on failure".
StepProgress refuseProcessStep( const std::shared_ptr<ResponseRun>& run, int index,
                                const QString& refusal, QString* errorMessage )
{
    const auto& spec = run->steps.at( index ).spec;
    ResponseProcessResult result;
    result.stepIndex = index;
    result.program = spec.program;
    result.finished = true;
    result.failed = true;
    run->processResults.push_back( result );
    LOG_WARNING << "Response id=" << run->responseId << " step index=" << index
                << " program " << spec.program.toStdString()
                << " refused: " << refusal.toStdString();
    journalProcess( *run, QStringLiteral( "process_failed" ),
                    QStringLiteral( "step %1 program %2 refused: %3" )
                        .arg( QString::number( index ), spec.program, refusal ),
                    { { QStringLiteral( "step" ), index },
                      { QStringLiteral( "program" ), spec.program },
                      { QStringLiteral( "exitCode" ), -1 },
                      { QStringLiteral( "refused" ), true } } );
    logRun( *run, QStringLiteral( "step %1: program %2 refused: %3; exit code -1%4" )
                      .arg( stepNumber( index ), spec.program, refusal,
                            spec.stopOnFailure ? QStringLiteral( "; the run stops" )
                                               : QString{} ) );
    if ( spec.stopOnFailure ) {
        setError( errorMessage, QObject::tr( "Program %1 of the response was refused: %2" )
                                    .arg( spec.program, refusal ) );
        return StepProgress::Failed;
    }
    return StepProgress::Continue;
}

// Why the approval a run fired with no longer covers its programs (#259b review round 4), or
// nothing: a listed response must still be listed, start the very programs it fired with, and
// have them approved (the user's approval, or its pack's trust); a definition run directly (not
// one of the listed responses) must still have its approval.
QString revokedProcessApproval( const ResponseRun& run )
{
    const auto& manager = ActionsManager::instance();
    if ( !run.listedResponse ) {
        return manager.processesApproved( run.firedResponse )
                   ? QString{}
                   : QStringLiteral( "its programs are not approved any more" );
    }
    const auto* current = manager.findResponseById( run.responseId );
    if ( current == nullptr ) {
        return QStringLiteral( "the response was deleted" );
    }
    if ( responseProcessFingerprint( *current ) != run.processFingerprint ) {
        return QStringLiteral( "the response's programs changed" );
    }
    if ( !manager.processesApproved( *current ) ) {
        return QStringLiteral( "its programs are not approved any more" );
    }
    return {};
}

// A process step whose approval went while the run waited (a delete or a revoke during a delay):
// it starts nothing, and the whole run stops, whatever "stop on failure" says, as a response
// that is not approved runs none of its steps.
StepProgress refuseRevokedProcessStep( const std::shared_ptr<ResponseRun>& run, int index,
                                       const QString& why, QString* errorMessage )
{
    const auto& spec = run->steps.at( index ).spec;
    LOG_WARNING << "Response id=" << run->responseId << " step index=" << index << " program "
                << spec.program.toStdString() << " not started: " << why.toStdString()
                << "; the run stops";
    journalProcess( *run, QStringLiteral( "process_not_approved" ),
                    QStringLiteral( "step %1 program %2 not started: %3; the run stops" )
                        .arg( QString::number( index ), spec.program, why ),
                    { { QStringLiteral( "step" ), index },
                      { QStringLiteral( "program" ), spec.program },
                      { QStringLiteral( "reason" ), QStringLiteral( "approval_revoked" ) },
                      { QStringLiteral( "detail" ), why } } );
    logRun( *run, QStringLiteral( "step %1: program %2 not started: %3; the run stops" )
                      .arg( stepNumber( index ), spec.program, why ) );
    setError( errorMessage, QObject::tr( "Program %1 of the response was not started: %2." )
                                .arg( spec.program, why ) );
    return StepProgress::Failed;
}

// A process step whose program resolves to no file (#259b review round 5): it fails as a program
// that fails to start does, starting nothing, and the run goes on, or stops with "stop on
// failure" (the response's run still counts as started, as with a start that fails later).
StepProgress failUnresolvedProcessStep( const std::shared_ptr<ResponseRun>& run, int index )
{
    const auto& spec = run->steps.at( index ).spec;
    ResponseProcessResult result;
    result.stepIndex = index;
    result.program = spec.program;
    result.finished = true;
    result.failed = true;
    run->processResults.push_back( result );
    const auto reason = QStringLiteral( "failed to start: the program was not found" );
    LOG_WARNING << "Response id=" << run->responseId << " step index=" << index << " program "
                << spec.program.toStdString() << " " << reason.toStdString();
    journalProcess( *run, QStringLiteral( "process_failed" ),
                    QStringLiteral( "step %1 program %2 failed: %3; 0 line(s) kept, 0 dropped" )
                        .arg( QString::number( index ), spec.program, reason ),
                    { { QStringLiteral( "step" ), index },
                      { QStringLiteral( "program" ), spec.program },
                      { QStringLiteral( "exitCode" ), -1 },
                      { QStringLiteral( "keptLines" ), 0 },
                      { QStringLiteral( "droppedLines" ), 0 },
                      { QStringLiteral( "lastLines" ), QStringList{} } } );
    logRun( *run, QStringLiteral( "step %1: program %2 %3; exit code -1%4" )
                      .arg( stepNumber( index ), spec.program, reason,
                            spec.stopOnFailure ? QStringLiteral( "; the run stops" )
                                               : QString{} ) );
    if ( spec.stopOnFailure ) {
        LOG_WARNING << "Response id=" << run->responseId << " stopped at step index=" << index;
        return StepProgress::Deferred; // nothing continues the run
    }
    return StepProgress::Continue;
}

// The end of a process step's program: its one journal entry (its line counts, its exit code and
// its last kept lines) and its Responses log entry (#259c), which says whether the run stops.
void reportProcessEnd( const ResponseRun& run, int index, const ResponseProcessResult& result,
                       const QString& reason, bool runStops )
{
    const QVariantMap data{ { QStringLiteral( "step" ), index },
                            { QStringLiteral( "program" ), result.program },
                            { QStringLiteral( "resolvedProgram" ), result.resolvedProgram },
                            { QStringLiteral( "exitCode" ), result.exitCode },
                            { QStringLiteral( "keptLines" ),
                              static_cast<int>( result.keptLines.size() ) },
                            { QStringLiteral( "droppedLines" ), result.droppedLines },
                            { QStringLiteral( "lastLines" ),
                              journaledProcessLines( result.keptLines ) } };
    const auto lines = QStringLiteral( "%1 line(s) kept, %2 dropped" )
                           .arg( QString::number( result.keptLines.size() ),
                                 QString::number( result.droppedLines ) );
    if ( result.failed ) {
        LOG_WARNING << "Response id=" << run.responseId << " step index=" << index << " program "
                    << result.program.toStdString() << " failed: " << reason.toStdString() << "; "
                    << lines.toStdString();
        journalProcess( run, QStringLiteral( "process_failed" ),
                        QStringLiteral( "step %1 program %2 failed: %3; %4" )
                            .arg( QString::number( index ), result.program, reason, lines ),
                        data );
    }
    else {
        LOG_INFO << "Response id=" << run.responseId << " step index=" << index << " program "
                 << result.program.toStdString() << " exited; " << lines.toStdString();
        journalProcess( run, QStringLiteral( "process_exited" ),
                        QStringLiteral( "step %1 program %2 exited with 0; %3" )
                            .arg( QString::number( index ), result.program, lines ),
                        data );
    }
    logRun( run, QStringLiteral( "step %1: program %2 %3; exit code %4; %5%6" )
                     .arg( stepNumber( index ), result.program,
                           result.failed ? QStringLiteral( "failed: %1" ).arg( reason )
                                         : QStringLiteral( "exited" ),
                           QString::number( result.exited ? result.exitCode : -1 ), lines,
                           runStops ? QStringLiteral( "; the run stops" ) : QString{} ) );
}

// Starts the program of process step `index` (#259b). Its QProcess belongs to the tab's session:
// it is never killed when the response fires again, only when the session goes (or when a waiting
// step times out). The start does not block: the run goes on from the program's `started` or
// `errorOccurred( FailedToStart )` signal (on Windows both come before start() returns), once. A
// step that waits continues the run when the program exits; one that does not continues it once
// the program started. A failure (a start that fails, an exit code other than 0, a timeout) is
// logged and ends the run only with "stop on failure". Once the run is stale (or its session is
// gone) its program keeps running, but neither its output nor its end does anything for the run.
StepProgress startProcessStep( const std::shared_ptr<ResponseRun>& run, int index,
                               QString* errorMessage )
{
    const auto& runStep = run->steps.at( index );
    if ( !runStep.refusal.isEmpty() ) {
        return refuseProcessStep( run, index, runStep.refusal, errorMessage );
    }
    // The approval was checked when the response fired; a step after a delay (or after another
    // step's program) checks it again: nothing below runs the event loop before start().
    if ( const auto why = revokedProcessApproval( *run ); !why.isEmpty() ) {
        return refuseRevokedProcessStep( run, index, why, errorMessage );
    }
    // Review round 5: what is checked is what runs. The program is resolved to the file the
    // operating system would run (processstep::resolvedProgram), that file (and the one it links
    // to) is checked for cmd.exe or a batch file, and QProcess gets its absolute path, so the
    // string checked is the very one CreateProcess (or execve) is given.
    const auto resolved = cilogg::plugins::processstep::resolvedProgram(
        runStep.spec.program, runStep.spec.workingDirectory );
    if ( resolved.isEmpty() ) {
        return failUnresolvedProcessStep( run, index );
    }
    if ( runStep.placeholderArguments
         && cilogg::plugins::processstep::resolvedParsesOwnArguments( resolved ) ) {
        return refuseProcessStep(
            run, index,
            QStringLiteral( "Response process step runs cmd.exe or a batch file (%1), whose "
                            "arguments may not hold a placeholder (${...})." )
                .arg( QDir::toNativeSeparators( resolved ) ),
            errorMessage );
    }
    // #259c review round 2: the arguments as they run (several ${output} of 8192 characters each
    // can add up past what a Windows command line holds), counted with the program as it runs.
    if ( const auto length = responseProcessCommandLineBound( resolved, runStep.spec.arguments );
         length > MaxProcessCommandLineChars ) {
        return refuseProcessStep(
            run, index,
            QStringLiteral( "Response process step command line would be too long: up to %1 "
                            "characters with its quoting, past the limit of %2 (a Windows command "
                            "line holds at most 32767)." )
                .arg( QString::number( length ), QString::number( MaxProcessCommandLineChars ) ),
            errorMessage );
    }
    const auto spec = runStep.spec;
    const auto resultIndex = run->processResults.size();
    ResponseProcessResult initial;
    initial.stepIndex = index;
    initial.program = spec.program;
    initial.resolvedProgram = resolved;
    run->processResults.push_back( initial );

    auto* process = new QProcess( run->session.data() );
    process->setProperty( ResponseIdProperty, run->responseId );
    process->setProgram( resolved );
    process->setArguments( spec.arguments );
    if ( !spec.workingDirectory.isEmpty() ) {
        process->setWorkingDirectory( spec.workingDirectory );
    }
    // A program reading its input gets none, at once, instead of waiting for it.
    process->setStandardInputFile( QProcess::nullDevice() );
    if ( !spec.capture ) {
        process->setStandardOutputFile( QProcess::nullDevice() );
        process->setStandardErrorFile( QProcess::nullDevice() );
    }
    else if ( spec.captureStderr ) {
        process->setProcessChannelMode( QProcess::MergedChannels );
    }
    else {
        process->setStandardErrorFile( QProcess::nullDevice() );
    }

    struct State {
        QByteArray pending;
        bool done = false;
        bool timedOut = false;
        // The run went on (or stopped) for this step: it does so only once.
        bool continued = false;
    };
    const auto state = std::make_shared<State>();
    const bool waits = spec.wait;
    const bool stopOnFailure = spec.stopOnFailure;
    const auto next = index + 1;
    const auto route = std::make_shared<ProcessOutputRoute>( *run, index, spec );

    // The run goes on after this step, or stops after a failure with "stop on failure"; once.
    const auto proceed = [ run, state, index, next, stopOnFailure ]( bool failed ) {
        if ( state->continued ) {
            return;
        }
        state->continued = true;
        if ( failed && stopOnFailure ) {
            LOG_WARNING << "Response id=" << run->responseId << " stopped at step index="
                        << index;
            return;
        }
        continueResponseSteps( run, next );
    };

    // One line of output: kept in the run's results when the filter keeps it, and routed on as it
    // comes (#259c: the Responses log, which logs it at debug level, the tab, the marker). The
    // journal gets the step's summary when it ends, not each line.
    const auto keepLine = [ run, process, resultIndex, route, filter = spec.filter,
                            regex = responseProcessFilterRegex( spec.filter ) ]( QByteArray raw ) {
        if ( run->session.isNull() || run->stale() ) {
            return;
        }
        if ( raw.endsWith( '\r' ) ) {
            raw.chop( 1 );
        }
        QString kept;
        if ( !responseProcessFilterKeeps( filter, regex, QString::fromLocal8Bit( raw ), &kept ) ) {
            return;
        }
        auto& result = run->processResults[ resultIndex ];
        if ( result.keptLines.size() >= MaxKeptProcessLines ) {
            result.keptLines.removeFirst();
            ++result.droppedLines;
        }
        result.keptLines.append( kept );
        process->setProperty( ResponseKeptLineCountProperty,
                              static_cast<qint64>( result.keptLines.size() ) + result.droppedLines );
        route->line( kept );
    };
    const auto drain = [ process, state, keepLine ]( bool all ) {
        state->pending += process->readAllStandardOutput();
        for ( auto newline = state->pending.indexOf( '\n' ); newline >= 0;
              newline = state->pending.indexOf( '\n' ) ) {
            keepLine( state->pending.left( newline ) );
            state->pending.remove( 0, newline + 1 );
        }
        if ( ( all && !state->pending.isEmpty() ) || state->pending.size() > MaxProcessLineBytes ) {
            keepLine( state->pending );
            state->pending.clear();
        }
    };
    // `exited`: the program exited by itself (no failed start, timeout or crash).
    const auto complete = [ run, state, process, index, resultIndex, waits, stopOnFailure, proceed,
                            route ]( bool failed, int exitCode, const QString& reason,
                                     bool exited ) {
        if ( state->done ) {
            return;
        }
        state->done = true;
        process->deleteLater();
        // The session is being destroyed (it kills its programs): nothing more for the run.
        if ( run->session.isNull() ) {
            return;
        }
        auto& result = run->processResults[ resultIndex ];
        result.finished = true;
        result.failed = failed;
        result.exited = exited;
        result.exitCode = exitCode;
        // A step that does not wait went on when its program started (or failed to start, which
        // also gets here first).
        const bool goesOn = waits || !state->continued;
        reportProcessEnd( *run, index, result, reason, goesOn && failed && stopOnFailure );
        // A stale run (automatic responses turned off, a new connection, a pack change) routes
        // nothing more: no tab footer, no marker, as it routed none of its lines.
        if ( run->stale() ) {
            LOG_DEBUG << "Response id=" << run->responseId << " step index=" << index
                      << " program ended after its run went stale: nothing routed";
        }
        else {
            route->finished( result, failed ? QStringLiteral( "failed: %1" ).arg( reason )
                                            : QStringLiteral( "exited with code 0" ) );
        }
        if ( goesOn ) {
            proceed( failed );
        }
    };

    if ( spec.capture ) {
        QObject::connect( process, &QProcess::readyReadStandardOutput, process,
                          [ drain ]() { drain( false ); } );
    }
    QObject::connect( process, &QProcess::started, process,
                      [ process, state, waits, proceed, timeoutMs = spec.timeoutMs ]() {
                          if ( !waits ) {
                              proceed( false );
                              return;
                          }
                          // The timeout counts from the start.
                          if ( timeoutMs > 0 ) {
                              QTimer::singleShot( timeoutMs, Qt::PreciseTimer, process,
                                                  [ process, state ]() {
                                                      if ( !state->done
                                                           && process->state()
                                                                  != QProcess::NotRunning ) {
                                                          state->timedOut = true;
                                                          process->kill();
                                                      }
                                                  } );
                          }
                      } );
    QObject::connect( process, &QProcess::finished, process,
                      [ state, drain, complete, capture = spec.capture ](
                          int exitCode, QProcess::ExitStatus status ) {
                          if ( capture ) {
                              drain( true );
                          }
                          const bool crashed = status == QProcess::CrashExit;
                          const auto reason
                              = state->timedOut ? QStringLiteral( "timed out (killed)" )
                                : crashed       ? QStringLiteral( "crashed" )
                                                : QStringLiteral( "exit code %1" ).arg( exitCode );
                          complete( state->timedOut || crashed || exitCode != 0, exitCode,
                                    reason, !state->timedOut && !crashed );
                      } );
    // A program that fails to start emits only errorOccurred (no finished).
    QObject::connect( process, &QProcess::errorOccurred, process,
                      [ process, complete ]( QProcess::ProcessError error ) {
                          if ( error == QProcess::FailedToStart ) {
                              complete( true, -1,
                                        QStringLiteral( "failed to start: %1" )
                                            .arg( process->errorString() ),
                                        false );
                          }
                      } );

    LOG_INFO << "Response id=" << run->responseId << " step index=" << index
             << " starting program " << spec.program.toStdString() << " as "
             << resolved.toStdString() << " arguments=" << spec.arguments.size()
             << " wait=" << waits;
    journalProcess( *run, QStringLiteral( "process_started" ),
                    QStringLiteral( "step %1 starts %2" ).arg( QString::number( index ),
                                                               spec.program ),
                    { { QStringLiteral( "step" ), index },
                      { QStringLiteral( "program" ), spec.program },
                      { QStringLiteral( "resolvedProgram" ), resolved },
                      { QStringLiteral( "wait" ), waits } } );
    logRun( *run, QStringLiteral( "step %1: starts %2%3" )
                      .arg( stepNumber( index ), spec.program,
                            waits ? QString{} : QStringLiteral( " (does not wait)" ) ) );
    route->started();
    process->start();
    // The program's signals continue the run (or stop it), now or later.
    return StepProgress::Deferred;
}

// Runs the steps from `index` on (its own delay already waited), then the finalization. Each
// step starts only once the previous one's last send went out (or its program exited, when it
// waits), its own delay after it: a saved action whose initial delay or repeats send later
// continues the run from that last send, so the steps reach the device in their order with their
// delays whatever the event loop's timing (Codex reviews of #277). The whole run, finalization
// included, stops when the tab's context changes, and, when it runs a pack's response or a pack
// action, when the packs change, so it never sends part of a sequence. Steps that run now report
// a failure in `errorMessage` (and stop); later ones log it.
// Sends step `index` (a saved or an inline action). Deferred when its action's last send is a
// timed one, which continues the run.
StepProgress sendRunStep( const std::shared_ptr<ResponseRun>& run, int index,
                          QString* errorMessage )
{
    LOG_DEBUG << "Response id=" << run->responseId << " sending step index=" << index;
    const auto& step = run->steps.at( index );
    const auto next = index + 1;
    logRun( *run, step.action.id >= 0
                      ? QStringLiteral( "step %1: sends action %2 \"%3\"" )
                            .arg( stepNumber( index ), QString::number( step.action.id ),
                                  step.action.name )
                      : QStringLiteral( "step %1: sends its inline action" )
                            .arg( stepNumber( index ) ) );
    QString sendError;
    bool deferred = false;
    if ( !sendActionDefinition( run->session, step.action, ActionSendOrigin::Automatic,
                                step.parameters, step.number, &sendError, &deferred,
                                [ run, next ]() { continueResponseSteps( run, next ); },
                                [ run ]() { return !run->packWork || run->packsUnchanged(); } ) ) {
        LOG_WARNING << "Response id=" << run->responseId << " step index=" << index
                    << " failed: " << sendError.toStdString();
        logRun( *run, QStringLiteral( "step %1 failed: %2; the run stops" )
                          .arg( stepNumber( index ), sendError ) );
        setError( errorMessage, sendError );
        return StepProgress::Failed;
    }
    return deferred ? StepProgress::Deferred : StepProgress::Continue;
}

bool runResponseSteps( const std::shared_ptr<ResponseRun>& run, int index, QString* errorMessage )
{
    const auto count = static_cast<int>( run->steps.size() );
    while ( index < count ) {
        if ( run->stale() ) {
            LOG_WARNING << "Response id=" << run->responseId << " skipped step index=" << index
                        << " because its execution context changed";
            logRun( *run, QStringLiteral( "stopped before step %1: its tab's context changed" )
                              .arg( stepNumber( index ) ) );
            setError( errorMessage, QObject::tr( "Response cancelled after its session changed." ) );
            return false;
        }
        // #259c: a step after a waiting process step gets its ${output} and ${exit_code} now.
        if ( !resolveLateStep( run, index, errorMessage ) ) {
            return false;
        }
        const auto progress = run->steps.at( index ).process
                                  ? startProcessStep( run, index, errorMessage )
                                  : sendRunStep( run, index, errorMessage );
        if ( progress == StepProgress::Failed ) {
            return false;
        }
        if ( progress == StepProgress::Deferred ) {
            return true; // the step's program or its last send continues the run
        }
        ++index;
        if ( index < count && run->steps.at( index ).delay > 0 ) {
            continueResponseSteps( run, index );
            return true;
        }
    }
    if ( run->stale() ) {
        LOG_DEBUG << "Response id=" << run->responseId << " skipped stale finalization";
        return true;
    }
    logRun( *run, QStringLiteral( "run done" ) );
    run->finalize();
    return true;
}

// Whether a program an earlier run of this response started on this session still runs.
bool responseProgramRunning( const StreamSession* session, int responseId )
{
    const auto processes = session->findChildren<QProcess*>( Qt::FindDirectChildrenOnly );
    return std::any_of( processes.cbegin(), processes.cend(), [ responseId ]( const QProcess* process ) {
        return process->property( ResponseIdProperty ).toInt() == responseId
               && process->state() != QProcess::NotRunning;
    } );
}

// Resolves every step of `response` before anything runs (in order; a legacy inline action not
// yet normalized into the steps is the first) into `runSteps`, and keeps what they resolve
// against in `values`. A step after a waiting process step (#259c) is checked with stand-ins for
// that step's ${output} and ${exit_code}, and resolved again when it runs. False with
// `errorMessage` when a step cannot run (an action that is gone, a binding or a placeholder
// without a value): then the response runs none of its steps.
bool resolveRunSteps( const ResponseDefinition& response, const StreamSession& session,
                      const QMap<QString, QString>& captures, const QString& lineText,
                      QVector<ResponseRunStep>* runSteps, ResponseStepValues* values,
                      QString* errorMessage )
{
    const auto steps = effectiveResponseSteps( response.response );
    values->captures = captures;
    if ( std::any_of( steps.cbegin(), steps.cend(),
                      []( const ResponseActionStep& step ) { return step.isProcess(); } ) ) {
        const auto tab = QFileInfo( session.filePath() ).fileName();
        values->placeholders = responseProcessPlaceholders(
            response, captures, lineText, session.sourceDisplayName(),
            tab.isEmpty() ? session.sourceDisplayName() : tab, QDateTime::currentDateTime() );
    }
    runSteps->reserve( steps.size() );
    // The step number scripts see (the action's send event): a saved action's place among the
    // saved actions, as before steps had kinds, and -1 for an inline step, as for the inline
    // action, so scripts keep seeing the same numbers for the same responses (#259).
    int savedActions = 0;
    // The waiting process step the next steps get ${output} and ${exit_code} from, or -1.
    int outputStep = -1;
    for ( int index = 0; index < static_cast<int>( steps.size() ); ++index ) {
        const auto& step = steps.at( index );
        // #322: never reached (responseProcessRefusal refuses the response first), but a step of a
        // kind this CILogg does not know must not run as a saved action.
        if ( step.isUnknown() ) {
            continue;
        }
        ResponseRunStep runStep;
        runStep.delay = qMax( 0, step.delayMs );
        runStep.source = step;
        runStep.outputStep = outputStep;
        if ( step.isInline() ) {
            // Sent as the inline action always was: an action of the response's name, with the
            // match's captures substituted.
            runStep.action.name = response.name;
            runStep.action.sequence = step.inlineAction;
        }
        else if ( step.runsAction() ) {
            const auto* action = ActionsManager::instance().findActionById( step.actionId );
            if ( action == nullptr ) {
                LOG_WARNING << "Response id=" << response.id
                            << " references unknown action id=" << step.actionId;
                setError( errorMessage,
                          QObject::tr( "Unknown action id %1." ).arg( step.actionId ) );
                return false;
            }
            runStep.action = *action;
            runStep.number = savedActions++;
        }
        // A step resolved again when it runs is checked now with stand-ins for ${output} and
        // ${exit_code}: its expressions that use them (or a parameter that does) are evaluated
        // then, every other one now, so one that cannot evaluate refuses the whole response.
        const bool late = outputStep >= 0;
        const auto output = late ? pendingOutputValues() : QMap<QString, QString>{};
        if ( !resolveRunStepValues( response.id, *values, output, &runStep, errorMessage,
                                    !late ) ) {
            return false;
        }
        runSteps->push_back( runStep );
        if ( step.isProcess() ) {
            // Its place among the run's steps (a skipped step has none), as its result is keyed.
            outputStep = step.process.wait ? static_cast<int>( runSteps->size() ) - 1 : -1;
        }
    }
    return true;
}
} // namespace

QMap<QString, QString> responseProcessPlaceholders( const ResponseDefinition& response,
                                                    const QMap<QString, QString>& captures,
                                                    const QString& lineText, const QString& port,
                                                    const QString& tab, const QDateTime& time )
{
    // The matched text: the whole match of a regular expression or a wildcard; for a string
    // match, the text in the line it matched (as the line spells it); for a hex match, the bytes
    // it matched, as Latin-1 text (as a line without decoded text is read), never the hex itself.
    QString matched = captures.value( QStringLiteral( "0" ) );
    if ( !captures.contains( QStringLiteral( "0" ) ) ) {
        if ( response.match.type == ResponseMatchType::HexString ) {
            const auto decoded = decodeHexStringToBytes( response.match.value );
            matched = decoded.ok ? QString::fromLatin1( decoded.bytes ) : QString();
        }
        else {
            const auto at = response.match.type == ResponseMatchType::String
                                ? lineText.indexOf( response.match.value, 0, Qt::CaseInsensitive )
                                : -1;
            matched = at >= 0 ? lineText.mid( at, response.match.value.size() )
                              : response.match.value;
        }
    }
    // A named capture of the same name wins: the user named it so.
    auto values = captures;
    const QMap<QString, QString> builtIns{
        { QStringLiteral( "line" ), lineText },
        { QStringLiteral( "match" ), matched },
        { QStringLiteral( "port" ), port },
        { QStringLiteral( "tab" ), tab },
        { QStringLiteral( "timestamp" ), time.toString( Qt::ISODateWithMs ) }
    };
    for ( auto builtIn = builtIns.constBegin(); builtIn != builtIns.constEnd(); ++builtIn ) {
        if ( !values.contains( builtIn.key() ) ) {
            values.insert( builtIn.key(), builtIn.value() );
        }
    }
    return values;
}

bool executeResponseDefinition( StreamSession* session, const ResponseDefinition& requestedResponse,
                                const QMap<QString, QString>& captures, QString* errorMessage,
                                const QString& lineText, bool* reported )
{
    if ( reported != nullptr ) {
        *reported = false;
    }
    const auto response = requestedResponse;
    if ( session == nullptr ) {
        LOG_WARNING << "Response id=" << response.id << " rejected because target session is null";
        setError( errorMessage, QObject::tr( "No target COM session." ) );
        return false;
    }

    const QPointer<StreamSession> safeSession = session;
    const auto generation = session->autoResponsesGeneration();
    if ( !actionContextIsCurrent( safeSession, generation, true ) ) {
        setError( errorMessage, QObject::tr( "No eligible COM session for automatic responses." ) );
        return false;
    }
    // A configuration pack's response, or a step that runs a pack action (E16c3): what it
    // schedules for later runs only while the packs are as they were, so disabling, updating or
    // removing a pack stops it.
    const auto packGeneration = ActionsManager::instance().packGeneration();
    const bool packResponse = response.id >= PackItemIdBase;
    const auto packsUnchanged = [ packGeneration ] {
        return ActionsManager::instance().packGeneration() == packGeneration;
    };

    // #259b: while a program an earlier run started still runs, this match starts no run.
    if ( response.response.skipIfRunning && responseProgramRunning( session, response.id ) ) {
        LOG_INFO << "Response id=" << response.id
                 << " skipped: a program an earlier run started still runs";
        cilogg::diagnostics::ActivityJournal::record(
            QStringLiteral( "response" ),
            QStringLiteral( "Response %1 \"%2\" skipped on %3: its program still runs" )
                .arg( QString::number( response.id ), response.name,
                      session->sourceDisplayName() ),
            { { QStringLiteral( "responseId" ), response.id },
              { QStringLiteral( "outcome" ), QStringLiteral( "skipped_running" ) } } );
        logResponse( response, QStringLiteral( "skipped on %1: a program an earlier run started "
                                               "still runs" )
                                   .arg( session->sourceDisplayName() ) );
        return true;
    }

    cilogg::diagnostics::ActivityJournal::record(
        QStringLiteral( "response" ),
        QStringLiteral( "Response %1 \"%2\" fired on %3" )
            .arg( QString::number( response.id ), response.name, session->sourceDisplayName() ),
        { { QStringLiteral( "responseId" ), response.id },
          { QStringLiteral( "captureNames" ), QStringList( captures.keys() ) } } );
    logResponse( response, QStringLiteral( "fired on %1" ).arg( session->sourceDisplayName() ) );

    // #259b review round 6: a process step the safety rules refuse, or (#322) a step of a kind this
    // CILogg does not know (both kept by the parser so a save never loses them), means the response
    // cannot run as its author meant: that step may be the guard its other steps depend on. None of
    // its steps runs, earlier ones included, whatever "stop on failure" says and whatever its
    // approval; logged once (outcome process_refused, as before #322), as an unapproved response is.
    if ( const auto refusal = responseProcessRefusal( response ); !refusal.isEmpty() ) {
        if ( ActionsManager::instance().takeRefusedReport( response ) ) {
            LOG_WARNING << "Response id=" << response.id
                        << " not run: a step is refused: " << refusal.toStdString();
            cilogg::diagnostics::ActivityJournal::record(
                QStringLiteral( "response" ),
                QStringLiteral( "Response %1 \"%2\" not run: its %3" )
                    .arg( QString::number( response.id ), response.name, refusal ),
                { { QStringLiteral( "responseId" ), response.id },
                  { QStringLiteral( "outcome" ), QStringLiteral( "process_refused" ) },
                  { QStringLiteral( "refusal" ), refusal } } );
            logResponse( response, QStringLiteral( "not run: its %1" ).arg( refusal ) );
        }
        setError( errorMessage,
                  QObject::tr( "The response was not run: a step is refused (%1)" )
                      .arg( refusal ) );
        if ( reported != nullptr ) {
            *reported = true;
        }
        return false;
    }

    // Every step, saved action, inline (#259) or process (#259b), in order, resolved now.
    QVector<ResponseRunStep> runSteps;
    ResponseStepValues values;
    QString resolveError;
    if ( !resolveRunSteps( response, *session, captures, lineText, &runSteps, &values,
                           &resolveError ) ) {
        logResponse( response, QStringLiteral( "not run: %1" ).arg( resolveError ) );
        setError( errorMessage, resolveError );
        return false;
    }
    const bool startsPrograms
        = std::any_of( runSteps.cbegin(), runSteps.cend(),
                       []( const ResponseRunStep& step ) { return step.process; } );

    // A response starts programs only once the user approved them (#259b): a user's response in
    // Edit Response or with approve_processes, a pack's when its pack was trusted. Without the
    // approval it runs none of its steps.
    if ( startsPrograms && !ActionsManager::instance().processesApproved( response ) ) {
        const auto programs = responseProcessPrograms( response );
        // Logged once per response (as it is now), not on every line it matches, until its
        // approval changes or the configuration is loaded again (independent review of #259b).
        if ( ActionsManager::instance().takeUnapprovedReport( response ) ) {
            LOG_WARNING << "Response id=" << response.id
                        << " not run: its programs are not approved: "
                        << programs.join( ", " ).toStdString();
            cilogg::diagnostics::ActivityJournal::record(
                QStringLiteral( "response" ),
                QStringLiteral( "Response %1 \"%2\" not run: its programs (%3) are not approved" )
                    .arg( QString::number( response.id ), response.name,
                          programs.join( QStringLiteral( ", " ) ) ),
                { { QStringLiteral( "responseId" ), response.id },
                  { QStringLiteral( "outcome" ), QStringLiteral( "process_not_approved" ) },
                  { QStringLiteral( "programs" ), programs } } );
            logResponse( response, QStringLiteral( "not run: its programs (%1) are not approved" )
                                       .arg( programs.join( QStringLiteral( ", " ) ) ) );
        }
        setError( errorMessage,
                  QObject::tr( "The response's programs are not approved: %1." )
                      .arg( programs.join( QStringLiteral( ", " ) ) ) );
        if ( reported != nullptr ) {
            *reported = true;
        }
        return false;
    }

    // Sending starts only once every step can run: a response that cannot run all of it (a step
    // whose action is gone, or a pack action whose pack is disabled) sends nothing, its inline
    // steps included.
    auto run = std::make_shared<ResponseRun>();
    run->session = safeSession;
    run->generation = generation;
    run->responseId = response.id;
    run->responseName = response.name;
    run->packResponse = packResponse;
    run->packsUnchanged = packsUnchanged;
    run->steps = std::move( runSteps );
    run->values = values;
    if ( startsPrograms ) {
        run->firedResponse = response;
        run->processFingerprint = responseProcessFingerprint( response );
        const auto* listed = ActionsManager::instance().findResponseById( response.id );
        run->listedResponse = listed != nullptr
                              && responseProcessFingerprint( *listed ) == run->processFingerprint;
    }
    run->packWork = packResponse
                    || std::any_of( run->steps.cbegin(), run->steps.cend(),
                                    []( const ResponseRunStep& step ) {
                                        return !step.process && step.action.id >= PackItemIdBase;
                                    } );
    run->finalize = [ safeSession, response, captures, generation, packResponse,
                      packsUnchanged ]() {
        if ( !actionContextIsCurrent( safeSession, generation, true )
             || ( packResponse && !packsUnchanged() ) ) {
            LOG_DEBUG << "Response id=" << response.id << " skipped stale finalization";
            return;
        }

        if ( !response.response.comment.isEmpty() || response.response.linebreak ) {
            QStringList missing;
            QString comment = response.response.comment;
            if ( !captures.isEmpty() ) {
                comment = resolveTemplateString( comment, captures, &missing );
            }
            if ( response.response.timestamp ) {
                const auto timestamp = QDateTime::currentDateTime().toString( Qt::ISODateWithMs );
                comment = comment.isEmpty() ? timestamp
                                            : QStringLiteral( "%1 %2" ).arg( timestamp, comment );
            }

            QByteArray output;
            if ( !comment.isEmpty() ) {
                output.append( comment.toLatin1() );
                output.append( "\r\n" );
            }
            if ( response.response.linebreak ) {
                output.append( "\r\n" );
            }
            safeSession->appendToFile( output );
        }

        if ( response.response.stopCommunication ) {
            safeSession->closeConnection();
        }
    };

    // The steps that have no wait run now (a failure is the caller's error); the rest, and the
    // finalization, follow one after the other.
    const auto firstWait = run->steps.isEmpty() ? 0 : run->steps.first().delay;
    if ( firstWait > 0 ) {
        QTimer::singleShot( firstWait, Qt::PreciseTimer, safeSession.data(),
                            [ run ]() { runResponseSteps( run, 0, nullptr ); } );
        return true;
    }
    return runResponseSteps( run, 0, errorMessage );
}
