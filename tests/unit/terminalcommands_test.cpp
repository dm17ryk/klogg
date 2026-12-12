// Copyright (C) 2026 CILogg contributors
// SPDX-License-Identifier: GPL-3.0-or-later
// UT02a: the five terminal commands through the CLI parser, IPC request maps and MCP discovery.
#include <catch2/catch.hpp>

#include "cli.h"
#include "commander.h"
#include "mcp/mcp.h"

#include <QJsonDocument>
#include <QJsonObject>

#include <limits>

namespace {
CliParameters parse( QStringList arguments )
{
    arguments.prepend( QStringLiteral( "command" ) );
    arguments.prepend( QStringLiteral( "cilogg" ) );
    return CliParameters( arguments );
}
const QStringList epochArguments{ "--endpoint-id", "ep-1", "--connection-generation",
                                  "18446744073709551615" };
} // namespace

TEST_CASE( "Terminal commands parse, round trip and are discoverable", "[commander][terminal][UT02a]" )
{
    const CliParameters help( { "cilogg", "command", "--help" } );
    const auto catalog
        = cilogg::mcp::parseCommandHelp( help.exit_message ).value( "commands" ).toObject();
    for ( const auto* action : { "get_terminal_state", "get_terminal_screen", "set_terminal_mode",
                                 "resize_terminal", "set_terminal_automation_permission" } ) {
        CHECK( catalog.contains( action ) );
        const auto parsed = commanderActionFromString( action );
        REQUIRE( parsed );
        CHECK( isCommanderTerminalAction( *parsed ) );
        CHECK( commanderActionToString( *parsed ) == action );
    }
    CHECK_FALSE( isCommanderTerminalAction( CommanderAction::SetActionsEnabled ) );

    auto mode = parse( QStringList{ "--action", "set_terminal_mode", "--terminal-mode", "INSPECT",
                                    "--tab-id", "t1" }
                       + epochArguments );
    REQUIRE_FALSE( mode.parse_error );
    REQUIRE( mode.commander_request );
    CHECK( mode.commander_request->terminal.mode == "inspect" );
    CHECK( mode.commander_request->terminal.endpointId == "ep-1" );
    // 2^64-1 survives the CLI, the IPC map and back exactly.
    CHECK( mode.commander_request->terminal.connectionGeneration
           == std::numeric_limits<quint64>::max() );
    const auto map = commanderRequestToVariantMap( *mode.commander_request );
    CHECK( map.value( "terminal" ).toMap().value( "connection_generation" ).toString()
           == "18446744073709551615" );
    const auto restored = commanderRequestFromVariantMap( map );
    REQUIRE( restored );
    CHECK( restored->terminal.connectionGeneration == std::numeric_limits<quint64>::max() );
    CHECK( restored->tabId == "t1" );

    auto screen = parse( { "--action", "get_terminal_screen", "--first-cell", "200",
                           "--cell-count", "16384", "--attachment-id", "a-1",
                           "--connection-generation", "7", "--screen-revision",
                           "9007199254740993" } );
    REQUIRE_FALSE( screen.parse_error );
    CHECK( screen.commander_request->terminal.firstCell == 200 );
    CHECK( screen.commander_request->terminal.cellCount == 16384 );
    CHECK( screen.commander_request->terminal.revision == quint64( 9007199254740993ULL ) );

    auto resize
        = parse( QStringList{ "--action", "resize_terminal", "--columns", "1000", "--rows", "500" }
                 + epochArguments );
    REQUIRE_FALSE( resize.parse_error );
    CHECK( resize.commander_request->terminal.columns == 1000 );
    CHECK( resize.commander_request->terminal.rows == 500 );

    auto permission
        = parse( QStringList{ "--action", "set_terminal_automation_permission", "--enabled" }
                 + epochArguments );
    REQUIRE_FALSE( permission.parse_error );
    CHECK( permission.commander_request->enabled == true );

    CHECK_FALSE( parse( { "--action", "get_terminal_state" } ).parse_error );
}

TEST_CASE( "Terminal command values are validated, never clamped", "[commander][terminal][UT02a]" )
{
    // One over every bound, negative, fractional and non-numeric values are refused.
    CHECK( parse( QStringList{ "--action", "resize_terminal", "--columns", "1001", "--rows", "1" }
                  + epochArguments )
               .parse_error );
    CHECK( parse( QStringList{ "--action", "resize_terminal", "--columns", "1", "--rows", "501" }
                  + epochArguments )
               .parse_error );
    CHECK( parse( { "--action", "get_terminal_screen", "--cell-count", "16385" } ).parse_error );
    CHECK( parse( { "--action", "get_terminal_screen", "--first-cell", "-1" } ).parse_error );
    CHECK( parse( { "--action", "get_terminal_screen", "--cell-count", "1.5" } ).parse_error );
    CHECK( parse( { "--action", "get_terminal_screen", "--screen-revision", "-3" } ).parse_error );
    CHECK( parse( { "--action", "get_terminal_screen", "--screen-revision",
                    "18446744073709551616" } )
               .parse_error );
    CHECK( parse( { "--action", "get_terminal_screen", "--connection-generation", "1e3" } )
               .parse_error );
    // Terminal options belong to the terminal commands only.
    CHECK( parse( { "--action", "set_actions_enabled", "--enabled", "--columns", "80" } )
               .parse_error );
    // The permission needs a state; the other commands take none.
    CHECK( parse( QStringList{ "--action", "set_terminal_automation_permission" }
                  + epochArguments )
               .parse_error );
    CHECK( parse( { "--action", "get_terminal_state", "--enabled" } ).parse_error );

    // Request maps are strict too: generations must be decimal strings (JSON numbers lose
    // precision), counts whole numbers, and unknown fields are refused.
    QString error;
    CHECK_FALSE( commanderTerminalFieldsFromVariantMap(
        { { "connection_generation", 9007199254740993.0 } }, &error ) );
    CHECK_FALSE( commanderTerminalFieldsFromVariantMap( { { "first_cell", 1.5 } }, &error ) );
    CHECK_FALSE( commanderTerminalFieldsFromVariantMap( { { "rows", -1 } }, &error ) );
    CHECK_FALSE( commanderTerminalFieldsFromVariantMap( { { "input", "x" } }, &error ) );
    CHECK( error.contains( "input" ) );
    const auto whole = commanderTerminalFieldsFromVariantMap( { { "first_cell", 40.0 } } );
    REQUIRE( whole );
    CHECK( whole->firstCell == 40 );
    CHECK_FALSE( commanderRequestFromVariantMap(
        { { "action", "get_terminal_state" }, { "terminal", "not an object" } } ) );
}

TEST_CASE( "Terminal input commands parse, round trip and are discoverable",
           "[commander][terminal][UT03a]" )
{
    const CliParameters help( { "cilogg", "command", "--help" } );
    const auto catalog = cilogg::mcp::parseCommandHelp( help.exit_message );
    const auto commands = catalog.value( "commands" ).toObject();
    const auto options = catalog.value( "options" ).toObject();
    for ( const auto* action : { "set_terminal_input", "set_terminal_input_permission",
                                 "send_terminal_key", "paste_terminal_text" } ) {
        CHECK( commands.contains( action ) );
        const auto parsed = commanderActionFromString( action );
        REQUIRE( parsed );
        CHECK( isCommanderTerminalAction( *parsed ) );
        CHECK( isCommanderTerminalInputAction( *parsed ) );
        CHECK( commanderActionToString( *parsed ) == action );
    }
    CHECK_FALSE( isCommanderTerminalInputAction( CommanderAction::SetTerminalMode ) );
    for ( const auto* option : { "terminal_key", "key_modifiers", "terminal_text",
                                 "confirm_multiline" } )
        CHECK( options.contains( option ) );

    auto arm = parse( QStringList{ "--action", "set_terminal_input", "--enabled" } + epochArguments );
    REQUIRE_FALSE( arm.parse_error );
    CHECK( arm.commander_request->enabled == true );
    auto grant = parse( QStringList{ "--action", "set_terminal_input_permission", "--disabled" }
                        + epochArguments );
    REQUIRE_FALSE( grant.parse_error );
    CHECK( grant.commander_request->enabled == false );

    auto key = parse( QStringList{ "--action", "send_terminal_key", "--terminal-key", "LEFT",
                                   "--key-modifiers", "control+Alt" }
                      + epochArguments );
    REQUIRE_FALSE( key.parse_error );
    CHECK( key.commander_request->terminal.key == "left" );
    CHECK( key.commander_request->terminal.control );
    CHECK( key.commander_request->terminal.alt );
    CHECK_FALSE( key.commander_request->terminal.shift );

    // Text is sent exactly as given: spaces, control characters and line ends survive the CLI,
    // the IPC map and back.
    const QString typed = QStringLiteral( "  ls\x03 -l\n" );
    auto text = parse( QStringList{ "--action", "send_terminal_key", "--terminal-text", typed }
                       + epochArguments );
    REQUIRE_FALSE( text.parse_error );
    CHECK( text.commander_request->terminal.text == typed );
    const auto map = commanderRequestToVariantMap( *text.commander_request );
    const auto restored = commanderRequestFromVariantMap( map );
    REQUIRE( restored );
    CHECK( restored->terminal.text == typed );

    auto paste = parse( QStringList{ "--action", "paste_terminal_text", "--terminal-text",
                                     "one\ntwo", "--confirm-multiline" }
                        + epochArguments );
    REQUIRE_FALSE( paste.parse_error );
    CHECK( paste.commander_request->terminal.confirmMultiline );
    const auto pasteBack
        = commanderRequestFromVariantMap( commanderRequestToVariantMap( *paste.commander_request ) );
    REQUIRE( pasteBack );
    CHECK( pasteBack->terminal.text == "one\ntwo" );
    CHECK( pasteBack->terminal.confirmMultiline );
    const auto keyBack
        = commanderRequestFromVariantMap( commanderRequestToVariantMap( *key.commander_request ) );
    REQUIRE( keyBack );
    CHECK( keyBack->terminal.key == "left" );
    CHECK( keyBack->terminal.control );
    CHECK( keyBack->terminal.alt );
}

TEST_CASE( "Terminal input values are validated", "[commander][terminal][UT03a]" )
{
    // Both switches need a state.
    CHECK( parse( QStringList{ "--action", "set_terminal_input" } + epochArguments ).parse_error );
    CHECK( parse( QStringList{ "--action", "set_terminal_input_permission" } + epochArguments )
               .parse_error );
    // Only named keys and the three modifiers.
    CHECK( parse( QStringList{ "--action", "send_terminal_key", "--terminal-key", "f13" }
                  + epochArguments )
               .parse_error );
    CHECK( parse( QStringList{ "--action", "send_terminal_key", "--terminal-key", "up",
                               "--key-modifiers", "super" }
                  + epochArguments )
               .parse_error );
    // Input fields belong to the input commands.
    CHECK( parse( { "--action", "get_terminal_state", "--terminal-text", "x" } ).parse_error );
    CHECK( parse( QStringList{ "--action", "set_terminal_mode", "--terminal-mode", "inspect",
                               "--confirm-multiline" }
                  + epochArguments )
               .parse_error );

    QString error;
    CHECK_FALSE( commanderTerminalFieldsFromVariantMap( { { "key", "f13" } }, &error ) );
    CHECK_FALSE(
        commanderTerminalFieldsFromVariantMap( { { "modifiers", "control+meta" } }, &error ) );
    CHECK_FALSE( commanderTerminalFieldsFromVariantMap( { { "text", 3 } }, &error ) );
    CHECK_FALSE(
        commanderTerminalFieldsFromVariantMap( { { "confirm_multiline", "yes" } }, &error ) );
    // A bounded transport: longer texts are refused, never cut.
    CHECK_FALSE( commanderTerminalFieldsFromVariantMap(
        { { "text", QString( 65537, QLatin1Char( 'a' ) ) } }, &error ) );
    const auto longest = commanderTerminalFieldsFromVariantMap(
        { { "text", QString( 65536, QLatin1Char( 'a' ) ) } }, &error );
    REQUIRE( longest );
    CHECK( longest->text.size() == 65536 );
}

TEST_CASE( "The journal of terminal input holds no typed text", "[commander][terminal][UT03a]" )
{
    CommanderRequest request;
    request.action = CommanderAction::PasteTerminalText;
    request.origin = CommanderOriginMcp;
    request.tabId = QStringLiteral( "t1" );
    request.terminal.text = QStringLiteral( "secret-password\n" );
    request.terminal.endpointId = QStringLiteral( "ep-1" );
    request.terminal.connectionGeneration = 7;
    auto refused = commanderFailure( CommanderResultCode::InvalidRequest, "refused" );
    refused.payload.insert( QStringLiteral( "reason" ), QStringLiteral( "permission_denied" ) );
    const auto entry = commanderTerminalInputJournal( request, refused );
    CHECK( entry.value( "action" ) == "paste_terminal_text" );
    CHECK( entry.value( "origin" ) == "mcp" );
    CHECK( entry.value( "tabId" ) == "t1" );
    CHECK( entry.value( "inputBytes" ).toInt() == 16 );
    CHECK( entry.value( "ok" ) == false );
    CHECK( entry.value( "reason" ) == "permission_denied" );
    const auto everything = QJsonDocument( QJsonObject::fromVariantMap( entry ) ).toJson();
    CHECK_FALSE( everything.contains( "secret" ) );

    CommanderRequest key;
    key.action = CommanderAction::SendTerminalKey;
    key.origin = CommanderOriginPython;
    key.terminal.key = QStringLiteral( "enter" );
    const auto keyEntry = commanderTerminalInputJournal( key, commanderSuccess() );
    CHECK( keyEntry.value( "ok" ) == true );
    CHECK_FALSE( keyEntry.contains( "key" ) );
    CHECK_FALSE(
        QJsonDocument( QJsonObject::fromVariantMap( keyEntry ) ).toJson().contains( "enter" ) );
}

TEST_CASE( "A request map cannot claim the GUI origin", "[commander][terminal][UT02a]" )
{
    // The GUI's manual permission bypass depends on the origin, which only the receiving
    // transport sets; a serialized field is ignored.
    const auto restored
        = commanderRequestFromVariantMap( { { "action", "set_terminal_mode" },
                                            { "origin", CommanderOriginGui },
                                            { "terminal", QVariantMap{ { "mode", "inspect" } } } } );
    REQUIRE( restored );
    CHECK( restored->origin.isEmpty() );
}
