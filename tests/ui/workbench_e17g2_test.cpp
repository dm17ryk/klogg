// Copyright (C) 2026 CILogg contributors
// SPDX-License-Identifier: GPL-3.0-or-later
// E17g2: notifications, clipboard text, message box extras and file dialogs in a CILogg window
// (docs/plugin-sdk-advanced.md sections 13.3, 13.4 and 13.9).
#include "pluginmanager.h"
#include "pluginviewhost.h"
#include "pluginwindownotices.h"
#include <QApplication>
#include <QCheckBox>
#include <QClipboard>
#include <QComboBox>
#include <QCursor>
#include <QDialogButtonBox>
#include <QFileDialog>
#include <QFileInfo>
#include <QFrame>
#include <QGridLayout>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLabel>
#include <QLineEdit>
#include <QMainWindow>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QTemporaryDir>
#include <QTest>
#include <QToolButton>
#include <catch2/catch.hpp>

using cilogg::plugins::PluginManager;

namespace {
const QString PluginId = QStringLiteral( "org.test.e17g2" );
const QString Prefix = QStringLiteral( "pluginNotification_org.test.e17g2_" );

bool waitFor( const std::function<bool()>& predicate, int timeout = 5000 )
{
    return QTest::qWaitFor( predicate, timeout );
}

// A window with a plugin view host and a running fixture plugin whose `send` action sends the
// frames a test names; the plugin records the host's notifications in host-messages.jsonl.
struct Window {
    QTemporaryDir temp;
    QString folder;
    std::unique_ptr<PluginManager> manager;
    QMainWindow window;
    std::unique_ptr<PluginViewHost> host;

    Window()
    {
        const auto shipped = QDir( temp.path() ).filePath( "shipped" );
        folder = QDir( shipped ).filePath( PluginId );
        REQUIRE( QDir().mkpath( folder ) );
        const auto executable = QFileInfo( QString::fromUtf8( PLUGIN_FIXTURE_PATH ) ).fileName();
        const QJsonObject manifest{
            { "id", PluginId },
            { "name", "E17g2 fixture" },
            { "version", "1.0.0" },
            { "protocol_version", 1 },
            { "executable", executable },
            { "capabilities", QJsonArray{ "tool" } },
            { "actions", QJsonArray{ QJsonObject{ { "id", "send" }, { "capability", "tool" } } } } };
        QFile file( QDir( folder ).filePath( "plugin.json" ) );
        REQUIRE( file.open( QIODevice::WriteOnly ) );
        file.write( QJsonDocument( manifest ).toJson() );
        file.close();
        REQUIRE( QFile::copy( QString::fromUtf8( PLUGIN_FIXTURE_PATH ),
                              QDir( folder ).filePath( executable ) ) );
        manager
            = std::make_unique<PluginManager>( QDir( temp.path() ).filePath( "data" ), shipped );
        REQUIRE( manager->manage( "enable", PluginId, {} ).ok() );
        manager->setNotificationRateLimit( 100, 1000 );
        window.resize( 1000, 700 );
        window.setCentralWidget( new QWidget( &window ) );
        window.show();
        host = std::make_unique<PluginViewHost>(
            &window, "w1", [] { return QVariantMap{ { "windowId", "w1" } }; }, manager.get(),
            []( const CommanderRequest& ) { return CommanderResult{}; } );
        host->notices()->setNativeFileDialogs( false );
    }
    void send( const QString& method, const QJsonObject& params )
    {
        const QJsonArray frames{ QJsonObject{ { "method", method }, { "params", params } } };
        const auto result
            = manager->invoke( PluginId, "send", { { "frames", frames.toVariantList() } }, {} );
        REQUIRE( result.ok() );
        const auto id = result.payload.value( "jobId" ).toString();
        REQUIRE( waitFor(
            [ & ] { return manager->job( id ).payload.value( "state" ) == "completed"; },
            15000 ) );
        QCoreApplication::processEvents();
    }
    QList<QJsonObject> received( const QString& method ) const
    {
        QList<QJsonObject> result;
        QFile log( QDir( folder ).filePath( "host-messages.jsonl" ) );
        if ( log.open( QIODevice::ReadOnly ) ) {
            for ( const auto& line : log.readAll().split( '\n' ) ) {
                const auto frame = QJsonDocument::fromJson( line ).object();
                if ( frame.value( "method" ) == method ) {
                    result.append( frame.value( "params" ).toObject() );
                }
            }
        }
        return result;
    }
    QJsonObject waitReceived( const QString& method, int count )
    {
        REQUIRE( waitFor( [ & ] { return received( method ).size() >= count; } ) );
        REQUIRE( received( method ).size() == count );
        return received( method ).last();
    }
    QFrame* notification( const QString& id ) const
    {
        return host->notices()->notification( PluginId, id );
    }
};

QJsonObject notification( const QString& id, const QJsonObject& extra = {} )
{
    QJsonObject params{ { "notification_id", id }, { "title", "Build " + id }, { "text", "Done" } };
    for ( auto it = extra.begin(); it != extra.end(); ++it ) {
        params.insert( it.key(), it.value() );
    }
    return params;
}

int gridRow( QMessageBox* box, QWidget* widget )
{
    auto* grid = qobject_cast<QGridLayout*>( box->layout() );
    REQUIRE( grid );
    const auto index = grid->indexOf( widget );
    REQUIRE( index >= 0 );
    int row = 0;
    int column = 0;
    int rowSpan = 0;
    int columnSpan = 0;
    grid->getItemPosition( index, &row, &column, &rowSpan, &columnSpan );
    return row;
}
} // namespace

TEST_CASE( "E17g2 notifications stack in the corner and answer actions, close and timeout",
           "[ui][workbench][E17]" )
{
    Window fixture;
    fixture.host->setTimeScale( 0.01 );
    fixture.send( "ui/notify",
                  notification( "n1", { { "tone", "error" },
                                        { "timeout_ms", 0 },
                                        { "actions", QJsonArray{ QJsonObject{ { "id", "open" },
                                                                              { "label", "Open" } } } } } ) );
    REQUIRE( waitFor( [ & ] { return fixture.notification( "n1" ); } ) );
    auto* first = fixture.notification( "n1" );
    REQUIRE( first->objectName() == Prefix + "n1" );
    REQUIRE( first->isVisible() );
    REQUIRE( first->findChild<QLabel*>( Prefix + "n1_title" )->text() == "Build n1" );
    REQUIRE( first->findChild<QLabel*>( Prefix + "n1_text" )->textFormat() == Qt::PlainText );
    REQUIRE( first->styleSheet().contains( "#c62828" ) ); // the error tone's border
    // In the bottom-right corner of the window.
    REQUIRE( first->geometry().right() <= fixture.window.width() - 1 );
    REQUIRE( first->geometry().bottom() <= fixture.window.height() - 1 );
    REQUIRE( first->x() > fixture.window.width() / 2 );

    // A second one stacks below the first; the first moves up.
    fixture.send( "ui/notify", notification( "n2", { { "timeout_ms", 0 } } ) );
    REQUIRE( waitFor( [ & ] { return fixture.notification( "n2" ); } ) );
    REQUIRE( fixture.notification( "n2" )->y() > first->y() );

    // Clicking an action answers it and closes the notification.
    first->findChild<QPushButton*>( Prefix + "n1_open" )->click();
    auto result = fixture.waitReceived( "ui/notification_result", 1 );
    REQUIRE( result == QJsonObject{ { "notification_id", "n1" }, { "action", "open" } } );
    REQUIRE( waitFor( [ & ] { return !fixture.notification( "n1" ); } ) );

    // The close button answers "closed".
    fixture.notification( "n2" )->findChild<QToolButton*>( Prefix + "n2_close" )->click();
    result = fixture.waitReceived( "ui/notification_result", 2 );
    REQUIRE( result == QJsonObject{ { "notification_id", "n2" }, { "action", "closed" } } );

    // A timeout answers "timed_out" (1 s at 100 times the speed), also for a notification that
    // appears under a resting pointer.
    QCursor::setPos( fixture.window.mapToGlobal(
        QPoint( fixture.window.width() - 30, fixture.window.height() - 30 ) ) );
    fixture.send( "ui/notify", notification( "n3", { { "timeout_ms", 1000 } } ) );
    result = fixture.waitReceived( "ui/notification_result", 3 );
    REQUIRE( result == QJsonObject{ { "notification_id", "n3" }, { "action", "timed_out" } } );
    REQUIRE_FALSE( fixture.notification( "n3" ) );

    // The plugin closes one itself; the same id replaces a shown one.
    fixture.send( "ui/notify", notification( "n4", { { "timeout_ms", 0 } } ) );
    fixture.send( "ui/notify", notification( "n4", { { "timeout_ms", 0 }, { "text", "Again" } } ) );
    REQUIRE( fixture.host->notices()->notificationKeys().size() == 1 );
    REQUIRE( fixture.notification( "n4" )->findChild<QLabel*>( Prefix + "n4_text" )->text()
             == "Again" );
    fixture.send( "ui/close_notification", { { "notification_id", "n4" } } );
    result = fixture.waitReceived( "ui/notification_result", 4 );
    REQUIRE( result == QJsonObject{ { "notification_id", "n4" }, { "action", "closed" } } );

    // Three fit in a window; a fourth closes the oldest.
    for ( const auto* id : { "a", "b", "c", "d" } ) {
        fixture.send( "ui/notify", notification( id, { { "timeout_ms", 0 } } ) );
    }
    result = fixture.waitReceived( "ui/notification_result", 5 );
    REQUIRE( result == QJsonObject{ { "notification_id", "a" }, { "action", "closed" } } );
    REQUIRE( waitFor( [ & ] { return !fixture.notification( "a" ); } ) );
    REQUIRE( fixture.host->notices()->notificationKeys()
             == QStringList{ PluginId + "\nb", PluginId + "\nc", PluginId + "\nd" } );

    // A closing window answers the rest "closed".
    fixture.host->windowClosing();
    fixture.manager->closeWindow( "w1" );
    REQUIRE( waitFor( [ & ] { return fixture.received( "ui/notification_result" ).size() == 8; } ) );
    for ( const auto& answer : fixture.received( "ui/notification_result" ).mid( 5 ) ) {
        REQUIRE( answer[ "action" ] == "closed" );
    }
}

TEST_CASE( "E17g2 a pointer moved onto a notification holds its countdown",
           "[ui][workbench][E17]" )
{
    Window fixture;
    fixture.host->setTimeScale( 0.01 );
    QCursor::setPos( fixture.window.mapToGlobal( QPoint( 5, 5 ) ) );
    // 300 ms once scaled: long enough to be still shown when send() returns on a loaded machine
    // (a 10 ms countdown could run out while send() waited for the plugin's job).
    fixture.send( "ui/notify", notification( "h1", { { "timeout_ms", 30000 } } ) );
    REQUIRE( waitFor( [ & ] { return fixture.notification( "h1" ); } ) );
    auto* frame = fixture.notification( "h1" );
    // The user moves the pointer onto it: no answer while it stays there.
    QCursor::setPos( frame->mapToGlobal( frame->rect().center() ) );
    QEvent enter( QEvent::Enter );
    QCoreApplication::sendEvent( frame, &enter );
    QTest::qWait( 900 ); // three times the scaled timeout
    REQUIRE( fixture.received( "ui/notification_result" ).isEmpty() );
    REQUIRE( fixture.notification( "h1" ) );
    // It leaves: the countdown goes on.
    QEvent leave( QEvent::Leave );
    QCoreApplication::sendEvent( frame, &leave );
    const auto result = fixture.waitReceived( "ui/notification_result", 1 );
    REQUIRE( result == QJsonObject{ { "notification_id", "h1" }, { "action", "timed_out" } } );
}

TEST_CASE( "E17g2 the countdown of a replaced notification never closes its replacement",
           "[ui][workbench][E17]" )
{
    Window fixture;
    fixture.host->setTimeScale( 0.01 );
    QCursor::setPos( fixture.window.mapToGlobal( QPoint( 5, 5 ) ) );
    fixture.send( "ui/notify", notification( "p1", { { "timeout_ms", 30000 } } ) );
    REQUIRE( waitFor( [ & ] { return fixture.notification( "p1" ); } ) );
    auto* first = fixture.notification( "p1" );
    // Replaced by a persistent one before its 300 ms run out.
    fixture.send( "ui/notify", notification( "p1", { { "timeout_ms", 0 }, { "text", "Stays" } } ) );
    REQUIRE( waitFor( [ & ] {
        auto* shown = fixture.notification( "p1" );
        return shown && shown != first;
    } ) );
    QTest::qWait( 900 ); // three times the first countdown
    REQUIRE( fixture.received( "ui/notification_result" ).isEmpty() );
    REQUIRE( fixture.notification( "p1" ) );
}

TEST_CASE( "E17g2 clipboard text reaches the system clipboard", "[ui][workbench][E17]" )
{
    Window fixture;
    QGuiApplication::clipboard()->setText( "before" );
    fixture.send( "ui/clipboard", { { "text", "copied by the plugin" } } );
    REQUIRE( waitFor(
        [ & ] { return QGuiApplication::clipboard()->text() == "copied by the plugin"; } ) );
}

TEST_CASE( "E17g2 message boxes show details, a check box and an input under the text",
           "[ui][workbench][E17]" )
{
    Window fixture;
    const auto name = QStringLiteral( "pluginMessage_org.test.e17g2_m1" );
    fixture.send( "ui/message",
                  { { "message_id", "m1" },
                    { "text", "Rename the capture?" },
                    { "buttons", QJsonArray{ "ok", "cancel" } },
                    { "details", "The old name stays in the log." },
                    { "checkbox", QJsonObject{ { "text", "Remember" }, { "checked", false } } },
                    { "input", QJsonObject{ { "kind", "text" },
                                            { "value", "old" },
                                            { "placeholder", "New name" } } } } );
    REQUIRE( waitFor( [ & ] { return fixture.host->messageBox( PluginId, "m1" ); } ) );
    auto* box = fixture.host->messageBox( PluginId, "m1" );
    REQUIRE( box->detailedText() == "The old name stays in the log." );
    auto* checkbox = box->findChild<QCheckBox*>( name + "_checkbox" );
    auto* input = box->findChild<QLineEdit*>( name + "_input" );
    REQUIRE( checkbox );
    REQUIRE( input );
    REQUIRE( input->text() == "old" );
    REQUIRE( input->placeholderText() == "New name" );
    // The input is right under the text; the check box and buttons follow.
    const auto textRow = gridRow( box, box->findChild<QLabel*>( "qt_msgbox_label" ) );
    REQUIRE( gridRow( box, input ) == textRow + 1 );
    REQUIRE( gridRow( box, checkbox ) > textRow + 1 );
    REQUIRE( gridRow( box, box->findChild<QDialogButtonBox*>() ) > gridRow( box, checkbox ) );

    input->setText( "new" );
    checkbox->setChecked( true );
    box->findChild<QPushButton*>( name + "_ok" )->click();
    auto result = fixture.waitReceived( "ui/message_result", 1 );
    REQUIRE( result
             == QJsonObject{ { "message_id", "m1" },
                             { "button", "ok" },
                             { "timed_out", false },
                             { "checked", true },
                             { "value", "new" } } );

    // A secret hides its text; a choice is a list; a multi-line value is a text box.
    fixture.send( "ui/message", { { "message_id", "s" },
                                  { "text", "Token?" },
                                  { "input", QJsonObject{ { "kind", "secret" } } } } );
    fixture.send( "ui/message",
                  { { "message_id", "c" },
                    { "text", "Port?" },
                    { "input", QJsonObject{ { "kind", "choice" },
                                            { "choices", QJsonArray{ "COM1", "COM2" } },
                                            { "value", "COM2" } } } } );
    fixture.send( "ui/message", { { "message_id", "t" },
                                  { "text", "Notes?" },
                                  { "input", QJsonObject{ { "kind", "multiline" },
                                                          { "value", "a\nb" } } } } );
    REQUIRE( waitFor( [ & ] { return fixture.host->messageBox( PluginId, "t" ); } ) );
    auto* secret = fixture.host->messageBox( PluginId, "s" )->findChild<QLineEdit*>(
        "pluginMessage_org.test.e17g2_s_input" );
    REQUIRE( secret->echoMode() == QLineEdit::Password );
    auto* choice = fixture.host->messageBox( PluginId, "c" )->findChild<QComboBox*>(
        "pluginMessage_org.test.e17g2_c_input" );
    REQUIRE( choice->currentText() == "COM2" );
    REQUIRE( choice->count() == 2 );
    auto* notes = fixture.host->messageBox( PluginId, "t" )->findChild<QPlainTextEdit*>(
        "pluginMessage_org.test.e17g2_t_input" );
    REQUIRE( notes->toPlainText() == "a\nb" );
    choice->setCurrentIndex( 0 );
    fixture.host->messageBox( PluginId, "c" )
        ->findChild<QPushButton*>( "pluginMessage_org.test.e17g2_c_ok" )
        ->click();
    result = fixture.waitReceived( "ui/message_result", 2 );
    REQUIRE( result[ "value" ] == "COM1" );
    REQUIRE_FALSE( result.contains( "checked" ) );
}

TEST_CASE( "E17g2 pressing Show Details stops a message box countdown", "[ui][workbench][E17]" )
{
    Window fixture;
    fixture.host->setTimeScale( 0.01 );
    fixture.send( "ui/message", { { "message_id", "d1" },
                                  { "text", "Apply the update?" },
                                  { "buttons", QJsonArray{ "ok", "cancel" } },
                                  { "default", "ok" },
                                  { "timeout_ms", 30000 },
                                  { "details", "Three files change." } } );
    REQUIRE( waitFor( [ & ] { return fixture.host->messageBox( PluginId, "d1" ); } ) );
    auto* box = fixture.host->messageBox( PluginId, "d1" );
    QAbstractButton* detailsButton = nullptr;
    for ( auto* button : box->findChildren<QAbstractButton*>() ) {
        if ( box->buttonRole( button ) == QMessageBox::ActionRole ) {
            detailsButton = button;
        }
    }
    REQUIRE( detailsButton );
    QTest::mouseClick( detailsButton, Qt::LeftButton );
    QTest::qWait( 900 ); // three times the 300 ms countdown
    REQUIRE( fixture.received( "ui/message_result" ).isEmpty() );
    REQUIRE( fixture.host->messageBox( PluginId, "d1" ) == box );
    box->findChild<QPushButton*>( "pluginMessage_org.test.e17g2_d1_cancel" )->click();
    REQUIRE( fixture.waitReceived( "ui/message_result", 1 )[ "button" ] == "cancel" );
}

TEST_CASE( "E17g2 file dialogs open asynchronously and return paths or a cancel",
           "[ui][workbench][E17]" )
{
    Window fixture;
    QTemporaryDir files;
    for ( const auto* name : { "a.log", "b.log", "c.txt" } ) {
        QFile file( QDir( files.path() ).filePath( name ) );
        REQUIRE( file.open( QIODevice::WriteOnly ) );
    }
    const auto directory = QDir::fromNativeSeparators( files.path() );
    fixture.send( "ui/file_dialog", { { "request_id", "f1" },
                                      { "mode", "open_many" },
                                      { "title", "Pick logs" },
                                      { "filter", "Logs (*.log);;All files (*)" },
                                      { "directory", directory } } );
    REQUIRE( waitFor( [ & ] { return fixture.host->notices()->fileDialog( PluginId, "f1" ); } ) );
    auto* dialog = fixture.host->notices()->fileDialog( PluginId, "f1" );
    REQUIRE( dialog->objectName() == "pluginFileDialog_org.test.e17g2_f1" );
    REQUIRE( dialog->windowTitle() == "Pick logs" );
    REQUIRE( dialog->fileMode() == QFileDialog::ExistingFiles );
    REQUIRE( dialog->nameFilters() == QStringList{ "Logs (*.log)", "All files (*)" } );
    REQUIRE( QDir( dialog->directory() ) == QDir( files.path() ) );
    // The dialog does not block: the window keeps handling plugin requests.
    fixture.send( "ui/clipboard", { { "text", "while the dialog is open" } } );
    REQUIRE( waitFor(
        [ & ] { return QGuiApplication::clipboard()->text() == "while the dialog is open"; } ) );

    auto* name = dialog->findChild<QLineEdit*>( "fileNameEdit" );
    REQUIRE( name );
    name->setText( "\"a.log\" \"b.log\"" );
    static_cast<QDialog*>( dialog )->accept(); // QFileDialog::accept, through the public slot
    auto result = fixture.waitReceived( "ui/file_dialog_result", 1 );
    REQUIRE( result[ "request_id" ] == "f1" );
    REQUIRE( result[ "cancelled" ] == false );
    // Forward slashes; compared by their canonical form (the temporary folder may have a short
    // 8.3 name on Windows).
    QStringList chosen;
    for ( const auto& path : result[ "paths" ].toArray() ) {
        REQUIRE_FALSE( path.toString().contains( '\\' ) );
        chosen.append( QFileInfo( path.toString() ).canonicalFilePath() );
    }
    REQUIRE( chosen
             == QStringList{ QFileInfo( directory + "/a.log" ).canonicalFilePath(),
                             QFileInfo( directory + "/b.log" ).canonicalFilePath() } );
    REQUIRE( waitFor( [ & ] { return !fixture.host->notices()->fileDialog( PluginId, "f1" ); } ) );

    // A save dialog suggests a name; cancelling answers an empty, cancelled result.
    fixture.send( "ui/file_dialog", { { "request_id", "f2" },
                                      { "mode", "save" },
                                      { "suggested_name", "out.txt" },
                                      { "directory", directory } } );
    REQUIRE( waitFor( [ & ] { return fixture.host->notices()->fileDialog( PluginId, "f2" ); } ) );
    dialog = fixture.host->notices()->fileDialog( PluginId, "f2" );
    REQUIRE( dialog->acceptMode() == QFileDialog::AcceptSave );
    REQUIRE( dialog->findChild<QLineEdit*>( "fileNameEdit" )->text() == "out.txt" );
    dialog->reject();
    result = fixture.waitReceived( "ui/file_dialog_result", 2 );
    REQUIRE( result
             == QJsonObject{ { "request_id", "f2" }, { "paths", QJsonArray{} }, { "cancelled", true } } );

    // A directory dialog; a closing window cancels it.
    fixture.send( "ui/file_dialog", { { "request_id", "f3" }, { "mode", "directory" } } );
    REQUIRE( waitFor( [ & ] { return fixture.host->notices()->fileDialog( PluginId, "f3" ); } ) );
    REQUIRE( fixture.host->notices()->fileDialog( PluginId, "f3" )->fileMode()
             == QFileDialog::Directory );
    fixture.host->windowClosing();
    result = fixture.waitReceived( "ui/file_dialog_result", 3 );
    REQUIRE( result
             == QJsonObject{ { "request_id", "f3" }, { "paths", QJsonArray{} }, { "cancelled", true } } );
}
