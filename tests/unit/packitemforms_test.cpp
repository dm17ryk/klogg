// A pack's action or response in the same form as the user's own, and Edit as JSON (#257).
#include <catch2/catch.hpp>

#include <QApplication>
#include <QCoreApplication>
#include <QDialogButtonBox>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QRegularExpression>
#include <QSettings>
#include <QTableWidget>
#include <QTemporaryDir>
#include <QTest>
#include <QTimer>
#include <functional>
#include <memory>

#include "actioneditdialog.h"
#include "highlighterset.h"
#include "jsontexteditor.h"
#include "packcanonical.h"
#include "packitemforms.h"
#include "pluginmanager.h"
#include "responseeditdialog.h"

using namespace cilogg::plugins;

namespace {
constexpr auto PackId = "org.example.actions";
const auto ActionPath = QStringLiteral( "actions/7.json" );
const auto ResponsePath = QStringLiteral( "responses/3.json" );

// Two actions and a response that runs both; the response has a field this CILogg does not know.
constexpr auto ActionsJson = R"json({ "version": 4,
  "actions": [ { "id": 3, "name": "Reset", "sequence": { "type": "string", "value": "reset\n" } },
               { "id": 7, "name": "Status", "sequence": { "type": "string", "value": "status\n" } } ],
  "responses": [ { "id": 3, "name": "After boot", "x_note": "kept",
                   "match": { "type": "string", "value": "boot done" },
                   "response": { "steps": [ { "action_id": 7, "delay_ms": 0 },
                                            { "action_id": 3, "delay_ms": 0 } ] } } ] })json";

// A pack of `version` with an actions file or a highlighters file (`kind`: "actions" or
// "highlights").
QString writePackage( const QString& folder, const QString& version = QStringLiteral( "1.0.0" ),
                      const QByteArray& document = ActionsJson,
                      const QString& kind = QStringLiteral( "actions" ) )
{
    REQUIRE( QDir().mkpath( folder ) );
    const auto file = kind == "actions" ? QStringLiteral( "actions.json" )
                                        : QStringLiteral( "highlights.conf" );
    const QJsonObject manifest{ { "id", PackId },
                                { "name", "Example actions" },
                                { "version", version },
                                { "protocol_version", 1 },
                                { "kind", "config-pack" },
                                { "pack_format", 1 },
                                { "content", QJsonObject{ { kind, file } } } };
    const auto write = [ &folder ]( const QString& name, const QByteArray& bytes ) {
        QFile written( folder + '/' + name );
        REQUIRE( written.open( QIODevice::WriteOnly ) );
        written.write( bytes );
    };
    write( "plugin.json", QJsonDocument( manifest ).toJson() );
    write( file, document );
    return folder;
}

void installPack( PluginManager& manager, const QString& folder )
{
    const auto started = manager.manage( "install", {}, { { "path", folder } } );
    REQUIRE( started.ok() );
    const auto jobId = started.payload.value( "jobId" ).toString();
    QElapsedTimer timer;
    timer.start();
    while ( timer.elapsed() < 20000 ) {
        QCoreApplication::processEvents( QEventLoop::AllEvents, 50 );
        const auto state = manager.job( jobId ).payload.value( "state" ).toString();
        if ( state == "completed" ) {
            return;
        }
        REQUIRE( ( state != "failed" && state != "cancelled" ) );
    }
    FAIL( "the install did not finish" );
}

pluginsui::Executor executorFor( PluginManager& manager )
{
    return [ &manager ]( const CommanderRequest& request ) {
        const auto result = manager.manage( request.pluginOperation, request.pluginId,
                                            request.pluginArguments );
        CommanderResult answer;
        answer.payload = result.payload;
        if ( !result.ok() ) {
            answer.code = CommanderResultCode::ExecutionFailed;
            answer.message = result.error;
        }
        return answer;
    };
}

// Runs `step` once a modal window matching `match` is open (dialogs run their own loop).
void whenModal( std::function<bool( QWidget* )> match, std::function<void( QWidget* )> step )
{
    auto* timer = new QTimer;
    auto* clock = new QElapsedTimer;
    clock->start();
    timer->setInterval( 20 );
    QObject::connect( timer, &QTimer::timeout, [ timer, clock, match, step ] {
        auto* widget = QApplication::activeModalWidget();
        const bool found = widget && match( widget );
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

void whenOpen( const QString& objectName, std::function<void( QWidget* )> step )
{
    whenModal( [ objectName ]( QWidget* widget ) { return widget->objectName() == objectName; },
               std::move( step ) );
}

// Answers the next message box with `answer` and keeps its text.
void answerNextMessageBox( QMessageBox::StandardButton answer, QString* text = nullptr )
{
    whenModal( []( QWidget* widget ) { return qobject_cast<QMessageBox*>( widget ) != nullptr; },
               [ answer, text ]( QWidget* widget ) {
                   auto* box = qobject_cast<QMessageBox*>( widget );
                   if ( text ) {
                       *text = box->text();
                   }
                   if ( auto* button = box->button( answer ) ) {
                       button->click();
                   }
                   else {
                       box->reject();
                   }
               } );
}

QPushButton* buttonIn( QWidget* window, const char* name )
{
    auto* found = window->findChild<QPushButton*>( name );
    REQUIRE( found );
    return found;
}

QPushButton* standardButton( QWidget* window, QDialogButtonBox::StandardButton which )
{
    auto* box = window->findChild<QDialogButtonBox*>();
    REQUIRE( box );
    REQUIRE( box->button( which ) );
    return box->button( which );
}

QLineEdit* nameField( QWidget* window, const char* name )
{
    auto* field = window->findChild<QLineEdit*>( name );
    REQUIRE( field );
    return field;
}

QJsonObject stored( PluginManager& manager, const QString& path )
{
    const auto content
        = manager.manage( "pack_read", PackId, { { "path", path } } ).payload[ "content" ].toString();
    return QJsonDocument::fromJson( content.toUtf8() ).object();
}

// The pack's own actions as the Responses window gives them: their ids in the pack.
QVector<ActionDefinition> packActions()
{
    ActionDefinition reset;
    reset.id = 3;
    reset.name = QStringLiteral( "Reset" );
    reset.sequence.value = QStringLiteral( "reset\n" );
    ActionDefinition status;
    status.id = 7;
    status.name = QStringLiteral( "Status" );
    status.sequence.value = QStringLiteral( "status\n" );
    return { reset, status };
}
} // namespace

TEST_CASE( "A form's edit of a pack item writes only what changed", "[packitemforms][E16]" )
{
    const QJsonObject item{
        { "id", 3 },
        { "name", "After boot" },
        { "x_note", "kept" },
        { "match", QJsonObject{ { "type", "string" }, { "value", "boot done" }, { "x", 1 } } },
        { "expression", "a" } };
    const QVariantMap before{
        { "id", 3 },
        { "name", "After boot" },
        { "enabled", true },
        { "match", QVariantMap{ { "type", "string" }, { "value", "boot done" } } },
        { "expression", "a" } };
    auto after = before;
    after[ "match" ] = QVariantMap{ { "type", "string" }, { "value", "boot finished" } };
    after.remove( "expression" );

    const auto edited = pluginsui::packItemWithEdit( item, before, after );
    // The edit, and only it: unknown keys stay, unchanged defaults are not added, a removed key
    // goes.
    CHECK( edited.value( "match" ).toObject().value( "value" ).toString() == "boot finished" );
    CHECK( edited.value( "match" ).toObject().value( "x" ).toInt() == 1 );
    CHECK( edited.value( "x_note" ).toString() == "kept" );
    CHECK_FALSE( edited.contains( "enabled" ) );
    CHECK_FALSE( edited.contains( "expression" ) );
    CHECK( pluginsui::packItemWithEdit( item, before, before ) == item );

    // In a list, a step changed in its place keeps the keys the form does not know, a moved one
    // stays as stored, and a new one is the form's (Codex review of #270).
    const QJsonObject withSteps{
        { "id", 3 },
        { "response",
          QJsonObject{ { "steps", QJsonArray{ QJsonObject{ { "action_id", 7 },
                                                           { "delay_ms", 0 },
                                                           { "x_extension", "a" } },
                                              QJsonObject{ { "action_id", 3 },
                                                           { "delay_ms", 0 },
                                                           { "x_extension", "b" } } } } } } };
    const auto step = []( int action, int delay ) {
        return QVariantMap{ { "action_id", action }, { "delay_ms", delay } };
    };
    const QVariantMap stepsBefore{
        { "id", 3 },
        { "response", QVariantMap{ { "steps", QVariantList{ step( 7, 0 ), step( 3, 0 ) } } } } };
    const auto stepsOf = []( const QJsonObject& object ) {
        return object.value( "response" ).toObject().value( "steps" ).toArray();
    };
    auto delayed = stepsBefore;
    delayed[ "response" ] = QVariantMap{ { "steps", QVariantList{ step( 7, 250 ), step( 3, 0 ) } } };
    auto steps = stepsOf( pluginsui::packItemWithEdit( withSteps, stepsBefore, delayed ) );
    REQUIRE( steps.size() == 2 );
    CHECK( steps.at( 0 ).toObject().value( "delay_ms" ).toInt() == 250 );
    CHECK( steps.at( 0 ).toObject().value( "x_extension" ).toString() == "a" );
    CHECK( steps.at( 1 ).toObject().value( "x_extension" ).toString() == "b" );

    auto moved = stepsBefore;
    moved[ "response" ]
        = QVariantMap{ { "steps", QVariantList{ step( 3, 0 ), step( 7, 0 ), step( 3, 10 ) } } };
    steps = stepsOf( pluginsui::packItemWithEdit( withSteps, stepsBefore, moved ) );
    REQUIRE( steps.size() == 3 );
    CHECK( steps.at( 0 ).toObject().value( "x_extension" ).toString() == "b" );
    CHECK( steps.at( 1 ).toObject().value( "x_extension" ).toString() == "a" );
    CHECK_FALSE( steps.at( 2 ).toObject().contains( "x_extension" ) );
    CHECK( steps.at( 2 ).toObject().value( "delay_ms" ).toInt() == 10 );

    // A new step inserted before the others takes no stored step's keys, and those keep theirs.
    auto inserted = stepsBefore;
    inserted[ "response" ]
        = QVariantMap{ { "steps", QVariantList{ step( 3, 10 ), step( 7, 0 ), step( 3, 0 ) } } };
    steps = stepsOf( pluginsui::packItemWithEdit( withSteps, stepsBefore, inserted ) );
    REQUIRE( steps.size() == 3 );
    CHECK_FALSE( steps.at( 0 ).toObject().contains( "x_extension" ) );
    CHECK( steps.at( 1 ).toObject().value( "x_extension" ).toString() == "a" );
    CHECK( steps.at( 2 ).toObject().value( "x_extension" ).toString() == "b" );

    // Of two equal steps, editing the first keeps each one's own keys.
    const QJsonObject twins{
        { "id", 3 },
        { "response",
          QJsonObject{ { "steps", QJsonArray{ QJsonObject{ { "action_id", 7 },
                                                           { "delay_ms", 0 },
                                                           { "x_extension", "first" } },
                                              QJsonObject{ { "action_id", 7 },
                                                           { "delay_ms", 0 },
                                                           { "x_extension", "second" } } } } } } };
    const QVariantMap twinsBefore{
        { "id", 3 },
        { "response", QVariantMap{ { "steps", QVariantList{ step( 7, 0 ), step( 7, 0 ) } } } } };
    auto twinEdited = twinsBefore;
    twinEdited[ "response" ]
        = QVariantMap{ { "steps", QVariantList{ step( 7, 100 ), step( 7, 0 ) } } };
    steps = stepsOf( pluginsui::packItemWithEdit( twins, twinsBefore, twinEdited ) );
    REQUIRE( steps.size() == 2 );
    CHECK( steps.at( 0 ).toObject().value( "x_extension" ).toString() == "first" );
    CHECK( steps.at( 0 ).toObject().value( "delay_ms" ).toInt() == 100 );
    CHECK( steps.at( 1 ).toObject().value( "x_extension" ).toString() == "second" );

    // Deleting the first of two equal steps with different keys: which one is left cannot be
    // known, so it takes neither's keys.
    auto twinDeleted = twinsBefore;
    twinDeleted[ "response" ] = QVariantMap{ { "steps", QVariantList{ step( 7, 0 ) } } };
    steps = stepsOf( pluginsui::packItemWithEdit( twins, twinsBefore, twinDeleted ) );
    REQUIRE( steps.size() == 1 );
    CHECK_FALSE( steps.at( 0 ).toObject().contains( "x_extension" ) );
    CHECK( steps.at( 0 ).toObject().value( "action_id" ).toInt() == 7 );

    // A step deleted and another added in its place (same length) takes none of its keys.
    auto replaced = stepsBefore;
    replaced[ "response" ] = QVariantMap{ { "steps", QVariantList{ step( 5, 0 ), step( 3, 0 ) } } };
    steps = stepsOf( pluginsui::packItemWithEdit( withSteps, stepsBefore, replaced ) );
    REQUIRE( steps.size() == 2 );
    CHECK_FALSE( steps.at( 0 ).toObject().contains( "x_extension" ) );
    CHECK( steps.at( 0 ).toObject().value( "action_id" ).toInt() == 5 );
    CHECK( steps.at( 1 ).toObject().value( "x_extension" ).toString() == "b" );

    // A changed step that also moved is the form's alone: no other step's keys.
    auto swapped = stepsBefore;
    swapped[ "response" ] = QVariantMap{ { "steps", QVariantList{ step( 3, 0 ), step( 7, 5 ) } } };
    steps = stepsOf( pluginsui::packItemWithEdit( withSteps, stepsBefore, swapped ) );
    REQUIRE( steps.size() == 2 );
    CHECK( steps.at( 0 ).toObject().value( "x_extension" ).toString() == "b" );
    CHECK_FALSE( steps.at( 1 ).toObject().contains( "x_extension" ) );
}

TEST_CASE( "A pack's response and action open in their form and save to the pack",
           "[packitemforms][E16]" )
{
    QTemporaryDir root;
    REQUIRE( root.isValid() );
    PluginManager manager( root.filePath( "data" ), root.filePath( "none" ) );
    installPack( manager, writePackage( root.filePath( "package" ) ) );
    const auto executor = executorFor( manager );
    const auto original = stored( manager, ResponsePath );
    REQUIRE( original.value( "name" ).toString() == "After boot" );

    // The response's form shows the pack, its linked actions by their names in the pack, and OK
    // saves the edit as the pack's item.
    bool noted = false;
    QStringList linked;
    whenOpen( "responseEditDialog", [ & ]( QWidget* dialog ) {
        auto* note = dialog->findChild<QLabel*>( "responseEditNote" );
        noted = note && !note->isHidden() && note->text().contains( "Example actions" );
        auto* steps = dialog->findChild<QTableWidget*>();
        REQUIRE( steps );
        for ( int row = 0; row < steps->rowCount(); ++row ) {
            linked << steps->item( row, 0 )->text();
        }
        CHECK( buttonIn( dialog, "packItemHistoryButton" )->isVisible() );
        CHECK( buttonIn( dialog, "packItemResetButton" )->isVisible() );
        CHECK( buttonIn( dialog, "responseEditJsonButton" )->isVisible() );
        nameField( dialog, "responseNameEdit" )->setText( "After boot, edited" );
        standardButton( dialog, QDialogButtonBox::Ok )->click();
    } );
    pluginsui::editPackResponse( nullptr, executor, PackId, "Example actions", ResponsePath,
                                 packActions() );
    CHECK( noted );
    REQUIRE( linked.size() == 2 );
    CHECK( linked.at( 0 ).contains( "Status" ) );
    CHECK( linked.at( 1 ).contains( "Reset" ) );
    auto edited = stored( manager, ResponsePath );
    CHECK( edited.value( "name" ).toString() == "After boot, edited" );
    // Only the name changed: the steps run the pack's actions by their ids in the pack, the field
    // this CILogg does not know stays, and no defaults were added.
    CHECK( edited.value( "x_note" ).toString() == "kept" );
    CHECK( edited.value( "response" ) == original.value( "response" ) );
    CHECK_FALSE( edited.contains( "enabled" ) );
    CHECK( manager.manage( "pack_edits", PackId, {} ).payload[ "files" ].toList().size() == 1 );

    // Reset to Pack Version (after asking) shows the pack's version in the form and stores it.
    QString shownName;
    whenOpen( "responseEditDialog", [ & ]( QWidget* dialog ) {
        CHECK( nameField( dialog, "responseNameEdit" )->text() == "After boot, edited" );
        answerNextMessageBox( QMessageBox::Yes );
        buttonIn( dialog, "packItemResetButton" )->click();
        shownName = nameField( dialog, "responseNameEdit" )->text();
        standardButton( dialog, QDialogButtonBox::Cancel )->click();
    } );
    pluginsui::editPackResponse( nullptr, executor, PackId, "Example actions", ResponsePath,
                                 packActions() );
    CHECK( shownName == "After boot" );
    CHECK( stored( manager, ResponsePath ) == original );

    // History lists the item's versions; a revert loads it into the form.
    int versions = 0;
    whenOpen( "responseEditDialog", [ & ]( QWidget* dialog ) {
        whenOpen( "packHistoryDialog", [ & ]( QWidget* history ) {
            auto* list = history->findChild<QListWidget*>( "packHistoryList" );
            REQUIRE( list );
            versions = list->count();
            buttonIn( history, "packHistoryClose" )->click();
        } );
        buttonIn( dialog, "packItemHistoryButton" )->click();
        standardButton( dialog, QDialogButtonBox::Cancel )->click();
    } );
    pluginsui::editPackResponse( nullptr, executor, PackId, "Example actions", ResponsePath,
                                 packActions() );
    CHECK( versions >= 2 );

    // A refused save (here a response that runs an action the pack does not have) says why and
    // keeps the form open with the edit.
    QString refusal;
    bool stillOpen = false;
    whenOpen( "responseEditDialog", [ & ]( QWidget* dialog ) {
        whenOpen( "jsonTextEditor", []( QWidget* editor ) {
            auto* text = editor->findChild<QPlainTextEdit*>( "jsonTextEditorText" );
            REQUIRE( text );
            auto json = text->toPlainText();
            json.replace( QRegularExpression( "\"action_id\": 7" ), "\"action_id\": 9" );
            text->setPlainText( json );
            buttonIn( editor, "jsonTextEditorApply" )->click();
        } );
        buttonIn( dialog, "responseEditJsonButton" )->click();
        answerNextMessageBox( QMessageBox::Ok, &refusal );
        whenOpen( "responseEditDialog", [ &stillOpen ]( QWidget* again ) {
            stillOpen = true;
            standardButton( again, QDialogButtonBox::Cancel )->click();
        } );
        standardButton( dialog, QDialogButtonBox::Ok )->click();
    } );
    pluginsui::editPackResponse( nullptr, executor, PackId, "Example actions", ResponsePath,
                                 packActions() );
    CHECK_FALSE( refusal.isEmpty() );
    CHECK( stillOpen );
    CHECK( stored( manager, ResponsePath ) == original );

    // The action's form saves the same way.
    whenOpen( "actionEditDialog", [ & ]( QWidget* dialog ) {
        auto* note = dialog->findChild<QLabel*>( "actionEditNote" );
        CHECK( ( note && !note->isHidden() ) );
        nameField( dialog, "actionNameEdit" )->setText( "Status, edited" );
        standardButton( dialog, QDialogButtonBox::Ok )->click();
    } );
    pluginsui::editPackAction( nullptr, executor, PackId, "Example actions", ActionPath );
    CHECK( stored( manager, ActionPath ).value( "name" ).toString() == "Status, edited" );
    CHECK( stored( manager, ActionPath ).value( "id" ).toInt() == 7 );

    // A form edit stays when the pack is updated: the new version's other changes merge with it.
    whenOpen( "responseEditDialog", [ & ]( QWidget* dialog ) {
        nameField( dialog, "responseNameEdit" )->setText( "After boot, mine" );
        standardButton( dialog, QDialogButtonBox::Ok )->click();
    } );
    pluginsui::editPackResponse( nullptr, executor, PackId, "Example actions", ResponsePath,
                                 packActions() );
    REQUIRE( stored( manager, ResponsePath ).value( "name" ).toString() == "After boot, mine" );
    auto next = QString::fromUtf8( ActionsJson );
    next.replace( "\"boot done\"", "\"boot complete\"" );
    installPack( manager,
                 writePackage( root.filePath( "package2" ), "1.1.0", next.toUtf8() ) );
    const auto updated = stored( manager, ResponsePath );
    CHECK( updated.value( "name" ).toString() == "After boot, mine" );
    CHECK( updated.value( "match" ).toObject().value( "value" ).toString() == "boot complete" );
    CHECK( stored( manager, ActionPath ).value( "name" ).toString() == "Status, edited" );
}

TEST_CASE( "Edit as JSON loads the edited text into the form", "[packitemforms][E16]" )
{
    ActionDefinition action;
    action.id = 5;
    action.order = 2;
    action.name = QStringLiteral( "Mine" );
    action.sequence.value = QStringLiteral( "mine\n" );
    ActionEditDialog dialog;
    dialog.setAction( action );

    // Another id is refused with the reason, and the editor stays open; Apply loads the text.
    QString refusal;
    whenOpen( "jsonTextEditor", [ & ]( QWidget* editor ) {
        auto* text = editor->findChild<QPlainTextEdit*>( "jsonTextEditorText" );
        REQUIRE( text );
        CHECK( text->toPlainText().contains( "\"Mine\"" ) );
        CHECK_FALSE( text->toPlainText().contains( "\"order\"" ) );
        const auto json = text->toPlainText();
        text->setPlainText( QString( json ).replace( "\"id\": 5", "\"id\": 6" ) );
        answerNextMessageBox( QMessageBox::Ok, &refusal );
        buttonIn( editor, "jsonTextEditorApply" )->click();
        CHECK( editor->isVisible() );
        text->setPlainText( QString( json ).replace( "\"Mine\"", "\"From JSON\"" ) );
        buttonIn( editor, "jsonTextEditorApply" )->click();
    } );
    buttonIn( &dialog, "actionEditJsonButton" )->click();
    CHECK( refusal.contains( "id cannot change" ) );
    CHECK( nameField( &dialog, "actionNameEdit" )->text() == "From JSON" );
    // Cancel in the JSON editor leaves the form as it is.
    whenOpen( "jsonTextEditor", []( QWidget* editor ) {
        auto* text = editor->findChild<QPlainTextEdit*>( "jsonTextEditorText" );
        text->setPlainText( "{ not json" );
        buttonIn( editor, "jsonTextEditorCancel" )->click();
    } );
    buttonIn( &dialog, "actionEditJsonButton" )->click();
    CHECK( nameField( &dialog, "actionNameEdit" )->text() == "From JSON" );
    // The external editor: the item's JSON in a file, then Reload From External Editor and Apply.
    QString openedFile;
    setExternalEditorOpener( [ &openedFile ]( const QString& path ) {
        openedFile = path;
        QFile file( path );
        REQUIRE( file.open( QIODevice::ReadWrite ) );
        const auto json = QString::fromUtf8( file.readAll() );
        CHECK( json.contains( "\"From JSON\"" ) );
        file.resize( 0 );
        file.write( QString( json ).replace( "\"From JSON\"", "\"From outside\"" ).toUtf8() );
        return true;
    } );
    whenOpen( "jsonTextEditor", []( QWidget* editor ) {
        CHECK_FALSE( buttonIn( editor, "jsonTextEditorReload" )->isEnabled() );
        buttonIn( editor, "jsonTextEditorExternal" )->click();
        buttonIn( editor, "jsonTextEditorReload" )->click();
        auto* text = editor->findChild<QPlainTextEdit*>( "jsonTextEditorText" );
        CHECK( text->toPlainText().contains( "\"From outside\"" ) );
        buttonIn( editor, "jsonTextEditorApply" )->click();
    } );
    buttonIn( &dialog, "actionEditJsonButton" )->click();
    setExternalEditorOpener( {} );
    CHECK( openedFile.endsWith( ".json" ) );
    CHECK( nameField( &dialog, "actionNameEdit" )->text() == "From outside" );
    // OK keeps the id and the place in the list.
    whenOpen( "actionEditDialog", []( QWidget* shown ) {
        standardButton( shown, QDialogButtonBox::Ok )->click();
    } );
    REQUIRE( dialog.exec() == QDialog::Accepted );
    CHECK( dialog.action().name == "From outside" );
    CHECK( dialog.action().id == 5 );
    CHECK( dialog.action().order == 2 );

    // The response form has the same button.
    ResponseDefinition response;
    response.id = 4;
    response.name = QStringLiteral( "Mine" );
    response.match.value = QStringLiteral( "boot" );
    response.response.comment = QStringLiteral( "seen" );
    ResponseEditDialog responseDialog;
    responseDialog.setResponse( response, {} );
    whenOpen( "jsonTextEditor", []( QWidget* editor ) {
        auto* text = editor->findChild<QPlainTextEdit*>( "jsonTextEditorText" );
        text->setPlainText( text->toPlainText().replace( "\"boot\"", "\"booted\"" ) );
        buttonIn( editor, "jsonTextEditorApply" )->click();
    } );
    buttonIn( &responseDialog, "responseEditJsonButton" )->click();
    whenOpen( "responseEditDialog", []( QWidget* shown ) {
        standardButton( shown, QDialogButtonBox::Ok )->click();
    } );
    REQUIRE( responseDialog.exec() == QDialog::Accepted );
    CHECK( responseDialog.response().match.value == "booted" );
    CHECK( responseDialog.response().id == 4 );
}

TEST_CASE( "A pack's highlighter set opens in the set editor and saves to the pack",
           "[packitemforms][E16]" )
{
    QTemporaryDir root;
    REQUIRE( root.isValid() );
    // A highlighters file as Export writes it, with one set of one rule.
    auto set = HighlighterSet::createNewSet( QStringLiteral( "Errors" ) );
    set.highlighters().append(
        Highlighter( QStringLiteral( "ERROR" ), false, false, Qt::black, Qt::red ) );
    const auto conf = root.filePath( "highlights.conf" );
    {
        QSettings settings( conf, QSettings::IniFormat );
        HighlighterSetCollection collection;
        collection.setHighlighterSets( { set } );
        collection.saveToStorage( settings );
    }
    QFile confFile( conf );
    REQUIRE( confFile.open( QIODevice::ReadOnly ) );
    const auto document = confFile.readAll();
    PluginManager manager( root.filePath( "data" ), root.filePath( "none" ) );
    installPack( manager, writePackage( root.filePath( "package" ), "1.0.0", document,
                                        QStringLiteral( "highlights" ) ) );
    const auto executor = executorFor( manager );
    const auto path = QStringLiteral( "highlights/%1.set" ).arg( packcanonical::encodeName( set.id() ) );
    const auto original = manager.manage( "pack_read", PackId, { { "path", path } } )
                              .payload[ "content" ]
                              .toString();
    REQUIRE( original.contains( "ERROR" ) );

    // The stored text and the set convert both ways.
    QString error;
    const auto read = pluginsui::highlighterSetFromText( original.toUtf8(), path, &error );
    REQUIRE( read );
    CHECK( error.isEmpty() );
    CHECK( read->id() == set.id() );
    CHECK( read->name() == "Errors" );
    CHECK( pluginsui::highlighterSetText( *read, &error )
           == packcanonical::canonicalHighlightSet( original.toUtf8() ) );

    // The set editor shows the pack's set; OK saves the edit to the pack.
    whenOpen( "packHighlighterSetEditor", []( QWidget* dialog ) {
        auto* note = dialog->findChild<QLabel*>( "packHighlighterSetNote" );
        CHECK( ( note && note->text().contains( "Example actions" ) ) );
        CHECK( buttonIn( dialog, "packItemHistoryButton" )->isVisible() );
        CHECK( buttonIn( dialog, "packItemResetButton" )->isVisible() );
        CHECK( buttonIn( dialog, "packHighlighterSetText" )->isVisible() );
        auto* editor = dialog->findChild<QWidget*>( "packHighlighterSetEdit" );
        REQUIRE( editor );
        auto* name = editor->findChild<QLineEdit*>( "nameEdit" );
        REQUIRE( name );
        CHECK( name->text() == "Errors" );
        name->clear();
        QTest::keyClicks( name, QStringLiteral( "Errors, mine" ) );
        standardButton( dialog, QDialogButtonBox::Ok )->click();
    } );
    pluginsui::editPackHighlighterSet( nullptr, executor, PackId, "Example actions", path );
    const auto edited = manager.manage( "pack_read", PackId, { { "path", path } } )
                            .payload[ "content" ]
                            .toString();
    CHECK( edited.contains( "Errors, mine" ) );
    CHECK( edited.contains( "ERROR" ) );

    // Edit as Text... closes the set editor and opens the item's text in the pack item editor.
    bool textOpened = false;
    whenOpen( "packHighlighterSetEditor", [ &textOpened ]( QWidget* dialog ) {
        whenOpen( "packItemEditor", [ &textOpened ]( QWidget* editor ) {
            auto* text = editor->findChild<QPlainTextEdit*>( "packItemEditorText" );
            textOpened = text && text->toPlainText().contains( "Errors, mine" );
            buttonIn( editor, "packItemEditorClose" )->click();
        } );
        buttonIn( dialog, "packHighlighterSetText" )->click();
    } );
    pluginsui::editPackHighlighterSet( nullptr, executor, PackId, "Example actions", path );
    CHECK( textOpened );
}

TEST_CASE( "A pack response's process steps survive a form edit", "[packitemforms][E16][process]" )
{
    // #259b in #270's form: a pack response that starts a program opens in its form, saves an edit
    // of another field without touching its steps, and asks for no approval of its own (the pack's
    // trust covers its programs).
    const auto processPack = QByteArray( R"json({ "version": 5,
  "actions": [ { "id": 3, "name": "Reset", "sequence": { "type": "string", "value": "reset\n" } } ],
  "responses": [ { "id": 3, "name": "Notify", "x_note": "kept",
                   "match": { "type": "string", "value": "boot done" },
                   "response": { "skip_if_running": true,
                                 "steps": [ { "action_id": 3, "delay_ms": 0 },
                                            { "kind": "process", "program": "notify",
                                              "arguments": [ "${port}", "two words" ],
                                              "wait": false,
                                              "filter": { "pattern": "^OK", "group": 0 },
                                              "delay_ms": 10 } ] } } ] })json" );
    QTemporaryDir root;
    REQUIRE( root.isValid() );
    PluginManager manager( root.filePath( "data" ), root.filePath( "none" ) );
    installPack( manager, writePackage( root.filePath( "package" ), QStringLiteral( "1.0.0" ),
                                        processPack ) );
    const auto executor = executorFor( manager );
    const auto original = stored( manager, ResponsePath );
    REQUIRE( original.value( "response" ).toObject().value( "steps" ).toArray().size() == 2 );
    ActionDefinition reset;
    reset.id = 3;
    reset.name = QStringLiteral( "Reset" );
    reset.sequence.value = QStringLiteral( "reset\n" );

    // A message box while the form saves would be an approval prompt; the watcher stops looking
    // once the form is closed, so it answers no later test's box.
    const auto asked = std::make_shared<bool>( false );
    const auto watching = std::make_shared<bool>( true );
    whenOpen( "responseEditDialog", [ asked, watching ]( QWidget* dialog ) {
        whenModal(
            [ watching ]( QWidget* widget ) {
                return *watching && qobject_cast<QMessageBox*>( widget ) != nullptr;
            },
                   [ asked ]( QWidget* widget ) {
                       *asked = true;
                       qobject_cast<QMessageBox*>( widget )->reject();
                   } );
        auto* steps = dialog->findChild<QTableWidget*>();
        REQUIRE( steps );
        REQUIRE( steps->rowCount() == 2 );
        nameField( dialog, "responseNameEdit" )->setText( "Notify, edited" );
        standardButton( dialog, QDialogButtonBox::Ok )->click();
    } );
    pluginsui::editPackResponse( nullptr, executor, PackId, "Example actions", ResponsePath,
                                 { reset } );
    *watching = false;
    CHECK_FALSE( *asked );
    const auto edited = stored( manager, ResponsePath );
    CHECK( edited.value( "name" ).toString() == "Notify, edited" );
    CHECK( edited.value( "x_note" ).toString() == "kept" );
    // The steps and skip_if_running exactly as stored: no defaults added to the process step.
    CHECK( edited.value( "response" ) == original.value( "response" ) );

    // packItemWithEdit itself: a process step changed in its place is the form's, an unchanged
    // action step stays as stored.
    QString error;
    auto definition = responseDefinitionFromVariantMap( original.toVariantMap(), &error );
    REQUIRE( error.isEmpty() );
    const auto before = responseDefinitionToVariantMap( definition );
    REQUIRE( definition.response.steps.size() == 2 );
    REQUIRE( definition.response.steps.at( 1 ).isProcess() );
    definition.response.steps[ 1 ].process.arguments = { QStringLiteral( "--quiet" ) };
    const auto changed
        = pluginsui::packItemWithEdit( original, before, responseDefinitionToVariantMap( definition ) );
    const auto steps = changed.value( "response" ).toObject().value( "steps" ).toArray();
    REQUIRE( steps.size() == 2 );
    CHECK( steps.at( 0 ) == original.value( "response" ).toObject().value( "steps" ).toArray().at( 0 ) );
    const auto process = steps.at( 1 ).toObject();
    CHECK( process.value( "kind" ).toString() == "process" );
    CHECK( process.value( "program" ).toString() == "notify" );
    CHECK( process.value( "arguments" ).toArray() == QJsonArray{ "--quiet" } );
    CHECK_FALSE( process.value( "wait" ).toBool() );
    CHECK( process.value( "delay_ms" ).toInt() == 10 );
    CHECK( changed.value( "response" ).toObject().value( "skip_if_running" ).toBool() );
    // And the result is a response the pack store takes.
    auto file = QJsonDocument::fromJson( processPack ).object();
    file[ "responses" ] = QJsonArray{ changed };
    QString refused;
    CHECK( !packcanonical::fromActions( QJsonDocument( file ).toJson(), &refused ).isEmpty() );
    INFO( refused.toStdString() );
}
