#pragma once

#include <QList>

#include "commander.h"

class QWidget;
class QObject;

// A control only the person at the desk may operate, such as a grant to automation or the switch
// that sends typing to a device. Generic UI automation (invoke_action, activate_ui, set_ui) refuses
// it and everything inside it; get_ui still describes it.
inline constexpr char kUiUserOnlyProperty[] = "ciloggUserOnly";
bool isUiUserOnly( const QObject* object );

void queueUiActivation( QObject* object, const QString& keySequence = {},
                        const QVariantMap& gesture = {} );

// Extra roots are the owner's unparented auxiliary windows. Selectors are objectName
// (when unique) or an objectPath obtained from the latest get_ui result.
CommanderResult executeUiAutomation( QWidget* owner, const CommanderRequest& request,
                                     const QList<QWidget*>& extraRoots = {} );
