// Copyright (C) 2026 CILogg contributors
// SPDX-License-Identifier: GPL-3.0-or-later
// E17g2: notifications, clipboard, message box extras and file dialogs in the plugin manager
// (docs/plugin-sdk-advanced.md sections 13.3, 13.4 and 13.9).
#include "pluginfeatures.h"
#include "pluginmanager.h"
#include "pluginnotices.h"
#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QThread>
#include <catch2/catch.hpp>

using namespace cilogg::plugins;

namespace {
const QString PluginId = QStringLiteral( "org.test.notices" );
constexpr int PluginStartWaitMs = 15000;

bool waitFor( const std::function<bool()>& predicate, int timeout = 5000 )
{
    QElapsedTimer timer;
    timer.start();
    while ( !predicate() && timer.elapsed() < timeout ) {
        QCoreApplication::processEvents( QEventLoop::AllEvents, 10 );
        QThread::msleep( 2 );
    }
    return predicate();
}

// A fixture plugin whose `send` action sends the frames a test names; it records the host's
// notifications in host-messages.jsonl.
struct Notices {
    QTemporaryDir temp;
    QString folder;
    std::unique_ptr<PluginManager> manager;
    std::unique_ptr<QSignalSpy> requests;

    Notices()
    {
        const auto shipped = QDir( temp.path() ).filePath( "shipped" );
        folder = QDir( shipped ).filePath( PluginId );
        REQUIRE( QDir().mkpath( folder ) );
        const auto executable = QFileInfo( QString::fromUtf8( PLUGIN_FIXTURE_PATH ) ).fileName();
        const QJsonObject manifest{
            { "id", PluginId },
            { "name", "Notices fixture" },
            { "version", "1.0.0" },
            { "protocol_version", 1 },
            { "executable", executable },
            { "capabilities", QJsonArray{ "tool" } },
            { "actions", QJsonArray{ QJsonObject{ { "id", "send" }, { "capability", "tool" } },
                                     QJsonObject{ { "id", "helpers" }, { "capability", "tool" } } } } };
        QFile file( QDir( folder ).filePath( "plugin.json" ) );
        REQUIRE( file.open( QIODevice::WriteOnly ) );
        file.write( QJsonDocument( manifest ).toJson() );
        file.close();
        REQUIRE( QFile::copy( QString::fromUtf8( PLUGIN_FIXTURE_PATH ),
                              QDir( folder ).filePath( executable ) ) );
        manager
            = std::make_unique<PluginManager>( QDir( temp.path() ).filePath( "data" ), shipped );
        REQUIRE( manager->manage( "enable", PluginId, {} ).ok() );
        manager->noteActiveWindow( "w2" );
        manager->noteActiveWindow( "w1" );
        requests = std::make_unique<QSignalSpy>( manager.get(), &PluginManager::viewRequest );
    }
    // Sends the frames and waits until the action finished (the frames come before its result).
    void send( const QJsonArray& frames )
    {
        const auto result = manager->invoke( PluginId, "send", { { "frames", frames.toVariantList() } },
                                             {} );
        REQUIRE( result.ok() );
        const auto id = result.payload.value( "jobId" ).toString();
        REQUIRE( waitFor(
            [ & ] {
                const auto state = manager->job( id ).payload.value( "state" ).toString();
                return state == "completed" || state == "failed";
            },
            PluginStartWaitMs ) );
        REQUIRE( manager->job( id ).payload.value( "state" ) == "completed" );
        QCoreApplication::processEvents();
    }
    void send( const QString& method, const QJsonObject& params )
    {
        send( QJsonArray{ QJsonObject{ { "method", method }, { "params", params } } } );
    }
    // The UI requests the manager emitted for `method`.
    QList<QJsonObject> shown( const QString& method ) const
    {
        QList<QJsonObject> result;
        for ( const auto& args : *requests ) {
            if ( args[ 0 ] == PluginId && args[ 1 ] == method ) {
                result.append( args[ 2 ].toJsonObject() );
            }
        }
        return result;
    }
    // The host notifications the plugin received.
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
    QJsonObject lastReceived( const QString& method, qsizetype count )
    {
        REQUIRE( waitFor( [ & ] { return received( method ).size() >= count; } ) );
        REQUIRE( received( method ).size() == count );
        return received( method ).last();
    }
};

QJsonObject notification( const QString& id, const QJsonObject& extra = {} )
{
    QJsonObject params{ { "notification_id", id }, { "title", "Build" }, { "text", "Done" } };
    for ( auto it = extra.begin(); it != extra.end(); ++it ) {
        params.insert( it.key(), it.value() );
    }
    return params;
}
} // namespace

TEST_CASE( "E17g2 the host announces notifications, clipboard, message extras and file dialogs",
           "[plugins][E17]" )
{
    const auto names = hostFeatureNames();
    for ( const auto* feature : { "notifications", "clipboard", "message_extras", "file_dialogs" } ) {
        INFO( feature );
        REQUIRE( names.contains( QString::fromLatin1( feature ) ) );
        REQUIRE( hostFeatureVersions().value( QString::fromLatin1( feature ) ) == 1 );
    }
}

TEST_CASE( "E17g2 notifications are checked, routed, replaced, limited and answered",
           "[plugins][E17]" )
{
    Notices fixture;
    fixture.manager->setNotificationRateLimit( 4, 60000 );
    fixture.send( "ui/notify",
                  notification( "n1", { { "tone", "ok" },
                                        { "icon", "builtin:info" },
                                        { "timeout_ms", 0 },
                                        { "actions", QJsonArray{ QJsonObject{ { "id", "open" },
                                                                              { "label", "Open" } } } } } ) );
    REQUIRE( fixture.shown( "ui/notify" ).size() == 1 );
    auto shown = fixture.shown( "ui/notify" ).front();
    // The most recently active window shows it; the plugin's values are kept.
    REQUIRE( shown[ "window_id" ] == "w1" );
    REQUIRE( shown[ "notification_id" ] == "n1" );
    REQUIRE( shown[ "title" ] == "Build" );
    REQUIRE( shown[ "text" ] == "Done" );
    REQUIRE( shown[ "tone" ] == "ok" );
    REQUIRE( shown[ "icon" ] == "builtin:info" );
    REQUIRE( shown[ "timeout_ms" ] == 0 );
    REQUIRE( shown[ "actions" ].toArray().size() == 1 );

    // Defaults: tone normal, 8 seconds, no actions; an explicit window is kept.
    fixture.send( "ui/notify", notification( "n2", { { "window_id", "w2" } } ) );
    shown = fixture.shown( "ui/notify" ).last();
    REQUIRE( shown[ "window_id" ] == "w2" );
    REQUIRE( shown[ "tone" ] == "normal" );
    REQUIRE( shown[ "timeout_ms" ] == 8000 );
    REQUIRE( shown[ "actions" ].toArray().isEmpty() );

    // Invalid notifications are answered with an error and never shown.
    const QList<QJsonObject> invalid{
        notification( "bad1", { { "tone", "purple" } } ),
        notification( "bad2", { { "title", "" }, { "text", "" } } ),
        notification( "bad3", { { "timeout_ms", -5 } } ),
        notification( "bad4", { { "icon", "../outside.png" } } ),
        notification( "bad5", { { "window_id", "nowhere" } } ),
        notification( "bad6",
                      { { "actions", QJsonArray{ QJsonObject{ { "id", "a" }, { "label", "A" } },
                                                 QJsonObject{ { "id", "b" }, { "label", "B" } },
                                                 QJsonObject{ { "id", "c" }, { "label", "C" } },
                                                 QJsonObject{ { "id", "d" }, { "label", "D" } } } } } ),
        notification( "bad7", { { "actions", QJsonArray{ QJsonObject{ { "id", "closed" },
                                                                      { "label", "Closed" } } } } } ),
        notification( "bad8", { { "actions", QJsonArray{ QJsonObject{ { "id", "a" }, { "label", "A" } },
                                                         QJsonObject{ { "id", "a" }, { "label", "B" } } } } } ),
        notification( "bad9", { { "actions", QJsonArray{ QJsonObject{ { "id", "a" } } } } } ),
    };
    for ( qsizetype index = 0; index < invalid.size(); ++index ) {
        fixture.send( "ui/notify", invalid[ index ] );
        const auto result = fixture.lastReceived( "ui/notification_result", index + 1 );
        INFO( result[ "notification_id" ].toString().toStdString() );
        REQUIRE( result[ "notification_id" ] == invalid[ index ][ "notification_id" ] );
        REQUIRE( result[ "action" ] == "" );
        REQUIRE_FALSE( result[ "error" ].toString().isEmpty() );
    }
    REQUIRE( fixture.shown( "ui/notify" ).size() == 2 );
    // A notification without an id cannot be answered: it is dropped.
    fixture.send( "ui/notify", QJsonObject{ { "title", "No id" } } );
    REQUIRE( fixture.received( "ui/notification_result" ).size() == invalid.size() );

    // The same id again replaces the shown notification (it counts towards the rate limit).
    fixture.send( "ui/notify", notification( "n1", { { "text", "Done again" } } ) );
    REQUIRE( fixture.shown( "ui/notify" ).size() == 3 );
    REQUIRE( fixture.shown( "ui/notify" ).last()[ "window_id" ] == "w1" );
    REQUIRE( fixture.shown( "ui/notify" ).last()[ "text" ] == "Done again" );

    // The rate limit: four new notifications per minute in this test (5 per 10 s by default).
    fixture.send( "ui/notify", notification( "n3" ) );
    REQUIRE( fixture.shown( "ui/notify" ).size() == 4 );
    fixture.send( "ui/notify", notification( "n4" ) );
    auto result = fixture.lastReceived( "ui/notification_result", invalid.size() + 1 );
    REQUIRE( result[ "notification_id" ] == "n4" );
    REQUIRE( result[ "error" ].toString().contains( "rate", Qt::CaseInsensitive ) );
    REQUIRE( fixture.shown( "ui/notify" ).size() == 4 );

    // The window answers once; a second answer or one for an unknown id is ignored.
    fixture.manager->finishNotification( PluginId, "n1", "open" );
    fixture.manager->finishNotification( PluginId, "n1", "closed" );
    fixture.manager->finishNotification( PluginId, "unknown", "closed" );
    result = fixture.lastReceived( "ui/notification_result", invalid.size() + 2 );
    REQUIRE( result == QJsonObject{ { "notification_id", "n1" }, { "action", "open" } } );

    // ui/close_notification goes to the window that shows it; unknown ids are ignored.
    fixture.send( "ui/close_notification", { { "notification_id", "n2" } } );
    fixture.send( "ui/close_notification", { { "notification_id", "n1" } } );
    REQUIRE( fixture.shown( "ui/close_notification" ).size() == 1 );
    REQUIRE( fixture.shown( "ui/close_notification" ).front()
             == QJsonObject{ { "notification_id", "n2" }, { "window_id", "w2" } } );

    // A closing window answers its notifications with "closed".
    fixture.manager->closeWindow( "w1" );
    result = fixture.lastReceived( "ui/notification_result", invalid.size() + 3 );
    REQUIRE( result == QJsonObject{ { "notification_id", "n3" }, { "action", "closed" } } );

    // A stopped plugin's notifications end without results.
    REQUIRE( fixture.manager->manage( "disable", PluginId, {} ).ok() );
    REQUIRE( waitFor( [ & ] { return fixture.manager->pluginState( PluginId ) == "stopped"; } ) );
    fixture.manager->finishNotification( PluginId, "n2", "closed" );
    QCoreApplication::processEvents();
    REQUIRE( fixture.received( "ui/notification_result" ).size() == invalid.size() + 3 );
}

TEST_CASE( "E17g2 replaced and moved notifications keep the window limit and its order",
           "[plugins][E17]" )
{
    Notices fixture;
    fixture.manager->setNotificationRateLimit( 100, 1000 );
    const auto silentCloses = [ & ] {
        QStringList closes;
        for ( const auto& close : fixture.shown( "ui/close_notification" ) ) {
            if ( close[ "silent" ] == true ) {
                closes.append( close[ "notification_id" ].toString() + "@"
                               + close[ "window_id" ].toString() );
            }
        }
        return closes;
    };
    // A replacement is the newest again: after a, b, c and a again, d closes b, not a.
    for ( const auto* id : { "a", "b", "c", "a", "d" } ) {
        fixture.send( "ui/notify", notification( id, { { "window_id", "w1" } } ) );
    }
    auto result = fixture.lastReceived( "ui/notification_result", 1 );
    REQUIRE( result == QJsonObject{ { "notification_id", "b" }, { "action", "closed" } } );
    REQUIRE( silentCloses() == QStringList{ "b@w1" } );

    // Moved into a full window (c, a, d), x closes the oldest there and leaves its old window.
    fixture.send( "ui/notify", notification( "x", { { "window_id", "w2" } } ) );
    fixture.send( "ui/notify", notification( "x", { { "window_id", "w1" } } ) );
    result = fixture.lastReceived( "ui/notification_result", 2 );
    REQUIRE( result == QJsonObject{ { "notification_id", "c" }, { "action", "closed" } } );
    REQUIRE( silentCloses() == QStringList{ "b@w1", "x@w2", "c@w1" } );
    REQUIRE( fixture.shown( "ui/notify" ).last()[ "window_id" ] == "w1" );

    // A selection too large for one frame is answered as an error, not sent.
    fixture.send( "ui/file_dialog", { { "request_id", "big" }, { "mode", "open_many" } } );
    QStringList paths;
    const QString name( 200, QLatin1Char( 'n' ) );
    for ( int index = 0; index < 3000; ++index ) {
        paths.append( QStringLiteral( "C:/logs/%1/%2.log" ).arg( index ).arg( name ) );
    }
    fixture.manager->finishFileDialog( PluginId, "big", paths, false );
    result = fixture.lastReceived( "ui/file_dialog_result", 1 );
    REQUIRE( result[ "request_id" ] == "big" );
    REQUIRE( result[ "cancelled" ] == true );
    REQUIRE( result[ "paths" ].toArray().isEmpty() );
    REQUIRE( result[ "error" ].toString().contains( "too large" ) );
    // The plugin still runs: it completes another action.
    fixture.send( "ui/clipboard", { { "text", "still here" } } );
}

TEST_CASE( "E17g2 a refused replacement also closes the shown notification", "[plugins][E17]" )
{
    Notices fixture;
    fixture.manager->setNotificationRateLimit( 3, 60000 );
    const auto closes = [ & ] { return fixture.shown( "ui/close_notification" ); };
    // A replacement that fails a check answers the id once, with the error, and closes it.
    fixture.send( "ui/notify", notification( "s", { { "window_id", "w1" } } ) );
    fixture.send( "ui/notify", notification( "s", { { "tone", "purple" } } ) );
    auto result = fixture.lastReceived( "ui/notification_result", 1 );
    REQUIRE( result[ "notification_id" ] == "s" );
    REQUIRE( result[ "action" ] == "" );
    REQUIRE_FALSE( result[ "error" ].toString().isEmpty() );
    REQUIRE( closes().size() == 1 );
    REQUIRE( closes().last() == QJsonObject{ { "notification_id", "s" },
                                             { "window_id", "w1" },
                                             { "silent", true } } );

    // So does a replacement over the rate limit; the closed one can no longer answer.
    fixture.send( "ui/notify", notification( "r", { { "window_id", "w2" } } ) );
    fixture.send( "ui/notify", notification( "r", { { "text", "Again" } } ) );
    fixture.send( "ui/notify", notification( "r", { { "text", "Too often" } } ) );
    result = fixture.lastReceived( "ui/notification_result", 2 );
    REQUIRE( result[ "notification_id" ] == "r" );
    REQUIRE( result[ "error" ].toString().contains( "rate", Qt::CaseInsensitive ) );
    REQUIRE( closes().size() == 2 );
    REQUIRE( closes().last() == QJsonObject{ { "notification_id", "r" },
                                             { "window_id", "w2" },
                                             { "silent", true } } );
    fixture.manager->finishNotification( PluginId, "r", "closed" );
    fixture.send( "ui/clipboard", { { "text", "sync" } } );
    REQUIRE( fixture.received( "ui/notification_result" ).size() == 2 );

    // An id the plugin can match is always answered: too long, or with a window_id not a string.
    const QString longId( 129, QLatin1Char( 'L' ) );
    fixture.send( "ui/notify", notification( longId ) );
    result = fixture.lastReceived( "ui/notification_result", 3 );
    REQUIRE( result[ "notification_id" ] == longId );
    REQUIRE( result[ "error" ].toString().contains( "at most 128" ) );
    fixture.send( "ui/notify", notification( "w", { { "window_id", 7 } } ) );
    result = fixture.lastReceived( "ui/notification_result", 4 );
    REQUIRE( result[ "notification_id" ] == "w" );
    REQUIRE( result[ "error" ].toString().contains( "window_id" ) );
    fixture.send( "ui/file_dialog", { { "request_id", longId } } );
    result = fixture.lastReceived( "ui/file_dialog_result", 1 );
    REQUIRE( result[ "request_id" ] == longId );
    REQUIRE( result[ "cancelled" ] == true );
    fixture.send( "ui/file_dialog", { { "request_id", "d" }, { "window_id", true } } );
    result = fixture.lastReceived( "ui/file_dialog_result", 2 );
    REQUIRE( result[ "request_id" ] == "d" );
    REQUIRE( result[ "error" ].toString().contains( "window_id" ) );
    REQUIRE( fixture.shown( "ui/notify" ).size() == 3 );
    REQUIRE( fixture.shown( "ui/file_dialog" ).isEmpty() );
}

TEST_CASE( "E17g2 a replacement with a window_id not a string closes the shown notification",
           "[plugins][E17]" )
{
    Notices fixture;
    fixture.send( "ui/notify", notification( "v", { { "window_id", "w1" } } ) );
    fixture.send( "ui/notify", notification( "v", { { "window_id", 7 } } ) );
    const auto result = fixture.lastReceived( "ui/notification_result", 1 );
    REQUIRE( result[ "notification_id" ] == "v" );
    REQUIRE( result[ "error" ].toString().contains( "window_id" ) );
    REQUIRE( fixture.shown( "ui/close_notification" )
             == QList<QJsonObject>{ QJsonObject{
                 { "notification_id", "v" }, { "window_id", "w1" }, { "silent", true } } } );
    // The closed notification is no longer registered, so it never answers again.
    fixture.manager->finishNotification( PluginId, "v", "closed" );
    fixture.send( "ui/clipboard", { { "text", "sync" } } );
    REQUIRE( fixture.received( "ui/notification_result" ).size() == 1 );
}

TEST_CASE( "E17g2 the C++ SDK helpers send notifications, clipboard text and file dialogs",
           "[plugins][E17]" )
{
    Notices fixture;
    const auto invoked = fixture.manager->invoke( PluginId, "helpers", {}, {} );
    REQUIRE( invoked.ok() );
    const auto id = invoked.payload.value( "jobId" ).toString();
    REQUIRE( waitFor(
        [ & ] { return fixture.manager->job( id ).payload.value( "state" ) == "completed"; },
        PluginStartWaitMs ) );
    QCoreApplication::processEvents();
    const auto result = fixture.manager->job( id ).payload.value( "result" ).toMap();
    for ( const auto* helper : { "notify", "close", "clipboard", "dialog" } ) {
        INFO( helper );
        REQUIRE( result.value( helper ).toBool() );
    }
    REQUIRE( fixture.shown( "ui/notify" ).size() == 1 );
    REQUIRE( fixture.shown( "ui/notify" ).front()[ "title" ] == "From the SDK" );
    REQUIRE( fixture.shown( "ui/close_notification" ).size() == 1 );
    REQUIRE( fixture.shown( "ui/clipboard" ).front()
             == QJsonObject{ { "text", "sdk text" }, { "window_id", "w2" } } );
    REQUIRE( fixture.shown( "ui/file_dialog" ).front()[ "mode" ] == "save" );
}

TEST_CASE( "E17g2 clipboard text goes to one window and is bounded", "[plugins][E17]" )
{
    Notices fixture;
    fixture.send( QJsonArray{
        QJsonObject{ { "method", "ui/clipboard" }, { "params", QJsonObject{ { "text", "copied" } } } },
        QJsonObject{ { "method", "ui/clipboard" }, { "params", QJsonObject{ { "text", 42 } } } },
        QJsonObject{ { "method", "ui/clipboard" }, { "params", QJsonObject{} } } } );
    REQUIRE( fixture.shown( "ui/clipboard" ).size() == 1 );
    REQUIRE( fixture.shown( "ui/clipboard" ).front()
             == QJsonObject{ { "text", "copied" }, { "window_id", "w1" } } );
    // Text longer than 1 MiB never reaches the transport (the message limit); the manager
    // checks it anyway, so a later larger message limit keeps the clipboard limit.
    REQUIRE( MaxClipboardChars == 1024 * 1024 );
}

TEST_CASE( "E17g2 message boxes carry details, a check box and an input, and return them",
           "[plugins][E17]" )
{
    Notices fixture;
    const QJsonObject box{ { "message_id", "m1" },
                           { "text", "Rename?" },
                           { "buttons", QJsonArray{ "ok", "cancel" } },
                           { "details", "More text" },
                           { "checkbox", QJsonObject{ { "text", "Don't ask again" }, { "checked", true } } },
                           { "input", QJsonObject{ { "kind", "choice" },
                                                   { "value", "b" },
                                                   { "choices", QJsonArray{ "a", "b" } },
                                                   { "placeholder", "Pick" } } } };
    fixture.send( "ui/message", box );
    REQUIRE( fixture.shown( "ui/message" ).size() == 1 );
    const auto shown = fixture.shown( "ui/message" ).front();
    REQUIRE( shown[ "details" ] == "More text" );
    REQUIRE( shown[ "checkbox" ] == box[ "checkbox" ] );
    REQUIRE( shown[ "input" ] == box[ "input" ] );

    // The result carries `checked` and `value` only for a box that has them.
    fixture.manager->finishMessage( PluginId, "m1", "ok", false,
                                    { { "checked", false }, { "value", "a" } } );
    auto result = fixture.lastReceived( "ui/message_result", 1 );
    REQUIRE( result[ "button" ] == "ok" );
    REQUIRE( result[ "checked" ] == false );
    REQUIRE( result[ "value" ] == "a" );

    // Invalid extras reject the box with an error result.
    const QList<QJsonObject> invalid{
        QJsonObject{ { "details", 5 } },
        QJsonObject{ { "checkbox", QJsonObject{ { "text", "" } } } },
        QJsonObject{ { "checkbox", QJsonObject{ { "text", "x" }, { "checked", "yes" } } } },
        QJsonObject{ { "input", QJsonObject{ { "kind", "number" } } } },
        QJsonObject{ { "input", QJsonObject{ { "kind", "choice" } } } },
        QJsonObject{ { "input", QJsonObject{ { "kind", "choice" },
                                             { "choices", QJsonArray{ "a" } },
                                             { "value", "z" } } } },
        QJsonObject{ { "input", QJsonObject{ { "kind", "text" }, { "value", 3 } } } },
    };
    for ( qsizetype index = 0; index < invalid.size(); ++index ) {
        auto params = invalid[ index ];
        params.insert( "message_id", QString( "bad%1" ).arg( index ) );
        params.insert( "text", "x" );
        fixture.send( "ui/message", params );
        result = fixture.lastReceived( "ui/message_result", index + 2 );
        INFO( index );
        REQUIRE( result[ "message_id" ] == params[ "message_id" ] );
        REQUIRE_FALSE( result[ "error" ].toString().isEmpty() );
    }
    REQUIRE( fixture.shown( "ui/message" ).size() == 1 );

    // Details and a multi-line value are bounded to 64 KiB.
    fixture.send( "ui/message", { { "message_id", "long" },
                                  { "text", "x" },
                                  { "details", QString( 70000, 'd' ) },
                                  { "input", QJsonObject{ { "kind", "multiline" },
                                                          { "value", QString( 70000, 'v' ) } } } } );
    REQUIRE( fixture.shown( "ui/message" ).last()[ "details" ].toString().size() == 65536 );
    REQUIRE( fixture.shown( "ui/message" ).last()[ "input" ].toObject()[ "value" ].toString().size()
             == 65536 );
    // A box without extras keeps the earlier result form.
    fixture.send( "ui/message", { { "message_id", "older" }, { "text", "x" } } );
    fixture.manager->finishMessage( PluginId, "older", "ok", false, { { "value", "ignored" } } );
    result = fixture.lastReceived( "ui/message_result", invalid.size() + 2 );
    REQUIRE( result
             == QJsonObject{ { "message_id", "older" }, { "button", "ok" }, { "timed_out", false } } );
}

TEST_CASE( "E17g2 file dialogs are checked, one at a time per window, and answered",
           "[plugins][E17]" )
{
    Notices fixture;
    const auto directory = QDir::fromNativeSeparators( fixture.temp.path() );
    fixture.send( "ui/file_dialog", { { "request_id", "f1" },
                                      { "mode", "open_many" },
                                      { "title", "Pick logs" },
                                      { "filter", "Logs (*.log);;All files (*)" },
                                      { "directory", directory } } );
    REQUIRE( fixture.shown( "ui/file_dialog" ).size() == 1 );
    auto shown = fixture.shown( "ui/file_dialog" ).front();
    REQUIRE( shown[ "window_id" ] == "w1" );
    REQUIRE( shown[ "mode" ] == "open_many" );
    REQUIRE( shown[ "title" ] == "Pick logs" );
    REQUIRE( shown[ "filter" ] == "Logs (*.log);;All files (*)" );
    REQUIRE( shown[ "directory" ] == directory );

    // One open dialog per plugin and window; another window may have its own.
    fixture.send( "ui/file_dialog", { { "request_id", "f2" } } );
    auto result = fixture.lastReceived( "ui/file_dialog_result", 1 );
    REQUIRE( result[ "request_id" ] == "f2" );
    REQUIRE( result[ "cancelled" ] == true );
    REQUIRE( result[ "paths" ].toArray().isEmpty() );
    REQUIRE_FALSE( result[ "error" ].toString().isEmpty() );
    fixture.send( "ui/file_dialog", { { "request_id", "f3" },
                                      { "mode", "save" },
                                      { "suggested_name", "out.txt" },
                                      { "window_id", "w2" } } );
    REQUIRE( fixture.shown( "ui/file_dialog" ).size() == 2 );
    REQUIRE( fixture.shown( "ui/file_dialog" ).last()[ "mode" ] == "save" );
    REQUIRE( fixture.shown( "ui/file_dialog" ).last()[ "suggested_name" ] == "out.txt" );

    // Invalid requests are answered with an error.
    const QList<QJsonObject> invalid{
        QJsonObject{ { "request_id", "bad1" }, { "mode", "folder" } },
        QJsonObject{ { "request_id", "bad2" }, { "directory", "relative/dir" } },
        QJsonObject{ { "request_id", "bad3" }, { "filter", 7 } },
        QJsonObject{ { "request_id", "bad4" }, { "suggested_name", "a/b.txt" } },
        QJsonObject{ { "request_id", "bad5" }, { "window_id", "nowhere" } },
    };
    for ( qsizetype index = 0; index < invalid.size(); ++index ) {
        fixture.send( "ui/file_dialog", invalid[ index ] );
        result = fixture.lastReceived( "ui/file_dialog_result", index + 2 );
        INFO( index );
        REQUIRE( result[ "request_id" ] == invalid[ index ][ "request_id" ] );
        REQUIRE( result[ "cancelled" ] == true );
        REQUIRE_FALSE( result[ "error" ].toString().isEmpty() );
    }

    // The window answers once, with forward slashes.
    fixture.manager->finishFileDialog(
        PluginId, "f1", { QDir::toNativeSeparators( "C:/logs/a.log" ), "C:/logs/b.log" }, false );
    fixture.manager->finishFileDialog( PluginId, "f1", {}, true );
    result = fixture.lastReceived( "ui/file_dialog_result", invalid.size() + 2 );
    REQUIRE( result
             == QJsonObject{ { "request_id", "f1" },
                             { "paths", QJsonArray{ "C:/logs/a.log", "C:/logs/b.log" } },
                             { "cancelled", false } } );
    // Now the first window can open another one.
    fixture.send( "ui/file_dialog", { { "request_id", "f4" }, { "mode", "directory" } } );
    REQUIRE( fixture.shown( "ui/file_dialog" ).size() == 3 );

    // A closing window cancels its dialogs.
    fixture.manager->closeWindow( "w2" );
    result = fixture.lastReceived( "ui/file_dialog_result", invalid.size() + 3 );
    REQUIRE( result
             == QJsonObject{ { "request_id", "f3" }, { "paths", QJsonArray{} }, { "cancelled", true } } );
}
