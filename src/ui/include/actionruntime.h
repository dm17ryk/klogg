#pragma once

#include <functional>

#include <QByteArray>
#include <QMap>
#include <QString>
#include <QVariantMap>

#include "actionsconfig.h"

class StreamSession;

struct ResponseMatchResult {
    bool matched = false;
    QMap<QString, QString> captures;
    QString lineText;
};

ResponseMatchResult matchResponseDefinition( const ResponseDefinition& response,
                                            const QByteArray& lineBytes,
                                            const QString& lineText = {} );
// Who asked for a send. Every caller states it: the action's initial delay applies only to
// automatic sends.
enum class ActionSendOrigin {
    // The user or a client asked for it (Send button, menu, parameter dialog, Commander).
    Manual,
    // A response scheduled it.
    Automatic
};

// How long the first send of `action` waits. A manual send goes out at once; only automatic
// sends (responses) wait for the action's initial delay.
int initialSendDelayMs( const ActionDefinition& action, ActionSendOrigin origin );
bool sendActionDefinition( StreamSession* session, const ActionDefinition& action,
                           ActionSendOrigin origin, const QVariantMap& parameters = {},
                           int stepIndex = -1, QString* errorMessage = nullptr );
// The same, for a response's steps (#259): when some of the action's sends are timed ones (its
// initial delay, its repeats), `lastSendDeferred` is set and `afterLastSend` runs once every timed
// send has run (sent, or cancelled; the caller checks whether to go on); otherwise every send
// went out before it returns and `afterLastSend` is not called. Each timed send also goes out only
// while `stillWanted` (when given) says so: the response's run as a whole may be cancelled.
bool sendActionDefinition( StreamSession* session, const ActionDefinition& action,
                           ActionSendOrigin origin, const QVariantMap& parameters, int stepIndex,
                           QString* errorMessage, bool* lastSendDeferred,
                           std::function<void()> afterLastSend,
                           std::function<bool()> stillWanted = {} );
bool executeResponseDefinition( StreamSession* session,
                                const ResponseDefinition& response,
                                const QMap<QString, QString>& captures = {},
                                QString* errorMessage = nullptr );
