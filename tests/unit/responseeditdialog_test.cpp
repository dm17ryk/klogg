// The response editor's steps (#259): saved-action and inline steps, each with its own delay.
#include <catch2/catch.hpp>

#include <QApplication>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QElapsedTimer>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSpinBox>
#include <QTableWidget>
#include <QTimer>
#include <functional>

#include "responseeditdialog.h"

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
