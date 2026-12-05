// Copyright (C) 2026 CILogg contributors
// SPDX-License-Identifier: GPL-3.0-or-later
// UT02a: the five terminal commands through the CLI parser, IPC request maps and MCP discovery.
#include <catch2/catch.hpp>

#include "cli.h"
#include "commander.h"
#include "mcp/mcp.h"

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
