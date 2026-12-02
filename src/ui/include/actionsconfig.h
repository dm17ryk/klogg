#pragma once

#include <QByteArray>
#include <QMap>
#include <QRegularExpression>
#include <QString>
#include <QStringList>
#include <QVariantMap>
#include <QVector>

struct ActionSequenceResult {
    bool ok = false;
    QByteArray bytes;
    QString error;
};

enum class ActionSequenceType { String, HexString };
QString actionSequenceTypeToString( ActionSequenceType type );
ActionSequenceType actionSequenceTypeFromString( const QString& text, bool* ok = nullptr );

enum class ResponseMatchType { String, HexString, Regex, Wildcard };
QString responseMatchTypeToString( ResponseMatchType type );
ResponseMatchType responseMatchTypeFromString( const QString& text, bool* ok = nullptr );

struct ActionChecksumDefinition {
    bool enabled = false;
    QString algorithm = QStringLiteral( "sum8" );
    QString placeholder = QStringLiteral( "${CHECKSUM}" );
};

struct ActionSequence {
    ActionSequenceType type = ActionSequenceType::String;
    QString value;
};

enum class ActionParameterType {
    Text,
    Integer,
    Decimal,
    Boolean,
    Choice,
    MultiChoice,
    Date,
    Time,
    DateTime,
    IpAddress,
    MacAddress,
    PhoneNumber,
    HexBytes
};
QString actionParameterTypeToString( ActionParameterType type );
ActionParameterType actionParameterTypeFromString( const QString& text, bool* ok = nullptr );

enum class ActionParameterPresentation { Automatic, TextBox, ComboBox, RadioButtons, CheckBoxes };
QString actionParameterPresentationToString( ActionParameterPresentation presentation );
ActionParameterPresentation actionParameterPresentationFromString( const QString& text,
                                                                   bool* ok = nullptr );

enum class ActionMultiValueMode { BitwiseOr, CommaSeparated, CustomSeparator };
QString actionMultiValueModeToString( ActionMultiValueMode mode );
ActionMultiValueMode actionMultiValueModeFromString( const QString& text, bool* ok = nullptr );

struct ActionParameterChoice {
    QString label;
    QVariant value;
};

struct ActionParameterDefinition {
    QString name;
    QString label;
    QString description;
    ActionParameterType type = ActionParameterType::Text;
    ActionParameterPresentation presentation = ActionParameterPresentation::Automatic;
    ActionMultiValueMode multiValueMode = ActionMultiValueMode::CommaSeparated;
    bool required = false;
    bool sensitive = false;
    bool remember = true;
    QVariant defaultValue;
    QVariant minimum;
    QVariant maximum;
    QVariant step;
    QString validationPattern;
    QString format;
    QString separator = QStringLiteral( "," );
    QString expression;
    QVector<ActionParameterChoice> choices;
};

struct ActionParameters {
    bool repeat = false;
    int delay = 0;
    int repeatCount = 1;
    int repeatInterval = 0;
    QStringList variableNames;
    QVector<ActionParameterDefinition> fields;
};

struct ActionDefinition {
    int id = -1;
    int order = 0;
    bool enabled = true;
    bool hidden = false;
    QString name;
    QString description;
    ActionSequence sequence;
    QString expression;
    ActionParameters parameters;
    ActionChecksumDefinition checksum;
};

struct ResponseMatchDefinition {
    ResponseMatchType type = ResponseMatchType::String;
    QString value;
    QRegularExpression compiled;
};

// What a response step sends (#259): a saved action (by its id) or an inline sequence of its own.
enum class ResponseStepKind { Action, Inline };
QString responseStepKindToString( ResponseStepKind kind );
ResponseStepKind responseStepKindFromString( const QString& text, bool* ok = nullptr );

struct ResponseActionStep {
    int actionId = -1;
    // Counted from the previous step (or from the match for the first step).
    int delayMs = 0;
    QVariantMap parameters{};
    // E16c3: the configuration pack action it runs as "<pack-id>/<local-id>", the same on every
    // PC ("pack_action"); empty for the user's own action. actionId is that action's run-time id
    // here, or none while no enabled pack has it.
    QString packAction{};
    // An Inline step sends inlineAction (with the match's captures substituted) and has no
    // action id, parameters or pack action; an Action step ignores inlineAction.
    ResponseStepKind kind = ResponseStepKind::Action;
    ActionSequence inlineAction{};

    bool isInline() const
    {
        return kind == ResponseStepKind::Inline;
    }
};

enum class ResponseParameterBindingSource { Legacy, Literal, Capture, Expression };

struct ResponseParameterBinding {
    ResponseParameterBindingSource source = ResponseParameterBindingSource::Legacy;
    QVariant value;
};

QString responseParameterBindingSourceToString( ResponseParameterBindingSource source );
ResponseParameterBindingSource responseParameterBindingSourceFromString( const QString& text,
                                                                          bool* ok = nullptr );
ResponseParameterBinding responseParameterBindingFromVariant( const QVariant& value,
                                                               QString* errorMessage = nullptr );
QVariant responseParameterBindingToVariant( const ResponseParameterBinding& binding );

struct ResponseActionDefinition {
    // These mirror the first Action-kind step (or none) once normalized.
    bool hasActionId = false;
    int actionId = -1;
    QVector<ResponseActionStep> steps;
    // The legacy inline action ("response.action"): normalization moves it into steps as the
    // first, Inline-kind step with no delay, so a normalized response has it false (#259).
    bool hasInlineAction = false;
    ActionSequence inlineAction;
    QString comment;
    bool linebreak = false;
    bool timestamp = false;
    bool snapshot = false;
    bool stopCommunication = false;
};

struct ResponseDefinition {
    int id = -1;
    int order = 0;
    bool enabled = true;
    bool hidden = false;
    QString name;
    QString description;
    ResponseMatchDefinition match;
    ResponseActionDefinition response;
};

struct ActionsParseResult {
    QVector<ActionDefinition> actions;
    QVector<ResponseDefinition> responses;
    QStringList errors;
    QStringList warnings;
};

ActionSequenceResult actionSequenceToBytes( const ActionSequence& sequence,
                                            const QMap<QString, QString>& substitutions = {},
                                            QStringList* missing = nullptr );
ActionSequenceResult actionDefinitionToBytes( const ActionDefinition& action,
                                              const QMap<QString, QString>& substitutions = {},
                                              QStringList* missing = nullptr );
ActionSequenceResult actionDefinitionToBytesWithParameters( const ActionDefinition& action,
                                                            const QVariantMap& values,
                                                            QStringList* missing = nullptr );
bool validateActionDefinition( const ActionDefinition& action, QString* errorMessage = nullptr );
bool validateResponseDefinition( const ResponseDefinition& response,
                                 QString* errorMessage = nullptr );
// An inline step's payload, as a response and the step editor check it: capture placeholders
// (${1}, ${name}, {name}) are allowed in hex, since they are substituted when it is sent.
bool validateResponseInlineStep( const QString& name, const ActionSequence& sequence,
                                 QString* errorMessage = nullptr );
void normalizeActionDefinitions( QVector<ActionDefinition>* actions );
void normalizeResponseDefinitions( QVector<ResponseDefinition>* responses );
// The steps a response runs, in order: its steps, after a legacy inline action that is not yet
// normalized into them (#259).
QVector<ResponseActionStep> effectiveResponseSteps( const ResponseActionDefinition& response );
// Sets hasActionId and actionId from the first Action-kind step (none clears them).
void syncResponseActionId( ResponseActionDefinition* response );
// Whether the response can only be written with step kinds (actions file version 5): an inline
// step that is not the first step, a first inline step with a delay, or more than one inline step.
// Every other response is written in the legacy form older CILogg reads (version 4).
bool responseNeedsStepKinds( const ResponseDefinition& response );
// The actions file version for these responses: 5 when one needs step kinds, else 4.
int actionsFileVersionFor( const QVector<ResponseDefinition>& responses );
QVariantMap actionDefinitionToVariantMap( const ActionDefinition& action );
QVariantMap responseDefinitionToVariantMap( const ResponseDefinition& response );
ActionDefinition actionDefinitionFromVariantMap( const QVariantMap& map,
                                                QString* errorMessage = nullptr );
ResponseDefinition responseDefinitionFromVariantMap( const QVariantMap& map,
                                                    QString* errorMessage = nullptr );
