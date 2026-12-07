// The response editor's steps (#259): saved-action and inline steps, each with its own delay.
#include <catch2/catch.hpp>

#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QLineEdit>
#include <QMessageBox>
#include <QTest>
#include <QDialog>
#include <QDialogButtonBox>
#include <QElapsedTimer>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSpinBox>
#include <QTableWidget>
#include <QTimer>
#include <functional>
#include <limits>

#include <QLabel>
#include <QTableView>
#include <algorithm>

#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTemporaryDir>

#include "actionsmanager.h"
#include "actionsrepository.h"
#include "actionsresponseswindow.h"
#include "responseeditdialog.h"
#include "responseslog.h"

namespace {
// Runs `step` once the modal window named `objectName` is open (the step dialog runs its own
// loop); gives up after ten seconds, so a dialog that never opens fails the checks, not the run.
void whenOpen( const QString& objectName, std::function<void( QWidget* )> step )
{
    auto* timer = new QTimer;
    auto* clock = new QElapsedTimer;
    clock->start();
    timer->setInterval( 20 );
    QObject::connect( timer, &QTimer::timeout, [ timer, clock, objectName, step ] {
        auto* widget = QApplication::activeModalWidget();
        const bool found = widget && widget->objectName() == objectName;
        if ( found || clock->elapsed() > 10000 ) {
            timer->stop();
            timer->deleteLater();
            delete clock;
            if ( found ) {
                step( widget );
            }
        }
    } );
    timer->start();
}

template <typename T>
T* childOf( QWidget* parent, const char* name )
{
    auto* found = parent->findChild<T*>( QString::fromLatin1( name ) );
    REQUIRE( found );
    return found;
}

void selectData( QComboBox* combo, const QString& data )
{
    const auto index = combo->findData( data );
    REQUIRE( index >= 0 );
    combo->setCurrentIndex( index );
}

// Fills the open step dialog and accepts it.
void fillInlineStep( QWidget* dialog, const QString& value, int delayMs, bool* opened )
{
    *opened = true;
    selectData( childOf<QComboBox>( dialog, "responseStepKindCombo" ), QStringLiteral( "inline" ) );
    selectData( childOf<QComboBox>( dialog, "responseStepInlineTypeCombo" ),
                QStringLiteral( "hexString" ) );
    childOf<QPlainTextEdit>( dialog, "responseStepInlineValueEdit" )->setPlainText( value );
    childOf<QSpinBox>( dialog, "responseStepDelaySpin" )->setValue( delayMs );
    qobject_cast<QDialog*>( dialog )->accept();
}

void fillActionStep( QWidget* dialog, int actionId, int delayMs, bool* opened )
{
    *opened = true;
    selectData( childOf<QComboBox>( dialog, "responseStepKindCombo" ), QStringLiteral( "action" ) );
    auto* actions = childOf<QComboBox>( dialog, "responseStepActionCombo" );
    const auto index = actions->findData( actionId );
    REQUIRE( index >= 0 );
    actions->setCurrentIndex( index );
    childOf<QSpinBox>( dialog, "responseStepDelaySpin" )->setValue( delayMs );
    qobject_cast<QDialog*>( dialog )->accept();
}
} // namespace

TEST_CASE( "The response editor edits saved-action and inline steps as one list (#259)",
           "[actions][ui][responses]" )
{
    ActionDefinition saved;
    saved.id = 41;
    saved.name = QStringLiteral( "Saved command" );
    saved.sequence.value = QStringLiteral( "SAVED" );

    // A legacy response: its inline action and one saved-action step.
    ResponseDefinition legacy;
    legacy.id = 9;
    legacy.name = QStringLiteral( "Legacy" );
    legacy.match.value = QStringLiteral( "READY" );
    legacy.response.hasInlineAction = true;
    legacy.response.inlineAction.value = QStringLiteral( "FIRST ${1}" );
    legacy.response.steps = { { saved.id, 100 } };
    legacy.response.hasActionId = true;
    legacy.response.actionId = saved.id;

    ResponseEditDialog dialog;
    dialog.setResponse( legacy, { saved } );
    dialog.show();

    // The legacy inline action is the first step, without a delay.
    auto* table = childOf<QTableWidget>( &dialog, "responseStepsTable" );
    REQUIRE( table->rowCount() == 2 );
    CHECK( table->item( 0, 0 )->text() == QStringLiteral( "Inline (String): FIRST ${1}" ) );
    CHECK( table->item( 0, 1 )->text() == QStringLiteral( "0" ) );
    CHECK( table->item( 1, 0 )->text() == QStringLiteral( "Saved command (41)" ) );
    CHECK( table->item( 1, 1 )->text() == QStringLiteral( "100" ) );

    // Add an inline step and then a saved-action step through the step dialog.
    bool opened = false;
    whenOpen( QStringLiteral( "responseStepDialog" ), [ &opened ]( QWidget* stepDialog ) {
        CHECK( stepDialog->windowTitle() == QStringLiteral( "Response Step" ) );
        fillInlineStep( stepDialog, QStringLiteral( "AA BB" ), 250, &opened );
    } );
    childOf<QPushButton>( &dialog, "responseAddStepButton" )->click();
    REQUIRE( opened );
    REQUIRE( table->rowCount() == 3 );
    CHECK( table->item( 2, 0 )->text() == QStringLiteral( "Inline (Hex): AA BB" ) );

    opened = false;
    whenOpen( QStringLiteral( "responseStepDialog" ), [ &opened, &saved ]( QWidget* stepDialog ) {
        fillActionStep( stepDialog, saved.id, 30, &opened );
    } );
    childOf<QPushButton>( &dialog, "responseAddStepButton" )->click();
    REQUIRE( opened );
    REQUIRE( table->rowCount() == 4 );

    // Move the new inline step (row 2) up, before the first saved-action step.
    table->selectRow( 2 );
    childOf<QPushButton>( &dialog, "responseMoveStepUpButton" )->click();
    CHECK( table->item( 1, 0 )->text() == QStringLiteral( "Inline (Hex): AA BB" ) );

    static_cast<QDialog&>( dialog ).accept(); // QDialog::accept is public; the override validates.
    CHECK( dialog.result() == QDialog::Accepted );
    const auto response = dialog.response().response;
    CHECK_FALSE( response.hasInlineAction );
    CHECK( response.hasActionId );
    CHECK( response.actionId == saved.id );
    REQUIRE( response.steps.size() == 4 );
    CHECK( response.steps.at( 0 ).isInline() );
    CHECK( response.steps.at( 0 ).inlineAction.value == QStringLiteral( "FIRST ${1}" ) );
    CHECK( response.steps.at( 0 ).delayMs == 0 );
    CHECK( response.steps.at( 1 ).isInline() );
    CHECK( response.steps.at( 1 ).inlineAction.type == ActionSequenceType::HexString );
    CHECK( response.steps.at( 1 ).inlineAction.value == QStringLiteral( "AA BB" ) );
    CHECK( response.steps.at( 1 ).delayMs == 250 );
    CHECK_FALSE( response.steps.at( 2 ).isInline() );
    CHECK( response.steps.at( 2 ).actionId == saved.id );
    CHECK( response.steps.at( 2 ).delayMs == 100 );
    CHECK_FALSE( response.steps.at( 3 ).isInline() );
    CHECK( response.steps.at( 3 ).actionId == saved.id );
    CHECK( response.steps.at( 3 ).delayMs == 30 );
}

TEST_CASE( "An inline response step can be added before any saved action exists (#259)",
           "[actions][ui][responses]" )
{
    ResponseDefinition response;
    response.id = 3;
    response.name = QStringLiteral( "No actions yet" );
    response.match.value = QStringLiteral( "BOOT" );

    ResponseEditDialog dialog;
    dialog.setResponse( response, {} );
    dialog.show();

    bool opened = false;
    bool savedKindAccepted = true;
    whenOpen( QStringLiteral( "responseStepDialog" ),
              [ &opened, &savedKindAccepted ]( QWidget* stepDialog ) {
                  // A saved-action step has nothing to link: it cannot be accepted.
                  auto* kind = childOf<QComboBox>( stepDialog, "responseStepKindCombo" );
                  CHECK( kind->currentData().toString() == QStringLiteral( "inline" ) );
                  selectData( kind, QStringLiteral( "action" ) );
                  auto* buttons = stepDialog->findChild<QDialogButtonBox*>();
                  REQUIRE( buttons );
                  REQUIRE( buttons->button( QDialogButtonBox::Ok ) );
                  savedKindAccepted = buttons->button( QDialogButtonBox::Ok )->isEnabled();
                  fillInlineStep( stepDialog, QStringLiteral( "01" ), 0, &opened );
              } );
    childOf<QPushButton>( &dialog, "responseAddStepButton" )->click();
    REQUIRE( opened );
    CHECK_FALSE( savedKindAccepted );

    static_cast<QDialog&>( dialog ).accept(); // QDialog::accept is public; the override validates.
    CHECK( dialog.result() == QDialog::Accepted );
    const auto edited = dialog.response().response;
    REQUIRE( edited.steps.size() == 1 );
    CHECK( edited.steps.front().isInline() );
    CHECK_FALSE( edited.hasActionId );
}

TEST_CASE( "The response editor adds a process step and asks to allow its programs (#259b)",
           "[actions][ui][responses][process]" )
{
    const bool allow = GENERATE( true, false );
    CAPTURE( allow );
    ResponseDefinition response;
    response.id = 777;
    response.name = QStringLiteral( "Runs a tool" );
    response.match.value = QStringLiteral( "READY" );
    const auto forget = [ &response ] {
        auto none = response;
        none.response.steps.clear();
        ActionsManager::instance().approveProcesses( none );
    };
    forget();

    ResponseEditDialog dialog;
    dialog.setResponse( response, {} );
    dialog.show();

    bool opened = false;
    whenOpen( QStringLiteral( "responseStepDialog" ), [ &opened ]( QWidget* stepDialog ) {
        opened = true;
        selectData( childOf<QComboBox>( stepDialog, "responseStepKindCombo" ),
                    QStringLiteral( "process" ) );
        CHECK( childOf<QWidget>( stepDialog, "responseStepProcessPanel" )->isVisible() );
        childOf<QLineEdit>( stepDialog, "responseStepProcessProgram" )
            ->setText( QStringLiteral( "tool.exe" ) );
        childOf<QPlainTextEdit>( stepDialog, "responseStepProcessArguments" )
            ->setPlainText( QStringLiteral( "--port\n${port}\n\ntwo words\n" ) );
        childOf<QLineEdit>( stepDialog, "responseStepProcessWorkingDirectory" )
            ->setText( QStringLiteral( "C:/work" ) );
        childOf<QCheckBox>( stepDialog, "responseStepProcessWait" )->setChecked( true );
        // Any timeout the validation takes is kept, beyond a day too (independent review of
        // #259b: the box once clipped at 86,400,000).
        auto* timeout = childOf<QSpinBox>( stepDialog, "responseStepProcessTimeout" );
        CHECK( timeout->maximum() == std::numeric_limits<int>::max() );
        timeout->setValue( 100000000 );
        CHECK( timeout->value() == 100000000 );
        // The filter applies only to captured output.
        auto* pattern = childOf<QLineEdit>( stepDialog, "responseStepProcessFilterPattern" );
        CHECK_FALSE( pattern->isEnabled() );
        childOf<QCheckBox>( stepDialog, "responseStepProcessCapture" )->setChecked( true );
        CHECK( pattern->isEnabled() );
        childOf<QCheckBox>( stepDialog, "responseStepProcessCaptureStderr" )->setChecked( true );
        pattern->setText( QStringLiteral( "^OK (\\d+)" ) );
        childOf<QCheckBox>( stepDialog, "responseStepProcessFilterInvert" )->setChecked( false );
        childOf<QCheckBox>( stepDialog, "responseStepProcessFilterCaseInsensitive" )
            ->setChecked( true );
        childOf<QLineEdit>( stepDialog, "responseStepProcessFilterGroup" )
            ->setText( QStringLiteral( "1" ) );
        childOf<QCheckBox>( stepDialog, "responseStepProcessStopOnFailure" )->setChecked( true );
        childOf<QSpinBox>( stepDialog, "responseStepDelaySpin" )->setValue( 15 );
        qobject_cast<QDialog*>( stepDialog )->accept();
    } );
    childOf<QPushButton>( &dialog, "responseAddStepButton" )->click();
    REQUIRE( opened );
    auto* table = childOf<QTableWidget>( &dialog, "responseStepsTable" );
    REQUIRE( table->rowCount() == 1 );
    CHECK( table->item( 0, 0 )->text()
           == QStringLiteral( "Run: tool.exe --port ${port} two words" ) );
    childOf<QCheckBox>( &dialog, "responseSkipIfRunningCheck" )->setChecked( true );

    // Saving asks whether its programs may run.
    bool asked = false;
    whenOpen( QStringLiteral( "responseProcessApprovalBox" ), [ &asked, allow ]( QWidget* box ) {
        asked = true;
        auto* message = qobject_cast<QMessageBox*>( box );
        REQUIRE( message );
        CHECK( message->text().contains( QStringLiteral( "tool.exe" ) ) );
        // The full command: its arguments and its working directory too.
        CHECK( message->text().contains( QStringLiteral( "${port}" ) ) );
        CHECK( message->text().contains( QStringLiteral( "two words" ) ) );
        CHECK( message->text().contains( QStringLiteral( "C:/work" ) ) );
        message->button( allow ? QMessageBox::Yes : QMessageBox::No )->click();
    } );
    static_cast<QDialog&>( dialog ).accept(); // QDialog::accept is public; the override validates.
    CHECK( asked );
    // It is saved either way; only an allowed one runs its programs.
    CHECK( dialog.result() == QDialog::Accepted );
    const auto edited = dialog.response();
    CHECK( edited.response.skipIfRunning );
    REQUIRE( edited.response.steps.size() == 1 );
    const auto& step = edited.response.steps.front();
    REQUIRE( step.isProcess() );
    CHECK( step.delayMs == 15 );
    CHECK( step.process.program == QStringLiteral( "tool.exe" ) );
    CHECK( step.process.arguments
           == QStringList{ QStringLiteral( "--port" ), QStringLiteral( "${port}" ),
                           QStringLiteral( "two words" ) } );
    CHECK( step.process.workingDirectory == QStringLiteral( "C:/work" ) );
    CHECK( step.process.wait );
    CHECK( step.process.timeoutMs == 100000000 );
    CHECK( step.process.capture );
    CHECK( step.process.captureStderr );
    CHECK( step.process.filter.pattern == QStringLiteral( "^OK (\\d+)" ) );
    CHECK_FALSE( step.process.filter.invert );
    CHECK( step.process.filter.caseInsensitive );
    CHECK( step.process.filter.group == QStringLiteral( "1" ) );
    CHECK( step.process.stopOnFailure );
    // Review round 2: the dialog only reports the answer; nothing is stored before the save.
    CHECK( dialog.processesAllowed() == allow );
    CHECK_FALSE( ActionsManager::instance().processesApproved( edited ) );
    // The caller's save stores it, as the Responses window does.
    auto& manager = ActionsManager::instance();
    const auto ownResponses = manager.responses();
    const auto ownActions = manager.actions();
    QString error;
    REQUIRE( manager.createResponse( edited, &error, dialog.processesAllowed() ) );
    CHECK( manager.processesApproved( edited ) == allow );

    // Saved again unchanged once allowed: no question.
    if ( allow ) {
        ResponseEditDialog again;
        again.setResponse( edited, {} );
        // A watcher that ends with this scope (whenOpen's would outlive it and answer the next
        // test's question).
        bool askedAgain = false;
        QTimer watcher;
        watcher.setInterval( 20 );
        QObject::connect( &watcher, &QTimer::timeout, [ &askedAgain ] {
            auto* box = qobject_cast<QMessageBox*>( QApplication::activeModalWidget() );
            if ( box && box->objectName() == QStringLiteral( "responseProcessApprovalBox" ) ) {
                askedAgain = true;
                box->button( QMessageBox::No )->click();
            }
        } );
        watcher.start();
        static_cast<QDialog&>( again ).accept();
        CHECK( again.result() == QDialog::Accepted );
        QTest::qWait( 100 );
        CHECK_FALSE( askedAgain );
        CHECK_FALSE( again.processesAllowed() );
    }
    REQUIRE( manager.importFromDefinitions( ownActions, ownResponses ).ok );
    forget();
}

namespace {
ResponseDefinition processResponse( int id, const QStringList& arguments )
{
    ResponseDefinition response;
    response.id = id;
    response.name = QStringLiteral( "Runs a tool %1" ).arg( id );
    response.match.value = QStringLiteral( "READY" );
    ResponseActionStep step;
    step.kind = ResponseStepKind::Process;
    step.process.program = QStringLiteral( "tool.exe" );
    step.process.arguments = arguments;
    response.response.steps = { step };
    return response;
}
} // namespace

TEST_CASE( "The response editor keeps arguments one per line cannot show (#259b review round 3)",
           "[actions][ui][responses][process]" )
{
    // An empty argument, or one with a line break, from a file or Commander: an unrelated edit of
    // the step keeps them exactly, and the form shows them quoted and read only, with a note.
    const auto tricky = GENERATE( true, false );
    CAPTURE( tricky );
    const auto arguments = tricky ? QStringList{ QString(), QStringLiteral( "a\nb" ),
                                                 QStringLiteral( "x" ) }
                                  : QStringList{ QStringLiteral( "a" ), QStringLiteral( "two words" ) };
    const auto response = processResponse( 778, arguments );

    ResponseEditDialog dialog;
    dialog.setResponse( response, {} );
    dialog.show();
    auto* table = childOf<QTableWidget>( &dialog, "responseStepsTable" );
    REQUIRE( table->rowCount() == 1 );
    table->selectRow( 0 );

    bool opened = false;
    whenOpen( QStringLiteral( "responseStepDialog" ), [ &opened, tricky ]( QWidget* stepDialog ) {
        opened = true;
        auto* edit = childOf<QPlainTextEdit>( stepDialog, "responseStepProcessArguments" );
        auto* note = childOf<QLabel>( stepDialog, "responseStepProcessArgumentsNote" );
        CHECK( edit->isReadOnly() == tricky );
        CHECK( note->isVisible() == tricky );
        if ( tricky ) {
            CHECK( edit->toPlainText() == QStringLiteral( "\"\"\n\"a\\nb\"\n\"x\"" ) );
        }
        else {
            CHECK( edit->toPlainText() == QStringLiteral( "a\ntwo words" ) );
        }
        // An unrelated edit.
        childOf<QSpinBox>( stepDialog, "responseStepProcessTimeout" )->setValue( 1234 );
        qobject_cast<QDialog*>( stepDialog )->accept();
    } );
    childOf<QPushButton>( &dialog, "responseEditStepButton" )->click();
    REQUIRE( opened );

    // Saved: the arguments are the step's own, exactly. The approval question is answered No.
    whenOpen( QStringLiteral( "responseProcessApprovalBox" ), []( QWidget* box ) {
        qobject_cast<QMessageBox*>( box )->button( QMessageBox::No )->click();
    } );
    static_cast<QDialog&>( dialog ).accept(); // QDialog::accept is public; the override validates.
    CHECK( dialog.result() == QDialog::Accepted );
    const auto edited = dialog.response();
    REQUIRE( edited.response.steps.size() == 1 );
    CHECK( edited.response.steps.front().process.timeoutMs == 1234 );
    CHECK( edited.response.steps.front().process.arguments == arguments );
    CHECK( responseProcessFingerprint( edited ) == responseProcessFingerprint( response ) );

    // A one-per-line list the user edits is read from the text, as before.
    if ( !tricky ) {
        ResponseEditDialog again;
        again.setResponse( edited, {} );
        again.show();
        childOf<QTableWidget>( &again, "responseStepsTable" )->selectRow( 0 );
        opened = false;
        whenOpen( QStringLiteral( "responseStepDialog" ), [ &opened ]( QWidget* stepDialog ) {
            opened = true;
            childOf<QPlainTextEdit>( stepDialog, "responseStepProcessArguments" )
                ->setPlainText( QStringLiteral( "b\n\nthree words" ) );
            qobject_cast<QDialog*>( stepDialog )->accept();
        } );
        childOf<QPushButton>( &again, "responseEditStepButton" )->click();
        REQUIRE( opened );
        whenOpen( QStringLiteral( "responseProcessApprovalBox" ), []( QWidget* box ) {
            qobject_cast<QMessageBox*>( box )->button( QMessageBox::No )->click();
        } );
        static_cast<QDialog&>( again ).accept();
        REQUIRE( again.response().response.steps.size() == 1 );
        CHECK( again.response().response.steps.front().process.arguments
               == QStringList{ QStringLiteral( "b" ), QStringLiteral( "three words" ) } );
    }
}

TEST_CASE( "Duplicate approves the command it showed, not one changed while it asked "
           "(#259b review round 3)",
           "[actions][ui][responses][process]" )
{
    // The question runs a modal loop, in which Commander, the CLI, Python, MCP or an import can
    // replace the responses: the window asks about a value copy and approves that, never a
    // pointer into the manager that may dangle by then.
    auto& manager = ActionsManager::instance();
    const auto ownResponses = manager.responses();
    const auto ownActions = manager.actions();
    const bool removed = GENERATE( false, true );
    CAPTURE( removed );
    const auto source = processResponse( 1, { QStringLiteral( "--old" ) } );
    // The import forgets the approvals of every other id.
    REQUIRE( manager.importFromDefinitions( {}, { source } ).ok );
    const auto copyId = manager.nextResponseId();

    ActionsResponsesWindow window;
    auto* responsesTable = window.findChild<QTableView*>( QStringLiteral( "responsesTableView" ) );
    REQUIRE( responsesTable != nullptr );
    // The user's own response first (a pack's, if any, after it).
    REQUIRE( responsesTable->model()->rowCount() >= 1 );
    responsesTable->selectRow( 0 );

    bool asked = false;
    ResponseDefinition shown;
    whenOpen( QStringLiteral( "responseProcessApprovalBox" ),
              [ &asked, &shown, &manager, copyId, removed ]( QWidget* box ) {
                  asked = true;
                  auto* message = qobject_cast<QMessageBox*>( box );
                  REQUIRE( message );
                  CHECK( message->text().contains( QStringLiteral( "--old" ) ) );
                  const auto* copy = manager.findResponseById( copyId );
                  REQUIRE( copy != nullptr );
                  shown = *copy;
                  // Meanwhile the responses are replaced: the copy changed, or gone.
                  auto changed = shown;
                  changed.response.steps.front().process.arguments = { QStringLiteral( "--new" ) };
                  auto replaced = manager.responses();
                  replaced.erase( std::remove_if( replaced.begin(), replaced.end(),
                                                  [ copyId ]( const ResponseDefinition& candidate ) {
                                                      return candidate.id == copyId;
                                                  } ),
                                  replaced.end() );
                  if ( !removed ) {
                      replaced.append( changed );
                  }
                  REQUIRE( manager.importFromDefinitions( manager.actions(), replaced ).ok );
                  message->button( QMessageBox::Yes )->click();
              } );
    childOf<QPushButton>( &window, "duplicateResponseButton" )->click();
    REQUIRE( asked );
    REQUIRE( shown.id == copyId );

    if ( removed ) {
        // No approval is left for the id: a later response with it and the same command asks.
        CHECK( manager.findResponseById( copyId ) == nullptr );
        CHECK_FALSE( manager.processesApproved( shown ) );
    }
    else {
        // The stored approval is the command the user saw; the changed response is not approved.
        const auto* current = manager.findResponseById( copyId );
        REQUIRE( current != nullptr );
        CHECK( current->response.steps.front().process.arguments
               == QStringList{ QStringLiteral( "--new" ) } );
        CHECK_FALSE( manager.processesApproved( *current ) );
        CHECK( manager.processesApproved( shown ) );
    }
    REQUIRE( manager.importFromDefinitions( ownActions, ownResponses ).ok );
    for ( const auto id : { source.id, copyId } ) {
        auto none = processResponse( id, {} );
        none.response.steps.clear();
        manager.approveProcesses( none );
    }
}
TEST_CASE( "The approval question shows every space of a command (#259b review round 5)",
           "[actions][ui][responses][process]" )
{
    // Rich text folds "a     b" into "a b", so two different arguments could look the same: the
    // question is plain text, every space kept.
    ResponseDefinition response;
    response.id = 987501;
    response.name = QStringLiteral( "spaces" );
    ResponseActionStep step;
    step.kind = ResponseStepKind::Process;
    step.process.program = QStringLiteral( "tool.exe" );
    step.process.arguments = { QStringLiteral( "a     b" ), QStringLiteral( "<b>x</b>" ) };
    response.response.steps = { step };
    REQUIRE_FALSE( ActionsManager::instance().processesApproved( response ) );
    bool asked = false;
    whenOpen( QStringLiteral( "responseProcessApprovalBox" ), [ &asked ]( QWidget* box ) {
        asked = true;
        auto* message = qobject_cast<QMessageBox*>( box );
        REQUIRE( message );
        CHECK( message->textFormat() == Qt::PlainText );
        CHECK( message->text().contains( QStringLiteral( "tool.exe \"a     b\" \"<b>x</b>\"" ) ) );
        // What the label shows, as it shows it.
        auto* label = message->findChild<QLabel*>( QStringLiteral( "qt_msgbox_label" ) );
        REQUIRE( label );
        CHECK( label->textFormat() == Qt::PlainText );
        CHECK( label->text().contains( QStringLiteral( "\"a     b\"" ) ) );
        message->button( QMessageBox::No )->click();
    } );
    CHECK_FALSE( askResponseProcessApproval( nullptr, response, QStringLiteral( "Edit Response" ) ) );
    CHECK( asked );
}

namespace {
// Restores the actions and responses a test replaced.
class ScopedResponses {
  public:
    ScopedResponses()
        : actions_( ActionsManager::instance().actions() )
        , responses_( ActionsManager::instance().responses() )
    {
    }
    ~ScopedResponses()
    {
        CHECK( ActionsManager::instance().importFromDefinitions( actions_, responses_ ).ok );
    }
    ScopedResponses( const ScopedResponses& ) = delete;
    ScopedResponses& operator=( const ScopedResponses& ) = delete;

  private:
    QVector<ActionDefinition> actions_;
    QVector<ResponseDefinition> responses_;
};

// Imports an actions file (version 5) with response `id`, matching "READY", whose only step is
// `step`; the import saves it to the actions file.
void importProcessResponse( int id, const QJsonObject& step )
{
    QTemporaryDir folder;
    REQUIRE( folder.isValid() );
    const auto path = folder.filePath( QStringLiteral( "round7.json" ) );
    {
        QFile file( path );
        REQUIRE( file.open( QIODevice::WriteOnly ) );
        const QJsonObject response{
            { "id", id },
            { "name", QStringLiteral( "Round 7 response %1" ).arg( id ) },
            { "enabled", true },
            { "hidden", false },
            { "match", QJsonObject{ { "type", "string" }, { "value", "READY" } } },
            { "response", QJsonObject{ { "steps", QJsonArray{ step } } } } };
        file.write( QJsonDocument( QJsonObject{ { "version", 5 },
                                                { "actions", QJsonArray{} },
                                                { "responses", QJsonArray{ response } } } )
                        .toJson() );
    }
    const auto imported = ActionsManager::instance().importFromFile( path );
    REQUIRE( imported.ok );
    REQUIRE( ActionsManager::instance().findResponseById( id ) != nullptr );
}

// The first step of response `id` as the actions file on disk holds it, read back by the loader.
ResponseActionStep savedFirstStep( int id )
{
    const auto loaded = ActionsRepository().load();
    for ( const auto& response : loaded.responses ) {
        if ( response.id == id && !response.response.steps.isEmpty() ) {
            return response.response.steps.front();
        }
    }
    FAIL( "the response is not in the actions file" );
    return {};
}

// Answers the next message box (not the approval question) with OK, keeping its text.
void answerNextWarning( QString* text )
{
    auto* timer = new QTimer;
    auto* clock = new QElapsedTimer;
    clock->start();
    timer->setInterval( 20 );
    QObject::connect( timer, &QTimer::timeout, [ timer, clock, text ] {
        auto* box = qobject_cast<QMessageBox*>( QApplication::activeModalWidget() );
        const bool found = box != nullptr;
        if ( found || clock->elapsed() > 10000 ) {
            timer->stop();
            timer->deleteLater();
            delete clock;
            if ( found ) {
                *text = box->text();
                box->accept();
            }
        }
    } );
    timer->start();
}

void answerApprovalNo()
{
    whenOpen( QStringLiteral( "responseProcessApprovalBox" ), []( QWidget* box ) {
        qobject_cast<QMessageBox*>( box )->button( QMessageBox::No )->click();
    } );
}
} // namespace

TEST_CASE( "Apply in Edit as JSON refuses a lossy process step it did not change, and the file "
           "keeps it (#259b review round 7)",
           "[actions][ui][responses][process][responseeditdialog]" )
{
    // The JSON view once turned "wait": "false" into false and "timeout_ms": "abc" into 0, and
    // dropped an unknown filter key, on an Apply with no edit.
    ScopedResponses restore;
    const QJsonObject lossyStep{ { "kind", "process" },
                                 { "program", "tool.exe" },
                                 { "wait", "false" },
                                 { "timeout_ms", "abc" },
                                 { "filter", QJsonObject{ { "pattern", "x" }, { "later", true } } } };
    importProcessResponse( 7620, lossyStep );
    const auto original = savedFirstStep( 7620 ).process.source;
    REQUIRE( QJsonObject::fromVariantMap( original ) == lossyStep );

    ResponseEditDialog dialog;
    dialog.setResponse( *ActionsManager::instance().findResponseById( 7620 ), {} );
    dialog.show();
    QString refusal;
    bool shown = false;
    whenOpen( QStringLiteral( "jsonTextEditor" ), [ &refusal, &shown ]( QWidget* editor ) {
        auto* text = childOf<QPlainTextEdit>( editor, "jsonTextEditorText" );
        // The step as the file holds it.
        shown = text->toPlainText().contains( "\"later\"" )
                && text->toPlainText().contains( "\"abc\"" );
        answerNextWarning( &refusal );
        childOf<QPushButton>( editor, "jsonTextEditorApply" )->click();
        CHECK( editor->isVisible() );
        childOf<QPushButton>( editor, "jsonTextEditorCancel" )->click();
    } );
    childOf<QPushButton>( &dialog, "responseEditJsonButton" )->click();
    CHECK( shown );
    INFO( refusal.toStdString() );
    CHECK( refusal.contains( "wait" ) );
    CHECK( refusal.contains( "timeout_ms" ) );
    CHECK( refusal.contains( "filter property 'later'" ) );

    // OK in the form, and the save: the step in the file is as it was.
    answerApprovalNo();
    static_cast<QDialog&>( dialog ).accept(); // QDialog::accept is public; the override validates.
    REQUIRE( dialog.result() == QDialog::Accepted );
    QString error;
    REQUIRE( ActionsManager::instance().updateResponse( 7620, dialog.response(), &error ) );
    CHECK( QJsonObject::fromVariantMap( savedFirstStep( 7620 ).process.source ) == lossyStep );
}

TEST_CASE( "A response with a refused process step opens in Edit as JSON, and the step fixed there "
           "is saved (#259b review round 7)",
           "[actions][ui][responses][process][responseeditdialog]" )
{
    // Edit as JSON once validated the form first, so the step that kept the response from running
    // could not be fixed there.
    ScopedResponses restore;
    const QJsonObject refusedStep{ { "kind", "process" },
                                   { "program", "C:\\tools\\backup.bat." },
                                   { "wait", true },
                                   { "stop_on_failure", true } };
    importProcessResponse( 7621, refusedStep );
    REQUIRE_FALSE(
        responseProcessRefusal( *ActionsManager::instance().findResponseById( 7621 ) ).isEmpty() );

    ResponseEditDialog dialog;
    dialog.setResponse( *ActionsManager::instance().findResponseById( 7621 ), {} );
    dialog.show();
    bool opened = false;
    whenOpen( QStringLiteral( "jsonTextEditor" ), [ &opened ]( QWidget* editor ) {
        opened = true;
        auto* text = childOf<QPlainTextEdit>( editor, "jsonTextEditorText" );
        CHECK( text->toPlainText().contains( "backup.bat." ) );
        text->setPlainText( text->toPlainText().replace( "backup.bat.", "backup.exe" ) );
        childOf<QPushButton>( editor, "jsonTextEditorApply" )->click();
    } );
    childOf<QPushButton>( &dialog, "responseEditJsonButton" )->click();
    REQUIRE( opened );

    answerApprovalNo();
    static_cast<QDialog&>( dialog ).accept(); // QDialog::accept is public; the override validates.
    REQUIRE( dialog.result() == QDialog::Accepted );
    const auto fixed = dialog.response();
    REQUIRE( fixed.response.steps.size() == 1 );
    CHECK( fixed.response.steps.front().process.program == QStringLiteral( "C:\\tools\\backup.exe" ) );
    CHECK( fixed.response.steps.front().process.wait );
    CHECK( fixed.response.steps.front().process.stopOnFailure );
    CHECK( responseProcessRefusal( fixed ).isEmpty() );
    QString error;
    REQUIRE( ActionsManager::instance().updateResponse( 7621, fixed, &error ) );
    const auto saved = savedFirstStep( 7621 );
    CHECK( saved.process.program == QStringLiteral( "C:\\tools\\backup.exe" ) );
    CHECK( saved.process.source.isEmpty() );
    CHECK( responseProcessStepRefusal( saved.process ).isEmpty() );
}

TEST_CASE( "The Run program step edits where the kept output goes (#259c)",
           "[actions][ui][responses][process]" )
{
    const auto tabChoice = GENERATE( 0, 1, 2 ); // no tab, "Process output", a named tab
    CAPTURE( tabChoice );
    auto response = processResponse( 779, { QStringLiteral( "--all" ) } );
    ResponseEditDialog dialog;
    dialog.setResponse( response, {} );
    dialog.show();
    auto* table = childOf<QTableWidget>( &dialog, "responseStepsTable" );
    REQUIRE( table->rowCount() == 1 );
    table->selectRow( 0 );

    bool opened = false;
    whenOpen( QStringLiteral( "responseStepDialog" ), [ &opened, tabChoice ]( QWidget* stepDialog ) {
        opened = true;
        auto* tab = childOf<QComboBox>( stepDialog, "responseStepProcessOutputTab" );
        auto* name = childOf<QLineEdit>( stepDialog, "responseStepProcessOutputTabName" );
        auto* marker = childOf<QCheckBox>( stepDialog, "responseStepProcessOutputMarker" );
        auto* capture = childOf<QCheckBox>( stepDialog, "responseStepProcessCapture" );
        CHECK( childOf<QLabel>( stepDialog, "responseStepProcessOutputHint" )
                   ->text()
                   .contains( QStringLiteral( "${output}" ) ) );
        // Off by default, and only for captured output.
        CHECK( tab->currentData().toString() == QStringLiteral( "off" ) );
        CHECK_FALSE( marker->isChecked() );
        CHECK_FALSE( tab->isEnabled() );
        CHECK_FALSE( marker->isEnabled() );
        capture->setChecked( true );
        CHECK( tab->isEnabled() );
        CHECK( marker->isEnabled() );
        // The name only for a named tab.
        CHECK_FALSE( name->isEnabled() );
        selectData( tab, tabChoice == 0   ? QStringLiteral( "off" )
                         : tabChoice == 1 ? QStringLiteral( "default" )
                                          : QStringLiteral( "named" ) );
        CHECK( name->isEnabled() == ( tabChoice == 2 ) );
        if ( tabChoice == 2 ) {
            name->setText( QStringLiteral( "  Build log  " ) );
        }
        marker->setChecked( true );
        qobject_cast<QDialog*>( stepDialog )->accept();
    } );
    childOf<QPushButton>( &dialog, "responseEditStepButton" )->click();
    REQUIRE( opened );

    answerApprovalNo();
    static_cast<QDialog&>( dialog ).accept(); // QDialog::accept is public; the override validates.
    REQUIRE( dialog.result() == QDialog::Accepted );
    const auto edited = dialog.response();
    REQUIRE( edited.response.steps.size() == 1 );
    const auto& process = edited.response.steps.front().process;
    CHECK( process.capture );
    CHECK( process.outputMarker );
    const auto expectedTab = tabChoice == 0   ? QString()
                             : tabChoice == 1 ? QStringLiteral( "Process output" )
                                              : QStringLiteral( "Build log" );
    CHECK( process.outputTab == expectedTab );
    // The routing is no part of the approval: the same programs as before.
    CHECK( responseProcessFingerprint( edited ) == responseProcessFingerprint( response ) );

    // Opened again, the step shows its choice.
    ResponseEditDialog again;
    again.setResponse( edited, {} );
    again.show();
    childOf<QTableWidget>( &again, "responseStepsTable" )->selectRow( 0 );
    opened = false;
    whenOpen( QStringLiteral( "responseStepDialog" ),
              [ &opened, tabChoice ]( QWidget* stepDialog ) {
                  opened = true;
                  auto* tab = childOf<QComboBox>( stepDialog, "responseStepProcessOutputTab" );
                  CHECK( tab->currentData().toString()
                         == ( tabChoice == 0   ? QStringLiteral( "off" )
                              : tabChoice == 1 ? QStringLiteral( "default" )
                                               : QStringLiteral( "named" ) ) );
                  CHECK( childOf<QLineEdit>( stepDialog, "responseStepProcessOutputTabName" )
                             ->text()
                         == ( tabChoice == 2 ? QStringLiteral( "Build log" ) : QString() ) );
                  CHECK( childOf<QCheckBox>( stepDialog, "responseStepProcessOutputMarker" )
                             ->isChecked() );
                  qobject_cast<QDialog*>( stepDialog )->reject();
              } );
    childOf<QPushButton>( &again, "responseEditStepButton" )->click();
    REQUIRE( opened );
}

TEST_CASE( "The Responses window shows the Responses log, and Clear empties it (#259c)",
           "[actions][ui][responses]" )
{
    auto& log = ResponsesLog::instance();
    log.clear();
    log.append( 31, QStringLiteral( "Earlier" ), QStringLiteral( "fired on COM9" ) );
    ActionsResponsesWindow window;
    window.setResponsesOnly( true );
    window.show();
    auto* view = childOf<QPlainTextEdit>( &window, "responsesLogView" );
    CHECK( view->isReadOnly() );
    CHECK( view->isVisible() );
    CHECK( view->maximumBlockCount() == ResponsesLog::MaxEntries );
    // What the log held before the window opened, and what comes after.
    CHECK( view->toPlainText().contains( QStringLiteral( "[31 \"Earlier\"] fired on COM9" ) ) );
    log.append( 32, QStringLiteral( "Later" ), QStringLiteral( "step 1: hello" ), true );
    CHECK( view->toPlainText().contains( QStringLiteral( "[32 \"Later\"] | step 1: hello" ) ) );
    childOf<QPushButton>( &window, "clearResponsesLogButton" )->click();
    CHECK( view->toPlainText().isEmpty() );
    CHECK( log.entries().isEmpty() );
}
