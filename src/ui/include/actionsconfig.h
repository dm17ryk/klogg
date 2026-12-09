#pragma once

#include <QByteArray>
#include <QJsonValue>
#include <QMap>
#include <QRegularExpression>
#include <QString>
#include <QStringList>
#include <QVariantMap>
#include <QVector>

class QJsonObject;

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

// What a response step does (#259): send a saved action (by its id) or an inline sequence of its
// own, or start a program (#259b). Unknown (#322): a step whose kind this CILogg does not know (a
// later version's, or a typo) in the actions file; it is kept as written and refuses its response.
enum class ResponseStepKind { Action, Inline, Process, Unknown };
QString responseStepKindToString( ResponseStepKind kind );
ResponseStepKind responseStepKindFromString( const QString& text, bool* ok = nullptr );
// #323: a response step's delay_ms, read the same way for every step kind and from every source
// (the actions file, a definition map; the pack check uses the same rule): a whole number of
// milliseconds from 0 up to the largest int. An absent value (undefined) is 0 and fine. Anything
// else (text such as "500", a fraction, a negative number, null, a boolean) puts 0 in `delayMs`
// and returns false.
bool readResponseStepDelay( const QJsonValue& value, int* delayMs );

// Which lines of a process step's output are kept (#259b): every line while the pattern is empty;
// else the lines it matches (or, inverted, those it does not), each whole or, with a group (its
// number or name), only that group's text.
struct ResponseProcessFilter {
    QString pattern;
    bool invert = false;
    bool caseInsensitive = false;
    QString group;
};

// A step that starts a program (#259b). Each argument may use the match placeholders; the
// arguments go to the program as a list, never through a shell. The program and the working
// directory are taken as written: a placeholder there would let the log choose what runs, so they
// may hold none (independent review of #259b).
struct ResponseProcessStep {
    static constexpr int DefaultTimeoutMs = 30000;

    QString program;
    QStringList arguments;
    QString workingDirectory;
    // The run goes on after the program exits (or after timeoutMs, when it is killed and the step
    // fails; 0 waits without a limit), else at once.
    bool wait = true;
    int timeoutMs = DefaultTimeoutMs;
    bool capture = false;
    bool captureStderr = false;
    ResponseProcessFilter filter;
    // A failure (a start that fails, an exit code other than 0, a timeout) ends the run.
    bool stopOnFailure = false;
    // #259c: where the kept output lines go besides the Responses log (which always gets them),
    // while the output is captured: the CILogg tab of this name (empty: none; the "Process output"
    // choice is responseProcessDefaultOutputTab()), and a marker in the tab whose line fired.
    QString outputTab;
    bool outputMarker = false;
    // #259b review round 6: the step's object as the actions file (or a definition map) held it,
    // kept when the fields above do not carry all of it: the safety rules refuse the step, it has
    // no program, or it holds a field this CILogg does not know or could not read. A save writes
    // it back as it was while the fields are still the ones read from it (sourceFields, their
    // processStepToVariantMap form), so a save never loses the step, nor the guard it is, nor
    // what a newer CILogg wrote; once the step is edited it is written from its fields. Empty for
    // a step the fields carry whole.
    QVariantMap source;
    QVariantMap sourceFields;
};

// The output line a filter keeps, in `kept` (the whole line, or its group's text), or false.
bool responseProcessFilterKeeps( const ResponseProcessFilter& filter, const QString& line,
                                 QString* kept );
// The same with the filter's expression compiled once (responseProcessFilterRegex), for a
// program's every output line.
QRegularExpression responseProcessFilterRegex( const ResponseProcessFilter& filter );
bool responseProcessFilterKeeps( const ResponseProcessFilter& filter,
                                 const QRegularExpression& regex, const QString& line,
                                 QString* kept );
// The tab name of the "Process output" choice of a process step's output tab (#259c).
QString responseProcessDefaultOutputTab();
// Why `name` may not name a process step's output tab (#259c), or an empty string: an empty name
// (no tab) is fine; else it must hold something other than spaces, at most
// processstep::MaxOutputTabNameChars characters and no control or invisible format character.
QString responseProcessOutputTabRefusal( const QString& name );
// Whether `text` holds a placeholder (anything from "${").
bool responseProcessTextHasPlaceholder( const QString& text );
// Whether `program` parses its own arguments as a command line (processstep::parsesOwnArguments):
// cmd / cmd.exe, or a batch file (.bat or .cmd, which Windows runs through cmd.exe), any case,
// after trailing dots and spaces are stripped. QProcess does not quote for cmd.exe's rules, so
// text from the log could add commands there.
bool responseProcessProgramParsesOwnArguments( const QString& program );
// Why a process step may not run as written (no program, a placeholder in its program or working
// directory, a quote or a colon other than the drive's in its program, a shape Windows rewrites,
// or a command interpreter with a placeholder in its arguments), or an empty string. The
// validation and the runtime refuse such a step, and the actions file parser keeps it with a
// warning (review round 6) so the runtime refuses its whole response; the pack check uses the
// same rule (processstepsafety.h).
QString responseProcessStepRefusal( const ResponseProcessStep& process );
struct ResponseDefinition;
// #259b review round 6: why `response` may not run at all, or an empty string: the first of its
// process steps the safety rules refuse ("step <n> (<program>): <reason>"), or (#322) the first
// step of a kind this CILogg does not know ("step <n>: unknown kind '<kind>'"). Such a response runs
// none of its steps, earlier ones included: the step may be the guard the others depend on.
QString responseProcessRefusal( const ResponseDefinition& response );
// Keeps `source` (a process step's object, as read) on `process`, with the fields it was read as.
void keepResponseProcessStepSource( ResponseProcessStep* process, const QVariantMap& source );
// #259b review round 7: the one reader of a process step's object, for the actions file and for a
// definition map (Commander, the CLI, Python, the JSON view, a pack form, the pack edit prompt)
// alike, so every path decodes a step the same: its fields (each with its default when absent),
// and its source (keepResponseProcessStepSource) when the fields do not carry the object whole.
// Each property this CILogg does not know, and each one of the wrong type (a string where a flag,
// a number or a list of strings belongs), is added to `problems` as "<what> for <context>" and
// keeps its default. A step the safety rules refuse (responseProcessStepRefusal) keeps its source
// too, without a problem: the caller says why it may not run. The actions file loader takes the
// problems as warnings and keeps the step; an interactive input takes them as errors and saves
// nothing (responseDefinitionFromVariantMap).
void readResponseProcessStep( const QJsonObject& object, ResponseProcessStep* out,
                              QStringList* problems, const QString& context );
// Gives `edited` the source of `original` when the edit left every field as it was, so an
// editor that rebuilds a step does not drop what only the source holds.
void carryResponseProcessStepSource( ResponseProcessStep* edited,
                                     const ResponseProcessStep& original );
// `text` with each ${name} replaced by its value; a name without one is added to `missing` and
// left as it is. Only the ${name} form: an argument may hold braces of its own.
QString resolveResponseProcessText( const QString& text, const QMap<QString, QString>& values,
                                    QStringList* missing = nullptr );

struct ResponseActionStep {
    int actionId = -1;
    // Counted from the previous step (or from the match for the first step).
    int delayMs = 0;
    QVariantMap parameters{};
    // E16c3: the configuration pack action it runs as "<pack-id>/<local-id>", the same on every
    // PC ("pack_action"); empty for the user's own action. actionId is that action's run-time id
    // here, or none while no enabled pack has it.
    QString packAction{};
    // An Inline step sends inlineAction (with the match's captures substituted) and a Process
    // step starts `process`; neither has an action id, parameters or pack action. Each kind
    // ignores the other kinds' fields.
    ResponseStepKind kind = ResponseStepKind::Action;
    ActionSequence inlineAction{};
    ResponseProcessStep process{};
    // #322: an Unknown step's object as the actions file held it, written back unchanged.
    QVariantMap unknownSource{};

    bool isInline() const
    {
        return kind == ResponseStepKind::Inline;
    }
    bool isProcess() const
    {
        return kind == ResponseStepKind::Process;
    }
    // Whether it runs a saved action (and so links to one).
    bool runsAction() const
    {
        return kind == ResponseStepKind::Action;
    }
    bool isUnknown() const
    {
        return kind == ResponseStepKind::Unknown;
    }
    // The kind an Unknown step's object names, as written (a string, or a JSON value).
    QString unknownKindText() const;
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
    // A match while a program an earlier run of this response started (on the same tab) still
    // runs starts no new run (#259b).
    bool skipIfRunning = false;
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
// A process step (#259b), as a response and the step editor check it: a program, a timeout of 0
// or more, a filter pattern that compiles, and an output tab name it may have (#259c).
bool validateResponseProcessStep( const ResponseProcessStep& process,
                                  QString* errorMessage = nullptr );
void normalizeActionDefinitions( QVector<ActionDefinition>* actions );
void normalizeResponseDefinitions( QVector<ResponseDefinition>* responses );
// The steps a response runs, in order: its steps, after a legacy inline action that is not yet
// normalized into them (#259).
QVector<ResponseActionStep> effectiveResponseSteps( const ResponseActionDefinition& response );
// Sets hasActionId and actionId from the first Action-kind step (none clears them).
void syncResponseActionId( ResponseActionDefinition* response );
// Whether the response can only be written with step kinds (actions file version 5): an inline
// step that is not the first step, a first inline step with a delay, more than one inline step, a
// process step, or "skip_if_running". Every other response is written in the legacy form older
// CILogg reads (version 4).
bool responseNeedsStepKinds( const ResponseDefinition& response );
// The programs a response's process steps start, in step order (#259b); empty when it has none.
QStringList responseProcessPrograms( const ResponseDefinition& response );
// `text` in double quotes, as the approval questions show an argument (#259b review round 3): '\'
// and '"' escaped with '\', a line break, a carriage return and a tab as \n, \r and \t, and any
// other control or formatting character (a right-to-left override, say) as \xNN or \uNNNN.
QString responseProcessQuotedText( const QString& text );
// A program or a working directory as the questions show it: as written, or quoted and escaped as
// above when it holds a quote or a control or formatting character.
QString responseProcessShownPath( const QString& path );
// One line per process step: its program, its arguments (each quoted and escaped) and its working
// directory, as the approval questions show them (independent review of #259b).
QStringList responseProcessCommands( const ResponseDefinition& response );
// A hash of what the response's process steps start (program, arguments, working directory), or
// an empty string when it has none: an approval to run them holds while it is the same (#259b).
QString responseProcessFingerprint( const ResponseDefinition& response );
// The actions file version for these responses: 5 when one needs step kinds, else 4.
int actionsFileVersionFor( const QVector<ResponseDefinition>& responses );
QVariantMap actionDefinitionToVariantMap( const ActionDefinition& action );
QVariantMap responseDefinitionToVariantMap( const ResponseDefinition& response );
ActionDefinition actionDefinitionFromVariantMap( const QVariantMap& map,
                                                QString* errorMessage = nullptr );
// A response from a definition map: Commander / CLI / Python create_response and update_response,
// the response editor's JSON view, a pack response's form and the pack edit prompt. Its process
// steps are read by readResponseProcessStep, as the actions file is; a property one of them does
// not know or holds with the wrong type sets `errorMessage` naming it (#259b review round 7), and
// the caller saves nothing. The step is still decoded as a file load would decode it.
ResponseDefinition responseDefinitionFromVariantMap( const QVariantMap& map,
                                                    QString* errorMessage = nullptr );
