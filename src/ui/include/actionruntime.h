#pragma once

#include <functional>

#include <QByteArray>
#include <QDateTime>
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
// `lineText` is the line that matched: process steps (#259b) get it as ${line}. `reported` (when
// given) is set when the response was not run for a reason it reports itself, once per response
// (a refused process step, programs not approved), so the caller does not log it on every line.
bool executeResponseDefinition( StreamSession* session,
                                const ResponseDefinition& response,
                                const QMap<QString, QString>& captures = {},
                                QString* errorMessage = nullptr,
                                const QString& lineText = {}, bool* reported = nullptr );
// #259c: the most characters ${output} holds. A later program gets it as an argument, and on
// Windows the whole command line (CreateProcess) holds at most 32767 characters, so it stays well
// below that, leaving room for the program and its other arguments (review of #259c).
constexpr qsizetype MaxProcessOutputPlaceholderChars = 8192;
// #259c review round 2: the longest command line a process step starts, as
// responseProcessCommandLineBound counts it, below the 32767 characters of a Windows command line.
// Several ${output} arguments can add up to more: such a step is refused, starting nothing.
constexpr qsizetype MaxProcessCommandLineChars = 32000;
// An upper bound of the command line QProcess builds for `program` and `arguments` on Windows:
// each argument may at worst double in length when quoted and escaped, plus its two quotes, and
// the program (quoted too) and a space before each argument.
qsizetype responseProcessCommandLineBound( const QString& program, const QStringList& arguments );
// ${output} as the steps after a waiting process step get it: the step's kept lines joined with
// "\n"; past MaxProcessOutputPlaceholderChars, only the last ones, from the first line that starts
// among them (or the last characters as they are, when no line starts there).
QString responseProcessOutputText( const QStringList& keptLines );
// The placeholders a response's process steps (#259b) resolve in their arguments (never in their
// program or working directory): the match's captures (${1}, ${name}), ${line}, ${match} (the
// matched text), ${port} (the tab's port or source), ${tab} (the tab: its capture file's name,
// else the port) and ${timestamp} (local time, ISO 8601 with milliseconds). A step after a
// waiting process step also gets ${output} and ${exit_code} (#259c, not listed here: they are
// resolved when that step runs).
QMap<QString, QString> responseProcessPlaceholders( const ResponseDefinition& response,
                                                    const QMap<QString, QString>& captures,
                                                    const QString& lineText,
                                                    const QString& port,
                                                    const QString& tab,
                                                    const QDateTime& time );
