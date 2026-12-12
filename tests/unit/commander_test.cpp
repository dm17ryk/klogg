#include <catch2/catch.hpp>

#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSettings>
#include <QTemporaryDir>
#include <QTimer>
#ifdef Q_OS_WIN
#include <qt_windows.h>
#endif

#include "actionruntime.h"
#include "actionsmanager.h"
#include "cli.h"
#include "commander.h"
#include "comportutils.h"
#include "configuration.h"
#include "predefinedfilters.h"
#include "mcp/mcp.h"

TEST_CASE( "Preview decoder commands preserve configuration and discovery", "[commander][previewdecodercommands]" )
{
    const CliParameters help( { "cilogg", "command", "--help" } );
    const auto catalog = cilogg::mcp::parseCommandHelp( help.exit_message ).value( "commands" ).toObject();
    CHECK( catalog.value( "preview_message" ).toString().contains( "decoder (auto/json/tshark)" ) );
    CHECK_FALSE( catalog.value( "show_preview_decoder_settings" ).toString().contains( "inputEncoding" ) );
    for ( const auto& action : { "get_preview_decoder", "set_preview_decoder", "show_preview_decoder_settings" } ) {
        QStringList argv{ "cilogg", "command", "--action", action };
        if ( QString( action ) == "set_preview_decoder" )
            argv << "--analysis-json" << R"({"enabled":false,"lua":[]})";
        CliParameters cli( argv );
        REQUIRE_FALSE( cli.parse_error );
        REQUIRE( cli.commander_request );
        const auto restored = commanderRequestFromVariantMap( commanderRequestToVariantMap( *cli.commander_request ) );
        REQUIRE( restored );
        CHECK( commanderActionToString( restored->action ) == action );
        CHECK( catalog.contains( action ) );
        CHECK( restored->analysisArguments == cli.commander_request->analysisArguments );
    }
    CHECK( CliParameters( { "cilogg", "command", "--action", "set_preview_decoder", "--analysis-json", "[]" } ).parse_error );
    CHECK( CliParameters( { "cilogg", "command", "--action", "get_preview_decoder", "--analysis-json", "{}" } ).parse_error );
    CHECK( CliParameters( { "cilogg", "command", "--action", "show_preview_decoder_settings", "--analysis-json", "{}" } ).parse_error );
}

TEST_CASE( "Analysis commands preserve JSON options through CLI and IPC", "[commander][analysiscommands]" )
{
    const QString json = R"json({"scope":"text","text":"first\nsecond","pattern":"(?<v>\\w+)","requestRevision":"9007199254740993"})json";
    CliParameters evaluate( { "cilogg", "command", "--action", "regex_evaluate", "--analysis-json", json } );
    REQUIRE_FALSE( evaluate.parse_error );
    REQUIRE( evaluate.commander_request );
    const auto restored = commanderRequestFromVariantMap( commanderRequestToVariantMap( *evaluate.commander_request ) );
    REQUIRE( restored );
    CHECK( restored->analysisArguments == evaluate.commander_request->analysisArguments );
    CHECK( restored->analysisArguments.value( "requestRevision" ) == "9007199254740993" );
    for ( const auto& action : { "get_analysis_job", "get_analysis_results", "cancel_analysis_job", "release_analysis_job" } ) {
        CliParameters command( { "cilogg", "command", "--action", action, "--job-id", "job" } );
        REQUIRE_FALSE( command.parse_error );
        CHECK( commanderActionToString( command.commander_request->action ) == action );
        CHECK( command.commander_request->analysisArguments.value( "jobId" ) == "job" );
    }
    CliParameters page( { "cilogg", "command", "--action", "get_analysis_results", "--job-id", "job", "--cursor", "opaque", "--page-size", "12", "--window-index", "0", "--tab-index", "1" } );
    REQUIRE_FALSE( page.parse_error );
    CHECK( page.commander_request->analysisArguments.value( "pageSize" ).toInt() == 12 );
    CHECK( page.commander_request->analysisArguments.value( "cursor" ) == "opaque" );
    CHECK( page.commander_request->tabIndex == 1 );
    CHECK( CliParameters( { "cilogg", "command", "--action", "regex_evaluate", "--analysis-json", "[]" } ).parse_error );
    CHECK( CliParameters( { "cilogg", "command", "--action", "get_analysis_job" } ).parse_error );
    CHECK( CliParameters( { "cilogg", "command", "--action", "get_analysis_results", "--job-id", "job", "--page-size", "1.5" } ).parse_error );
}

TEST_CASE( "Format commands take their request as analysis JSON", "[commander][F02]" )
{
    // F02b: list_formats, get_format, validate_format and put_format.
    const QString put = R"json({"format":{"schemaVersion":1,"id":"2b6f4f3e-9c1d-4e7a-8b5c-0d1e2f3a4b5c","name":"x","parser":{"kind":"json"}},"expectedRevision":"3"})json";
    CliParameters command( { "cilogg", "command", "--action", "put_format", "--analysis-json", put } );
    REQUIRE_FALSE( command.parse_error );
    REQUIRE( command.commander_request );
    CHECK( command.commander_request->action == CommanderAction::PutFormat );
    CHECK( isCommanderAnalysisAction( command.commander_request->action ) );
    const auto& arguments = command.commander_request->analysisArguments;
    CHECK( arguments.value( "expectedRevision" ) == "3" );
    CHECK( arguments.value( "format" ).toMap().value( "parser" ).toMap().value( "kind" ) == "json" );
    const auto restored = commanderRequestFromVariantMap( commanderRequestToVariantMap( *command.commander_request ) );
    REQUIRE( restored );
    CHECK( restored->analysisArguments == arguments );

    // list_formats lists everything without JSON; the others need their request.
    CliParameters list( { "cilogg", "command", "--action", "list_formats" } );
    REQUIRE_FALSE( list.parse_error );
    CHECK( list.commander_request->analysisArguments.isEmpty() );
    for ( const auto& action : { "get_format", "validate_format", "put_format" } ) {
        INFO( action );
        CHECK( CliParameters( { "cilogg", "command", "--action", action } ).parse_error );
        CHECK( commanderActionToString( *commanderActionFromString( QString::fromLatin1( action ) ) ) == action );
    }

    const CliParameters help( { "cilogg", "command", "--help" } );
    const auto commands = cilogg::mcp::parseCommandHelp( help.exit_message ).value( "commands" ).toObject();
    for ( const auto& action : { "list_formats", "get_format", "validate_format", "put_format" } )
        CHECK( commands.contains( action ) );
}

TEST_CASE( "Source format commands name one tab and take analysis JSON", "[commander][F02]" )
{
    // F02b2: detect_format and get_source_format run without JSON; set_source_format needs it.
    CliParameters detect( { "cilogg", "command", "--action", "detect_format", "--source", "tab:t1",
                            "--analysis-json", R"json({"maxLines":50})json" } );
    REQUIRE_FALSE( detect.parse_error );
    REQUIRE( detect.commander_request );
    CHECK( detect.commander_request->action == CommanderAction::DetectFormat );
    CHECK( detect.commander_request->source == "tab:t1" );
    CHECK( detect.commander_request->analysisArguments.value( "maxLines" ).toInt() == 50 );
    CliParameters bare( { "cilogg", "command", "--action", "detect_format", "--tab-id", "t2" } );
    REQUIRE_FALSE( bare.parse_error );
    CHECK( bare.commander_request->tabId == "t2" );
    CHECK( bare.commander_request->analysisArguments.isEmpty() );
    CHECK_FALSE( CliParameters( { "cilogg", "command", "--action", "get_source_format" } ).parse_error );
    CHECK( CliParameters( { "cilogg", "command", "--action", "set_source_format" } ).parse_error );
    CliParameters set( { "cilogg", "command", "--action", "set_source_format", "--analysis-json",
                         R"json({"clear":true})json" } );
    REQUIRE_FALSE( set.parse_error );
    CHECK( set.commander_request->analysisArguments.value( "clear" ).toBool() );

    const CliParameters help( { "cilogg", "command", "--help" } );
    const auto commands = cilogg::mcp::parseCommandHelp( help.exit_message ).value( "commands" ).toObject();
    for ( const auto& action : { "detect_format", "set_source_format", "get_source_format" } ) {
        INFO( action );
        const auto parsed = commanderActionFromString( QString::fromLatin1( action ) );
        REQUIRE( parsed );
        CHECK( commanderActionToString( *parsed ) == action );
        CHECK( isCommanderAnalysisAction( *parsed ) );
        CHECK( commanderActionAcceptsSource( *parsed ) );
        CHECK( commands.contains( action ) );
    }
}

TEST_CASE( "Typed dataset requests travel whole as analysis JSON", "[commander][analysiscommands]" )
{
    // F01h2: the dataset selection and the typed cursor are objects, which no flag can carry.
    const QString typed = R"json({"jobId":"job","pageSize":3,"dataset":{"subpattern":0,"captures":["v"]},"cursor":{"kind":"cursor","token":"t"}})json";
    CliParameters page( { "cilogg", "command", "--action", "get_analysis_results", "--analysis-json", typed, "--tab-id", "t1" } );
    REQUIRE_FALSE( page.parse_error );
    REQUIRE( page.commander_request );
    const auto& arguments = page.commander_request->analysisArguments;
    CHECK( arguments.value( "jobId" ) == "job" );
    CHECK( arguments.value( "pageSize" ).toInt() == 3 );
    CHECK( arguments.value( "dataset" ).toMap().value( "captures" ).toList() == QVariantList{ "v" } );
    CHECK( arguments.value( "cursor" ).toMap().value( "token" ) == "t" );
    CHECK( page.commander_request->definitionPayload.isEmpty() );
    const auto restored = commanderRequestFromVariantMap( commanderRequestToVariantMap( *page.commander_request ) );
    REQUIRE( restored );
    CHECK( restored->analysisArguments == arguments );

    const QString describe = R"json({"jobId":"job","dataset":{"subpattern":0}})json";
    CliParameters described( { "cilogg", "command", "--action", "describe_dataset", "--analysis-json", describe } );
    REQUIRE_FALSE( described.parse_error );
    REQUIRE( described.commander_request );
    CHECK( commanderActionToString( described.commander_request->action ) == "describe_dataset" );
    CHECK( isCommanderAnalysisAction( described.commander_request->action ) );
    CHECK( described.commander_request->analysisArguments.value( "dataset" ).toMap().contains( "subpattern" ) );

    // The JSON is the request: no merge with the flags, and describe_dataset has no flag form.
    for ( const auto& flag : { QStringList{ "--job-id", "job" }, QStringList{ "--cursor", "c" }, QStringList{ "--page-size", "2" } } ) {
        QStringList argv{ "cilogg", "command", "--action", "get_analysis_results", "--analysis-json", typed };
        argv << flag;
        CHECK( CliParameters( argv ).parse_error );
    }
    for ( const auto& action : { "get_analysis_job", "cancel_analysis_job", "release_analysis_job", "describe_dataset" } ) {
        INFO( action );
        CHECK( CliParameters( { "cilogg", "command", "--action", action, "--job-id", "job", "--analysis-json", R"({"jobId":"job"})" } ).parse_error );
    }
    // A request file is read whole, as for the other analysis commands.
    QTemporaryDir directory;
    REQUIRE( directory.isValid() );
    QFile file( directory.filePath( "request.json" ) );
    REQUIRE( file.open( QIODevice::WriteOnly ) );
    file.write( R"({"jobId":"from-file"})" );
    file.close();
    for ( const auto& action : { "get_analysis_job", "cancel_analysis_job", "release_analysis_job" } ) {
        INFO( action );
        CliParameters fromFile( { "cilogg", "command", "--action", action, "--json-file", file.fileName() } );
        REQUIRE_FALSE( fromFile.parse_error );
        CHECK( fromFile.commander_request->analysisArguments == QVariantMap{ { "jobId", "from-file" } } );
    }
    CHECK( CliParameters( { "cilogg", "command", "--action", "describe_dataset", "--job-id", "job" } ).parse_error );
    CHECK( CliParameters( { "cilogg", "command", "--action", "describe_dataset", "--analysis-json", "[]" } ).parse_error );
    CHECK( CliParameters( { "cilogg", "command", "--action", "get_analysis_job", "--analysis-json", "{}", "--json-file", "x.json" } ).parse_error );

    // Native MCP builds its catalog from this help text; the JSON form is discoverable.
    const CliParameters help( { "cilogg", "command", "--help" } );
    const auto commands = cilogg::mcp::parseCommandHelp( help.exit_message ).value( "commands" ).toObject();
    CHECK( commands.value( "describe_dataset" ).toString().contains( "--analysis-json" ) );
    CHECK( commands.value( "get_analysis_results" ).toString().contains( "dataset" ) );
}

TEST_CASE( "Regex Lab commands support window selectors and round trip definitions", "[commander][regexlab]" )
{
    for ( const auto& name : { "show_regex_lab", "get_regex_lab", "set_regex_lab",
                               "apply_regex_lab_pattern" } ) {
        QStringList argv{ "cilogg", "command", "--action", name, "--window-index", "0" };
        if ( QString( name ) == "set_regex_lab" )
            argv << "--analysis-json" << R"json({"pattern":"(?<v>.+)","scope":"text","text":"sample"})json";
        CliParameters command( argv );
        REQUIRE_FALSE( command.parse_error );
        REQUIRE( command.commander_request );
        const auto request = *command.commander_request;
        CHECK( request.windowIndex == 0 );
        CHECK_FALSE( request.tabIndex );
        const auto restored = commanderRequestFromVariantMap( commanderRequestToVariantMap( request ) );
        REQUIRE( restored );
        CHECK( commanderActionToString( restored->action ) == name );
        CHECK( restored->definitionPayload == request.definitionPayload );
    }
    CHECK( CliParameters( { "cilogg", "command", "--action", "get_regex_lab", "--tab-index", "0" } ).parse_error );
    CHECK_FALSE( CliParameters( { "cilogg", "command", "--action", "get_analysis_job", "--job-id", "id", "--window-index", "0" } ).parse_error );
}

TEST_CASE( "source_selector_through_cli_ipc_and_mcp: tab-bound tools take one source option",
           "[commander][workbench][U15]" )
{
    const auto parse = []( QStringList arguments ) {
        arguments.prepend( "command" );
        arguments.prepend( "cilogg" );
        return CliParameters( arguments );
    };
    // Every U15b consumer accepts --source; the value survives the IPC round trip.
    const QList<QStringList> accepted{
        { "--action", "invoke_plugin", "--plugin-id", "p", "--plugin-action", "a", "--source",
          "all" },
        { "--action", "open_plugin_view", "--plugin-id", "p", "--view-id", "main", "--source",
          "tab:t-2" },
        { "--action", "run_script", "--script-file", "s.py", "--source", "all" },
        { "--action", "preview_message", "--analysis-json", R"({"line":3})", "--source",
          "tab:t-1" },
        { "--action", "search", "--text", "ERROR", "--source", "all", "--wait", "--timeout-ms",
          "500" },
    };
    for ( const auto& arguments : accepted ) {
        INFO( arguments.join( ' ' ).toStdString() );
        const auto cli = parse( arguments );
        REQUIRE_FALSE( cli.parse_error );
        REQUIRE( cli.commander_request );
        const auto restored = commanderRequestFromVariantMap(
            commanderRequestToVariantMap( *cli.commander_request ) );
        REQUIRE( restored );
        CHECK( restored->source == arguments.at( arguments.indexOf( "--source" ) + 1 ) );
        CHECK( restored->viewId == cli.commander_request->viewId );
    }
    const auto view = parse( { "--action", "open_plugin_view", "--plugin-id", "p", "--view-id",
                               "main", "--window-index", "1" } );
    REQUIRE_FALSE( view.parse_error );
    CHECK( view.commander_request->viewId == "main" );
    CHECK( view.commander_request->windowIndex == 1 );

    // A file source is made absolute on the caller's side.
    const auto file = parse( { "--action", "search", "--text", "x", "--source", "file:rel.log" } );
    REQUIRE_FALSE( file.parse_error );
    CHECK( file.commander_request->source
           == "file:" + QFileInfo( QStringLiteral( "rel.log" ) ).absoluteFilePath() );

    // A script needs either a tab selector or a source.
    CHECK( parse( { "--action", "run_script", "--script-file", "s.py" } ).parse_error );
    // Unsupported actions, bad selections and misplaced view ids are refused before IPC.
    CHECK( parse( { "--action", "set_filter", "--filter-string", "x", "--source", "all" } )
               .parse_error );
    CHECK( parse( { "--action", "search", "--text", "x", "--source", "window" } ).parse_error );
    CHECK( parse( { "--action", "search", "--text", "x", "--source", "tab:" } ).parse_error );
    CHECK( parse( { "--action", "invoke_plugin", "--plugin-id", "p", "--view-id", "v" } )
               .parse_error );
    CHECK( parse( { "--action", "open_plugin_view", "--plugin-id", "p" } ).parse_error );
    CHECK( parse( { "--action", "get_info", "--wait" } ).parse_error );
    // IPC refuses a non-string source.
    auto map
        = commanderRequestToVariantMap( *parse( { "--action", "get_info" } ).commander_request );
    map.insert( "source", 5 );
    CHECK_FALSE( commanderRequestFromVariantMap( map ) );

    // Native MCP discovers the same options (it builds its schema from this help text).
    const CliParameters help( { "cilogg", "command", "--help" } );
    const auto catalog = cilogg::mcp::parseCommandHelp( help.exit_message );
    const auto options = catalog.value( "options" ).toObject();
    CHECK( options.value( "source" ).toObject().value( "flag" ).toString() == "--source" );
    CHECK( options.value( "view_id" ).toObject().value( "flag" ).toString() == "--view-id" );
    CHECK( catalog.value( "commands" ).toObject().contains( "open_plugin_view" ) );
}

TEST_CASE( "Commander waits for readable responses without resending", "[commander][transport]" )
{
    QTemporaryDir directory;
    const auto path = directory.filePath( "response.json" );
    QString error;
    QTimer::singleShot( 40, [&]() { writeCommanderResult( path, commanderSuccess( "delayed" ) ); } );
    auto result = waitForCommanderResult( path, 1000, &error );
    REQUIRE( result );
    REQUIRE( result->message == "delayed" );
    REQUIRE( error.isEmpty() );
#ifdef Q_OS_WIN
    const auto handle = CreateFileW( reinterpret_cast<LPCWSTR>( path.utf16() ), GENERIC_READ, 0,
                                     nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr );
    REQUIRE( handle != INVALID_HANDLE_VALUE );
    QTimer::singleShot( 60, [handle]() { CloseHandle( handle ); } );
    REQUIRE_FALSE( readCommanderResult( path, &error ) );
    result = waitForCommanderResult( path, 1000, &error );
    REQUIRE( result );
    REQUIRE( result->message == "delayed" );
    REQUIRE( error.isEmpty() );
#endif
    QFile::remove( path );
    REQUIRE_FALSE( waitForCommanderResult( path, 40, &error ) );
    REQUIRE_FALSE( error.isEmpty() );
}

TEST_CASE( "Commander exposes dialog controls through CLI and IPC", "[commander][automation]" )
{
    for ( const auto& name : { "get_ui", "set_ui", "activate_ui" } ) {
        const auto action = commanderActionFromString( name );
        REQUIRE( action.has_value() );
        REQUIRE( commanderActionToString( *action ) == name );
        CommanderRequest request;
        request.action = *action;
        request.objectName = "ui:123/2";
        request.definitionPayload = { { "text", "value" } };
        const auto restored = commanderRequestFromVariantMap( commanderRequestToVariantMap( request ) );
        REQUIRE( restored.has_value() );
        REQUIRE( restored->action == request.action );
        REQUIRE( restored->objectName == request.objectName );
        REQUIRE( restored->definitionPayload == request.definitionPayload );
    }
    CliParameters inspect( { "cilogg", "command", "--action", "get_ui", "--window-index", "2" } );
    REQUIRE_FALSE( inspect.parse_error );
    REQUIRE( inspect.commander_request->windowIndex == 2 );
    CliParameters existingOnly( { "cilogg", "command", "--action", "open_file", "--file",
                                 "test.log", "--require-running" } );
    REQUIRE_FALSE( existingOnly.parse_error );
    REQUIRE( existingOnly.commander_require_running );
    CliParameters activate( { "cilogg", "command", "--action", "activate_ui", "--object-name", "ok" } );
    REQUIRE_FALSE( activate.parse_error );
    REQUIRE( activate.commander_request->objectName == "ok" );
    CliParameters missing( { "cilogg", "command", "--action", "set_ui" } );
    REQUIRE( missing.parse_error );
    QTemporaryDir directory;
    QFile file( directory.filePath( "properties.json" ) );
    REQUIRE( file.open( QIODevice::WriteOnly ) );
    file.write( "{\"text\":\"updated\"}" );
    file.close();
    CliParameters edit( { "cilogg", "command", "--action", "set_ui", "--object-name", "field",
                          "--json-file", file.fileName() } );
    REQUIRE_FALSE( edit.parse_error );
    REQUIRE( edit.commander_request->definitionPayload.value( "text" ).toString() == "updated" );
}

namespace {
struct ComDefaultsRestoreGuard {
    QSerialPort::BaudRate baudRate = Configuration::get().defaultComBaudRate();
    QSerialPort::DataBits dataBits = Configuration::get().defaultComDataBits();
    QSerialPort::Parity parity = Configuration::get().defaultComParity();
    QSerialPort::StopBits stopBits = Configuration::get().defaultComStopBits();
    QSerialPort::FlowControl flowControl = Configuration::get().defaultComFlowControl();
    QString logPath = Configuration::get().defaultComLogPath();
    bool timestamps = Configuration::get().defaultComTimestampEnabled();
    QString timestampFormat = Configuration::get().defaultComTimestampFormat();
    bool logTransmits = Configuration::get().defaultComLogTransmits();

    ~ComDefaultsRestoreGuard()
    {
        auto& config = Configuration::getSynced();
        config.setDefaultComBaudRate( baudRate );
        config.setDefaultComDataBits( dataBits );
        config.setDefaultComParity( parity );
        config.setDefaultComStopBits( stopBits );
        config.setDefaultComFlowControl( flowControl );
        config.setDefaultComLogPath( logPath );
        config.setDefaultComTimestampEnabled( timestamps );
        config.setDefaultComTimestampFormat( timestampFormat );
        config.setDefaultComLogTransmits( logTransmits );
    }
};
} // namespace

TEST_CASE( "Commander CLI parses open_file requests", "[commander][cli]" )
{
    CliParameters parameters(
        { "cilogg", "command", "--action", "open_file", "--file", "relative.log", "--follow" } );

    REQUIRE_FALSE( parameters.parse_error );
    REQUIRE( parameters.commander_request.has_value() );
    REQUIRE( parameters.commander_request->action == CommanderAction::OpenFile );
    REQUIRE( parameters.commander_request->followFile );
    REQUIRE( parameters.commander_request->filePath.endsWith( "relative.log" ) );
}

TEST_CASE( "Commander CLI exposes command help", "[commander][cli]" )
{
    CliParameters parameters( { "cilogg", "command", "--help" } );

    REQUIRE( parameters.exit_requested );
    REQUIRE( parameters.exit_code == EXIT_SUCCESS );
    REQUIRE( parameters.exit_message.contains( "open_com" ) );
    REQUIRE( parameters.exit_message.contains( "get_info" ) );
    REQUIRE( parameters.exit_message.contains( "get_actions" ) );
    REQUIRE( parameters.exit_message.contains( "get_responses" ) );
    REQUIRE( parameters.exit_message.contains( "create_action" ) );
    REQUIRE( parameters.exit_message.contains( "update_response" ) );
    REQUIRE( parameters.exit_message.contains( "send_action" ) );
    REQUIRE( parameters.exit_message.contains( "wait_response" ) );
    REQUIRE( parameters.exit_message.contains( "start_comm" ) );
    REQUIRE( parameters.exit_message.contains( "play_comm" ) );
    REQUIRE( parameters.exit_message.contains( "pause_comm" ) );
    REQUIRE( parameters.exit_message.contains( "start_new_comm_file" ) );
    REQUIRE( parameters.exit_message.contains( "get_comm_status" ) );
    REQUIRE( parameters.exit_message.contains( "get_response_counter" ) );
    REQUIRE( parameters.exit_message.contains( "run_script" ) );
    REQUIRE( parameters.exit_message.contains( "get_script_status" ) );
    REQUIRE( parameters.exit_message.contains( "get_script_subscriptions" ) );
    REQUIRE( parameters.exit_message.contains( "clear_script_subscriptions" ) );
    REQUIRE( parameters.exit_message.contains( "run_global_script" ) );
    REQUIRE( parameters.exit_message.contains( "get_global_script_status" ) );
    REQUIRE( parameters.exit_message.contains( "get_global_script_subscriptions" ) );
    REQUIRE( parameters.exit_message.contains( "clear_global_script_subscriptions" ) );
    REQUIRE( parameters.exit_message.contains( "run_scenario" ) );
    REQUIRE( parameters.exit_message.contains( "run_suite" ) );
    REQUIRE( parameters.exit_message.contains( "stop_scenario_run" ) );
    REQUIRE( parameters.exit_message.contains( "get_scenario_status" ) );
    REQUIRE( parameters.exit_message.contains( "get_scenario_report" ) );
    REQUIRE( parameters.exit_message.contains( "get_filters" ) );
    REQUIRE( parameters.exit_message.contains( "set_filter" ) );
    REQUIRE( parameters.exit_message.contains( "close_cilogg" ) );
    REQUIRE( parameters.exit_message.contains( "close_tab" ) );
    REQUIRE( parameters.exit_message.contains( "--port <name>" ) );
}

TEST_CASE( "Scenario batch CLI parses run and utility requests", "[scenario][cli]" )
{
    CliParameters runSuite( { "cilogg", "scenario", "run", "--suite-file", "suite.json",
                              "--device-map-file", "devices.json", "--report-dir", "reports" } );
    REQUIRE_FALSE( runSuite.parse_error );
    REQUIRE( runSuite.scenario_batch_request.has_value() );
    REQUIRE( runSuite.scenario_batch_request->action == ScenarioBatchAction::Run );
    REQUIRE( runSuite.scenario_batch_request->suiteFilePath.endsWith( "suite.json" ) );
    REQUIRE( runSuite.scenario_batch_request->deviceMapFilePath.endsWith( "devices.json" ) );
    REQUIRE( runSuite.scenario_batch_request->reportDirPath.endsWith( "reports" ) );

    CliParameters runScenario( { "cilogg", "scenario", "run", "--scenario-file", "scenario.py",
                                 "--args-json-file", "args.json" } );
    REQUIRE_FALSE( runScenario.parse_error );
    REQUIRE( runScenario.scenario_batch_request.has_value() );
    REQUIRE( runScenario.scenario_batch_request->action == ScenarioBatchAction::Run );
    REQUIRE( runScenario.scenario_batch_request->scenarioFilePath.endsWith( "scenario.py" ) );
    REQUIRE( runScenario.scenario_batch_request->argsJsonFilePath.endsWith( "args.json" ) );

    CliParameters validateSuite( { "cilogg", "scenario", "validate", "--suite-file", "suite.json",
                                   "--device-map-file", "devices.json" } );
    REQUIRE_FALSE( validateSuite.parse_error );
    REQUIRE( validateSuite.scenario_batch_request.has_value() );
    REQUIRE( validateSuite.scenario_batch_request->action == ScenarioBatchAction::Validate );

    CliParameters listDevices(
        { "cilogg", "scenario", "list-devices", "--suite-file", "suite.json" } );
    REQUIRE_FALSE( listDevices.parse_error );
    REQUIRE( listDevices.scenario_batch_request.has_value() );
    REQUIRE( listDevices.scenario_batch_request->action == ScenarioBatchAction::ListDevices );
}

TEST_CASE( "Scenario batch CLI rejects invalid combinations", "[scenario][cli]" )
{
    CliParameters missingTarget( { "cilogg", "scenario", "run" } );
    REQUIRE( missingTarget.parse_error );
    REQUIRE( missingTarget.parse_error_message.contains( "exactly one" ) );

    CliParameters conflictingTargets( { "cilogg", "scenario", "run", "--suite-file", "suite.json",
                                        "--scenario-file", "scenario.py" } );
    REQUIRE( conflictingTargets.parse_error );
    REQUIRE( conflictingTargets.parse_error_message.contains( "exactly one" ) );

    CliParameters suiteWithArgs( { "cilogg", "scenario", "run", "--suite-file", "suite.json",
                                   "--args-json-file", "args.json" } );
    REQUIRE( suiteWithArgs.parse_error );
    REQUIRE( suiteWithArgs.parse_error_message.contains( "--args-json-file" ) );

    CliParameters validateInvalid( { "cilogg", "scenario", "validate", "--suite-file", "suite.json",
                                     "--report-dir", "reports" } );
    REQUIRE( validateInvalid.parse_error );
    REQUIRE( validateInvalid.parse_error_message.contains( "only accepts" ) );

    CliParameters listInvalid( { "cilogg", "scenario", "list-devices", "--suite-file", "suite.json",
                                 "--device-map-file", "devices.json" } );
    REQUIRE( listInvalid.parse_error );
    REQUIRE( listInvalid.parse_error_message.contains( "only accepts" ) );
}

TEST_CASE( "Main CLI exposes remote lab help", "[lab][cli]" )
{
    CliParameters parameters( { "cilogg", "--help" } );

    REQUIRE( parameters.exit_requested );
    REQUIRE( parameters.exit_code == EXIT_SUCCESS );
    REQUIRE( parameters.exit_message.contains( "lab-controller serve" ) );
    REQUIRE( parameters.exit_message.contains( "lab-agent run" ) );
    REQUIRE( parameters.exit_message.contains( "lab submit" ) );
    REQUIRE( parameters.exit_message.contains( "lab artifacts" ) );
}

TEST_CASE( "Lab CLI parses controller and agent requests", "[lab][cli]" )
{
    CliParameters controller( { "cilogg", "lab-controller", "serve", "--listen", "127.0.0.1:5091",
                                "--state-dir", "lab-state", "--token-file", "token.txt" } );
    REQUIRE_FALSE( controller.parse_error );
    REQUIRE( controller.lab_request.has_value() );
    REQUIRE( controller.lab_request->mode == LabCliMode::ControllerServe );
    REQUIRE( controller.lab_request->listenAddress == "127.0.0.1" );
    REQUIRE( controller.lab_request->listenPort == 5091 );
    REQUIRE( controller.lab_request->stateDirPath.endsWith( "lab-state" ) );
    REQUIRE( controller.lab_request->tokenFilePath.endsWith( "token.txt" ) );

    CliParameters agent( { "cilogg", "lab-agent", "run", "--controller-url",
                           "http://127.0.0.1:5091", "--agent-config", "agent.json", "--token-file",
                           "token.txt" } );
    REQUIRE_FALSE( agent.parse_error );
    REQUIRE( agent.lab_request.has_value() );
    REQUIRE( agent.lab_request->mode == LabCliMode::AgentRun );
    REQUIRE( agent.lab_request->controllerUrl == "http://127.0.0.1:5091" );
    REQUIRE( agent.lab_request->agentConfigPath.endsWith( "agent.json" ) );
    REQUIRE( agent.lab_request->tokenFilePath.endsWith( "token.txt" ) );
}

TEST_CASE( "Lab operator CLI parses requests", "[lab][cli]" )
{
    CliParameters submitSuite( { "cilogg", "lab", "submit", "--controller-url",
                                 "http://127.0.0.1:5091", "--token-file", "token.txt",
                                 "--suite-file", "suite.json", "--agent-label", "rack-a",
                                 "--report-dir", "reports" } );
    REQUIRE_FALSE( submitSuite.parse_error );
    REQUIRE( submitSuite.lab_request.has_value() );
    REQUIRE( submitSuite.lab_request->mode == LabCliMode::Submit );
    REQUIRE( submitSuite.lab_request->suiteFilePath.endsWith( "suite.json" ) );
    REQUIRE( submitSuite.lab_request->agentLabel == "rack-a" );
    REQUIRE( submitSuite.lab_request->reportDirPath.endsWith( "reports" ) );

    CliParameters queue( { "cilogg", "lab", "queue", "--controller-url", "http://127.0.0.1:5091",
                           "--token-file", "token.txt" } );
    REQUIRE_FALSE( queue.parse_error );
    REQUIRE( queue.lab_request.has_value() );
    REQUIRE( queue.lab_request->mode == LabCliMode::Queue );

    CliParameters status( { "cilogg", "lab", "status", "--controller-url", "http://127.0.0.1:5091",
                            "--token-file", "token.txt", "--job-id", "job-1" } );
    REQUIRE_FALSE( status.parse_error );
    REQUIRE( status.lab_request.has_value() );
    REQUIRE( status.lab_request->mode == LabCliMode::Status );
    REQUIRE( status.lab_request->jobId == "job-1" );

    CliParameters cancel( { "cilogg", "lab", "cancel", "--controller-url", "http://127.0.0.1:5091",
                            "--token-file", "token.txt", "--job-id", "job-2" } );
    REQUIRE_FALSE( cancel.parse_error );
    REQUIRE( cancel.lab_request.has_value() );
    REQUIRE( cancel.lab_request->mode == LabCliMode::Cancel );
    REQUIRE( cancel.lab_request->jobId == "job-2" );

    CliParameters agents( { "cilogg", "lab", "agents", "--controller-url", "http://127.0.0.1:5091",
                            "--token-file", "token.txt" } );
    REQUIRE_FALSE( agents.parse_error );
    REQUIRE( agents.lab_request.has_value() );
    REQUIRE( agents.lab_request->mode == LabCliMode::Agents );

    CliParameters artifacts( { "cilogg", "lab", "artifacts", "--controller-url",
                               "http://127.0.0.1:5091", "--token-file", "token.txt", "--job-id",
                               "job-3", "--output-dir", "downloads" } );
    REQUIRE_FALSE( artifacts.parse_error );
    REQUIRE( artifacts.lab_request.has_value() );
    REQUIRE( artifacts.lab_request->mode == LabCliMode::Artifacts );
    REQUIRE( artifacts.lab_request->outputDirPath.endsWith( "downloads" ) );
}

TEST_CASE( "Lab operator CLI rejects invalid combinations", "[lab][cli]" )
{
    CliParameters missingToken(
        { "cilogg", "lab", "queue", "--controller-url", "http://127.0.0.1:5091" } );
    REQUIRE( missingToken.parse_error );
    REQUIRE( missingToken.parse_error_message.contains( "--token-file" ) );

    CliParameters invalidSubmit(
        { "cilogg", "lab", "submit", "--controller-url", "http://127.0.0.1:5091", "--token-file",
          "token.txt", "--suite-file", "suite.json", "--scenario-file", "scenario.py" } );
    REQUIRE( invalidSubmit.parse_error );
    REQUIRE( invalidSubmit.parse_error_message.contains( "exactly one" ) );

    CliParameters missingArtifactOutput( { "cilogg", "lab", "artifacts", "--controller-url",
                                           "http://127.0.0.1:5091", "--token-file", "token.txt",
                                           "--job-id", "job-9" } );
    REQUIRE( missingArtifactOutput.parse_error );
    REQUIRE( missingArtifactOutput.parse_error_message.contains( "--output-dir" ) );

    CliParameters missingAgentConfig( { "cilogg", "lab-agent", "run", "--controller-url",
                                        "http://127.0.0.1:5091", "--token-file", "token.txt" } );
    REQUIRE( missingAgentConfig.parse_error );
    REQUIRE( missingAgentConfig.parse_error_message.contains( "--agent-config" ) );
}

TEST_CASE( "Commander CLI rejects missing required arguments", "[commander][cli]" )
{
    CliParameters parameters( { "cilogg", "command", "--action", "close_file" } );

    REQUIRE( parameters.parse_error );
    REQUIRE( parameters.parse_error_message.contains( "--file" ) );
}

TEST_CASE( "Commander CLI rejects unknown options with help text", "[commander][cli]" )
{
    CliParameters parameters( { "cilogg", "command", "--action", "open_com", "--portss", "COM1" } );

    REQUIRE( parameters.parse_error );
    REQUIRE( parameters.parse_error_message.contains( "portss" ) );
    REQUIRE( parameters.parse_error_message.contains( "open_com" ) );
}

TEST_CASE( "Commander CLI parses open_com overrides", "[commander][cli]" )
{
    CliParameters parameters( { "cilogg",           "command",
                                "--action",         "open_com",
                                "--port",           "COM7",
                                "--baud",           "230400",
                                "--data-bits",      "7",
                                "--parity",         "even",
                                "--stop-bits",      "2",
                                "--flow-control",   "hardware",
                                "--timestamps",     "--timestamp-format",
                                "HH:mm:ss",         "--log-transmits",
                                "--use-for-actions" } );

    REQUIRE_FALSE( parameters.parse_error );
    REQUIRE( parameters.commander_request.has_value() );
    REQUIRE( parameters.commander_request->action == CommanderAction::OpenCom );
    REQUIRE( parameters.commander_request->portName == "COM7" );
    REQUIRE( parameters.commander_request->comSettings.baudRate.has_value() );
    REQUIRE( *parameters.commander_request->comSettings.baudRate == 230400 );
    REQUIRE( parameters.commander_request->comSettings.dataBits.has_value() );
    REQUIRE( *parameters.commander_request->comSettings.dataBits == QSerialPort::Data7 );
    REQUIRE( parameters.commander_request->comSettings.parity.has_value() );
    REQUIRE( *parameters.commander_request->comSettings.parity == QSerialPort::EvenParity );
    REQUIRE( parameters.commander_request->comSettings.stopBits.has_value() );
    REQUIRE( *parameters.commander_request->comSettings.stopBits == QSerialPort::TwoStop );
    REQUIRE( parameters.commander_request->comSettings.flowControl.has_value() );
    REQUIRE( *parameters.commander_request->comSettings.flowControl
             == QSerialPort::HardwareControl );
    REQUIRE( parameters.commander_request->comSettings.addTimestamps.has_value() );
    REQUIRE( *parameters.commander_request->comSettings.addTimestamps );
    REQUIRE( parameters.commander_request->comSettings.timestampFormat.has_value() );
    REQUIRE( *parameters.commander_request->comSettings.timestampFormat == "HH:mm:ss" );
    REQUIRE( parameters.commander_request->comSettings.logTransmits.has_value() );
    REQUIRE( *parameters.commander_request->comSettings.logTransmits );
    REQUIRE( parameters.commander_request->comSettings.useForActions.has_value() );
    REQUIRE( *parameters.commander_request->comSettings.useForActions );
}

TEST_CASE( "Commander CLI parses get_info action", "[commander][cli]" )
{
    CliParameters parameters( { "cilogg", "command", "--action", "get_info" } );

    REQUIRE_FALSE( parameters.parse_error );
    REQUIRE( parameters.commander_request.has_value() );
    REQUIRE( parameters.commander_request->action == CommanderAction::GetInfo );
}

TEST_CASE( "Main CLI parses dump_ui_tree automation mode", "[cli][automation]" )
{
    CliParameters parameters(
        { "cilogg", "--dump-ui-tree", "--window-width", "1440", "--window-height", "900" } );

    REQUIRE_FALSE( parameters.parse_error );
    REQUIRE_FALSE( parameters.commander_request.has_value() );
    REQUIRE( parameters.dump_ui_tree );
    REQUIRE( parameters.multi_instance );
    REQUIRE( parameters.window_width == 1440 );
    REQUIRE( parameters.window_height == 900 );
}

TEST_CASE( "Main CLI parses dump_state_json automation mode", "[cli][automation]" )
{
    CliParameters parameters( { "cilogg", "--dump-state-json", "state.json", "--window-width",
                                "1280", "--window-height", "720" } );

    REQUIRE_FALSE( parameters.parse_error );
    REQUIRE_FALSE( parameters.commander_request.has_value() );
    REQUIRE( parameters.dump_state_json_path == "state.json" );
    REQUIRE_FALSE( parameters.multi_instance );
    REQUIRE( parameters.window_width == 1280 );
    REQUIRE( parameters.window_height == 720 );
}

TEST_CASE( "Commander CLI parses actions CRUD requests", "[commander][cli]" )
{
    QTemporaryDir dir;
    REQUIRE( dir.isValid() );

    const auto payloadPath = dir.filePath( "action.json" );
    QFile payloadFile( payloadPath );
    REQUIRE( payloadFile.open( QIODevice::WriteOnly ) );
    payloadFile.write(
        QJsonDocument( QJsonObject{
                           { "id", 17 },
                           { "name", "Ping" },
                           { "sequence", QJsonObject{ { "type", "String" }, { "value", "AT" } } },
                       } )
            .toJson( QJsonDocument::Compact ) );
    payloadFile.close();

    CliParameters createParameters(
        { "cilogg", "command", "--action", "create_action", "--json-file", payloadPath } );
    REQUIRE_FALSE( createParameters.parse_error );
    REQUIRE( createParameters.commander_request.has_value() );
    REQUIRE( createParameters.commander_request->action == CommanderAction::CreateAction );
    REQUIRE( createParameters.commander_request->definitionPayload.value( "name" ).toString()
             == "Ping" );

    CliParameters updateParameters( { "cilogg", "command", "--action", "update_action", "--id",
                                      "17", "--json-file", payloadPath } );
    REQUIRE_FALSE( updateParameters.parse_error );
    REQUIRE( updateParameters.commander_request.has_value() );
    REQUIRE( updateParameters.commander_request->entityId == 17 );

    CliParameters deleteParameters(
        { "cilogg", "command", "--action", "delete_response", "--id", "9" } );
    REQUIRE_FALSE( deleteParameters.parse_error );
    REQUIRE( deleteParameters.commander_request.has_value() );
    REQUIRE( deleteParameters.commander_request->action == CommanderAction::DeleteResponse );
    REQUIRE( deleteParameters.commander_request->entityId == 9 );
}

TEST_CASE( "Commander CLI parses send and wait response requests", "[commander][cli]" )
{
    CliParameters sendParameters(
        { "cilogg", "command", "--action", "send_action", "--id", "12", "--tab-id", "tab-1" } );
    REQUIRE_FALSE( sendParameters.parse_error );
    REQUIRE( sendParameters.commander_request.has_value() );
    REQUIRE( sendParameters.commander_request->action == CommanderAction::SendAction );
    REQUIRE( sendParameters.commander_request->entityId == 12 );
    REQUIRE( sendParameters.commander_request->tabId == "tab-1" );

    CliParameters waitParameters( { "cilogg", "command", "--action", "wait_response", "--name",
                                    "Ready", "--timeout-ms", "1500", "--window-index", "0",
                                    "--tab-index", "1" } );
    REQUIRE_FALSE( waitParameters.parse_error );
    REQUIRE( waitParameters.commander_request.has_value() );
    REQUIRE( waitParameters.commander_request->action == CommanderAction::WaitResponse );
    REQUIRE( waitParameters.commander_request->entityName == "Ready" );
    REQUIRE( waitParameters.commander_request->timeoutMs == 1500 );
    REQUIRE( waitParameters.commander_request->windowIndex == 0 );
    REQUIRE( waitParameters.commander_request->tabIndex == 1 );
}

TEST_CASE( "Commander CLI parses communication automation requests", "[commander][cli]" )
{
    CliParameters startComm(
        { "cilogg", "command", "--action", "start_comm", "--tab-id", "tab-1" } );
    REQUIRE_FALSE( startComm.parse_error );
    REQUIRE( startComm.commander_request.has_value() );
    REQUIRE( startComm.commander_request->action == CommanderAction::StartComm );
    REQUIRE( startComm.commander_request->tabId == "tab-1" );

    CliParameters playComm( { "cilogg", "command", "--action", "play_comm", "--tab-id", "tab-1" } );
    REQUIRE_FALSE( playComm.parse_error );
    REQUIRE( playComm.commander_request.has_value() );
    REQUIRE( playComm.commander_request->action == CommanderAction::PlayComm );
    REQUIRE( playComm.commander_request->tabId == "tab-1" );

    CliParameters pauseComm( { "cilogg", "command", "--action", "pause_comm", "--window-index", "0",
                               "--tab-index", "1" } );
    REQUIRE_FALSE( pauseComm.parse_error );
    REQUIRE( pauseComm.commander_request.has_value() );
    REQUIRE( pauseComm.commander_request->action == CommanderAction::PauseComm );
    REQUIRE( pauseComm.commander_request->windowIndex == 0 );
    REQUIRE( pauseComm.commander_request->tabIndex == 1 );

    CliParameters startNewCommFile(
        { "cilogg", "command", "--action", "start_new_comm_file", "--tab-id", "tab-1" } );
    REQUIRE_FALSE( startNewCommFile.parse_error );
    REQUIRE( startNewCommFile.commander_request.has_value() );
    REQUIRE( startNewCommFile.commander_request->action == CommanderAction::StartNewCommFile );
    REQUIRE( startNewCommFile.commander_request->tabId == "tab-1" );

    CliParameters addComment(
        { "cilogg", "command", "--action", "add_comment", "--text", "hello", "--timestamp" } );
    REQUIRE_FALSE( addComment.parse_error );
    REQUIRE( addComment.commander_request.has_value() );
    REQUIRE( addComment.commander_request->action == CommanderAction::AddComment );
    REQUIRE( addComment.commander_request->commentText == "hello" );
    REQUIRE( addComment.commander_request->timestampComment );

    CliParameters getCounter(
        { "cilogg", "command", "--action", "get_response_counter", "--all", "--pretty" } );
    REQUIRE_FALSE( getCounter.parse_error );
    REQUIRE( getCounter.commander_request.has_value() );
    REQUIRE( getCounter.commander_request->action == CommanderAction::GetResponseCounter );
    REQUIRE( getCounter.commander_request->allEntities );
    REQUIRE( getCounter.commander_request->prettyOutput );
}

TEST_CASE( "Commander CLI parses script runner requests", "[commander][cli]" )
{
    CliParameters runScript( { "cilogg", "command", "--action", "run_script", "--script-file",
                               "test.py", "--args-json-file", "args.json", "--tab-id", "tab-1" } );
    REQUIRE_FALSE( runScript.parse_error );
    REQUIRE( runScript.commander_request.has_value() );
    REQUIRE( runScript.commander_request->action == CommanderAction::RunScript );
    REQUIRE( runScript.commander_request->scriptFilePath.endsWith( "test.py" ) );
    REQUIRE( runScript.commander_request->argsJsonFilePath.endsWith( "args.json" ) );
    REQUIRE( runScript.commander_request->tabId == "tab-1" );

    CliParameters getStatus(
        { "cilogg", "command", "--action", "get_script_status", "--all", "--pretty" } );
    REQUIRE_FALSE( getStatus.parse_error );
    REQUIRE( getStatus.commander_request.has_value() );
    REQUIRE( getStatus.commander_request->action == CommanderAction::GetScriptStatus );
    REQUIRE( getStatus.commander_request->allEntities );
    REQUIRE( getStatus.commander_request->prettyOutput );

    CliParameters getSubscriptions( { "cilogg", "command", "--action", "get_script_subscriptions",
                                      "--tab-id", "tab-1", "--pretty" } );
    REQUIRE_FALSE( getSubscriptions.parse_error );
    REQUIRE( getSubscriptions.commander_request.has_value() );
    REQUIRE( getSubscriptions.commander_request->action
             == CommanderAction::GetScriptSubscriptions );
    REQUIRE( getSubscriptions.commander_request->tabId == "tab-1" );
    REQUIRE( getSubscriptions.commander_request->prettyOutput );

    CliParameters clearSubscriptions(
        { "cilogg", "command", "--action", "clear_script_subscriptions", "--all" } );
    REQUIRE_FALSE( clearSubscriptions.parse_error );
    REQUIRE( clearSubscriptions.commander_request.has_value() );
    REQUIRE( clearSubscriptions.commander_request->action
             == CommanderAction::ClearScriptSubscriptions );
    REQUIRE( clearSubscriptions.commander_request->allEntities );
}

TEST_CASE( "Commander CLI parses global script runner requests", "[commander][cli]" )
{
    CliParameters runGlobal( { "cilogg", "command", "--action", "run_global_script",
                               "--script-file", "global.py", "--args-json-file", "args.json" } );
    REQUIRE_FALSE( runGlobal.parse_error );
    REQUIRE( runGlobal.commander_request.has_value() );
    REQUIRE( runGlobal.commander_request->action == CommanderAction::RunGlobalScript );
    REQUIRE( runGlobal.commander_request->scriptFilePath.endsWith( "global.py" ) );
    REQUIRE( runGlobal.commander_request->argsJsonFilePath.endsWith( "args.json" ) );

    CliParameters getGlobalStatus(
        { "cilogg", "command", "--action", "get_global_script_status", "--pretty" } );
    REQUIRE_FALSE( getGlobalStatus.parse_error );
    REQUIRE( getGlobalStatus.commander_request.has_value() );
    REQUIRE( getGlobalStatus.commander_request->action == CommanderAction::GetGlobalScriptStatus );
    REQUIRE( getGlobalStatus.commander_request->prettyOutput );

    CliParameters getGlobalSubscriptions(
        { "cilogg", "command", "--action", "get_global_script_subscriptions", "--pretty" } );
    REQUIRE_FALSE( getGlobalSubscriptions.parse_error );
    REQUIRE( getGlobalSubscriptions.commander_request.has_value() );
    REQUIRE( getGlobalSubscriptions.commander_request->action
             == CommanderAction::GetGlobalScriptSubscriptions );
    REQUIRE( getGlobalSubscriptions.commander_request->prettyOutput );

    CliParameters clearGlobalSubscriptions(
        { "cilogg", "command", "--action", "clear_global_script_subscriptions" } );
    REQUIRE_FALSE( clearGlobalSubscriptions.parse_error );
    REQUIRE( clearGlobalSubscriptions.commander_request.has_value() );
    REQUIRE( clearGlobalSubscriptions.commander_request->action
             == CommanderAction::ClearGlobalScriptSubscriptions );
}

TEST_CASE( "Commander CLI parses scenario runner requests", "[commander][cli]" )
{
    CliParameters runScenario( { "cilogg", "command", "--action", "run_scenario", "--scenario-file",
                                 "scenario.py", "--args-json-file", "args.json" } );
    REQUIRE_FALSE( runScenario.parse_error );
    REQUIRE( runScenario.commander_request.has_value() );
    REQUIRE( runScenario.commander_request->action == CommanderAction::RunScenario );
    REQUIRE( runScenario.commander_request->scenarioFilePath.endsWith( "scenario.py" ) );
    REQUIRE( runScenario.commander_request->argsJsonFilePath.endsWith( "args.json" ) );

    CliParameters runSuite(
        { "cilogg", "command", "--action", "run_suite", "--suite-file", "suite.json" } );
    REQUIRE_FALSE( runSuite.parse_error );
    REQUIRE( runSuite.commander_request.has_value() );
    REQUIRE( runSuite.commander_request->action == CommanderAction::RunSuite );
    REQUIRE( runSuite.commander_request->suiteFilePath.endsWith( "suite.json" ) );

    CliParameters getStatus(
        { "cilogg", "command", "--action", "get_scenario_status", "--pretty" } );
    REQUIRE_FALSE( getStatus.parse_error );
    REQUIRE( getStatus.commander_request.has_value() );
    REQUIRE( getStatus.commander_request->action == CommanderAction::GetScenarioStatus );
    REQUIRE( getStatus.commander_request->prettyOutput );

    CliParameters getReport(
        { "cilogg", "command", "--action", "get_scenario_report", "--pretty" } );
    REQUIRE_FALSE( getReport.parse_error );
    REQUIRE( getReport.commander_request.has_value() );
    REQUIRE( getReport.commander_request->action == CommanderAction::GetScenarioReport );
    REQUIRE( getReport.commander_request->prettyOutput );
}

TEST_CASE( "Commander CLI rejects invalid scenario selectors", "[commander][cli]" )
{
    CliParameters missingScenarioFile( { "cilogg", "command", "--action", "run_scenario" } );
    REQUIRE( missingScenarioFile.parse_error );
    REQUIRE( missingScenarioFile.parse_error_message.contains( "--scenario-file" ) );

    CliParameters missingSuiteFile( { "cilogg", "command", "--action", "run_suite" } );
    REQUIRE( missingSuiteFile.parse_error );
    REQUIRE( missingSuiteFile.parse_error_message.contains( "--suite-file" ) );

    CliParameters scenarioWithTab( { "cilogg", "command", "--action", "run_scenario",
                                     "--scenario-file", "scenario.py", "--tab-id", "tab-1" } );
    REQUIRE( scenarioWithTab.parse_error );
    REQUIRE(
        scenarioWithTab.parse_error_message.contains( "does not accept tab selectors or --all" ) );

    CliParameters scenarioStatusWithAll(
        { "cilogg", "command", "--action", "get_scenario_status", "--all" } );
    REQUIRE( scenarioStatusWithAll.parse_error );
    REQUIRE( scenarioStatusWithAll.parse_error_message.contains(
        "does not accept tab selectors or --all" ) );
}

TEST_CASE( "Commander CLI rejects invalid global script selectors", "[commander][cli]" )
{
    CliParameters missingScript( { "cilogg", "command", "--action", "run_global_script" } );
    REQUIRE( missingScript.parse_error );
    REQUIRE( missingScript.parse_error_message.contains( "--script-file" ) );

    CliParameters globalWithTab( { "cilogg", "command", "--action", "run_global_script",
                                   "--script-file", "global.py", "--tab-id", "tab-1" } );
    REQUIRE( globalWithTab.parse_error );
    REQUIRE(
        globalWithTab.parse_error_message.contains( "does not accept tab selectors or --all" ) );

    CliParameters globalStatusWithAll(
        { "cilogg", "command", "--action", "get_global_script_status", "--all" } );
    REQUIRE( globalStatusWithAll.parse_error );
    REQUIRE( globalStatusWithAll.parse_error_message.contains(
        "does not accept tab selectors or --all" ) );
}

TEST_CASE( "Commander CLI rejects invalid response counter selectors", "[commander][cli]" )
{
    CliParameters missingSelector( { "cilogg", "command", "--action", "get_response_counter" } );
    REQUIRE( missingSelector.parse_error );
    REQUIRE(
        missingSelector.parse_error_message.contains( "exactly one of --id, --name, or --all" ) );

    CliParameters mixedSelectors(
        { "cilogg", "command", "--action", "reset_response_counter", "--id", "1", "--all" } );
    REQUIRE( mixedSelectors.parse_error );
    REQUIRE(
        mixedSelectors.parse_error_message.contains( "exactly one of --id, --name, or --all" ) );
}

TEST_CASE( "Commander CLI rejects invalid wait_response selectors", "[commander][cli]" )
{
    CliParameters missingSelector(
        { "cilogg", "command", "--action", "wait_response", "--timeout-ms", "1000" } );
    REQUIRE( missingSelector.parse_error );
    REQUIRE( missingSelector.parse_error_message.contains( "exactly one of --id or --name" ) );

    CliParameters missingTimeout(
        { "cilogg", "command", "--action", "wait_response", "--id", "7" } );
    REQUIRE( missingTimeout.parse_error );
    REQUIRE( missingTimeout.parse_error_message.contains( "--timeout-ms" ) );
}

TEST_CASE( "Commander CLI parses pretty JSON options", "[commander][cli]" )
{
    CliParameters getInfoPretty( { "cilogg", "command", "--action", "get_info", "--pretty" } );

    REQUIRE_FALSE( getInfoPretty.parse_error );
    REQUIRE( getInfoPretty.commander_request.has_value() );
    REQUIRE( getInfoPretty.commander_request->prettyOutput );

    CliParameters getFiltersPretty(
        { "cilogg", "command", "--action", "get_filters", "--preatty" } );

    REQUIRE_FALSE( getFiltersPretty.parse_error );
    REQUIRE( getFiltersPretty.commander_request.has_value() );
    REQUIRE( getFiltersPretty.commander_request->action == CommanderAction::GetFilters );
    REQUIRE( getFiltersPretty.commander_request->prettyOutput );
}

TEST_CASE( "Commander CLI parses close_tab selectors", "[commander][cli]" )
{
    CliParameters byId( { "cilogg", "command", "--action", "close_tab", "--tab-id", "abc123" } );
    REQUIRE_FALSE( byId.parse_error );
    REQUIRE( byId.commander_request.has_value() );
    REQUIRE( byId.commander_request->action == CommanderAction::CloseTab );
    REQUIRE( byId.commander_request->tabId == "abc123" );
    REQUIRE_FALSE( byId.commander_request->windowIndex.has_value() );
    REQUIRE_FALSE( byId.commander_request->tabIndex.has_value() );

    CliParameters byIndex( { "cilogg", "command", "--action", "close_tab", "--window-index", "2",
                             "--tab-index", "4" } );
    REQUIRE_FALSE( byIndex.parse_error );
    REQUIRE( byIndex.commander_request.has_value() );
    REQUIRE( byIndex.commander_request->action == CommanderAction::CloseTab );
    REQUIRE( byIndex.commander_request->windowIndex == 2 );
    REQUIRE( byIndex.commander_request->tabIndex == 4 );
    REQUIRE( byIndex.commander_request->tabId.isEmpty() );
}

TEST_CASE( "Commander CLI rejects invalid close_tab selectors", "[commander][cli]" )
{
    CliParameters missingSelector( { "cilogg", "command", "--action", "close_tab" } );
    REQUIRE( missingSelector.parse_error );
    REQUIRE( missingSelector.parse_error_message.contains( "close_tab requires" ) );

    CliParameters mixedSelectors( { "cilogg", "command", "--action", "close_tab", "--tab-id",
                                    "abc123", "--window-index", "1", "--tab-index", "0" } );
    REQUIRE( mixedSelectors.parse_error );
    REQUIRE( mixedSelectors.parse_error_message.contains( "Use either --tab-id" ) );

    CliParameters missingTabIndex(
        { "cilogg", "command", "--action", "close_tab", "--window-index", "1" } );
    REQUIRE( missingTabIndex.parse_error );
    REQUIRE( missingTabIndex.parse_error_message.contains( "--window-index and --tab-index" ) );

    CliParameters negativeTabIndex( { "cilogg", "command", "--action", "close_tab",
                                      "--window-index", "1", "--tab-index", "-1" } );
    REQUIRE( negativeTabIndex.parse_error );
    REQUIRE( negativeTabIndex.parse_error_message.contains( "--tab-index" ) );
}

TEST_CASE( "Commander CLI parses focus_tab selectors", "[commander][cli]" )
{
    CliParameters byId( { "cilogg", "command", "--action", "focus_tab", "--tab-id", "tab-42" } );
    REQUIRE_FALSE( byId.parse_error );
    REQUIRE( byId.commander_request.has_value() );
    REQUIRE( byId.commander_request->action == CommanderAction::FocusTab );
    REQUIRE( byId.commander_request->tabId == "tab-42" );

    CliParameters byIndex( { "cilogg", "command", "--action", "focus_tab", "--window-index", "2",
                             "--tab-index", "1" } );
    REQUIRE_FALSE( byIndex.parse_error );
    REQUIRE( byIndex.commander_request.has_value() );
    REQUIRE( byIndex.commander_request->windowIndex == 2 );
    REQUIRE( byIndex.commander_request->tabIndex == 1 );
}

TEST_CASE( "Commander CLI parses filter actions", "[commander][cli]" )
{
    CliParameters getFilters( { "cilogg", "command", "--action", "get_filters", "--tab-id", "tab-7",
                                "--filter-index", "3", "--pretty" } );
    REQUIRE_FALSE( getFilters.parse_error );
    REQUIRE( getFilters.commander_request.has_value() );
    REQUIRE( getFilters.commander_request->action == CommanderAction::GetFilters );
    REQUIRE( getFilters.commander_request->tabId == "tab-7" );
    REQUIRE( getFilters.commander_request->filterIndex == 3 );
    REQUIRE( getFilters.commander_request->prettyOutput );
    REQUIRE_FALSE( getFilters.commander_request->predefinedFilters );

    CliParameters setFilter( { "cilogg", "command", "--action", "set_filter", "--window-index", "0",
                               "--tab-index", "1", "--filter-id", "flt-1", "--predefined",
                               "--search", "--auto-refresh" } );
    REQUIRE_FALSE( setFilter.parse_error );
    REQUIRE( setFilter.commander_request.has_value() );
    REQUIRE( setFilter.commander_request->action == CommanderAction::SetFilter );
    REQUIRE( setFilter.commander_request->windowIndex == 0 );
    REQUIRE( setFilter.commander_request->tabIndex == 1 );
    REQUIRE( setFilter.commander_request->filterId == "flt-1" );
    REQUIRE( setFilter.commander_request->predefinedFilters );
    REQUIRE( setFilter.commander_request->runSearch );
    REQUIRE( setFilter.commander_request->rearmAutoRefresh );
}

TEST_CASE( "Commander CLI parses automation actions", "[commander][cli]" )
{
    CliParameters search( { "cilogg", "command", "--action", "search", "--text", "ERROR", "--regex",
                            "--case-sensitive", "--inverse", "--boolean", "--auto-refresh",
                            "--keep-results" } );
    REQUIRE_FALSE( search.parse_error );
    REQUIRE( search.commander_request.has_value() );
    REQUIRE( search.commander_request->action == CommanderAction::Search );
    REQUIRE( search.commander_request->searchText == "ERROR" );
    REQUIRE( search.commander_request->searchUseRegex );
    REQUIRE( search.commander_request->searchCaseSensitive );
    REQUIRE( search.commander_request->searchInverseMatch );
    REQUIRE( search.commander_request->searchUseBoolean );
    REQUIRE( search.commander_request->searchAutoRefresh );
    REQUIRE( search.commander_request->searchKeepResults );

    CliParameters follow( { "cilogg", "command", "--action", "set_follow_mode", "--enabled" } );
    REQUIRE_FALSE( follow.parse_error );
    REQUIRE( follow.commander_request.has_value() );
    REQUIRE( follow.commander_request->action == CommanderAction::SetFollowMode );
    REQUIRE( follow.commander_request->enabled.has_value() );
    REQUIRE( *follow.commander_request->enabled );

    CliParameters invoke(
        { "cilogg", "command", "--action", "invoke_action", "--object-name", "followAction" } );
    REQUIRE_FALSE( invoke.parse_error );
    REQUIRE( invoke.commander_request.has_value() );
    REQUIRE( invoke.commander_request->action == CommanderAction::InvokeAction );
    REQUIRE( invoke.commander_request->objectName == "followAction" );
}

TEST_CASE( "Commander CLI rejects invalid set_filter selectors", "[commander][cli]" )
{
    CliParameters missingFilter( { "cilogg", "command", "--action", "set_filter" } );
    REQUIRE( missingFilter.parse_error );
    REQUIRE( missingFilter.parse_error_message.contains( "exactly one" ) );

    CliParameters multipleFilters( { "cilogg", "command", "--action", "set_filter", "--filter-id",
                                     "flt-1", "--filter-index", "0" } );
    REQUIRE( multipleFilters.parse_error );
    REQUIRE( multipleFilters.parse_error_message.contains( "exactly one" ) );

    CliParameters missingFocusSelector( { "cilogg", "command", "--action", "focus_tab" } );
    REQUIRE( missingFocusSelector.parse_error );
    REQUIRE( missingFocusSelector.parse_error_message.contains( "focus_tab requires" ) );
}

TEST_CASE( "Main CLI help advertises commander mode", "[commander][cli]" )
{
    CliParameters parameters( { "cilogg", "--help" } );

    REQUIRE( parameters.exit_requested );
    REQUIRE( parameters.exit_message.contains( "cilogg command --action open_file" ) );
    REQUIRE( parameters.exit_message.contains( "cilogg command --action close_com" ) );
    REQUIRE( parameters.exit_message.contains( "cilogg command --action get_info" ) );
    REQUIRE( parameters.exit_message.contains( "cilogg command --action start_comm" ) );
    REQUIRE( parameters.exit_message.contains( "cilogg command --action play_comm" ) );
    REQUIRE( parameters.exit_message.contains( "cilogg command --action pause_comm" ) );
    REQUIRE( parameters.exit_message.contains( "cilogg command --action start_new_comm_file" ) );
    REQUIRE( parameters.exit_message.contains( "cilogg command --action get_comm_status" ) );
    REQUIRE( parameters.exit_message.contains( "cilogg command --action run_script" ) );
    REQUIRE( parameters.exit_message.contains( "cilogg command --action get_script_status" ) );
    REQUIRE( parameters.exit_message.contains( "cilogg command --action get_actions" ) );
    REQUIRE( parameters.exit_message.contains( "cilogg command --action send_action" ) );
    REQUIRE( parameters.exit_message.contains( "cilogg command --action get_filters" ) );
    REQUIRE( parameters.exit_message.contains( "cilogg command --action set_filter" ) );
}

TEST_CASE( "Commander request variant roundtrip", "[commander][ipc]" )
{
    CommanderRequest request;
    request.action = CommanderAction::CloseTab;
    request.tabId = "tab-123";
    request.windowIndex = 1;
    request.tabIndex = 2;
    request.filterId = "flt-1";
    request.filterIndex = 4;
    request.filterString = "alpha|beta";
    request.entityId = 7;
    request.entityName = "Ready";
    request.commentText = "manual note";
    request.scriptFilePath = "D:/scripts/demo.py";
    request.argsJsonFilePath = "D:/scripts/demo.args.json";
    request.timeoutMs = 5000;
    request.beforeContext = 4;
    request.afterContext = 7;
    request.maxMatches = 25;
    request.matchMode = QStringLiteral( "whole_word" );
    request.allEntities = true;
    request.timestampComment = true;
    request.prettyOutput = true;
    request.predefinedFilters = true;
    request.runSearch = true;
    request.rearmAutoRefresh = true;
    request.portName = "COM9";
    request.comSettings.portName = "COM9";
    request.comSettings.baudRate = 115200;
    request.comSettings.addTimestamps = false;
    request.comSettings.useForActions = true;
    request.definitionPayload = QVariantMap{ { "name", "Ping" }, { "order", 1 } };
    request.actionParameters = QVariantMap{ { "mode", 3 }, { "interfaces", QVariantList{ 1, 4 } } };

    QString errorMessage;
    const auto serializedRequest = commanderRequestToVariantMap( request );
    REQUIRE( serializedRequest.value( "before_context" ).toULongLong() == 4 );
    REQUIRE( serializedRequest.value( "after_context" ).toULongLong() == 7 );
    REQUIRE( serializedRequest.value( "max_matches" ).toULongLong() == 25 );
    REQUIRE( serializedRequest.value( "match_mode" ).toString() == "whole_word" );
    const auto restored = commanderRequestFromVariantMap( serializedRequest, &errorMessage );

    REQUIRE( restored.has_value() );
    REQUIRE( errorMessage.isEmpty() );
    REQUIRE( restored->action == request.action );
    REQUIRE( restored->tabId == request.tabId );
    REQUIRE( restored->windowIndex == request.windowIndex );
    REQUIRE( restored->tabIndex == request.tabIndex );
    REQUIRE( restored->filterId == request.filterId );
    REQUIRE( restored->filterIndex == request.filterIndex );
    REQUIRE( restored->filterString == request.filterString );
    REQUIRE( restored->entityId == request.entityId );
    REQUIRE( restored->entityName == request.entityName );
    REQUIRE( restored->commentText == request.commentText );
    REQUIRE( restored->scriptFilePath == request.scriptFilePath );
    REQUIRE( restored->argsJsonFilePath == request.argsJsonFilePath );
    REQUIRE( restored->timeoutMs == request.timeoutMs );
    REQUIRE( restored->beforeContext == request.beforeContext );
    REQUIRE( restored->afterContext == request.afterContext );
    REQUIRE( restored->maxMatches == request.maxMatches );
    REQUIRE( restored->matchMode == request.matchMode );
    REQUIRE( restored->allEntities == request.allEntities );
    REQUIRE( restored->timestampComment == request.timestampComment );
    REQUIRE( restored->prettyOutput == request.prettyOutput );
    REQUIRE( restored->predefinedFilters == request.predefinedFilters );
    REQUIRE( restored->runSearch == request.runSearch );
    REQUIRE( restored->rearmAutoRefresh == request.rearmAutoRefresh );
    REQUIRE( restored->portName == request.portName );
    REQUIRE( restored->comSettings.baudRate.has_value() );
    REQUIRE( restored->comSettings.baudRate == request.comSettings.baudRate );
    REQUIRE( restored->comSettings.addTimestamps.has_value() );
    REQUIRE( restored->comSettings.addTimestamps == request.comSettings.addTimestamps );
    REQUIRE( restored->comSettings.useForActions.has_value() );
    REQUIRE( restored->comSettings.useForActions == request.comSettings.useForActions );
    REQUIRE( restored->definitionPayload == request.definitionPayload );
    REQUIRE( restored->actionParameters == request.actionParameters );

    for ( const auto action : { CommanderAction::PlayComm, CommanderAction::PauseComm,
                                CommanderAction::StartNewCommFile } ) {
        CommanderRequest commandRequest;
        commandRequest.action = action;
        commandRequest.tabId = "tab-123";

        const auto restoredCommand = commanderRequestFromVariantMap(
            commanderRequestToVariantMap( commandRequest ), &errorMessage );
        REQUIRE( restoredCommand.has_value() );
        REQUIRE( errorMessage.isEmpty() );
        REQUIRE( restoredCommand->action == action );
        REQUIRE( restoredCommand->tabId == commandRequest.tabId );
    }
}

TEST_CASE( "Commander rejects non-object action parameters", "[commander][ipc][actions]" )
{
    QVariantMap payload{ { "action", "send_action" },
                         { "entityId", 7 },
                         { "actionParameters", QStringLiteral( "mode=3" ) } };

    QString errorMessage;
    const auto restored = commanderRequestFromVariantMap( payload, &errorMessage );

    REQUIRE_FALSE( restored.has_value() );
    REQUIRE( errorMessage.contains( "action parameters", Qt::CaseInsensitive ) );
}

TEST_CASE( "Commander CLI loads send_action parameters from JSON", "[commander][cli][actions]" )
{
    QTemporaryDir directory;
    REQUIRE( directory.isValid() );
    const auto parametersPath = directory.filePath( "parameters.json" );
    QFile parametersFile( parametersPath );
    REQUIRE( parametersFile.open( QIODevice::WriteOnly ) );
    REQUIRE( parametersFile.write( R"({"mode":3,"interfaces":[1,4]})" ) > 0 );
    parametersFile.close();

    CliParameters parameters( { "cilogg", "command", "--action", "send_action", "--id", "9",
                                "--params-json-file", parametersPath } );

    REQUIRE_FALSE( parameters.parse_error );
    REQUIRE( parameters.commander_request.has_value() );
    REQUIRE( parameters.commander_request->actionParameters.value( "mode" ).toInt() == 3 );
    REQUIRE( parameters.commander_request->actionParameters.value( "interfaces" ).toList()
             == QVariantList{ 1, 4 } );
}

TEST_CASE( "The CLI approves a response's programs only when asked (#259b)",
           "[commander][cli][actions]" )
{
    QTemporaryDir directory;
    REQUIRE( directory.isValid() );
    const auto path = directory.filePath( "response.json" );
    QFile file( path );
    REQUIRE( file.open( QIODevice::WriteOnly ) );
    REQUIRE( file.write( R"({"name":"r","match":{"type":"string","value":"X"},)"
                         R"("response":{"steps":[{"kind":"process","program":"tool"}]}})" )
             > 0 );
    file.close();

    CliParameters plain( { "cilogg", "command", "--action", "create_response", "--json-file",
                           path } );
    REQUIRE_FALSE( plain.parse_error );
    REQUIRE( plain.commander_request.has_value() );
    CHECK_FALSE( plain.commander_request->definitionPayload.contains( "approve_processes" ) );

    CliParameters approved( { "cilogg", "command", "--action", "update_response", "--id", "4",
                              "--json-file", path, "--approve-processes" } );
    REQUIRE_FALSE( approved.parse_error );
    REQUIRE( approved.commander_request.has_value() );
    CHECK( approved.commander_request->definitionPayload.value( "approve_processes" ).toBool() );

    CliParameters wrong( { "cilogg", "command", "--action", "create_action", "--json-file", path,
                           "--approve-processes" } );
    CHECK( wrong.parse_error );
}

TEST_CASE( "Commander create_response and update_response approve programs only after a "
           "successful save (#259b review round 3)",
           "[commander][cli][actions][responses][process]" )
{
    // The CLI's request, run as the running instance runs it (executeResponseSaveRequest, which
    // KloggApp calls for both actions).
    auto& manager = ActionsManager::instance();
    const auto ownActions = manager.actions();
    const auto ownResponses = manager.responses();
    // The import forgets the approvals of every id it does not keep: none is left from before.
    REQUIRE( manager.importFromDefinitions( {}, {} ).ok );
    QTemporaryDir directory;
    REQUIRE( directory.isValid() );
    const auto writeResponse = [ &directory ]( int id, const QString& program,
                                               const QString& argument ) {
        const auto path = directory.filePath( QStringLiteral( "response-%1-%2.json" )
                                                  .arg( id )
                                                  .arg( argument ) );
        const QJsonObject step{ { "kind", "process" },
                                { "program", program },
                                { "arguments", QJsonArray{ argument } } };
        const QJsonObject definition{
            { "id", id },
            { "name", QStringLiteral( "r%1" ).arg( id ) },
            { "match", QJsonObject{ { "type", "string" }, { "value", "X" } } },
            { "response", QJsonObject{ { "steps", QJsonArray{ step } } } } };
        QFile file( path );
        REQUIRE( file.open( QIODevice::WriteOnly ) );
        REQUIRE( file.write( QJsonDocument( definition ).toJson() ) > 0 );
        return path;
    };
    const auto run = []( QStringList arguments, bool approve ) {
        arguments.prepend( QStringLiteral( "command" ) );
        arguments.prepend( QStringLiteral( "cilogg" ) );
        if ( approve ) {
            arguments.append( QStringLiteral( "--approve-processes" ) );
        }
        CliParameters parameters( arguments );
        REQUIRE_FALSE( parameters.parse_error );
        REQUIRE( parameters.commander_request.has_value() );
        CHECK( parameters.commander_request->definitionPayload.value( "approve_processes" ).toBool()
               == approve );
        return executeResponseSaveRequest( *parameters.commander_request );
    };
    const auto create = [ &run ]( const QString& path, bool approve ) {
        return run( { "--action", "create_response", "--json-file", path }, approve );
    };
    const auto update = [ &run ]( int id, const QString& path, bool approve ) {
        return run( { "--action", "update_response", "--id", QString::number( id ), "--json-file",
                      path },
                    approve );
    };
    const auto approvedNow = [ &manager ]( int id ) {
        const auto* response = manager.findResponseById( id );
        return response != nullptr && manager.processesApproved( *response );
    };
    // What a file would save as `id`, to ask whether exactly that is approved.
    const auto definitionOf = []( int id, const QString& argument ) {
        auto response = ResponseDefinition{};
        response.id = id;
        ResponseActionStep step;
        step.kind = ResponseStepKind::Process;
        step.process.program = QStringLiteral( "tool" );
        step.process.arguments = { argument };
        response.response.steps = { step };
        return response;
    };

    // Without the flag nothing is approved.
    REQUIRE( create( writeResponse( 7601, "tool", "a" ), false ).ok() );
    REQUIRE( manager.findResponseById( 7601 ) != nullptr );
    CHECK_FALSE( approvedNow( 7601 ) );
    REQUIRE( update( 7601, writeResponse( 7601, "tool", "b" ), false ).ok() );
    CHECK_FALSE( approvedNow( 7601 ) );

    // With it, a successful save approves what was saved.
    REQUIRE( update( 7601, writeResponse( 7601, "tool", "c" ), true ).ok() );
    CHECK( approvedNow( 7601 ) );
    REQUIRE( create( writeResponse( 7602, "tool", "d" ), true ).ok() );
    CHECK( approvedNow( 7602 ) );

    // A failed save approves nothing: a create whose id is taken, an update the validation
    // refuses, an update of a response that does not exist.
    const auto taken = create( writeResponse( 7601, "tool", "e" ), true );
    CHECK_FALSE( taken.ok() );
    CHECK( taken.code == CommanderResultCode::ExecutionFailed );
    CHECK_FALSE( manager.processesApproved( definitionOf( 7601, "e" ) ) );
    const auto refused = update( 7602, writeResponse( 7602, "\"tool\"", "f" ), true );
    CHECK_FALSE( refused.ok() );
    auto quoted = definitionOf( 7602, "f" );
    quoted.response.steps.front().process.program = QStringLiteral( "\"tool\"" );
    CHECK_FALSE( manager.processesApproved( quoted ) );
    CHECK( approvedNow( 7602 ) ); // the saved one stays as it was
    const auto missing = update( 7699, writeResponse( 7699, "tool", "g" ), true );
    CHECK_FALSE( missing.ok() );
    CHECK_FALSE( manager.processesApproved( definitionOf( 7699, "g" ) ) );

    REQUIRE( manager.importFromDefinitions( ownActions, ownResponses ).ok );
}

TEST_CASE( "Commander and the CLI name a pack's action or response as <pack-id>/<local-id>",
           "[commander][cli][actions][E16]" )
{
    // E16c3: the same on every PC; the running instance makes it the item's run-time id.
    QString errorMessage;
    const auto fromMap = [ &errorMessage ]( const QVariantMap& map ) {
        errorMessage.clear();
        return commanderRequestFromVariantMap( map, &errorMessage );
    };
    for ( const auto& key : { QStringLiteral( "entityId" ), QStringLiteral( "entityKey" ) } ) {
        INFO( key.toStdString() );
        const auto request
            = fromMap( { { "action", "send_action" }, { key, "org.example.pack/7" } } );
        REQUIRE( request.has_value() );
        CHECK( request->entityKey == "org.example.pack/7" );
        CHECK( !request->entityId );
        // It crosses to the running instance as it is.
        const auto again = fromMap( commanderRequestToVariantMap( *request ) );
        REQUIRE( again.has_value() );
        CHECK( again->entityKey == "org.example.pack/7" );
        CHECK( !again->entityId );
    }
    CHECK( fromMap( { { "action", "send_action" }, { "entityId", 7 } } )->entityId == 7 );
    CHECK( !fromMap( { { "action", "send_action" }, { "entityId", "seven" } } ) );
    CHECK( errorMessage.contains( "entity id" ) );
    CHECK( !fromMap(
        { { "action", "send_action" }, { "entityId", 7 }, { "entityKey", "a.pack/7" } } ) );
    CHECK( errorMessage.contains( "not both" ) );

    const auto cli = []( const QStringList& arguments ) {
        return CliParameters( QStringList{ "cilogg", "command", "--action" } + arguments );
    };
    {
        const auto parameters = cli( { "send_action", "--id", "org.example.pack/7" } );
        REQUIRE_FALSE( parameters.parse_error );
        REQUIRE( parameters.commander_request.has_value() );
        CHECK( parameters.commander_request->entityKey == "org.example.pack/7" );
        CHECK( !parameters.commander_request->entityId );
    }
    {
        const auto parameters = cli( { "send_action", "--id", "9" } );
        REQUIRE( parameters.commander_request.has_value() );
        CHECK( parameters.commander_request->entityId == 9 );
        CHECK( parameters.commander_request->entityKey.isEmpty() );
    }
    {
        const auto parameters
            = cli( { "wait_response", "--id", "a.pack/3", "--timeout-ms", "100" } );
        REQUIRE( parameters.commander_request.has_value() );
        CHECK( parameters.commander_request->entityKey == "a.pack/3" );
    }
    {
        const auto parameters = cli( { "reset_response_counter", "--id", "a.pack/3" } );
        REQUIRE( parameters.commander_request.has_value() );
        CHECK( parameters.commander_request->entityKey == "a.pack/3" );
    }
    // A local id is a whole number written plainly.
    for ( const auto* bad : { "a.pack/07", "a.pack/-1", "/7", "a.pack/x" } ) {
        INFO( bad );
        CHECK( !cli( { "send_action", "--id", bad } ).commander_request.has_value() );
    }
}

TEST_CASE( "Grep CLI parses context precedence and maximum count", "[cli][grep]" )
{
    CliParameters parameters(
        { "cilogg_grep", "-e", "needle", "-C", "4", "-A", "7", "-m", "0", "-w", "sample.log" },
        true );

    REQUIRE_FALSE( parameters.parse_error );
    REQUIRE( parameters.pattern == QStringLiteral( "needle" ) );
    REQUIRE( parameters.before_context == 4 );
    REQUIRE( parameters.after_context == 7 );
    REQUIRE( parameters.max_matches == 0 );
    REQUIRE( parameters.match_mode == MatchMode::WholeWord );

    CliParameters incompatible( { "cilogg_grep", "-e", "needle", "-w", "-x", "sample.log" }, true );
    REQUIRE( incompatible.parse_error );
}

TEST_CASE( "Commander CLI parses advanced filter options", "[commander][cli]" )
{
    CliParameters parameters( { "cilogg", "command", "--action", "set_filter", "--filter-string",
                                "needle", "--search", "--before-context", "2", "--after-context",
                                "5", "--max-matches", "9", "--match-mode", "whole_word" } );

    REQUIRE_FALSE( parameters.parse_error );
    REQUIRE( parameters.commander_request.has_value() );
    REQUIRE( parameters.commander_request->beforeContext == 2 );
    REQUIRE( parameters.commander_request->afterContext == 5 );
    REQUIRE( parameters.commander_request->maxMatches == 9 );
    REQUIRE( parameters.commander_request->matchMode == QStringLiteral( "whole_word" ) );
}

TEST_CASE( "Commander dump_state variant roundtrip", "[commander][ipc]" )
{
    CommanderRequest request;
    request.action = CommanderAction::DumpState;
    request.windowIndex = 2;

    QString errorMessage;
    const auto restored
        = commanderRequestFromVariantMap( commanderRequestToVariantMap( request ), &errorMessage );

    REQUIRE( restored.has_value() );
    REQUIRE( errorMessage.isEmpty() );
    REQUIRE( restored->action == CommanderAction::DumpState );
    REQUIRE( restored->windowIndex == 2 );
}

TEST_CASE( "Commander result file roundtrip", "[commander][ipc]" )
{
    QTemporaryDir dir;
    REQUIRE( dir.isValid() );

    const auto resultPath = dir.filePath( "commander_result.json" );
    const auto expected = commanderFailure( CommanderResultCode::NotFound, "no such target" );

    REQUIRE( writeCommanderResult( resultPath, expected ) );

    QString errorMessage;
    const auto restored = readCommanderResult( resultPath, &errorMessage );

    REQUIRE( restored.has_value() );
    REQUIRE( errorMessage.isEmpty() );
    REQUIRE( restored->code == expected.code );
    REQUIRE( restored->message == expected.message );
}

TEST_CASE( "Commander result payload roundtrip", "[commander][ipc]" )
{
    QTemporaryDir dir;
    REQUIRE( dir.isValid() );

    const auto resultPath = dir.filePath( "commander_payload.json" );
    QVariantMap payload;
    payload.insert( "windows", QVariantList{ QVariantMap{ { "windowIndex", 0 } } } );
    const auto expected = commanderSuccess( {}, payload );

    REQUIRE( writeCommanderResult( resultPath, expected ) );

    QString errorMessage;
    const auto restored = readCommanderResult( resultPath, &errorMessage );

    REQUIRE( restored.has_value() );
    REQUIRE( errorMessage.isEmpty() );
    REQUIRE( restored->ok() );
    REQUIRE( restored->payload == payload );
}

TEST_CASE( "Commander COM settings inherit preferences and support overrides", "[commander][com]" )
{
    ComDefaultsRestoreGuard restoreGuard;
    QTemporaryDir dir;
    REQUIRE( dir.isValid() );

    auto& config = Configuration::getSynced();
    config.setDefaultComBaudRate( QSerialPort::Baud57600 );
    config.setDefaultComDataBits( QSerialPort::Data7 );
    config.setDefaultComParity( QSerialPort::OddParity );
    config.setDefaultComStopBits( QSerialPort::TwoStop );
    config.setDefaultComFlowControl( QSerialPort::SoftwareControl );
    config.setDefaultComLogPath( dir.filePath( "preferred.log" ) );
    config.setDefaultComTimestampEnabled( true );
    config.setDefaultComTimestampFormat( "dd.MM.yyyy" );
    config.setDefaultComLogTransmits( true );

    CommanderComSettings defaultsOnly;
    defaultsOnly.portName = "COM5";

    const auto resolvedDefaults = resolveCommanderComSettings( defaultsOnly );
    REQUIRE( resolvedDefaults.portName == "COM5" );
    REQUIRE( resolvedDefaults.baudRate == QSerialPort::Baud57600 );
    REQUIRE( resolvedDefaults.dataBits == QSerialPort::Data7 );
    REQUIRE( resolvedDefaults.parity == QSerialPort::OddParity );
    REQUIRE( resolvedDefaults.stopBits == QSerialPort::TwoStop );
    REQUIRE( resolvedDefaults.flowControl == QSerialPort::SoftwareControl );
    REQUIRE( resolvedDefaults.addTimestamps );
    REQUIRE( resolvedDefaults.timestampFormat == "dd.MM.yyyy" );
    REQUIRE( resolvedDefaults.logTransmits );
    REQUIRE( QFileInfo{ resolvedDefaults.filePath }.absolutePath() == dir.path() );
    REQUIRE( QFileInfo{ resolvedDefaults.filePath }.fileName().contains( "com5_57600_" ) );

    CommanderComSettings overrides = defaultsOnly;
    overrides.filePath = dir.filePath( "manual_capture.log" );
    overrides.baudRate = 230400;
    overrides.addTimestamps = false;
    overrides.logTransmits = false;

    const auto resolvedOverrides = resolveCommanderComSettings( overrides );
    REQUIRE( resolvedOverrides.filePath
             == QFileInfo{ dir.filePath( "manual_capture.log" ) }.absoluteFilePath() );
    REQUIRE( resolvedOverrides.baudRate == 230400 );
    REQUIRE_FALSE( resolvedOverrides.addTimestamps );
    REQUIRE_FALSE( resolvedOverrides.logTransmits );
}

TEST_CASE( "Predefined filters migrate missing ids and persist them", "[commander][filters]" )
{
    QTemporaryDir dir;
    REQUIRE( dir.isValid() );

    const auto settingsPath = dir.filePath( "filters.ini" );
    {
        QSettings settings( settingsPath, QSettings::IniFormat );
        settings.beginGroup( "PredefinedFiltersCollection" );
        settings.setValue( "version", 2 );
        settings.beginWriteArray( "filters" );
        settings.setArrayIndex( 0 );
        settings.setValue( "name", "Errors" );
        settings.setValue( "filter", "ERROR" );
        settings.setValue( "regex", false );
        settings.endArray();
        settings.endGroup();
    }

    PredefinedFiltersCollection collection;
    {
        QSettings settings( settingsPath, QSettings::IniFormat );
        collection.retrieveFromStorage( settings );
    }

    const auto loadedFilters = collection.getFilters();
    REQUIRE( loadedFilters.size() == 1 );
    REQUIRE_FALSE( loadedFilters.front().id.isEmpty() );
    REQUIRE( loadedFilters.front().name == "Errors" );

    {
        QSettings settings( settingsPath, QSettings::IniFormat );
        collection.saveToStorage( settings );
    }

    QSettings reloadedSettings( settingsPath, QSettings::IniFormat );
    reloadedSettings.beginGroup( "PredefinedFiltersCollection" );
    REQUIRE( reloadedSettings.value( "version" ).toInt() == 3 );
    const auto size = reloadedSettings.beginReadArray( "filters" );
    REQUIRE( size == 1 );
    reloadedSettings.setArrayIndex( 0 );
    REQUIRE( reloadedSettings.value( "id" ).toString() == loadedFilters.front().id );
    reloadedSettings.endArray();
    reloadedSettings.endGroup();
}

TEST_CASE( "Action definition variant roundtrip preserves extended fields", "[commander][actions]" )
{
    ActionDefinition action;
    action.id = 42;
    action.order = 3;
    action.name = "Ping";
    action.description = "Send ping";
    action.sequence.type = ActionSequenceType::HexString;
    action.sequence.value = "41 54 ${CHECKSUM}";
    action.parameters.repeat = true;
    action.parameters.delay = 25;
    action.parameters.repeatCount = 4;
    action.parameters.repeatInterval = 150;
    action.parameters.variableNames = { "checksum" };
    action.checksum.enabled = true;
    action.checksum.algorithm = "sum8";
    action.checksum.placeholder = "${CHECKSUM}";

    QString errorMessage;
    const auto restored
        = actionDefinitionFromVariantMap( actionDefinitionToVariantMap( action ), &errorMessage );
    REQUIRE( errorMessage.isEmpty() );
    REQUIRE( restored.id == action.id );
    REQUIRE( restored.order == action.order );
    REQUIRE( restored.parameters.repeatCount == action.parameters.repeatCount );
    REQUIRE( restored.parameters.repeatInterval == action.parameters.repeatInterval );
    REQUIRE( restored.parameters.variableNames == action.parameters.variableNames );
    REQUIRE( restored.checksum.enabled == action.checksum.enabled );
    REQUIRE( restored.checksum.algorithm == action.checksum.algorithm );
}

TEST_CASE( "Wildcard response matching captures matching lines", "[commander][actions]" )
{
    ResponseDefinition response;
    response.id = 5;
    response.name = "Wildcard";
    response.match.type = ResponseMatchType::Wildcard;
    response.match.value = "READY * OK";
    response.match.compiled = QRegularExpression(
        QRegularExpression::wildcardToRegularExpression( response.match.value ),
        QRegularExpression::CaseInsensitiveOption );

    const auto match = matchResponseDefinition( response, QByteArray( "ready 123 ok" ) );
    REQUIRE( match.matched );
    REQUIRE( match.lineText == "ready 123 ok" );
}

TEST_CASE( "Actions tab commands preserve enabled states and tab selectors across IPC",
           "[commander][cli][ipc][actions]" )
{
    const bool automatic = GENERATE( false, true );
    const auto operation = automatic ? QStringLiteral( "set_auto_responses_enabled" )
                                     : QStringLiteral( "set_actions_enabled" );
    struct SelectorCase {
        QStringList arguments;
        QString tabId;
        std::optional<int> windowIndex;
        std::optional<int> tabIndex;
    };
    const SelectorCase selectors[] = {
        { {}, {}, std::nullopt, std::nullopt },
        { { "--tab-id", "actions-tab" }, "actions-tab", std::nullopt, std::nullopt },
        { { "--window-index", "1", "--tab-index", "2" }, {}, 1, 2 }
    };
    for ( const auto& selector : selectors ) {
        for ( const bool enabled : { false, true } ) {
            QStringList arguments{ "cilogg", "command", "--action", operation,
                                   enabled ? "--enabled" : "--disabled" };
            arguments.append( selector.arguments );
            const CliParameters parameters( arguments );
            INFO( arguments.join( ' ' ).toStdString() );
            REQUIRE_FALSE( parameters.parse_error );
            REQUIRE( parameters.commander_request.has_value() );
            const auto& request = *parameters.commander_request;
            REQUIRE( request.action
                     == ( automatic ? CommanderAction::SetAutoResponsesEnabled
                                    : CommanderAction::SetActionsEnabled ) );
            REQUIRE( request.enabled.has_value() );
            REQUIRE( *request.enabled == enabled );
            REQUIRE( request.tabId == selector.tabId );
            REQUIRE( request.windowIndex == selector.windowIndex );
            REQUIRE( request.tabIndex == selector.tabIndex );

            const auto payload = commanderRequestToVariantMap( request );
            REQUIRE( payload.value( "action" ).toString() == operation );
            REQUIRE( payload.contains( "enabled" ) );
            REQUIRE( payload.value( "enabled" ).toBool() == enabled );
            QString error;
            const auto restored = commanderRequestFromVariantMap( payload, &error );
            REQUIRE( restored.has_value() );
            REQUIRE( error.isEmpty() );
            REQUIRE( restored->action == request.action );
            REQUIRE( restored->enabled == request.enabled );
            REQUIRE( restored->tabId == selector.tabId );
            REQUIRE( restored->windowIndex == selector.windowIndex );
            REQUIRE( restored->tabIndex == selector.tabIndex );
        }

        QStringList arguments{ "cilogg", "command", "--action", "select_actions_tab" };
        arguments.append( selector.arguments );
        const CliParameters parameters( arguments );
        INFO( arguments.join( ' ' ).toStdString() );
        REQUIRE_FALSE( parameters.parse_error );
        REQUIRE( parameters.commander_request.has_value() );
        const auto& request = *parameters.commander_request;
        REQUIRE( request.action == CommanderAction::SelectActionsTab );
        REQUIRE_FALSE( request.enabled.has_value() );
        REQUIRE( request.tabId == selector.tabId );
        REQUIRE( request.windowIndex == selector.windowIndex );
        REQUIRE( request.tabIndex == selector.tabIndex );
        const auto payload = commanderRequestToVariantMap( request );
        REQUIRE( payload.value( "action" ).toString() == "select_actions_tab" );
        REQUIRE_FALSE( payload.contains( "enabled" ) );
        QString error;
        const auto restored = commanderRequestFromVariantMap( payload, &error );
        REQUIRE( restored.has_value() );
        REQUIRE( error.isEmpty() );
        REQUIRE( restored->action == request.action );
        REQUIRE_FALSE( restored->enabled.has_value() );
        REQUIRE( restored->tabId == selector.tabId );
        REQUIRE( restored->windowIndex == selector.windowIndex );
        REQUIRE( restored->tabIndex == selector.tabIndex );
    }
}

TEST_CASE( "Actions tab commands reject incomplete states and invalid selectors",
           "[commander][cli][actions]" )
{
    const QStringList invalidArguments[]
        = { { "set_auto_responses_enabled" },
            { "set_auto_responses_enabled", "--enabled", "--disabled" },
            { "set_auto_responses_enabled", "--enabled", "--window-index", "0" },
            { "set_auto_responses_enabled", "--enabled", "--tab-index", "0" },
            { "set_auto_responses_enabled", "--disabled", "--tab-id", "tab", "--window-index", "0",
              "--tab-index", "0" },
            { "set_actions_enabled" },
            { "set_actions_enabled", "--enabled", "--disabled" },
            { "set_actions_enabled", "--enabled", "--tab-id", "tab", "--window-index", "0",
              "--tab-index", "0" },
            { "set_actions_enabled", "--disabled", "--window-index", "0" },
            { "set_actions_enabled", "--enabled", "--tab-index", "0" },
            { "set_actions_enabled", "--enabled", "--window-index", "0", "--tab-index", "-1" },
            { "select_actions_tab", "--enabled" },
            { "select_actions_tab", "--disabled" },
            { "select_actions_tab", "--tab-id", "tab", "--window-index", "0", "--tab-index", "0" },
            { "select_actions_tab", "--window-index", "0" },
            { "select_actions_tab", "--tab-index", "0" },
            { "select_actions_tab", "--window-index", "-1", "--tab-index", "0" } };
    for ( const auto& invalid : invalidArguments ) {
        QStringList arguments{ "cilogg", "command", "--action" };
        arguments.append( invalid );
        const CliParameters parameters( arguments );
        INFO( arguments.join( ' ' ).toStdString() );
        REQUIRE( parameters.parse_error );
        REQUIRE_FALSE( parameters.commander_request.has_value() );
    }
}

TEST_CASE( "Actions tab commands are advertised in application and Commander help",
           "[commander][cli][actions]" )
{
    const CliParameters mainHelp( { "cilogg", "--help" } );
    REQUIRE( mainHelp.exit_requested );
    REQUIRE( mainHelp.exit_message.contains( "cilogg command --action set_actions_enabled" ) );
    REQUIRE(
        mainHelp.exit_message.contains( "cilogg command --action set_auto_responses_enabled" ) );
    REQUIRE( commanderActionFromString( " SET_AUTO_RESPONSES_ENABLED " )
             == CommanderAction::SetAutoResponsesEnabled );
    REQUIRE( mainHelp.exit_message.contains( "cilogg command --action select_actions_tab" ) );
    REQUIRE( commanderActionFromString( " SET_ACTIONS_ENABLED " )
             == CommanderAction::SetActionsEnabled );
    REQUIRE( commanderActionFromString( " SELECT_ACTIONS_TAB " )
             == CommanderAction::SelectActionsTab );
}

TEST_CASE( "pane_operations_cli: pane commands parse, round trip and are discoverable",
           "[commander][workbench][U16]" )
{
    const CliParameters help( { "cilogg", "command", "--help" } );
    const auto catalog = cilogg::mcp::parseCommandHelp( help.exit_message );
    const auto commands = catalog.value( "commands" ).toObject();
    const auto options = catalog.value( "options" ).toObject();
    for ( const auto* action : { "split_pane", "focus_pane", "close_pane", "merge_panes", "move_tab" } ) {
        INFO( action );
        CHECK( commands.contains( action ) );
    }
    for ( const auto* option : { "pane_id", "pane_index", "direction", "tabs" } ) {
        INFO( option );
        REQUIRE( options.contains( option ) );
        CHECK( options.value( option ).toObject().value( "type" ).toString() == "value" );
    }

    const auto parse = []( QStringList arguments ) {
        arguments.prepend( "command" );
        arguments.prepend( "cilogg" );
        return CliParameters( arguments );
    };
    const auto roundTrip = []( const CliParameters& cli ) {
        REQUIRE( cli.commander_request );
        const auto restored = commanderRequestFromVariantMap(
            commanderRequestToVariantMap( *cli.commander_request ) );
        REQUIRE( restored );
        return *restored;
    };

    // split_pane: the active pane by default, or a pane, a window or a tab; right by default.
    auto split = parse( { "--action", "split_pane" } );
    REQUIRE_FALSE( split.parse_error );
    auto request = roundTrip( split );
    CHECK( request.action == CommanderAction::SplitPane );
    CHECK( request.paneDirection.isEmpty() );
    CHECK_FALSE( request.paneIndex );

    split = parse( { "--action", "split_pane", "--window-index", "1", "--pane-index", "2",
                     "--direction", "down" } );
    REQUIRE_FALSE( split.parse_error );
    request = roundTrip( split );
    CHECK( request.windowIndex == 1 );
    CHECK( request.paneIndex == 2 );
    CHECK( request.paneDirection == "down" );

    split = parse( { "--action", "split_pane", "--tab-id", "tab", "--direction", "RIGHT" } );
    REQUIRE_FALSE( split.parse_error );
    request = roundTrip( split );
    CHECK( request.tabId == "tab" );
    CHECK( request.paneDirection == "right" );

    // focus_pane and close_pane need a pane.
    auto focus = parse( { "--action", "focus_pane", "--pane-id", "pane-1" } );
    REQUIRE_FALSE( focus.parse_error );
    request = roundTrip( focus );
    CHECK( request.action == CommanderAction::FocusPane );
    CHECK( request.paneId == "pane-1" );
    focus = parse( { "--action", "focus_pane", "--pane-index", "0" } );
    REQUIRE_FALSE( focus.parse_error );
    CHECK( roundTrip( focus ).paneIndex == 0 );

    auto close = parse( { "--action", "close_pane", "--window-index", "0", "--pane-index", "1",
                          "--tabs", "Move" } );
    REQUIRE_FALSE( close.parse_error );
    request = roundTrip( close );
    CHECK( request.action == CommanderAction::ClosePane );
    CHECK( request.paneTabs == "move" );
    CHECK( request.windowIndex == 0 );
    CHECK( request.paneIndex == 1 );

    auto merge = parse( { "--action", "merge_panes", "--window-index", "0" } );
    REQUIRE_FALSE( merge.parse_error );
    request = roundTrip( merge );
    CHECK( request.action == CommanderAction::MergePanes );
    CHECK( request.windowIndex == 0 );

    // move_tab: a tab id to a pane of its window or to a new pane.
    auto move = parse( { "--action", "move_tab", "--tab-id", "tab", "--pane-id", "pane-2" } );
    REQUIRE_FALSE( move.parse_error );
    request = roundTrip( move );
    CHECK( request.action == CommanderAction::MoveTab );
    CHECK( request.tabId == "tab" );
    CHECK( request.paneId == "pane-2" );
    move = parse( { "--action", "move_tab", "--tab-id", "tab", "--pane-index", "3" } );
    REQUIRE_FALSE( move.parse_error );
    CHECK( roundTrip( move ).paneIndex == 3 );
    move = parse( { "--action", "move_tab", "--tab-id", "tab", "--direction", "down" } );
    REQUIRE_FALSE( move.parse_error );
    CHECK( roundTrip( move ).paneDirection == "down" );

    const std::vector<QStringList> invalid{
        { "--action", "split_pane", "--direction", "left" },
        { "--action", "split_pane", "--pane-id", "pane", "--tab-id", "tab" },
        { "--action", "split_pane", "--pane-index", "-1" },
        { "--action", "split_pane", "--pane-index", "x" },
        { "--action", "split_pane", "--tabs", "close" },
        { "--action", "focus_pane" },
        { "--action", "focus_pane", "--window-index", "0" },
        { "--action", "focus_pane", "--pane-id", "pane", "--pane-index", "0" },
        { "--action", "focus_pane", "--pane-id", "pane", "--direction", "down" },
        { "--action", "close_pane" },
        { "--action", "close_pane", "--pane-id", "pane", "--tabs", "keep" },
        { "--action", "close_pane", "--tab-id", "tab" },
        { "--action", "merge_panes", "--pane-id", "pane" },
        { "--action", "merge_panes", "--tab-id", "tab" },
        { "--action", "move_tab", "--pane-id", "pane" },
        { "--action", "move_tab", "--tab-id", "tab" },
        { "--action", "move_tab", "--tab-id", "tab", "--pane-id", "pane", "--direction", "down" },
        { "--action", "move_tab", "--tab-id", "tab", "--pane-id", "pane", "--pane-index", "1" },
        { "--action", "move_tab", "--window-index", "0", "--tab-index", "0", "--pane-index", "1" },
        { "--action", "move_tab", "--tab-id", "tab", "--direction", "up" },
        { "--action", "move_tab", "--tab-id", "tab", "--pane-id", "pane", "--tabs", "move" },
        // Pane options belong to the pane commands only.
        { "--action", "focus_tab", "--tab-id", "tab", "--pane-id", "pane" },
        { "--action", "get_info", "--direction", "right" },
        { "--action", "close_tab", "--tab-id", "tab", "--tabs", "close" },
        { "--action", "open_file", "--file", "a.log", "--pane-index", "0" },
    };
    for ( const auto& arguments : invalid ) {
        INFO( arguments.join( ' ' ).toStdString() );
        CHECK( parse( arguments ).parse_error );
    }

    // Requests from scripts and the IPC transport are validated too.
    QString error;
    CHECK_FALSE( commanderRequestFromVariantMap(
        { { "action", "focus_pane" }, { "paneIndex", "x" } }, &error ) );
    CHECK_FALSE( error.isEmpty() );
    CHECK( commanderRequestFromVariantMap(
               { { "action", "split_pane" }, { "paneDirection", "down" } } )
               ->paneDirection
           == "down" );
    for ( const auto* action : { "split_pane", "focus_pane", "close_pane", "merge_panes", "move_tab" } ) {
        const auto parsed = commanderActionFromString( action );
        REQUIRE( parsed );
        CHECK( commanderActionToString( *parsed ) == action );
    }
}

TEST_CASE( "Commander create_response and update_response refuse a lossy process step, naming the "
           "field, and store and approve nothing (#259b review round 7)",
           "[commander][actions][responses][process]" )
{
    // Once the step was approved as Commander coerced it ("true" as true), while a reload of the
    // saved file read it otherwise (false): what ran was not what was approved.
    auto& manager = ActionsManager::instance();
    const auto ownActions = manager.actions();
    const auto ownResponses = manager.responses();
    REQUIRE( manager.importFromDefinitions( {}, {} ).ok );
    const auto definition = []( int id, const QVariantMap& more ) {
        QVariantMap step{ { "kind", "process" }, { "program", "tool" } };
        step.insert( more );
        return QVariantMap{ { "id", id },
                            { "name", QStringLiteral( "r%1" ).arg( id ) },
                            { "match", QVariantMap{ { "type", "string" }, { "value", "X" } } },
                            { "response", QVariantMap{ { "steps", QVariantList{ step } } } },
                            { "approve_processes", true } };
    };
    const auto save = []( CommanderAction action, int id, const QVariantMap& payload ) {
        CommanderRequest request;
        request.action = action;
        if ( action == CommanderAction::UpdateResponse ) {
            request.entityId = id;
        }
        request.definitionPayload = payload;
        return executeResponseSaveRequest( request );
    };
    const QVector<QPair<QVariantMap, QStringList>> lossy = {
        { { { "stop_on_failure", "true" }, { "later", 1 } }, { "stop_on_failure", "'later'" } },
        { { { "filter", QVariantMap{ { "pattern", "x" }, { "later", true } } } },
          { "filter property 'later'" } },
        { { { "arguments", QVariantList{ "a", 5 } } }, { "arguments" } },
        { { { "timeout_ms", "abc" } }, { "timeout_ms" } },
        { { { "wait", "false" } }, { "wait" } },
    };
    // A valid response to update.
    REQUIRE( save( CommanderAction::CreateResponse, 7611, definition( 7611, {} ) ).ok() );
    REQUIRE( manager.findResponseById( 7611 ) != nullptr );
    const auto stored = *manager.findResponseById( 7611 );
    for ( const auto& one : lossy ) {
        INFO( QJsonDocument( QJsonObject::fromVariantMap( one.first ) ).toJson().toStdString() );
        const auto created = save( CommanderAction::CreateResponse, 7612,
                                   definition( 7612, one.first ) );
        INFO( created.message.toStdString() );
        CHECK_FALSE( created.ok() );
        CHECK( created.code == CommanderResultCode::InvalidRequest );
        for ( const auto& name : one.second ) {
            CHECK( created.message.contains( name ) );
        }
        CHECK( manager.findResponseById( 7612 ) == nullptr );
        // Nothing approved either: not the step as written, nor as a coercion would read it.
        CHECK_FALSE( manager.processesApproved(
            responseDefinitionFromVariantMap( definition( 7612, one.first ) ) ) );

        const auto updated = save( CommanderAction::UpdateResponse, 7611,
                                   definition( 7611, one.first ) );
        CHECK_FALSE( updated.ok() );
        CHECK( updated.code == CommanderResultCode::InvalidRequest );
        REQUIRE( manager.findResponseById( 7611 ) != nullptr );
        CHECK( responseDefinitionToVariantMap( *manager.findResponseById( 7611 ) )
               == responseDefinitionToVariantMap( stored ) );
        CHECK( manager.processesApproved( stored ) ); // the saved one stays as it was
    }
    REQUIRE( manager.importFromDefinitions( ownActions, ownResponses ).ok );
}
