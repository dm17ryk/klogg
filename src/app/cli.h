/*
 * Copyright (C) 2021 Anton Filimonov and other contributors
 *
 * This file is part of cilogg.
 *
 * cilogg is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 *
 * cilogg is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with cilogg.  If not, see <http://www.gnu.org/licenses/>.
 */

#ifndef KLOGG_CLI_H
#define KLOGG_CLI_H

#include <algorithm>
#include <cstdint>
#include <iostream>
#include <optional>
#include <vector>

#include <QCommandLineOption>
#include <QCommandLineParser>
#include <QCoreApplication>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>
#include <QString>
#include <QStringList>

#include "commander.h"
#include "klogg_version.h"
#include "labrequest.h"
#include "log.h"
#include "regularexpressionpattern.h"
#include "scenariobatchrequest.h"
#include "updatearguments.h"

struct CliParameters {
    struct CommanderParseResult {
        std::optional<CommanderRequest> request;
        bool require_running = false;
        bool exit_requested = false;
        int exit_code = EXIT_FAILURE;
        QString output_message;
    };

    struct ScenarioBatchParseResult {
        std::optional<ScenarioBatchRequest> request;
        bool exit_requested = false;
        int exit_code = EXIT_FAILURE;
        QString output_message;
    };

    struct LabParseResult {
        std::optional<LabCliRequest> request;
        bool exit_requested = false;
        int exit_code = EXIT_FAILURE;
        QString output_message;
    };

    bool new_session = false;
    bool load_session = false;
    bool multi_instance = false;
    bool log_to_file = false;
    bool follow_file = false;
    bool dump_ui_tree = false;
    QString dump_state_json_path;

    bool enable_logging = false;
    int log_level = 3;

    bool parse_error = false;
    QString parse_error_message;
    bool exit_requested = false;
    int exit_code = EXIT_SUCCESS;
    QString exit_message;

    std::vector<QString> filenames;
    std::optional<CommanderRequest> commander_request;
    bool commander_require_running = false;
    std::optional<ScenarioBatchRequest> scenario_batch_request;
    std::optional<LabCliRequest> lab_request;

    int window_width = 0;
    int window_height = 0;

    QString pattern;
    uint64_t before_context = 0;
    uint64_t after_context = 0;
    std::optional<uint64_t> max_matches;
    MatchMode match_mode = MatchMode::Contains;

    CliParameters() = default;

    CliParameters( QCoreApplication& app, bool console = false )
    {
        parse( app.arguments(), console );
    }

    CliParameters( const QStringList& arguments, bool console = false )
    {
        parse( arguments, console );
    }

    bool isCommanderMode() const
    {
        return commander_request.has_value();
    }

    bool isScenarioBatchMode() const
    {
        return scenario_batch_request.has_value();
    }

    bool isLabMode() const
    {
        return lab_request.has_value();
    }

    static QString versionText()
    {
        QString output;
        output += QStringLiteral( "cilogg %1\n" ).arg( QString::fromLatin1( kloggVersion() ) );
        output += QStringLiteral( "Built %1 from %2(%3)\n" )
                      .arg( QString::fromLatin1( kloggBuildDate() ),
                            QString::fromLatin1( kloggCommit() ),
                            QString::fromLatin1( kloggGitVersion() ) );
        output += QStringLiteral( "Copyright (C) 2020 Nicolas Bonnefon, Anton Filimonov, Dmitry "
                                  "Kokotov and other contributors\n" );
        output += QStringLiteral(
            "This is free software.  You may redistribute copies of it under the terms of\n" );
        output += QStringLiteral(
            "the GNU General Public License <http://www.gnu.org/licenses/gpl.html>.\n" );
        output += QStringLiteral( "There is NO WARRANTY, to the extent permitted by law.\n" );
        return output;
    }

private:
    static QString mainHelpDescription()
    {
        return QStringLiteral(
            "CILogg log viewer\n\n"
            "Built-in MCP:\n"
            "  cilogg mcp serve\n"
            "  cilogg mcp install [--client codex] [--client claude-code]\n"
            "  cilogg mcp config\n"
            "  cilogg mcp skill [--output <skill-directory>]\n\n"
            "Scenario batch mode:\n"
            "  cilogg scenario run --suite-file <path> [--device-map-file <path>] [--report-dir "
            "<path>]\n"
            "  cilogg scenario run --scenario-file <path> [--args-json-file <path>] "
            "[--device-map-file <path>] [--report-dir <path>]\n"
            "  cilogg scenario validate --suite-file <path> [--device-map-file <path>]\n"
            "  cilogg scenario list-devices --suite-file <path>\n\n"
            "Remote lab mode:\n"
            "  cilogg lab-controller serve --listen <host:port> --state-dir <path> --token-file "
            "<path>\n"
            "  cilogg lab-agent run --controller-url <url> --agent-config <path> --token-file "
            "<path>\n"
            "  cilogg lab submit --controller-url <url> --token-file <path> (--suite-file <path> | "
            "--scenario-file <path>) [--args-json-file <path>] [--agent-label <label>] "
            "[--report-dir <path>]\n"
            "  cilogg lab queue --controller-url <url> --token-file <path>\n"
            "  cilogg lab status --controller-url <url> --token-file <path> --job-id <id>\n"
            "  cilogg lab cancel --controller-url <url> --token-file <path> --job-id <id>\n"
            "  cilogg lab agents --controller-url <url> --token-file <path>\n"
            "  cilogg lab artifacts --controller-url <url> --token-file <path> --job-id <id> "
            "--output-dir <path>\n\n"
            "Commander mode:\n"
            "  cilogg command --action open_file --file <path> [--follow]\n"
            "  cilogg command --action open_url --url <url>\n"
            "  cilogg command --action open_com --port <name> [serial options]\n"
            "  cilogg command --action close_file --file <path>\n"
            "  cilogg command --action close_url --url <url>\n"
            "  cilogg command --action close_com --port <name>\n"
            "  cilogg command --action close_cilogg\n"
            "  cilogg command --action close_all\n"
            "  cilogg command --action get_info [--pretty]\n"
            "  cilogg command --action start_comm [tab selector]\n"
            "  cilogg command --action play_comm [tab selector]\n"
            "  cilogg command --action pause_comm [tab selector] [--wait [--timeout-ms <ms>]]\n"
            "  cilogg command --action stop_comm [tab selector]\n"
            "  cilogg command --action start_new_comm_file [tab selector]\n"
            "  cilogg command --action get_comm_status [tab selector] [--pretty]\n"
            "  cilogg command --action start_logging [tab selector]\n"
            "  cilogg command --action stop_logging [tab selector]\n"
            "  cilogg command --action add_comment --text <value> [--timestamp] [tab selector]\n"
            "  cilogg command --action get_response_counter (--id <id> | --name <name> | --all) "
            "[tab selector] [--pretty]\n"
            "  cilogg command --action reset_response_counter (--id <id> | --name <name> | --all) "
            "[tab selector]\n"
            "  cilogg command --action clear_comm [tab selector]\n"
            "  cilogg command --action run_script --script-file <path> [--args-json-file <path>] "
            "[tab selector]\n"
            "  cilogg command --action run_global_script --script-file <path> [--args-json-file "
            "<path>]\n"
            "  cilogg command --action run_scenario --scenario-file <path> [--args-json-file "
            "<path>]\n"
            "  cilogg command --action run_suite --suite-file <path>\n"
            "  cilogg command --action stop_script [tab selector | --all]\n"
            "  cilogg command --action stop_global_script\n"
            "  cilogg command --action stop_scenario_run\n"
            "  cilogg command --action get_script_status [tab selector | --all] [--pretty]\n"
            "  cilogg command --action get_global_script_status [--pretty]\n"
            "  cilogg command --action get_scenario_status [--pretty]\n"
            "  cilogg command --action get_script_subscriptions [tab selector | --all] [--pretty]\n"
            "  cilogg command --action get_global_script_subscriptions [--pretty]\n"
            "  cilogg command --action clear_script_subscriptions [tab selector | --all]\n"
            "  cilogg command --action clear_global_script_subscriptions\n"
            "  cilogg command --action get_scenario_report [--pretty]\n"
            "  cilogg command --action get_actions [--pretty]\n"
            "  cilogg command --action get_responses [--pretty]\n"
            "  cilogg command --action create_action --json-file <path>\n"
            "  cilogg command --action update_action --id <id> --json-file <path>\n"
            "  cilogg command --action delete_action --id <id>\n"
            "  cilogg command --action create_response --json-file <path>\n"
            "  cilogg command --action update_response --id <id> --json-file <path>\n"
            "  cilogg command --action delete_response --id <id>\n"
            "  cilogg command --action send_action --id <id> [tab selector]\n"
            "  cilogg command --action set_actions_enabled (--enabled | --disabled) [tab "
            "selector]\n"
            "  cilogg command --action set_auto_responses_enabled (--enabled | --disabled) [tab "
            "selector]\n"
            "  cilogg command --action select_actions_tab [tab selector]\n"
            "  cilogg command --action wait_response (--id <id> | --name <name>) [tab selector] "
            "--timeout-ms <n>\n"
            "  cilogg command --action get_filters [tab selector] [filter selector] [--predefined] "
            "[--pretty]\n"
            "  cilogg command --action focus_tab (--tab-id <id> | --window-index <n> --tab-index "
            "<n>)\n"
            "  cilogg command --action set_filter [tab selector] (--filter-id <id> | "
            "--filter-index <n> | --filter-string <expr>) [--predefined] [--search] "
            "[--auto-refresh]\n"
            "  cilogg command --action close_tab (--tab-id <id> | --window-index <n> --tab-index "
            "<n>)\n"
            "  cilogg command --action split_pane [pane selector | tab selector] [--direction "
            "right|down]\n"
            "  cilogg command --action focus_pane (--pane-id <id> | [--window-index <n>] "
            "--pane-index <n>)\n"
            "  cilogg command --action close_pane (--pane-id <id> | [--window-index <n>] "
            "--pane-index <n>) [--tabs close|move]\n"
            "  cilogg command --action merge_panes [--window-index <n>]\n"
            "  cilogg command --action move_tab --tab-id <id> (--pane-id <id> | --pane-index <n> "
            "| --direction right|down)\n"
            "  cilogg command --action get_terminal_state [tab selector]\n"
            "  cilogg command --action set_terminal_mode --terminal-mode log|inspect --endpoint-id "
            "<id> --connection-generation <n> [tab selector]\n"
            "  cilogg command --action get_terminal_screen [tab selector] [--first-cell <n> "
            "--attachment-id <id> --connection-generation <n> --screen-revision <n>] "
            "[--cell-count <n>]\n"
            "  cilogg command --action resize_terminal --columns <n> --rows <n> --endpoint-id <id> "
            "--connection-generation <n> [tab selector]\n"
            "  cilogg command --action set_terminal_automation_permission (--enabled | --disabled) "
            "--endpoint-id <id> --connection-generation <n> [tab selector]\n"
            "  cilogg command --action set_terminal_input (--enabled | --disabled) --endpoint-id "
            "<id> --connection-generation <n> [tab selector]\n"
            "  cilogg command --action send_terminal_key (--terminal-key <name> [--key-modifiers "
            "<list>] | --terminal-text <text>) --endpoint-id <id> --connection-generation <n> "
            "[tab selector]\n"
            "  cilogg command --action paste_terminal_text --terminal-text <text> "
            "[--confirm-multiline] --endpoint-id <id> --connection-generation <n> [tab "
            "selector]\n\n"
            "Automation:\n"
            "  cilogg --dump-ui-tree [--window-width <n> --window-height <n>]\n\n"
            "  cilogg --dump-state-json <path> [--window-width <n> --window-height <n>]\n\n"
            "Run `cilogg scenario --help` for detailed scenario batch options.\n"
            "Run `cilogg lab --help`, `cilogg lab-agent --help`, or `cilogg lab-controller --help` "
            "for remote lab options.\n"
            "Run `cilogg command --help` for detailed commander options." );
    }

    static QString scenarioHelpDescription()
    {
        return QStringLiteral(
            "CILogg headless scenario runner\n\n"
            "Usage:\n"
            "  cilogg scenario run --suite-file <path> [--device-map-file <path>] [--report-dir "
            "<path>]\n"
            "  cilogg scenario run --scenario-file <path> [--args-json-file <path>] "
            "[--device-map-file <path>] [--report-dir <path>]\n"
            "  cilogg scenario validate --suite-file <path> [--device-map-file <path>]\n"
            "  cilogg scenario list-devices --suite-file <path>\n\n"
            "The suite manifest declares logical device names. The optional device-map JSON\n"
            "maps those logical device names to real COM ports and runtime serial overrides." );
    }

    static QString labControllerHelpDescription()
    {
        return QStringLiteral(
            "CILogg remote lab controller\n\n"
            "Usage:\n"
            "  cilogg lab-controller serve --listen <host:port> --state-dir <path> --token-file "
            "<path>\n\n"
            "The controller exposes HTTP JSON APIs for operators and a TCP agent channel on the\n"
            "next port number after the HTTP listen port." );
    }

    static QString labAgentHelpDescription()
    {
        return QStringLiteral( "CILogg remote lab agent\n\n"
                               "Usage:\n"
                               "  cilogg lab-agent run --controller-url <url> --agent-config "
                               "<path> --token-file <path>\n\n"
                               "The agent registers local COM inventory with the controller and "
                               "executes queued jobs." );
    }

    static QString labHelpDescription()
    {
        return QStringLiteral(
            "CILogg remote lab operator CLI\n\n"
            "Usage:\n"
            "  cilogg lab submit --controller-url <url> --token-file <path> (--suite-file <path> | "
            "--scenario-file <path>) [--args-json-file <path>] [--agent-label <label>] "
            "[--report-dir <path>]\n"
            "  cilogg lab queue --controller-url <url> --token-file <path>\n"
            "  cilogg lab status --controller-url <url> --token-file <path> --job-id <id>\n"
            "  cilogg lab cancel --controller-url <url> --token-file <path> --job-id <id>\n"
            "  cilogg lab agents --controller-url <url> --token-file <path>\n"
            "  cilogg lab artifacts --controller-url <url> --token-file <path> --job-id <id> "
            "--output-dir <path>\n\n"
            "The CLI uploads scenario bundles to the controller and fetches status, queue, and "
            "artifacts." );
    }

    static QString commanderHelpDescription()
    {
        return QStringLiteral(
            "CILogg commander\n\n"
            "Actions:\n"
            "  open_file  --file <path> [--follow]\n"
            "  open_url   --url <url>\n"
            "  open_com   --port <name> [--file <path>] [serial options]\n"
            "  close_file --file <path>\n"
            "  close_url  --url <url>\n"
            "  close_com  --port <name>\n"
            "  close_cilogg\n"
            "  close_all\n"
            "  get_info   [--pretty|--preatty]\n"
            "  get_plugins [--pretty]\n"
            "  plugin_manage --plugin-operation "
            "<install|remove|enable|disable|configure|restart|catalog|update|repositories|"
            "repository_add|repository_update|repository_remove|repository_move|"
            "repository_sign_in|repository_sign_out|check_updates|skip_update|set_source|"
            "reinstall|pack_files|pack_read|pack_edit|pack_edits|pack_history|pack_reset|"
            "pack_changes|pack_export_changes|pack_export|pack_propose|github_sign_in|"
            "github_sign_out> "
            "[--plugin-id <id>] [--json-file <options.json>]\n"
            "    Repositories: repository_add {\"name\",\"url\"[,\"sign_in\":\"azure-devops|github\","
            "\"branch\",\"path\",\"credential_source\",\"auto_update\"]} (github: url "
            "https://github.com/<owner>/<repo>, branch default its default branch, path default "
            "plugins.json); repository_update "
            "{\"repository\",\"name\"|\"enabled\"|\"auto_update\"|\"credential_source\"}; "
            "repository_remove "
            "{\"repository\"}; repository_move {\"repository\",\"position\"|\"direction\":"
            "\"up|down\"}; repository_sign_in {\"repository\",\"method\":"
            "\"git-credential-manager|personal-access-token\"} [--token-file <path>|"
            "--token-stdin]; repository_sign_out {\"repository\"}; catalog "
            "[{\"repository\"}]; install/update [{\"catalog_entry_id\",\"switch_source\"}].\n"
            "    Updates: check_updates [{\"repository\"}] (a job listing updates: id, installed, "
            "available, repository, entry_id); skip_update --plugin-id <id> {\"version\"} "
            "(Skip this version).\n"
            "    Local plugins: set_source --plugin-id <id> {\"path\"} (the folder or ZIP it is "
            "reinstalled from); reinstall --plugin-id <id>.\n"
            "    Configuration packs: install/update also take \"strategy\":"
            "\"fail|keep_mine|take_theirs\" (fail, the default, stops on a conflict with the "
            "job result conflicts[] and needsMerge) and \"resolutions\":[{\"path\",\"field\","
            "\"value\"|\"remove\":true} | {\"path\",\"text\"|\"take\":\"mine|theirs\"}] with "
            "\"revision\" from the failed job's result; pack_files, "
            "pack_edits --plugin-id <id>; pack_read {\"path\"}; pack_edit {\"path\",\"content\"|"
            "\"remove\":true[,\"message\"]}; pack_history [{\"path\"}]; pack_reset [{\"path\","
            "\"commit\"}] (no path: the whole pack; no commit: the installed version); "
            "pack_changes --plugin-id <id> (View Changes: files[] with diff, and the patch); "
            "pack_export_changes --plugin-id <id> {\"output\"[,\"as\":\"patch|pack\","
            "\"version\"]} (Export Changes: a .patch for git apply in the pack's folder, or the "
            "pack with your edits and a raised version as a folder or .zip).\n"
            "    Propose Changes: pack_propose --plugin-id <id> {\"confirm\":true|\"preview\":true"
            "[,\"title\",\"description\",\"plan\",\"strategy\",\"resolutions\",\"revision\"]} (a "
            "job: a branch cilogg/<login>/<pack>-<date> and a pull request on the pack's "
            "source_repository on GitHub or Azure DevOps; preview returns the plan, which confirm "
            "takes as \"plan\"; a source that changed the same items merges as an update does: "
            "strategy, resolutions and revision as above, conflicts[] and needsMerge otherwise); "
            "github_sign_in [{\"method\":\"git-credential-manager|personal-access-token\"}] "
            "[--token-file <path>|--token-stdin]; github_sign_out.\n"
            "    Export as Pack: pack_export {\"id\",\"name\",\"version\"[,\"description\"],"
            "\"output\":\"<folder or .zip>\",\"previews\"|\"filters\"|\"highlights\"|"
            "\"actions\"|\"responses\":[<your item's name or ID> | {\"pack\",\"name\"|\"id\"}],"
            "\"lua\"|\"python\":[<absolute path> | {\"pack\",\"file\"}]} (previews bring their "
            "blocks, responses their actions; responses are written off).\n"
            "  invoke_plugin --plugin-id <id> --plugin-action <action> [--json-file "
            "<arguments.json>] [--source <selection> | tab selector]\n"
            "  open_plugin_view --plugin-id <id> --view-id <view> [--source <selection> | "
            "--tab-id <id>] [--window-index <n>]\n"
            "    Source selections: focused, all, tab:<id>, file:<path>. An explicit tab "
            "selector wins over --source.\n"
            "  get_plugin_tooltip --plugin-id <id> --view-id <view> --element-id <element> "
            "[--row-id <row> --column-id <column>] [--node-id <node>] [--no-cache] "
            "[--window-index <n>]\n"
            "    The tooltip of an element or a table cell of an open plugin view, through the "
            "same path as a hover: its source (static, cache or plugin), the tooltip and the "
            "latency.\n"
            "  get_plugin_menus --location <plugins|menubar|tab|pane|log|element|toolbar|status> "
            "[--plugin-id "
            "<id>] "
            "[--lines <ranges>] [--view-id <view> --element-id <element> [--row-id <row>]] "
            "[tab selector]\n"
            "    The plugin menu entries of a location with their state, conditions and "
            "shortcuts, for the focused tab or the tab selector; element entries for a table, a "
            "tree or a menu button of an open plugin view.\n"
            "  trigger_plugin_menu --plugin-id <id> --menu-id <menu> --item-id <entry> "
            "[--lines <ranges>] [--checked <true|false>] [--view-id <view> --element-id "
            "<element> [--row-id <row>]] [tab selector]\n"
            "    Runs a plugin menu entry like a click (an action runs without its form); "
            "--lines selects file lines for log entries, e.g. 10-20,30; --row-id is the clicked "
            "row of an element entry (a menu button's entries take none).\n"
            "  get_plugin_job --plugin-job-id <id>\n"
            "  cancel_plugin_job --plugin-job-id <id>\n"
            "  get_github_account [--pretty]  (Sign in with GitHub: available, state, login and "
            "the API rate limit; never the token)\n"
            "  github_account_sign_out  (deletes the GitHub sign-in and asks GitHub to revoke "
            "it)\n"
            "  list_reports [--pretty]  (diagnostic report bundles, newest first)\n"
            "  create_report [--text <note>]  (write a diagnostic report bundle now)\n"
            "  regex_evaluate [--analysis-json <json> | --json-file <request.json>] [tab "
            "selector]\n"
            "  preview_message [--analysis-json <json> | --json-file <request.json>] [--source "
            "<focused|tab:<id>|file:<path>> | tab selector]\n"
            "    Preview options: decoder (auto/json/tshark), dissector, inputEncoding "
            "(utf8/hex/base64), timeoutMs (100..10000), resultLimitKiB (128..4096); without them "
            "the route's own apply.\n"
            "  get_preview_decoder [window selector]\n"
            "  set_preview_decoder [--analysis-json <config> | --json-file <config.json>] [window "
            "selector]\n"
            "    A preview or protocol route may set its own timeoutMs (100..10000) and "
            "resultLimitKiB (128..4096).\n"
            "  show_preview_decoder_settings [window selector]\n"
            "  get_analysis_job [--job-id <id> | --analysis-json <json> | --json-file "
            "<request.json>] [tab selector]\n"
            "  value_counts [--analysis-json <json> | --json-file <request.json>] [tab selector]\n"
            "  get_value_count [--analysis-json <json> | --json-file <row.json>] [tab selector]\n"
            "  export_value_counts [--analysis-json <json> | --json-file <export.json>] [tab "
            "selector]\n"
            "  apply_value_count [--analysis-json <json> | --json-file <row.json>] [tab selector]\n"
            "  open_value_count [--analysis-json <json> | --json-file <row.json>] [tab selector]\n"
            "  show_value_counts [--window-index <index> | tab selector]\n"
            "  get_value_counts [--window-index <index> | tab selector]\n"
            "  set_value_counts [--analysis-json <json> | --json-file <draft.json>] [tab "
            "selector]\n"
            "  get_analysis_results --job-id <id> [--cursor <cursor>] [--page-size <count>] [tab "
            "selector]\n"
            "    Or the whole request as [--analysis-json <json> | --json-file <request.json>] "
            "(jobId, cursor, pageSize, dataset); dataset selects typed capture pages, whose "
            "cursor is an object. The job commands take the same JSON form.\n"
            "  describe_dataset [--analysis-json <json> | --json-file <request.json>] [tab "
            "selector]\n"
            "    Typed capture-dataset descriptor of a regex job: jobId and dataset.\n"
            "  cancel_analysis_job [--job-id <id> | --analysis-json <json> | --json-file "
            "<request.json>] [tab selector]\n"
            "  release_analysis_job [--job-id <id> | --analysis-json <json> | --json-file "
            "<request.json>] [tab selector]\n"
            "  show_regex_lab [--window-index <index> | tab selector]\n"
            "  get_regex_lab [--window-index <index> | tab selector]\n"
            "  set_regex_lab [--analysis-json <json> | --json-file <draft.json>] [tab selector]\n"
            "  apply_regex_lab_pattern [--window-index <index> | tab selector]\n"
            "  ai_ask [--analysis-json <json> | --json-file <request.json>] [tab selector]\n"
            "    Ask AI (needs an AI provider in Preferences): question, scope "
            "(selection/visible/tab/search), send (false: preview only). Returns the exact text, "
            "size and digest; send true with that digest returns the history id to read with "
            "ai_history.\n"
            "  ai_search [--analysis-json <json> | --json-file <request.json>] [tab selector]\n"
            "    Natural-language search (needs an AI provider): question (what to find), scope "
            "(default visible: sample lines that show the log format), send, digest, as ai_ask. "
            "ai_history returns the proposed pattern and options, checked on the sent lines; "
            "nothing is searched until set_regex_lab or search runs it.\n"
            "  ai_index [--analysis-json <json> | --json-file <request.json>] [tab selector]\n"
            "    Vector index of the tab's file for similar-lines search (needs an embedding model "
            "in Preferences > AI): action status (default), build, cancel or delete; deleteAll "
            "true deletes every stored index. Returns the state and the build progress.\n"
            "  ai_similar [--analysis-json <json> | --json-file <request.json>] [tab selector]\n"
            "    Lines similar in meaning: text, or line (1-based) to use that line's text; limit "
            "(1..200, default 50). Needs a ready index; returns the history id, read the hits "
            "with ai_history.\n"
            "  ai_history [--analysis-json <json> | --json-file <request.json>]\n"
            "    Stored Ask AI answers, newest first; id selects one, limit (1..200) the count.\n"
            "  ai_cancel [--analysis-json <json> | --json-file <request.json>]  (id: a running "
            "ask)\n"
            "  ai_detect_local [--analysis-json <json> | --json-file <request.json>]\n"
            "    Local setup help: finds colibri, llama.cpp llama-server, Ollama and LM Studio on "
            "127.0.0.1 (default ports and the configured address) with the models they serve, and "
            "recommends models for this PC. The first call starts a detection; repeat until state "
            "is done. refresh true starts a new one.\n"
            "  list_formats [--analysis-json <json> | --json-file <request.json>]\n"
            "    Format profiles (latest revision of each): id, revision, name, parser, source.\n"
            "  get_format [--analysis-json <json> | --json-file <request.json>]  (id, revision?)\n"
            "  validate_format [--analysis-json <json> | --json-file <request.json>]  (format: a "
            "profile; checks it and its sample lines without storing it)\n"
            "  put_format [--analysis-json <json> | --json-file <request.json>]  (format, "
            "expectedRevision? to update; a new revision is stored, a stale one is "
            "revision_conflict)\n"
            "  start_comm [--tab-id <id> | --window-index <n> --tab-index <n>]\n"
            "  play_comm  [--tab-id <id> | --window-index <n> --tab-index <n>]\n"
            "  pause_comm [--tab-id <id> | --window-index <n> --tab-index <n>] [--wait "
            "[--timeout-ms <ms>]]\n"
            "  stop_comm  [--tab-id <id> | --window-index <n> --tab-index <n>]\n"
            "  start_new_comm_file [--tab-id <id> | --window-index <n> --tab-index <n>]\n"
            "  get_comm_status [--tab-id <id> | --window-index <n> --tab-index <n>] "
            "[--pretty|--preatty]\n"
            "  start_logging [--tab-id <id> | --window-index <n> --tab-index <n>]\n"
            "  stop_logging  [--tab-id <id> | --window-index <n> --tab-index <n>]\n"
            "  add_comment --text <value> [--timestamp] [--tab-id <id> | --window-index <n> "
            "--tab-index <n>]\n"
            "  get_response_counter (--id <id> | --name <name> | --all) [--tab-id <id> | "
            "--window-index <n> --tab-index <n>] [--pretty|--preatty]\n"
            "  reset_response_counter (--id <id> | --name <name> | --all) [--tab-id <id> | "
            "--window-index <n> --tab-index <n>]\n"
            "  clear_comm [--tab-id <id> | --window-index <n> --tab-index <n>]\n"
            "  run_script --script-file <path> [--args-json-file <path>] (--source "
            "<focused|all|tab:<id>> | --tab-id <id> | --window-index <n> --tab-index <n>)\n"
            "  run_global_script --script-file <path> [--args-json-file <path>]\n"
            "  run_scenario --scenario-file <path> [--args-json-file <path>]\n"
            "  run_suite --suite-file <path>\n"
            "  stop_script [--tab-id <id> | --window-index <n> --tab-index <n> | --all]\n"
            "  stop_global_script\n"
            "  stop_scenario_run\n"
            "  get_script_status [--tab-id <id> | --window-index <n> --tab-index <n> | --all] "
            "[--pretty|--preatty]\n"
            "  get_global_script_status [--pretty|--preatty]\n"
            "  get_scenario_status [--pretty|--preatty]\n"
            "  get_script_subscriptions [--tab-id <id> | --window-index <n> --tab-index <n> | "
            "--all] [--pretty|--preatty]\n"
            "  get_global_script_subscriptions [--pretty|--preatty]\n"
            "  clear_script_subscriptions [--tab-id <id> | --window-index <n> --tab-index <n> | "
            "--all]\n"
            "  clear_global_script_subscriptions\n"
            "  get_scenario_report [--pretty|--preatty]\n"
            "  get_actions [--pretty|--preatty]\n"
            "  get_responses [--pretty|--preatty]\n"
            "  create_action --json-file <path>\n"
            "  update_action --id <id> --json-file <path>\n"
            "  delete_action --id <id>\n"
            "  create_response --json-file <path>\n"
            "  update_response --id <id> --json-file <path>\n"
            "  delete_response --id <id>\n"
            "  send_action --id <id> [--tab-id <id> | --window-index <n> --tab-index <n>]\n"
            "  set_actions_enabled (--enabled | --disabled) [--tab-id <id> | --window-index <n> "
            "--tab-index <n>]\n"
            "  select_actions_tab [--tab-id <id> | --window-index <n> --tab-index <n>]\n"
            "  set_auto_responses_enabled (--enabled | --disabled) [--tab-id <id> | "
            "--window-index <n> --tab-index <n>]\n"
            "  wait_response (--id <id> | --name <name>) [--tab-id <id> | --window-index <n> "
            "--tab-index <n>] --timeout-ms <ms>\n"
            "  get_filters [--tab-id <id> | --window-index <n> --tab-index <n>] [--filter-id <id> "
            "| --filter-index <n>] [--predefined] [--pretty|--preatty]\n"
            "  focus_tab  (--tab-id <id> | --window-index <n> --tab-index <n>)\n"
            "  set_filter [--tab-id <id> | --window-index <n> --tab-index <n>] (--filter-id <id> | "
            "--filter-index <n> | --filter-string <expr>) [--predefined] [--search] "
            "[--auto-refresh]\n"
            "  close_tab  (--tab-id <id> | --window-index <n> --tab-index <n>)\n"
            "  split_pane [--pane-id <id> | --window-index <n> [--pane-index <n>] | --tab-id <id> "
            "| --window-index <n> --tab-index <n>] [--direction right|down]\n"
            "    Splits the active pane by default; the new pane opens right of or below it.\n"
            "  focus_pane (--pane-id <id> | [--window-index <n>] --pane-index <n>)\n"
            "  close_pane (--pane-id <id> | [--window-index <n>] --pane-index <n>) [--tabs "
            "close|move]\n"
            "    A pane with tabs closes only with --tabs; the last pane is never closed.\n"
            "  merge_panes [--window-index <n>]\n"
            "  move_tab --tab-id <id> (--pane-id <id> | --pane-index <n> | --direction "
            "right|down)\n"
            "    Pane indices count panes in layout order; without --window-index the active "
            "window "
            "(move_tab: the tab's window).\n"
            "  get_terminal_state [--tab-id <id> | --window-index <n> --tab-index <n>]\n"
            "    Read-only terminal inspection of a serial session tab: mode (log|inspect), "
            "endpointId, connectionGeneration, automationPermitted, the typing state (inputState "
            "disarmed|arming|armed|disarming, inputPermitted, lastInputRefusal, "
            "discardedInputBytes) and the attachment (lifecycle, revision, size, coverage, "
            "suppressed replies).\n"
            "  set_terminal_mode --terminal-mode log|inspect --endpoint-id <id> "
            "--connection-generation <n> [--tab-id <id> | --window-index <n> --tab-index <n>]\n"
            "    Needs the session's automation permission (set in the GUI or with "
            "set_terminal_automation_permission); only the GUI control can always go back to "
            "log, also after the connection closed. Typing modes are not available.\n"
            "  get_terminal_screen [--tab-id <id> | --window-index <n> --tab-index <n>] "
            "[--first-cell <n> --attachment-id <id> --connection-generation <n> "
            "--screen-revision <n>] [--cell-count <n>]\n"
            "    Cells of the current screen (default 200, at most 16384 per page); a next page "
            "names the attachment, generation and revision of the first one (stale_revision when "
            "the screen changed).\n"
            "  resize_terminal --columns <n> --rows <n> --endpoint-id <id> "
            "--connection-generation <n> [--tab-id <id> | --window-index <n> --tab-index <n>]\n"
            "  set_terminal_automation_permission (--enabled | --disabled) --endpoint-id <id> "
            "--connection-generation <n> [--tab-id <id> | --window-index <n> --tab-index <n>]\n"
            "    Runtime only, never saved; ends with the connection. Allows display changes "
            "only, never typing or sending.\n"
            "  set_terminal_input (--enabled | --disabled) --endpoint-id <id> "
            "--connection-generation <n> [--tab-id <id> | --window-index <n> --tab-index <n>]\n"
            "    Arms or disarms typing into the device; the state reached can still be arming. "
            "While typing is armed, Actions, response steps and scripts cannot write to the port "
            "(input_armed). Needs the session's input permission, which only the user grants in "
            "the GUI (Allow automation to type).\n"
            "  set_terminal_input_permission (--enabled | --disabled) --endpoint-id <id> "
            "--connection-generation <n> [--tab-id <id> | --window-index <n> --tab-index <n>]\n"
            "    Always refused with permission_denied outside the GUI: automation never grants "
            "itself the right to type.\n"
            "  send_terminal_key (--terminal-key <name> [--key-modifiers <list>] | "
            "--terminal-text <text>) --endpoint-id <id> --connection-generation <n> [--tab-id "
            "<id> | --window-index <n> --tab-index <n>]\n"
            "    One named key (enter, backspace, tab, escape, up, down, left, right, home, end, "
            "delete; modifiers shift, control, alt joined by '+') or a text sent unchanged. "
            "Needs the input permission and the armed state (not_armed). Typed bytes are not "
            "written to the capture file or the activity journal.\n"
            "  paste_terminal_text --terminal-text <text> [--confirm-multiline] --endpoint-id "
            "<id> --connection-generation <n> [--tab-id <id> | --window-index <n> --tab-index "
            "<n>]\n"
            "    One write with CR line ends; several lines need --confirm-multiline "
            "(multiline_confirmation_required) and a paste over the terminal's limit is refused "
            "(paste_limit), never split.\n"
            "    Terminal failures print a payload with a stable reason (permission_denied, "
            "stale_generation, stale_revision, resource_limit, feature_disabled, not_connected, "
            "not_attached, not_a_session, unsupported_mode, invalid_request, not_armed, "
            "input_armed, write_refused, paste_limit, multiline_confirmation_required) and the "
            "state.\n"
            "  search     [--source <selection> | --tab-id <id> | --window-index <n> --tab-index "
            "<n>] --text <expr> [--regex] [--case-sensitive] [--inverse] [--boolean] "
            "[--auto-refresh] [--keep-results] [--wait [--timeout-ms <ms>]]\n"
            "    --source all --wait waits up to --timeout-ms (default 20000, at most 25000) and "
            "fails with reason timeout if a tab is still searching.\n"
            "  set_follow_mode [--tab-id <id> | --window-index <n> --tab-index <n>] (--enabled | "
            "--disabled)\n"
            "  invoke_action --object-name <name> [--window-index <n>]\n"
            "  dump_state [--window-index <n>] [--pretty]\n"
            "  get_ui [--object-name <name-or-path>] [--window-index <n>] [--pretty]\n"
            "  set_ui --object-name <name-or-path> --json-file <properties.json> "
            "[--window-index <n>]\n"
            "  activate_ui --object-name <name-or-path> [--text <key-sequence> | --json-file "
            "<mouse-gesture.json>] "
            "[--window-index <n>]\n\n"
            "For open_com, omitted serial options inherit the current Preferences values." );
    }

    static QString formatParserError( const QCommandLineParser& parser,
                                      const QString& errorMessage )
    {
        auto output = errorMessage.trimmed();
        const auto helpText = parser.helpText().trimmed();
        if ( !helpText.isEmpty() ) {
            output += QStringLiteral( "\n\n" ) + helpText;
        }
        return output;
    }

    void parse( const QStringList& arguments, bool console )
    {
        if ( !console && arguments.size() > 1
             && arguments.at( 1 ).compare( QStringLiteral( "command" ), Qt::CaseInsensitive )
                    == 0 ) {
            const auto commanderResult = parseCommanderArguments( arguments );
            commander_request = commanderResult.request;
            commander_require_running = commanderResult.require_running;
            exit_requested = commanderResult.exit_requested;
            exit_code = commanderResult.exit_code;
            exit_message = commanderResult.output_message;
            if ( !commander_request && !exit_requested ) {
                parse_error = true;
                parse_error_message = commanderResult.output_message;
            }
            return;
        }

        if ( !console && arguments.size() > 1
             && arguments.at( 1 ).compare( QStringLiteral( "scenario" ), Qt::CaseInsensitive )
                    == 0 ) {
            const auto scenarioResult = parseScenarioArguments( arguments );
            scenario_batch_request = scenarioResult.request;
            exit_requested = scenarioResult.exit_requested;
            exit_code = scenarioResult.exit_code;
            exit_message = scenarioResult.output_message;
            if ( !scenario_batch_request && !exit_requested ) {
                parse_error = true;
                parse_error_message = scenarioResult.output_message;
            }
            return;
        }

        if ( !console && arguments.size() > 1
             && arguments.at( 1 ).compare( QStringLiteral( "lab-controller" ), Qt::CaseInsensitive )
                    == 0 ) {
            const auto labResult = parseLabControllerArguments( arguments );
            lab_request = labResult.request;
            exit_requested = labResult.exit_requested;
            exit_code = labResult.exit_code;
            exit_message = labResult.output_message;
            if ( !lab_request && !exit_requested ) {
                parse_error = true;
                parse_error_message = labResult.output_message;
            }
            return;
        }

        if ( !console && arguments.size() > 1
             && arguments.at( 1 ).compare( QStringLiteral( "lab-agent" ), Qt::CaseInsensitive )
                    == 0 ) {
            const auto labResult = parseLabAgentArguments( arguments );
            lab_request = labResult.request;
            exit_requested = labResult.exit_requested;
            exit_code = labResult.exit_code;
            exit_message = labResult.output_message;
            if ( !lab_request && !exit_requested ) {
                parse_error = true;
                parse_error_message = labResult.output_message;
            }
            return;
        }

        if ( !console && arguments.size() > 1
             && arguments.at( 1 ).compare( QStringLiteral( "lab" ), Qt::CaseInsensitive ) == 0 ) {
            const auto labResult = parseLabArguments( arguments );
            lab_request = labResult.request;
            exit_requested = labResult.exit_requested;
            exit_code = labResult.exit_code;
            exit_message = labResult.output_message;
            if ( !lab_request && !exit_requested ) {
                parse_error = true;
                parse_error_message = labResult.output_message;
            }
            return;
        }

        QCommandLineParser parser;
        parser.setApplicationDescription( mainHelpDescription() );
        const auto helpOption = parser.addHelpOption();
        const auto versionOption = parser.addVersionOption();

        const QCommandLineOption multiInstanceOption(
            QStringList() << "m"
                          << "multi",
            "allow multiple instance of cilogg to run simultaneously (use together with -s)" );

        const QCommandLineOption loadSessionOption(
            QStringList() << "s"
                          << "load-session",
            "load the previous session (default when no file is passed)" );

        const QCommandLineOption newSessionOption(
            QStringList() << "n"
                          << "new-session",
            "do not load the previous session (default when a file is passed)" );

        const QCommandLineOption logToFileOption( QStringList() << "l"
                                                                << "log",
                                                  "save the log to a file" );

        const QCommandLineOption followOption( QStringList() << "f"
                                                             << "follow",
                                               "follow initial opened files" );

        const QCommandLineOption patternOption( QStringList() << "e"
                                                              << "pattern",
                                                "pattern to search for", "pattern" );
        const QCommandLineOption afterContextOption( QStringList() << "A"
                                                                   << "after-context",
                                                     "print NUM lines of trailing context", "NUM" );
        const QCommandLineOption beforeContextOption( QStringList() << "B"
                                                                    << "before-context",
                                                      "print NUM lines of leading context", "NUM" );
        const QCommandLineOption contextOption( QStringList() << "C"
                                                              << "context",
                                                "print NUM lines of leading and trailing context",
                                                "NUM" );
        const QCommandLineOption wordRegexpOption( QStringList() << "w"
                                                                 << "word-regexp",
                                                   "match complete words" );
        const QCommandLineOption lineRegexpOption( QStringList() << "x"
                                                                 << "line-regexp",
                                                   "match complete lines" );
        const QCommandLineOption maxCountOption( QStringList() << "m"
                                                               << "max-count",
                                                 "stop after NUM matching lines", "NUM" );

        const QCommandLineOption debugOption(
            QStringList() << "d"
                          << "debug",
            "output more debug (increase number for more verbosity)", "debug_level", "0" );

        parser.addOption( debugOption );

        if ( !console ) {
            const QCommandLineOption windowWidthOption( "window-width", "new window width",
                                                        "1024" );
            const QCommandLineOption windowHeightOption( "window-height", "new window height",
                                                         "768" );
            const QCommandLineOption dumpUiTreeOption(
                "dump-ui-tree", "dump the automation UI tree as JSON and exit" );
            const QCommandLineOption dumpStateJsonOption(
                "dump-state-json",
                "dump the automation state snapshot as JSON to the given path and exit", "path" );
            QCommandLineOption updateTokenOption(
                QString::fromLatin1( cilogg::update_protocol::StartupTokenOption + 2 ), QString(),
                "token" );
            QCommandLineOption updateAckOption(
                QString::fromLatin1( cilogg::update_protocol::StartupAcknowledgementOption + 2 ),
                QString(), "path" );
            updateTokenOption.setFlags( QCommandLineOption::HiddenFromHelp );
            updateAckOption.setFlags( QCommandLineOption::HiddenFromHelp );
            parser.addOption( multiInstanceOption );
            parser.addOption( loadSessionOption );
            parser.addOption( newSessionOption );
            parser.addOption( logToFileOption );
            parser.addOption( followOption );
            parser.addOption( windowWidthOption );
            parser.addOption( windowHeightOption );
            parser.addOption( dumpUiTreeOption );
            parser.addOption( dumpStateJsonOption );
            parser.addOption( updateTokenOption );
            parser.addOption( updateAckOption );
        }
        else {
            parser.addOption( patternOption );
            parser.addOption( afterContextOption );
            parser.addOption( beforeContextOption );
            parser.addOption( contextOption );
            parser.addOption( wordRegexpOption );
            parser.addOption( lineRegexpOption );
            parser.addOption( maxCountOption );
        }

        if ( !parser.parse( arguments ) ) {
            parse_error = true;
            parse_error_message = formatParserError( parser, parser.errorText() );
            return;
        }

        if ( parser.isSet( helpOption ) ) {
            exit_requested = true;
            exit_code = EXIT_SUCCESS;
            exit_message = parser.helpText();
            return;
        }

        if ( parser.isSet( versionOption ) ) {
            exit_requested = true;
            exit_code = EXIT_SUCCESS;
            exit_message = versionText();
            return;
        }

        if ( parser.value( debugOption ).toInt() > 0 ) {
            enable_logging = true;
        }

        log_level += parser.value( debugOption ).toInt();

        if ( !console ) {
            if ( parser.isSet( multiInstanceOption ) ) {
                multi_instance = true;
            }

            if ( parser.isSet( loadSessionOption ) ) {
                load_session = true;
            }

            if ( parser.isSet( newSessionOption ) ) {
                new_session = true;
            }

            if ( parser.isSet( logToFileOption ) ) {
                log_to_file = true;
            }

            if ( parser.isSet( followOption ) ) {
                follow_file = true;
            }

            window_width = parser.value( QStringLiteral( "window-width" ) ).toInt();
            window_height = parser.value( QStringLiteral( "window-height" ) ).toInt();
            dump_ui_tree = parser.isSet( QStringLiteral( "dump-ui-tree" ) );
            dump_state_json_path = parser.value( QStringLiteral( "dump-state-json" ) ).trimmed();
            if ( dump_ui_tree ) {
                multi_instance = true;
            }
        }
        else {
            if ( parser.isSet( patternOption ) ) {
                pattern = parser.value( patternOption );
            }

            const auto parseNonnegative
                = [ & ]( const QCommandLineOption& option, uint64_t* value ) -> bool {
                if ( !parser.isSet( option ) ) {
                    return true;
                }

                bool ok = false;
                const auto parsed = parser.value( option ).toULongLong( &ok );
                if ( !ok ) {
                    parse_error = true;
                    parse_error_message = formatParserError(
                        parser, QStringLiteral( "Invalid nonnegative value for --%1." )
                                    .arg( option.names().constLast() ) );
                    return false;
                }
                *value = parsed;
                return true;
            };

            uint64_t combinedContext = 0;
            if ( !parseNonnegative( contextOption, &combinedContext ) ) {
                return;
            }
            if ( parser.isSet( contextOption ) ) {
                before_context = combinedContext;
                after_context = combinedContext;
            }
            if ( !parseNonnegative( beforeContextOption, &before_context )
                 || !parseNonnegative( afterContextOption, &after_context ) ) {
                return;
            }

            if ( parser.isSet( maxCountOption ) ) {
                uint64_t parsedMax = 0;
                if ( !parseNonnegative( maxCountOption, &parsedMax ) ) {
                    return;
                }
                max_matches = parsedMax;
            }

            if ( parser.isSet( wordRegexpOption ) && parser.isSet( lineRegexpOption ) ) {
                parse_error = true;
                parse_error_message = formatParserError(
                    parser,
                    QStringLiteral( "--word-regexp and --line-regexp are mutually exclusive." ) );
                return;
            }
            if ( parser.isSet( wordRegexpOption ) ) {
                match_mode = MatchMode::WholeWord;
            }
            else if ( parser.isSet( lineRegexpOption ) ) {
                match_mode = MatchMode::WholeLine;
            }
        }

        for ( const auto& file : parser.positionalArguments() ) {
            const auto fileInfo = QFileInfo( file );
            filenames.emplace_back( fileInfo.absoluteFilePath() );
        }
    }

    static std::optional<QSerialPort::DataBits> parseDataBits( const QString& rawValue )
    {
        bool ok = false;
        const auto value = rawValue.toInt( &ok );
        if ( !ok ) {
            return std::nullopt;
        }

        switch ( value ) {
        case 5:
            return QSerialPort::Data5;
        case 6:
            return QSerialPort::Data6;
        case 7:
            return QSerialPort::Data7;
        case 8:
            return QSerialPort::Data8;
        default:
            return std::nullopt;
        }
    }

    static std::optional<QSerialPort::Parity> parseParity( const QString& rawValue )
    {
        const auto value = rawValue.trimmed().toLower();
        if ( value == QStringLiteral( "none" ) ) {
            return QSerialPort::NoParity;
        }
        if ( value == QStringLiteral( "even" ) ) {
            return QSerialPort::EvenParity;
        }
        if ( value == QStringLiteral( "odd" ) ) {
            return QSerialPort::OddParity;
        }
        if ( value == QStringLiteral( "mark" ) ) {
            return QSerialPort::MarkParity;
        }
        if ( value == QStringLiteral( "space" ) ) {
            return QSerialPort::SpaceParity;
        }

        return std::nullopt;
    }

    static std::optional<QSerialPort::StopBits> parseStopBits( const QString& rawValue )
    {
        const auto value = rawValue.trimmed().toLower();
        if ( value == QStringLiteral( "1" ) ) {
            return QSerialPort::OneStop;
        }
        if ( value == QStringLiteral( "1.5" ) ) {
            return QSerialPort::OneAndHalfStop;
        }
        if ( value == QStringLiteral( "2" ) ) {
            return QSerialPort::TwoStop;
        }

        return std::nullopt;
    }

    static std::optional<QSerialPort::FlowControl> parseFlowControl( const QString& rawValue )
    {
        const auto value = rawValue.trimmed().toLower();
        if ( value == QStringLiteral( "none" ) ) {
            return QSerialPort::NoFlowControl;
        }
        if ( value == QStringLiteral( "hardware" ) || value == QStringLiteral( "rts/cts" ) ) {
            return QSerialPort::HardwareControl;
        }
        if ( value == QStringLiteral( "software" ) || value == QStringLiteral( "xon/xoff" ) ) {
            return QSerialPort::SoftwareControl;
        }

        return std::nullopt;
    }

    static bool validateExclusiveBooleanOptions( QCommandLineParser& parser,
                                                 const QCommandLineOption& enabledOption,
                                                 const QCommandLineOption& disabledOption,
                                                 QString* errorMessage )
    {
        if ( parser.isSet( enabledOption ) && parser.isSet( disabledOption ) ) {
            *errorMessage = QStringLiteral( "Options --%1 and --%2 cannot be used together." )
                                .arg( enabledOption.names().back(), disabledOption.names().back() );
            return false;
        }

        return true;
    }

    static std::optional<bool> parseOptionalBoolean( QCommandLineParser& parser,
                                                     const QCommandLineOption& enabledOption,
                                                     const QCommandLineOption& disabledOption )
    {
        if ( parser.isSet( enabledOption ) ) {
            return true;
        }
        if ( parser.isSet( disabledOption ) ) {
            return false;
        }

        return std::nullopt;
    }

    static std::optional<QVariantMap> loadJsonObjectFile( const QString& path,
                                                          QString* errorMessage )
    {
        QFile file( path );
        if ( !file.open( QIODevice::ReadOnly ) ) {
            if ( errorMessage != nullptr ) {
                *errorMessage = QStringLiteral( "Failed to open JSON file %1: %2" )
                                    .arg( path, file.errorString() );
            }
            return std::nullopt;
        }

        QJsonParseError parseError;
        const auto document = QJsonDocument::fromJson( file.readAll(), &parseError );
        if ( parseError.error != QJsonParseError::NoError || !document.isObject() ) {
            if ( errorMessage != nullptr ) {
                *errorMessage = QStringLiteral( "Invalid JSON object in %1." ).arg( path );
            }
            return std::nullopt;
        }

        return document.object().toVariantMap();
    }

    static ScenarioBatchParseResult parseScenarioArguments( const QStringList& arguments )
    {
        ScenarioBatchParseResult result;
        if ( arguments.size() <= 2 ) {
            result.exit_requested = true;
            result.exit_code = EXIT_SUCCESS;
            result.output_message = scenarioHelpDescription();
            return result;
        }

        const auto subcommand = arguments.at( 2 ).trimmed().toLower();
        if ( subcommand == QStringLiteral( "--help" ) || subcommand == QStringLiteral( "-h" ) ) {
            result.exit_requested = true;
            result.exit_code = EXIT_SUCCESS;
            result.output_message = scenarioHelpDescription();
            return result;
        }
        if ( subcommand == QStringLiteral( "--version" ) || subcommand == QStringLiteral( "-v" ) ) {
            result.exit_requested = true;
            result.exit_code = EXIT_SUCCESS;
            result.output_message = versionText();
            return result;
        }

        QStringList scenarioArguments;
        scenarioArguments.reserve( arguments.size() - 1 );
        scenarioArguments.push_back( arguments.value( 0 ) + QStringLiteral( " scenario " )
                                     + arguments.at( 2 ) );
        for ( int i = 3; i < arguments.size(); ++i ) {
            scenarioArguments.push_back( arguments.at( i ) );
        }

        QCommandLineParser parser;
        parser.setApplicationDescription( scenarioHelpDescription() );
        const auto helpOption = parser.addHelpOption();
        const auto versionOption = parser.addVersionOption();

        const QCommandLineOption suiteFileOption( QStringLiteral( "suite-file" ),
                                                  QStringLiteral( "Scenario suite JSON file." ),
                                                  QStringLiteral( "path" ) );
        const QCommandLineOption scenarioFileOption( QStringLiteral( "scenario-file" ),
                                                     QStringLiteral( "Python scenario file." ),
                                                     QStringLiteral( "path" ) );
        const QCommandLineOption argsJsonFileOption( QStringLiteral( "args-json-file" ),
                                                     QStringLiteral( "Optional JSON args file." ),
                                                     QStringLiteral( "path" ) );
        const QCommandLineOption deviceMapFileOption(
            QStringLiteral( "device-map-file" ),
            QStringLiteral( "JSON file mapping logical devices to real COM ports." ),
            QStringLiteral( "path" ) );
        const QCommandLineOption reportDirOption(
            QStringLiteral( "report-dir" ),
            QStringLiteral( "Directory for scenario report artifacts." ),
            QStringLiteral( "path" ) );

        parser.addOption( suiteFileOption );
        parser.addOption( scenarioFileOption );
        parser.addOption( argsJsonFileOption );
        parser.addOption( deviceMapFileOption );
        parser.addOption( reportDirOption );

        if ( !parser.parse( scenarioArguments ) ) {
            result.output_message = formatParserError( parser, parser.errorText() );
            return result;
        }

        if ( parser.isSet( helpOption ) ) {
            result.exit_requested = true;
            result.exit_code = EXIT_SUCCESS;
            result.output_message = parser.helpText();
            return result;
        }

        if ( parser.isSet( versionOption ) ) {
            result.exit_requested = true;
            result.exit_code = EXIT_SUCCESS;
            result.output_message = versionText();
            return result;
        }

        ScenarioBatchRequest request;
        if ( subcommand == QStringLiteral( "run" ) ) {
            request.action = ScenarioBatchAction::Run;
        }
        else if ( subcommand == QStringLiteral( "validate" ) ) {
            request.action = ScenarioBatchAction::Validate;
        }
        else if ( subcommand == QStringLiteral( "list-devices" ) ) {
            request.action = ScenarioBatchAction::ListDevices;
        }
        else {
            result.output_message = QStringLiteral( "Unknown scenario subcommand \"%1\".\n\n%2" )
                                        .arg( arguments.at( 2 ), scenarioHelpDescription() );
            return result;
        }

        request.suiteFilePath = normalizeCommanderFilePath( parser.value( suiteFileOption ) );
        request.scenarioFilePath = normalizeCommanderFilePath( parser.value( scenarioFileOption ) );
        request.argsJsonFilePath = normalizeCommanderFilePath( parser.value( argsJsonFileOption ) );
        request.deviceMapFilePath
            = normalizeCommanderFilePath( parser.value( deviceMapFileOption ) );
        request.reportDirPath = normalizeCommanderFilePath( parser.value( reportDirOption ) );

        const auto hasSuite = !request.suiteFilePath.isEmpty();
        const auto hasScenario = !request.scenarioFilePath.isEmpty();
        const auto hasArgs = !request.argsJsonFilePath.isEmpty();
        const auto hasReportDir = !request.reportDirPath.isEmpty();

        switch ( request.action ) {
        case ScenarioBatchAction::Run:
            if ( hasSuite == hasScenario ) {
                result.output_message = QStringLiteral(
                    "Scenario run requires exactly one of --suite-file or --scenario-file." );
                return result;
            }
            if ( hasSuite && hasArgs ) {
                result.output_message
                    = QStringLiteral( "--args-json-file is only supported with --scenario-file." );
                return result;
            }
            break;
        case ScenarioBatchAction::Validate:
            if ( !hasSuite ) {
                result.output_message
                    = QStringLiteral( "Scenario validate requires --suite-file." );
                return result;
            }
            if ( hasScenario || hasArgs || hasReportDir ) {
                result.output_message = QStringLiteral(
                    "Scenario validate only accepts --suite-file and optional --device-map-file." );
                return result;
            }
            break;
        case ScenarioBatchAction::ListDevices:
            if ( !hasSuite ) {
                result.output_message
                    = QStringLiteral( "Scenario list-devices requires --suite-file." );
                return result;
            }
            if ( hasScenario || hasArgs || !request.deviceMapFilePath.isEmpty() || hasReportDir ) {
                result.output_message
                    = QStringLiteral( "Scenario list-devices only accepts --suite-file." );
                return result;
            }
            break;
        case ScenarioBatchAction::None:
            break;
        }

        result.request = request;
        return result;
    }

    static bool parseListenValue( const QString& value, QString* host, quint16* port,
                                  QString* errorMessage )
    {
        const auto trimmed = value.trimmed();
        const auto separator = trimmed.lastIndexOf( ':' );
        if ( separator <= 0 || separator + 1 >= trimmed.size() ) {
            *errorMessage = QStringLiteral( "Expected --listen in host:port format." );
            return false;
        }

        bool ok = false;
        const auto parsedPort = trimmed.mid( separator + 1 ).toUShort( &ok );
        if ( !ok || parsedPort == 0 ) {
            *errorMessage = QStringLiteral( "Invalid listen port." );
            return false;
        }

        *host = trimmed.left( separator ).trimmed();
        *port = parsedPort;
        if ( host->isEmpty() ) {
            *errorMessage = QStringLiteral( "Listen host must not be empty." );
            return false;
        }

        return true;
    }

    static LabParseResult parseLabControllerArguments( const QStringList& arguments )
    {
        LabParseResult result;
        if ( arguments.size() <= 2 ) {
            result.exit_requested = true;
            result.exit_code = EXIT_SUCCESS;
            result.output_message = labControllerHelpDescription();
            return result;
        }

        const auto subcommand = arguments.at( 2 ).trimmed().toLower();
        if ( subcommand == QStringLiteral( "--help" ) || subcommand == QStringLiteral( "-h" ) ) {
            result.exit_requested = true;
            result.exit_code = EXIT_SUCCESS;
            result.output_message = labControllerHelpDescription();
            return result;
        }
        if ( subcommand == QStringLiteral( "--version" ) || subcommand == QStringLiteral( "-v" ) ) {
            result.exit_requested = true;
            result.exit_code = EXIT_SUCCESS;
            result.output_message = versionText();
            return result;
        }

        QStringList labArguments;
        labArguments.reserve( arguments.size() - 1 );
        labArguments.push_back( arguments.value( 0 ) + QStringLiteral( " lab-controller " )
                                + arguments.at( 2 ) );
        for ( int i = 3; i < arguments.size(); ++i ) {
            labArguments.push_back( arguments.at( i ) );
        }

        QCommandLineParser parser;
        parser.setApplicationDescription( labControllerHelpDescription() );
        const auto helpOption = parser.addHelpOption();
        const auto versionOption = parser.addVersionOption();
        const QCommandLineOption listenOption(
            QStringLiteral( "listen" ),
            QStringLiteral( "HTTP listen address in host:port format." ),
            QStringLiteral( "host:port" ) );
        const QCommandLineOption stateDirOption( QStringLiteral( "state-dir" ),
                                                 QStringLiteral( "Controller state directory." ),
                                                 QStringLiteral( "path" ) );
        const QCommandLineOption tokenFileOption( QStringLiteral( "token-file" ),
                                                  QStringLiteral( "Shared token file." ),
                                                  QStringLiteral( "path" ) );
        parser.addOption( listenOption );
        parser.addOption( stateDirOption );
        parser.addOption( tokenFileOption );

        if ( !parser.parse( labArguments ) ) {
            result.output_message = formatParserError( parser, parser.errorText() );
            return result;
        }
        if ( parser.isSet( helpOption ) ) {
            result.exit_requested = true;
            result.exit_code = EXIT_SUCCESS;
            result.output_message = parser.helpText();
            return result;
        }
        if ( parser.isSet( versionOption ) ) {
            result.exit_requested = true;
            result.exit_code = EXIT_SUCCESS;
            result.output_message = versionText();
            return result;
        }

        if ( subcommand != QStringLiteral( "serve" ) ) {
            result.output_message
                = QStringLiteral( "Unknown lab-controller subcommand \"%1\".\n\n%2" )
                      .arg( arguments.at( 2 ), labControllerHelpDescription() );
            return result;
        }

        LabCliRequest request;
        request.mode = LabCliMode::ControllerServe;
        request.stateDirPath = normalizeCommanderFilePath( parser.value( stateDirOption ) );
        request.tokenFilePath = normalizeCommanderFilePath( parser.value( tokenFileOption ) );
        QString errorMessage;
        if ( request.stateDirPath.isEmpty() || request.tokenFilePath.isEmpty()
             || !parseListenValue( parser.value( listenOption ), &request.listenAddress,
                                   &request.listenPort, &errorMessage ) ) {
            if ( request.stateDirPath.isEmpty() ) {
                errorMessage = QStringLiteral( "--state-dir is required." );
            }
            else if ( request.tokenFilePath.isEmpty() ) {
                errorMessage = QStringLiteral( "--token-file is required." );
            }
            result.output_message = formatParserError( parser, errorMessage );
            return result;
        }

        result.request = request;
        return result;
    }

    static LabParseResult parseLabAgentArguments( const QStringList& arguments )
    {
        LabParseResult result;
        if ( arguments.size() <= 2 ) {
            result.exit_requested = true;
            result.exit_code = EXIT_SUCCESS;
            result.output_message = labAgentHelpDescription();
            return result;
        }

        const auto subcommand = arguments.at( 2 ).trimmed().toLower();
        if ( subcommand == QStringLiteral( "--help" ) || subcommand == QStringLiteral( "-h" ) ) {
            result.exit_requested = true;
            result.exit_code = EXIT_SUCCESS;
            result.output_message = labAgentHelpDescription();
            return result;
        }
        if ( subcommand == QStringLiteral( "--version" ) || subcommand == QStringLiteral( "-v" ) ) {
            result.exit_requested = true;
            result.exit_code = EXIT_SUCCESS;
            result.output_message = versionText();
            return result;
        }

        QStringList labArguments;
        labArguments.reserve( arguments.size() - 1 );
        labArguments.push_back( arguments.value( 0 ) + QStringLiteral( " lab-agent " )
                                + arguments.at( 2 ) );
        for ( int i = 3; i < arguments.size(); ++i ) {
            labArguments.push_back( arguments.at( i ) );
        }

        QCommandLineParser parser;
        parser.setApplicationDescription( labAgentHelpDescription() );
        const auto helpOption = parser.addHelpOption();
        const auto versionOption = parser.addVersionOption();
        const QCommandLineOption controllerUrlOption( QStringLiteral( "controller-url" ),
                                                      QStringLiteral( "Controller base URL." ),
                                                      QStringLiteral( "url" ) );
        const QCommandLineOption agentConfigOption( QStringLiteral( "agent-config" ),
                                                    QStringLiteral( "Agent inventory JSON file." ),
                                                    QStringLiteral( "path" ) );
        const QCommandLineOption tokenFileOption( QStringLiteral( "token-file" ),
                                                  QStringLiteral( "Shared token file." ),
                                                  QStringLiteral( "path" ) );
        parser.addOption( controllerUrlOption );
        parser.addOption( agentConfigOption );
        parser.addOption( tokenFileOption );

        if ( !parser.parse( labArguments ) ) {
            result.output_message = formatParserError( parser, parser.errorText() );
            return result;
        }
        if ( parser.isSet( helpOption ) ) {
            result.exit_requested = true;
            result.exit_code = EXIT_SUCCESS;
            result.output_message = parser.helpText();
            return result;
        }
        if ( parser.isSet( versionOption ) ) {
            result.exit_requested = true;
            result.exit_code = EXIT_SUCCESS;
            result.output_message = versionText();
            return result;
        }

        if ( subcommand != QStringLiteral( "run" ) ) {
            result.output_message = QStringLiteral( "Unknown lab-agent subcommand \"%1\".\n\n%2" )
                                        .arg( arguments.at( 2 ), labAgentHelpDescription() );
            return result;
        }

        LabCliRequest request;
        request.mode = LabCliMode::AgentRun;
        request.controllerUrl = parser.value( controllerUrlOption ).trimmed();
        request.agentConfigPath = normalizeCommanderFilePath( parser.value( agentConfigOption ) );
        request.tokenFilePath = normalizeCommanderFilePath( parser.value( tokenFileOption ) );
        QString errorMessage;
        if ( request.controllerUrl.isEmpty() ) {
            errorMessage = QStringLiteral( "--controller-url is required." );
        }
        else if ( request.agentConfigPath.isEmpty() ) {
            errorMessage = QStringLiteral( "--agent-config is required." );
        }
        else if ( request.tokenFilePath.isEmpty() ) {
            errorMessage = QStringLiteral( "--token-file is required." );
        }
        if ( !errorMessage.isEmpty() ) {
            result.output_message = formatParserError( parser, errorMessage );
            return result;
        }

        result.request = request;
        return result;
    }

    static LabParseResult parseLabArguments( const QStringList& arguments )
    {
        LabParseResult result;
        if ( arguments.size() <= 2 ) {
            result.exit_requested = true;
            result.exit_code = EXIT_SUCCESS;
            result.output_message = labHelpDescription();
            return result;
        }

        const auto subcommand = arguments.at( 2 ).trimmed().toLower();
        if ( subcommand == QStringLiteral( "--help" ) || subcommand == QStringLiteral( "-h" ) ) {
            result.exit_requested = true;
            result.exit_code = EXIT_SUCCESS;
            result.output_message = labHelpDescription();
            return result;
        }
        if ( subcommand == QStringLiteral( "--version" ) || subcommand == QStringLiteral( "-v" ) ) {
            result.exit_requested = true;
            result.exit_code = EXIT_SUCCESS;
            result.output_message = versionText();
            return result;
        }

        QStringList labArguments;
        labArguments.reserve( arguments.size() - 1 );
        labArguments.push_back( arguments.value( 0 ) + QStringLiteral( " lab " )
                                + arguments.at( 2 ) );
        for ( int i = 3; i < arguments.size(); ++i ) {
            labArguments.push_back( arguments.at( i ) );
        }

        QCommandLineParser parser;
        parser.setApplicationDescription( labHelpDescription() );
        const auto helpOption = parser.addHelpOption();
        const auto versionOption = parser.addVersionOption();
        const QCommandLineOption controllerUrlOption( QStringLiteral( "controller-url" ),
                                                      QStringLiteral( "Controller base URL." ),
                                                      QStringLiteral( "url" ) );
        const QCommandLineOption tokenFileOption( QStringLiteral( "token-file" ),
                                                  QStringLiteral( "Shared token file." ),
                                                  QStringLiteral( "path" ) );
        const QCommandLineOption suiteFileOption( QStringLiteral( "suite-file" ),
                                                  QStringLiteral( "Scenario suite JSON file." ),
                                                  QStringLiteral( "path" ) );
        const QCommandLineOption scenarioFileOption( QStringLiteral( "scenario-file" ),
                                                     QStringLiteral( "Python scenario file." ),
                                                     QStringLiteral( "path" ) );
        const QCommandLineOption argsJsonFileOption( QStringLiteral( "args-json-file" ),
                                                     QStringLiteral( "Optional JSON args file." ),
                                                     QStringLiteral( "path" ) );
        const QCommandLineOption reportDirOption( QStringLiteral( "report-dir" ),
                                                  QStringLiteral( "Downloaded report directory." ),
                                                  QStringLiteral( "path" ) );
        const QCommandLineOption outputDirOption( QStringLiteral( "output-dir" ),
                                                  QStringLiteral( "Artifact output directory." ),
                                                  QStringLiteral( "path" ) );
        const QCommandLineOption agentLabelOption( QStringLiteral( "agent-label" ),
                                                   QStringLiteral( "Required agent label." ),
                                                   QStringLiteral( "label" ) );
        const QCommandLineOption jobIdOption( QStringLiteral( "job-id" ),
                                              QStringLiteral( "Lab job identifier." ),
                                              QStringLiteral( "id" ) );
        const QCommandLineOption prettyOption( QStringList() << QStringLiteral( "pretty" )
                                                             << QStringLiteral( "preatty" ),
                                               QStringLiteral( "Pretty print JSON output." ) );
        parser.addOption( controllerUrlOption );
        parser.addOption( tokenFileOption );
        parser.addOption( suiteFileOption );
        parser.addOption( scenarioFileOption );
        parser.addOption( argsJsonFileOption );
        parser.addOption( reportDirOption );
        parser.addOption( outputDirOption );
        parser.addOption( agentLabelOption );
        parser.addOption( jobIdOption );
        parser.addOption( prettyOption );

        if ( !parser.parse( labArguments ) ) {
            result.output_message = formatParserError( parser, parser.errorText() );
            return result;
        }
        if ( parser.isSet( helpOption ) ) {
            result.exit_requested = true;
            result.exit_code = EXIT_SUCCESS;
            result.output_message = parser.helpText();
            return result;
        }
        if ( parser.isSet( versionOption ) ) {
            result.exit_requested = true;
            result.exit_code = EXIT_SUCCESS;
            result.output_message = versionText();
            return result;
        }

        LabCliRequest request;
        request.controllerUrl = parser.value( controllerUrlOption ).trimmed();
        request.tokenFilePath = normalizeCommanderFilePath( parser.value( tokenFileOption ) );
        request.suiteFilePath = normalizeCommanderFilePath( parser.value( suiteFileOption ) );
        request.scenarioFilePath = normalizeCommanderFilePath( parser.value( scenarioFileOption ) );
        request.argsJsonFilePath = normalizeCommanderFilePath( parser.value( argsJsonFileOption ) );
        request.reportDirPath = normalizeCommanderFilePath( parser.value( reportDirOption ) );
        request.outputDirPath = normalizeCommanderFilePath( parser.value( outputDirOption ) );
        request.agentLabel = parser.value( agentLabelOption ).trimmed();
        request.jobId = parser.value( jobIdOption ).trimmed();
        request.prettyOutput = parser.isSet( prettyOption );

        const auto hasSuite = !request.suiteFilePath.isEmpty();
        const auto hasScenario = !request.scenarioFilePath.isEmpty();
        const auto hasArgs = !request.argsJsonFilePath.isEmpty();
        QString errorMessage;

        if ( subcommand == QStringLiteral( "submit" ) ) {
            request.mode = LabCliMode::Submit;
            if ( hasSuite == hasScenario ) {
                errorMessage = QStringLiteral(
                    "lab submit requires exactly one of --suite-file or --scenario-file." );
            }
            else if ( hasSuite && hasArgs ) {
                errorMessage
                    = QStringLiteral( "--args-json-file is only supported with --scenario-file." );
            }
        }
        else if ( subcommand == QStringLiteral( "queue" ) ) {
            request.mode = LabCliMode::Queue;
            if ( hasSuite || hasScenario || hasArgs || !request.jobId.isEmpty()
                 || !request.outputDirPath.isEmpty() || !request.reportDirPath.isEmpty()
                 || !request.agentLabel.isEmpty() ) {
                errorMessage
                    = QStringLiteral( "lab queue only accepts controller and token options." );
            }
        }
        else if ( subcommand == QStringLiteral( "status" ) ) {
            request.mode = LabCliMode::Status;
            if ( request.jobId.isEmpty() ) {
                errorMessage = QStringLiteral( "lab status requires --job-id." );
            }
        }
        else if ( subcommand == QStringLiteral( "cancel" ) ) {
            request.mode = LabCliMode::Cancel;
            if ( request.jobId.isEmpty() ) {
                errorMessage = QStringLiteral( "lab cancel requires --job-id." );
            }
        }
        else if ( subcommand == QStringLiteral( "agents" ) ) {
            request.mode = LabCliMode::Agents;
            if ( hasSuite || hasScenario || hasArgs || !request.jobId.isEmpty()
                 || !request.outputDirPath.isEmpty() || !request.reportDirPath.isEmpty()
                 || !request.agentLabel.isEmpty() ) {
                errorMessage
                    = QStringLiteral( "lab agents only accepts controller and token options." );
            }
        }
        else if ( subcommand == QStringLiteral( "artifacts" ) ) {
            request.mode = LabCliMode::Artifacts;
            if ( request.jobId.isEmpty() ) {
                errorMessage = QStringLiteral( "lab artifacts requires --job-id." );
            }
            else if ( request.outputDirPath.isEmpty() ) {
                errorMessage = QStringLiteral( "lab artifacts requires --output-dir." );
            }
        }
        else {
            result.output_message = QStringLiteral( "Unknown lab subcommand \"%1\".\n\n%2" )
                                        .arg( arguments.at( 2 ), labHelpDescription() );
            return result;
        }

        if ( request.controllerUrl.isEmpty() ) {
            errorMessage = QStringLiteral( "--controller-url is required." );
        }
        else if ( request.tokenFilePath.isEmpty() ) {
            errorMessage = QStringLiteral( "--token-file is required." );
        }

        if ( !errorMessage.isEmpty() ) {
            result.output_message = formatParserError( parser, errorMessage );
            return result;
        }

        result.request = request;
        return result;
    }

    static CommanderParseResult parseCommanderArguments( const QStringList& arguments )
    {
        CommanderParseResult result;
        QStringList commandArguments;
        commandArguments.reserve( arguments.size() - 1 );
        commandArguments.push_back( arguments.value( 0 ) + QStringLiteral( " command" ) );
        for ( int i = 2; i < arguments.size(); ++i ) {
            commandArguments.push_back( arguments.at( i ) );
        }

        QCommandLineParser parser;
        parser.setApplicationDescription( commanderHelpDescription() );
        const auto helpOption = parser.addHelpOption();
        const auto versionOption = parser.addVersionOption();

        const QCommandLineOption actionOption( QStringLiteral( "action" ),
                                               QStringLiteral( "Commander action to execute." ),
                                               QStringLiteral( "action" ) );
        const QCommandLineOption fileOption( QStringLiteral( "file" ),
                                             QStringLiteral( "Target file path." ),
                                             QStringLiteral( "path" ) );
        const QCommandLineOption urlOption(
            QStringLiteral( "url" ), QStringLiteral( "Target URL." ), QStringLiteral( "url" ) );
        const QCommandLineOption portOption( QStringLiteral( "port" ),
                                             QStringLiteral( "Target COM port name." ),
                                             QStringLiteral( "port" ) );
        const QCommandLineOption tabIdOption( QStringLiteral( "tab-id" ),
                                              QStringLiteral( "Target tab id." ),
                                              QStringLiteral( "id" ) );
        const QCommandLineOption filterIdOption( QStringLiteral( "filter-id" ),
                                                 QStringLiteral( "Target filter id." ),
                                                 QStringLiteral( "id" ) );
        const QCommandLineOption filterIndexOption( QStringLiteral( "filter-index" ),
                                                    QStringLiteral( "Target filter index." ),
                                                    QStringLiteral( "index" ) );
        const QCommandLineOption filterStringOption(
            QStringLiteral( "filter-string" ),
            QStringLiteral( "Literal filter/search expression to apply." ),
            QStringLiteral( "expr" ) );
        const QCommandLineOption textOption(
            QStringLiteral( "text" ), QStringLiteral( "Search text expression or comment text." ),
            QStringLiteral( "text" ) );
        const QCommandLineOption objectNameOption(
            QStringLiteral( "object-name" ), QStringLiteral( "Target automation object name." ),
            QStringLiteral( "name" ) );
        const QCommandLineOption scriptFileOption( QStringLiteral( "script-file" ),
                                                   QStringLiteral( "Python script file to run." ),
                                                   QStringLiteral( "path" ) );
        const QCommandLineOption argsJsonFileOption(
            QStringLiteral( "args-json-file" ),
            QStringLiteral( "Optional JSON file passed to the Python script." ),
            QStringLiteral( "path" ) );
        const QCommandLineOption scenarioFileOption(
            QStringLiteral( "scenario-file" ), QStringLiteral( "Python scenario file to run." ),
            QStringLiteral( "path" ) );
        const QCommandLineOption suiteFileOption(
            QStringLiteral( "suite-file" ), QStringLiteral( "Scenario suite JSON file to run." ),
            QStringLiteral( "path" ) );
        const QCommandLineOption timestampOption(
            QStringLiteral( "timestamp" ),
            QStringLiteral( "Prefix add_comment output with a timestamp." ) );
        const QCommandLineOption allOption(
            QStringLiteral( "all" ), QStringLiteral( "Target all matching response counters." ) );
        const QCommandLineOption idOption(
            QStringLiteral( "id" ),
            QStringLiteral( "Action/response id, or a configuration pack's "
                            "<pack-id>/<local-id>." ),
            QStringLiteral( "id" ) );
        const QCommandLineOption nameOption( QStringLiteral( "name" ),
                                             QStringLiteral( "Action/response name." ),
                                             QStringLiteral( "name" ) );
        const QCommandLineOption jsonFileOption( QStringLiteral( "json-file" ),
                                                 QStringLiteral( "Path to a JSON object payload." ),
                                                 QStringLiteral( "path" ) );
        // #259b: approves the programs a created or updated response's process steps start.
        const QCommandLineOption approveProcessesOption(
            QStringLiteral( "approve-processes" ),
            QStringLiteral( "create_response/update_response: allow the programs the response's "
                            "process steps start (else it runs none of its steps until they are "
                            "approved)." ) );
        const QCommandLineOption paramsJsonFileOption(
            QStringLiteral( "params-json-file" ),
            QStringLiteral( "JSON object containing send_action parameter values." ),
            QStringLiteral( "path" ) );
        const QCommandLineOption timeoutMsOption( QStringLiteral( "timeout-ms" ),
                                                  QStringLiteral( "Timeout in milliseconds." ),
                                                  QStringLiteral( "ms" ) );
        const QCommandLineOption waitOption(
            QStringLiteral( "wait" ),
            QStringLiteral( "pause_comm: return after the port is closed (--timeout-ms, default "
                            "5000). search: return once every searched tab finished "
                            "(--timeout-ms, default 30000)." ) );
        const QCommandLineOption sourceOption(
            QStringLiteral( "source" ),
            QStringLiteral( "Source of a tab-bound tool: focused, all, tab:<id> or file:<path> "
                            "(invoke_plugin, open_plugin_view, run_script, preview_message, "
                            "search). An explicit tab selector wins." ),
            QStringLiteral( "selection" ) );
        const QCommandLineOption viewIdOption( QStringLiteral( "view-id" ),
                                               QStringLiteral( "Plugin view identifier." ),
                                               QStringLiteral( "id" ) );
        // get_plugin_tooltip (E17a).
        const QCommandLineOption elementIdOption( QStringLiteral( "element-id" ),
                                                  QStringLiteral( "Plugin view element id." ),
                                                  QStringLiteral( "id" ) );
        const QCommandLineOption rowIdOption( QStringLiteral( "row-id" ),
                                              QStringLiteral( "Plugin table row id." ),
                                              QStringLiteral( "id" ) );
        const QCommandLineOption columnIdOption( QStringLiteral( "column-id" ),
                                                 QStringLiteral( "Plugin table column id." ),
                                                 QStringLiteral( "id" ) );
        const QCommandLineOption nodeIdOption(
            QStringLiteral( "node-id" ),
            QStringLiteral( "Plugin tree node id, or a path of a plugin file tree." ),
            QStringLiteral( "id" ) );
        const QCommandLineOption noCacheOption(
            QStringLiteral( "no-cache" ),
            QStringLiteral( "get_plugin_tooltip: ask the plugin even when a cached answer exists." ) );
        // get_plugin_menus and trigger_plugin_menu (E17b).
        const QCommandLineOption menuLocationOption(
            QStringLiteral( "location" ),
            QStringLiteral( "Plugin menu location: plugins, menubar, tab, pane, log, element, "
                            "toolbar or status." ),
            QStringLiteral( "location" ) );
        const QCommandLineOption menuIdOption( QStringLiteral( "menu-id" ),
                                               QStringLiteral( "Plugin menu id." ),
                                               QStringLiteral( "id" ) );
        const QCommandLineOption itemIdOption( QStringLiteral( "item-id" ),
                                               QStringLiteral( "Plugin menu entry id." ),
                                               QStringLiteral( "id" ) );
        const QCommandLineOption linesOption(
            QStringLiteral( "lines" ),
            QStringLiteral( "Selected file lines for log menu entries, e.g. 10-20,30." ),
            QStringLiteral( "ranges" ) );
        const QCommandLineOption checkedOption(
            QStringLiteral( "checked" ),
            QStringLiteral( "trigger_plugin_menu: the check mark to set (true or false)." ),
            QStringLiteral( "state" ) );
        const QCommandLineOption predefinedOption(
            QStringLiteral( "predefined" ),
            QStringLiteral( "Use predefined filters instead of search-history filters." ) );
        const QCommandLineOption windowIndexOption(
            QStringLiteral( "window-index" ),
            QStringLiteral( "Target window index for tab-focused actions." ),
            QStringLiteral( "index" ) );
        const QCommandLineOption tabIndexOption(
            QStringLiteral( "tab-index" ),
            QStringLiteral( "Target tab index for tab-focused actions." ),
            QStringLiteral( "index" ) );
        const QCommandLineOption paneIdOption(
            QStringLiteral( "pane-id" ), QStringLiteral( "Target pane id for pane commands." ),
            QStringLiteral( "id" ) );
        const QCommandLineOption paneIndexOption(
            QStringLiteral( "pane-index" ),
            QStringLiteral( "Target pane index (layout order) for pane commands." ),
            QStringLiteral( "index" ) );
        const QCommandLineOption directionOption(
            QStringLiteral( "direction" ),
            QStringLiteral( "Side of the new pane for split_pane and move_tab: right or down." ),
            QStringLiteral( "side" ) );
        const QCommandLineOption paneTabsOption(
            QStringLiteral( "tabs" ),
            QStringLiteral( "close_pane: close the pane's tabs or move them to the neighbouring "
                            "pane (close or move)." ),
            QStringLiteral( "close|move" ) );
        const QCommandLineOption followOption( QStringLiteral( "follow" ),
                                               QStringLiteral( "Follow the opened file." ) );
        const QCommandLineOption prettyOption(
            QStringList{ QStringLiteral( "pretty" ), QStringLiteral( "preatty" ) },
            QStringLiteral( "Print formatted JSON output." ) );
        const QCommandLineOption searchOption(
            QStringLiteral( "search" ), QStringLiteral( "Run search after setting the filter." ) );
        const QCommandLineOption autoRefreshOption(
            QStringLiteral( "auto-refresh" ),
            QStringLiteral( "Rearm auto-refresh after applying the filter." ) );
        const QCommandLineOption beforeContextCommanderOption(
            QStringLiteral( "before-context" ), QStringLiteral( "Leading context line count." ),
            QStringLiteral( "count" ) );
        const QCommandLineOption afterContextCommanderOption(
            QStringLiteral( "after-context" ), QStringLiteral( "Trailing context line count." ),
            QStringLiteral( "count" ) );
        const QCommandLineOption maxMatchesCommanderOption(
            QStringLiteral( "max-matches" ), QStringLiteral( "Maximum true match count." ),
            QStringLiteral( "count" ) );
        const QCommandLineOption matchModeCommanderOption(
            QStringLiteral( "match-mode" ),
            QStringLiteral( "Match mode: contains, whole_word, or whole_line." ),
            QStringLiteral( "mode" ), QStringLiteral( "contains" ) );
        const QCommandLineOption regexOption( QStringLiteral( "regex" ),
                                              QStringLiteral( "Use regex search semantics." ) );
        const QCommandLineOption caseSensitiveOption(
            QStringLiteral( "case-sensitive" ),
            QStringLiteral( "Use case-sensitive search semantics." ) );
        const QCommandLineOption inverseOption( QStringLiteral( "inverse" ),
                                                QStringLiteral( "Invert the search match." ) );
        const QCommandLineOption booleanOption( QStringLiteral( "boolean" ),
                                                QStringLiteral( "Use boolean search semantics." ) );
        const QCommandLineOption keepResultsOption(
            QStringLiteral( "keep-results" ),
            QStringLiteral( "Keep the current search results in a separate filtered view." ) );
        // UT02a terminal options (terminal commands only).
        const QCommandLineOption terminalModeOption(
            QStringLiteral( "terminal-mode" ),
            QStringLiteral( "Terminal presentation for set_terminal_mode: log or inspect." ),
            QStringLiteral( "mode" ) );
        const QCommandLineOption endpointIdOption(
            QStringLiteral( "endpoint-id" ),
            QStringLiteral( "Session endpoint id from get_terminal_state." ), QStringLiteral( "id" ) );
        const QCommandLineOption connectionGenerationOption(
            QStringLiteral( "connection-generation" ),
            QStringLiteral( "Connection generation from get_terminal_state." ),
            QStringLiteral( "n" ) );
        const QCommandLineOption attachmentIdOption(
            QStringLiteral( "attachment-id" ),
            QStringLiteral( "Terminal attachment id of the page being continued." ),
            QStringLiteral( "id" ) );
        const QCommandLineOption screenRevisionOption(
            QStringLiteral( "screen-revision" ),
            QStringLiteral( "Screen revision of the page being continued." ), QStringLiteral( "n" ) );
        const QCommandLineOption firstCellOption(
            QStringLiteral( "first-cell" ), QStringLiteral( "First terminal cell of a page." ),
            QStringLiteral( "n" ) );
        const QCommandLineOption cellCountOption(
            QStringLiteral( "cell-count" ),
            QStringLiteral( "Terminal cells per page (1 to 16384, default 200)." ),
            QStringLiteral( "n" ) );
        const QCommandLineOption columnsOption(
            QStringLiteral( "columns" ), QStringLiteral( "Terminal columns (1 to 1000)." ),
            QStringLiteral( "n" ) );
        const QCommandLineOption rowsOption( QStringLiteral( "rows" ),
                                             QStringLiteral( "Terminal rows (1 to 500)." ),
                                             QStringLiteral( "n" ) );
        // UT03a typing options (send_terminal_key and paste_terminal_text only).
        const QCommandLineOption terminalKeyOption(
            QStringLiteral( "terminal-key" ),
            QStringLiteral( "Named key for send_terminal_key: enter, backspace, tab, escape, up, "
                            "down, left, right, home, end or delete." ),
            QStringLiteral( "name" ) );
        const QCommandLineOption keyModifiersOption(
            QStringLiteral( "key-modifiers" ),
            QStringLiteral( "Modifiers of --terminal-key: shift, control, alt joined by '+'." ),
            QStringLiteral( "list" ) );
        const QCommandLineOption terminalTextOption(
            QStringLiteral( "terminal-text" ),
            QStringLiteral( "Text sent unchanged by send_terminal_key or paste_terminal_text." ),
            QStringLiteral( "text" ) );
        const QCommandLineOption confirmMultilineOption(
            QStringLiteral( "confirm-multiline" ),
            QStringLiteral( "Confirm a paste_terminal_text of several lines." ) );
        const QCommandLineOption enabledOption(
            QStringLiteral( "enabled" ), QStringLiteral( "Enable the requested toggle action." ) );
        const QCommandLineOption disabledOption(
            QStringLiteral( "disabled" ),
            QStringLiteral( "Disable the requested toggle action." ) );
        const QCommandLineOption baudOption( QStringLiteral( "baud" ),
                                             QStringLiteral( "COM baud rate." ),
                                             QStringLiteral( "baud" ) );
        const QCommandLineOption dataBitsOption( QStringLiteral( "data-bits" ),
                                                 QStringLiteral( "COM data bits (5, 6, 7, 8)." ),
                                                 QStringLiteral( "bits" ) );
        const QCommandLineOption parityOption(
            QStringLiteral( "parity" ),
            QStringLiteral( "COM parity (none, even, odd, mark, space)." ),
            QStringLiteral( "parity" ) );
        const QCommandLineOption stopBitsOption( QStringLiteral( "stop-bits" ),
                                                 QStringLiteral( "COM stop bits (1, 1.5, 2)." ),
                                                 QStringLiteral( "stop_bits" ) );
        const QCommandLineOption flowControlOption(
            QStringLiteral( "flow-control" ),
            QStringLiteral( "COM flow control (none, hardware, software)." ),
            QStringLiteral( "flow_control" ) );
        const QCommandLineOption timestampsOption(
            QStringLiteral( "timestamps" ), QStringLiteral( "Enable timestamps in COM capture." ) );
        const QCommandLineOption noTimestampsOption(
            QStringLiteral( "no-timestamps" ),
            QStringLiteral( "Disable timestamps in COM capture." ) );
        const QCommandLineOption timestampFormatOption(
            QStringLiteral( "timestamp-format" ),
            QStringLiteral( "Timestamp format for COM capture." ), QStringLiteral( "format" ) );
        const QCommandLineOption logTransmitsOption(
            QStringLiteral( "log-transmits" ), QStringLiteral( "Enable COM transmit logging." ) );
        const QCommandLineOption noLogTransmitsOption(
            QStringLiteral( "no-log-transmits" ),
            QStringLiteral( "Disable COM transmit logging." ) );
        const QCommandLineOption useForActionsOption(
            QStringLiteral( "use-for-actions" ),
            QStringLiteral( "Use the COM capture as the actions port." ) );
        const QCommandLineOption noUseForActionsOption(
            QStringLiteral( "no-use-for-actions" ),
            QStringLiteral( "Do not use the COM capture as the actions port." ) );

        const QCommandLineOption requireRunningOption(
            QStringLiteral( "require-running" ),
            QStringLiteral( "Require an existing GUI, including for open commands." ) );
        parser.addOption( requireRunningOption );
        parser.addOption( actionOption );
        parser.addOption( QCommandLineOption( "plugin-id", "Plugin identifier.", "id" ) );
        parser.addOption( QCommandLineOption( "plugin-operation", "Plugin management operation.", "operation" ) );
        parser.addOption( QCommandLineOption( "plugin-action", "Plugin action identifier.", "action" ) );
        parser.addOption( QCommandLineOption( "plugin-job-id", "Plugin job identifier.", "id" ) );
        // A personal access token never on the command line, where the shell history and the
        // process list would keep it (docs/plugin-repositories.md 3.6).
        parser.addOption( QCommandLineOption(
            "token-file", "repository_sign_in: read the personal access token from this file.",
            "path" ) );
        parser.addOption( QCommandLineOption(
            "token-stdin", "repository_sign_in: read the personal access token from standard input." ) );
        parser.addOption( QCommandLineOption( "analysis-json", "Analysis JSON object: pattern, options, scope, text and limits.", "json" ) );
        parser.addOption( QCommandLineOption( "job-id", "Analysis job identifier.", "id" ) );
        parser.addOption( QCommandLineOption( "cursor", "Opaque analysis result continuation cursor.", "cursor" ) );
        parser.addOption( QCommandLineOption( "page-size", "Analysis records per page (1-1000, default 200).", "count" ) );
        parser.addOption( fileOption );
        parser.addOption( urlOption );
        parser.addOption( portOption );
        parser.addOption( tabIdOption );
        parser.addOption( filterIdOption );
        parser.addOption( filterIndexOption );
        parser.addOption( filterStringOption );
        parser.addOption( textOption );
        parser.addOption( objectNameOption );
        parser.addOption( scriptFileOption );
        parser.addOption( argsJsonFileOption );
        parser.addOption( scenarioFileOption );
        parser.addOption( suiteFileOption );
        parser.addOption( timestampOption );
        parser.addOption( allOption );
        parser.addOption( idOption );
        parser.addOption( nameOption );
        parser.addOption( jsonFileOption );
        parser.addOption( approveProcessesOption );
        parser.addOption( paramsJsonFileOption );
        parser.addOption( timeoutMsOption );
        parser.addOption( waitOption );
        parser.addOption( sourceOption );
        parser.addOption( viewIdOption );
        parser.addOption( elementIdOption );
        parser.addOption( rowIdOption );
        parser.addOption( columnIdOption );
        parser.addOption( nodeIdOption );
        parser.addOption( noCacheOption );
        parser.addOption( menuLocationOption );
        parser.addOption( menuIdOption );
        parser.addOption( itemIdOption );
        parser.addOption( linesOption );
        parser.addOption( checkedOption );
        parser.addOption( predefinedOption );
        parser.addOption( windowIndexOption );
        parser.addOption( tabIndexOption );
        parser.addOption( paneIdOption );
        parser.addOption( paneIndexOption );
        parser.addOption( directionOption );
        parser.addOption( paneTabsOption );
        parser.addOption( followOption );
        parser.addOption( prettyOption );
        parser.addOption( searchOption );
        parser.addOption( autoRefreshOption );
        parser.addOption( beforeContextCommanderOption );
        parser.addOption( afterContextCommanderOption );
        parser.addOption( maxMatchesCommanderOption );
        parser.addOption( matchModeCommanderOption );
        parser.addOption( regexOption );
        parser.addOption( caseSensitiveOption );
        parser.addOption( inverseOption );
        parser.addOption( booleanOption );
        parser.addOption( keepResultsOption );
        parser.addOption( enabledOption );
        parser.addOption( disabledOption );
        for ( const auto* option :
              { &terminalModeOption, &endpointIdOption, &connectionGenerationOption,
                &attachmentIdOption, &screenRevisionOption, &firstCellOption, &cellCountOption,
                &columnsOption, &rowsOption, &terminalKeyOption, &keyModifiersOption,
                &terminalTextOption, &confirmMultilineOption } ) {
            parser.addOption( *option );
        }
        parser.addOption( baudOption );
        parser.addOption( dataBitsOption );
        parser.addOption( parityOption );
        parser.addOption( stopBitsOption );
        parser.addOption( flowControlOption );
        parser.addOption( timestampsOption );
        parser.addOption( noTimestampsOption );
        parser.addOption( timestampFormatOption );
        parser.addOption( logTransmitsOption );
        parser.addOption( noLogTransmitsOption );
        parser.addOption( useForActionsOption );
        parser.addOption( noUseForActionsOption );

        if ( !parser.parse( commandArguments ) ) {
            result.output_message = formatParserError( parser, parser.errorText() );
            return result;
        }

        if ( parser.isSet( helpOption ) ) {
            result.exit_requested = true;
            result.exit_code = EXIT_SUCCESS;
            result.output_message = parser.helpText();
            return result;
        }
        if ( parser.isSet( versionOption ) ) {
            result.exit_requested = true;
            result.exit_code = EXIT_SUCCESS;
            result.output_message = versionText();
            return result;
        }

        if ( !validateExclusiveBooleanOptions( parser, timestampsOption, noTimestampsOption,
                                               &result.output_message )
             || !validateExclusiveBooleanOptions( parser, logTransmitsOption, noLogTransmitsOption,
                                                  &result.output_message )
             || !validateExclusiveBooleanOptions( parser, useForActionsOption,
                                                  noUseForActionsOption, &result.output_message )
             || !validateExclusiveBooleanOptions( parser, enabledOption, disabledOption,
                                                  &result.output_message ) ) {
            result.output_message = formatParserError( parser, result.output_message );
            return result;
        }

        const auto action = commanderActionFromString( parser.value( actionOption ) );
        if ( !action ) {
            result.output_message = formatParserError(
                parser, QStringLiteral( "Missing or invalid --action value." ) );
            return result;
        }

        CommanderRequest request;
        result.require_running = parser.isSet( requireRunningOption );
        request.action = *action;
        request.origin = commanderCliOrigin();
        request.followFile = parser.isSet( followOption );
        request.prettyOutput = parser.isSet( prettyOption );
        request.runSearch = parser.isSet( searchOption );
        request.rearmAutoRefresh = parser.isSet( autoRefreshOption );
        request.predefinedFilters = parser.isSet( predefinedOption );
        request.entityName = parser.value( nameOption ).trimmed();
        request.commentText = parser.value( textOption );
        request.scriptFilePath = normalizeCommanderFilePath( parser.value( scriptFileOption ) );
        request.argsJsonFilePath = normalizeCommanderFilePath( parser.value( argsJsonFileOption ) );
        request.scenarioFilePath = normalizeCommanderFilePath( parser.value( scenarioFileOption ) );
        request.suiteFilePath = normalizeCommanderFilePath( parser.value( suiteFileOption ) );
        request.allEntities = parser.isSet( allOption );
        request.timestampComment = parser.isSet( timestampOption );
        request.waitForCompletion = parser.isSet( waitOption );
        if ( request.rearmAutoRefresh ) {
            request.runSearch = true;
        }
        if ( request.waitForCompletion && request.action != CommanderAction::PauseComm
             && request.action != CommanderAction::Search ) {
            result.output_message = formatParserError(
                parser, QStringLiteral( "--wait is only supported by pause_comm and search." ) );
            return result;
        }
        const bool hasSource = parser.isSet( sourceOption );
        if ( hasSource ) {
            if ( !commanderActionAcceptsSource( request.action ) ) {
                result.output_message = formatParserError(
                    parser, QStringLiteral( "--source is not supported by %1." )
                                .arg( commanderActionToString( request.action ) ) );
                return result;
            }
            QString sourceError;
            auto source = AnalysisSource::parse( parser.value( sourceOption ), &sourceError );
            if ( !source ) {
                result.output_message = formatParserError( parser, sourceError );
                return result;
            }
            if ( source->kind == AnalysisSource::Kind::File ) {
                // Relative paths are relative to the caller, not to the running GUI.
                source->filePath = normalizeCommanderFilePath( source->filePath );
            }
            request.source = source->toString();
        }
        const bool menuOperation = request.action == CommanderAction::GetPluginMenus
                                   || request.action == CommanderAction::TriggerPluginMenu;
        if ( parser.isSet( viewIdOption ) && request.action != CommanderAction::OpenPluginView
             && request.action != CommanderAction::GetPluginTooltip && !menuOperation ) {
            result.output_message = formatParserError(
                parser, QStringLiteral( "--view-id is only supported by open_plugin_view, "
                                        "get_plugin_tooltip and the plugin menu operations." ) );
            return result;
        }
        for ( const auto* option :
              { &elementIdOption, &rowIdOption, &columnIdOption, &nodeIdOption, &noCacheOption } ) {
            // E17d: element menus take --element-id and --row-id too; E17e: --node-id.
            const bool menuOption = menuOperation
                                    && ( option == &elementIdOption || option == &rowIdOption
                                         || option == &nodeIdOption );
            if ( parser.isSet( *option ) && request.action != CommanderAction::GetPluginTooltip
                 && !menuOption ) {
                result.output_message = formatParserError(
                    parser, QStringLiteral( "--%1 is only supported by get_plugin_tooltip." )
                                .arg( option->names().constFirst() ) );
                return result;
            }
        }
        for ( const auto* option :
              { &menuLocationOption, &menuIdOption, &itemIdOption, &linesOption, &checkedOption } ) {
            if ( parser.isSet( *option ) && !menuOperation ) {
                result.output_message = formatParserError(
                    parser, QStringLiteral( "--%1 is only supported by get_plugin_menus and "
                                            "trigger_plugin_menu." )
                                .arg( option->names().constFirst() ) );
                return result;
            }
        }

        const auto parseFilterCount
            = [ & ]( const QCommandLineOption& option, uint64_t* value ) -> bool {
            if ( !parser.isSet( option ) ) {
                return true;
            }
            bool ok = false;
            const auto parsed = parser.value( option ).toULongLong( &ok );
            if ( !ok ) {
                result.output_message = formatParserError(
                    parser, QStringLiteral( "Invalid nonnegative value for --%1." )
                                .arg( option.names().constLast() ) );
                return false;
            }
            *value = parsed;
            return true;
        };
        if ( !parseFilterCount( beforeContextCommanderOption, &request.beforeContext )
             || !parseFilterCount( afterContextCommanderOption, &request.afterContext ) ) {
            return result;
        }
        if ( parser.isSet( maxMatchesCommanderOption ) ) {
            uint64_t maxMatches = 0;
            if ( !parseFilterCount( maxMatchesCommanderOption, &maxMatches ) ) {
                return result;
            }
            request.maxMatches = maxMatches;
        }
        request.matchMode = parser.value( matchModeCommanderOption ).trimmed().toLower();
        if ( request.matchMode != QStringLiteral( "contains" )
             && request.matchMode != QStringLiteral( "whole_word" )
             && request.matchMode != QStringLiteral( "whole_line" ) ) {
            result.output_message
                = formatParserError( parser, QStringLiteral( "Invalid --match-mode value." ) );
            return result;
        }

        if ( parser.isSet( idOption ) ) {
            bool ok = false;
            const auto value = parser.value( idOption ).trimmed();
            const auto parsedId = value.toInt( &ok );
            // A configuration pack's item (E16c3): the running instance resolves it.
            const auto slash = value.lastIndexOf( QLatin1Char( '/' ) );
            bool localOk = false;
            const auto local = value.mid( slash + 1 ).toInt( &localOk );
            if ( slash > 0 && localOk && local >= 0
                 && QString::number( local ) == value.mid( slash + 1 ) ) {
                request.entityKey = value;
            }
            else if ( !ok || parsedId < 0 ) {
                result.output_message
                    = formatParserError( parser, QStringLiteral( "Invalid --id value." ) );
                return result;
            }
            else {
                request.entityId = parsedId;
            }
        }

        if ( parser.isSet( timeoutMsOption ) ) {
            bool ok = false;
            const auto parsedTimeout = parser.value( timeoutMsOption ).toInt( &ok );
            if ( !ok || parsedTimeout <= 0 ) {
                result.output_message
                    = formatParserError( parser, QStringLiteral( "Invalid --timeout-ms value." ) );
                return result;
            }
            request.timeoutMs = parsedTimeout;
        }

        const auto tabId = parser.value( tabIdOption ).trimmed();
        const bool hasTabId = !tabId.isEmpty();
        const bool hasWindowIndex = parser.isSet( windowIndexOption );
        const bool hasTabIndex = parser.isSet( tabIndexOption );
        const auto validateTabSelector
            = [ & ]( const QString& actionName, bool selectorRequired,
                     bool allowWindowOnly = false ) -> bool {
            if ( hasTabId && ( hasWindowIndex || hasTabIndex ) ) {
                result.output_message = formatParserError(
                    parser, QStringLiteral(
                                "Use either --tab-id or --window-index with --tab-index for %1." )
                                .arg( actionName ) );
                return false;
            }
            if ( ( hasTabIndex && !hasWindowIndex )
                 || ( hasWindowIndex && !hasTabIndex && !allowWindowOnly ) ) {
                result.output_message = formatParserError(
                    parser,
                    QStringLiteral( "--window-index and --tab-index must be used together for %1." )
                        .arg( actionName ) );
                return false;
            }
            if ( selectorRequired && !hasTabId && !hasWindowIndex ) {
                result.output_message = formatParserError(
                    parser,
                    QStringLiteral( "%1 requires --tab-id or --window-index with --tab-index." )
                        .arg( actionName ) );
                return false;
            }

            if ( hasTabId ) {
                request.tabId = tabId;
                return true;
            }

            if ( hasWindowIndex ) {
                bool windowOk = false;
                const auto parsedWindowIndex = parser.value( windowIndexOption ).toInt( &windowOk );
                bool tabOk = false;
                const auto parsedTabIndex = parser.value( tabIndexOption ).toInt( &tabOk );
                if ( !windowOk || parsedWindowIndex < 0 ) {
                    result.output_message = formatParserError(
                        parser, QStringLiteral( "Invalid --window-index value." ) );
                    return false;
                }
                if ( hasTabIndex && ( !tabOk || parsedTabIndex < 0 ) ) {
                    result.output_message = formatParserError(
                        parser, QStringLiteral( "Invalid --tab-index value." ) );
                    return false;
                }

                request.windowIndex = parsedWindowIndex;
                if ( hasTabIndex ) request.tabIndex = parsedTabIndex;
            }

            return true;
        };

        // Pane selectors and options (U16b) belong to the pane commands only.
        const auto paneId = parser.value( paneIdOption ).trimmed();
        const bool hasPaneId = parser.isSet( paneIdOption );
        const bool hasPaneIndex = parser.isSet( paneIndexOption );
        const bool hasDirection = parser.isSet( directionOption );
        const bool hasPaneTabs = parser.isSet( paneTabsOption );
        const auto actionName = commanderActionToString( *action );
        const auto paneFailure = [ & ]( const QString& message ) {
            result.output_message = formatParserError( parser, message.arg( actionName ) );
            return false;
        };
        // Reads exactly one of --analysis-json or --json-file as a JSON object of at most 16 MiB.
        const auto readAnalysisJson = [ & ]() -> std::optional<QVariantMap> {
            if ( parser.isSet( "analysis-json" ) == parser.isSet( jsonFileOption ) ) {
                result.output_message = formatParserError( parser, "Provide exactly one of --analysis-json or --json-file." );
                return std::nullopt;
            }
            QByteArray bytes;
            constexpr qint64 AnalysisJsonBytes = 16 * 1024 * 1024;
            if ( parser.isSet( jsonFileOption ) ) {
                QFile file( parser.value( jsonFileOption ) );
                if ( !file.open( QIODevice::ReadOnly ) || file.size() > AnalysisJsonBytes ) {
                    result.output_message = formatParserError( parser, "Cannot read analysis JSON (maximum 16 MiB)." );
                    return std::nullopt;
                }
                bytes = file.read( AnalysisJsonBytes + 1 );
            }
            else {
                bytes = parser.value( "analysis-json" ).toUtf8();
            }
            if ( bytes.size() > AnalysisJsonBytes ) {
                result.output_message = formatParserError( parser, "Analysis JSON exceeds 16 MiB." );
                return std::nullopt;
            }
            QJsonParseError error;
            const auto document = QJsonDocument::fromJson( bytes, &error );
            if ( error.error != QJsonParseError::NoError || !document.isObject() ) {
                result.output_message = formatParserError( parser, "Analysis JSON must be an object." );
                return std::nullopt;
            }
            return document.object().toVariantMap();
        };
        if ( !isCommanderPaneAction( *action )
             && ( hasPaneId || hasPaneIndex || hasDirection || hasPaneTabs ) ) {
            paneFailure( QStringLiteral(
                "--pane-id, --pane-index, --direction and --tabs are only valid for pane "
                "commands, not for %1." ) );
            return result;
        }
        if ( hasPaneId && paneId.isEmpty() ) {
            paneFailure( QStringLiteral( "Invalid --pane-id value for %1." ) );
            return result;
        }
        if ( hasPaneIndex ) {
            bool ok = false;
            const auto parsed = parser.value( paneIndexOption ).toInt( &ok );
            if ( !ok || parsed < 0 ) {
                paneFailure( QStringLiteral( "Invalid --pane-index value for %1." ) );
                return result;
            }
            request.paneIndex = parsed;
        }
        if ( hasDirection ) {
            request.paneDirection = parser.value( directionOption ).trimmed().toLower();
            if ( request.paneDirection != QStringLiteral( "right" )
                 && request.paneDirection != QStringLiteral( "down" ) ) {
                paneFailure( QStringLiteral( "--direction must be right or down for %1." ) );
                return result;
            }
        }
        if ( hasPaneTabs ) {
            request.paneTabs = parser.value( paneTabsOption ).trimmed().toLower();
            if ( request.paneTabs != QStringLiteral( "close" )
                 && request.paneTabs != QStringLiteral( "move" ) ) {
                paneFailure( QStringLiteral( "--tabs must be close or move for %1." ) );
                return result;
            }
        }
        request.paneId = paneId;
        // A pane: --pane-id (any window), or --pane-index in --window-index or the active window.
        const auto validatePaneSelector = [ & ]( bool required ) -> bool {
            if ( hasPaneId && hasPaneIndex ) {
                return paneFailure( QStringLiteral( "Use either --pane-id or --pane-index for %1." ) );
            }
            if ( hasPaneId && hasWindowIndex ) {
                return paneFailure(
                    QStringLiteral( "Use either --pane-id or --window-index for %1." ) );
            }
            if ( required && !hasPaneId && !hasPaneIndex ) {
                return paneFailure( QStringLiteral( "%1 requires --pane-id or --pane-index." ) );
            }
            if ( hasWindowIndex ) {
                bool ok = false;
                const auto parsed = parser.value( windowIndexOption ).toInt( &ok );
                if ( !ok || parsed < 0 ) {
                    return paneFailure( QStringLiteral( "Invalid --window-index value for %1." ) );
                }
                request.windowIndex = parsed;
            }
            return true;
        };
        const auto rejectPaneOptions = [ & ]( bool direction, bool tabs ) -> bool {
            if ( direction && hasDirection ) {
                return paneFailure( QStringLiteral( "%1 does not accept --direction." ) );
            }
            if ( tabs && hasPaneTabs ) {
                return paneFailure( QStringLiteral( "%1 does not accept --tabs." ) );
            }
            return true;
        };
        const auto rejectTabSelector = [ & ]() -> bool {
            if ( hasTabId || hasTabIndex ) {
                return paneFailure( QStringLiteral( "%1 does not accept a tab selector." ) );
            }
            return true;
        };

        {
            const QList<const QCommandLineOption*> terminalOptions{
                &terminalModeOption, &endpointIdOption,  &connectionGenerationOption,
                &attachmentIdOption, &screenRevisionOption, &firstCellOption,
                &cellCountOption,    &columnsOption,     &rowsOption,
                &terminalKeyOption,  &keyModifiersOption, &terminalTextOption,
                &confirmMultilineOption };
            const bool anyTerminalOption
                = std::any_of( terminalOptions.cbegin(), terminalOptions.cend(),
                               [ &parser ]( const QCommandLineOption* option ) {
                                   return parser.isSet( *option );
                               } );
            if ( anyTerminalOption && !isCommanderTerminalAction( *action ) ) {
                result.output_message = formatParserError(
                    parser, QStringLiteral( "Terminal options are only valid for the terminal "
                                            "commands, not for %1." )
                                .arg( actionName ) );
                return result;
            }
            if ( isCommanderTerminalAction( *action ) ) {
                QVariantMap fields;
                const auto put = [ & ]( const QCommandLineOption& option, const char* key,
                                        bool numeric ) {
                    if ( !parser.isSet( option ) )
                        return;
                    const auto value = parser.value( option ).trimmed();
                    bool ok = false;
                    const auto number = value.toLongLong( &ok );
                    fields.insert( QLatin1String( key ),
                                   numeric && ok ? QVariant( number ) : QVariant( value ) );
                };
                put( terminalModeOption, "mode", false );
                put( endpointIdOption, "endpoint_id", false );
                put( connectionGenerationOption, "connection_generation", false );
                put( attachmentIdOption, "attachment_id", false );
                put( screenRevisionOption, "revision", false );
                put( firstCellOption, "first_cell", true );
                put( cellCountOption, "cell_count", true );
                put( columnsOption, "columns", true );
                put( rowsOption, "rows", true );
                put( terminalKeyOption, "key", false );
                put( keyModifiersOption, "modifiers", false );
                // Typed text is sent exactly as given: never trimmed.
                if ( parser.isSet( terminalTextOption ) )
                    fields.insert( QStringLiteral( "text" ), parser.value( terminalTextOption ) );
                if ( parser.isSet( confirmMultilineOption ) )
                    fields.insert( QStringLiteral( "confirm_multiline" ), true );
                const bool anyInputOption = parser.isSet( terminalKeyOption )
                                            || parser.isSet( keyModifiersOption )
                                            || parser.isSet( terminalTextOption )
                                            || parser.isSet( confirmMultilineOption );
                if ( anyInputOption && *action != CommanderAction::SendTerminalKey
                     && *action != CommanderAction::PasteTerminalText ) {
                    result.output_message = formatParserError(
                        parser, QStringLiteral( "Typing options are only valid for "
                                                "send_terminal_key and paste_terminal_text, not "
                                                "for %1." )
                                    .arg( actionName ) );
                    return result;
                }
                QString terminalError;
                const auto parsed = commanderTerminalFieldsFromVariantMap( fields, &terminalError );
                if ( !parsed ) {
                    result.output_message = formatParserError( parser, terminalError );
                    return result;
                }
                request.terminal = *parsed;
                if ( !validateTabSelector( actionName, false ) ) {
                    return result;
                }
                const bool toggle = parser.isSet( enabledOption ) || parser.isSet( disabledOption );
                if ( *action == CommanderAction::SetTerminalAutomationPermission
                     || *action == CommanderAction::SetTerminalInput
                     || *action == CommanderAction::SetTerminalInputPermission ) {
                    request.enabled = parseOptionalBoolean( parser, enabledOption, disabledOption );
                    if ( !request.enabled.has_value() ) {
                        result.output_message = formatParserError(
                            parser, QStringLiteral( "%1 requires --enabled or --disabled." )
                                        .arg( actionName ) );
                        return result;
                    }
                }
                else if ( toggle ) {
                    result.output_message = formatParserError(
                        parser, QStringLiteral( "%1 does not accept --enabled or --disabled." )
                                    .arg( actionName ) );
                    return result;
                }
            }
        }

        switch ( *action ) {
        case CommanderAction::SplitPane:
            if ( !rejectPaneOptions( false, true ) ) {
                return result;
            }
            if ( hasPaneId || hasPaneIndex ) {
                if ( !rejectTabSelector() || !validatePaneSelector( false ) ) {
                    return result;
                }
            }
            else if ( !validateTabSelector( actionName, false, true ) ) {
                return result;
            }
            break;
        case CommanderAction::FocusPane:
        case CommanderAction::ClosePane:
            if ( !rejectPaneOptions( true, *action == CommanderAction::FocusPane )
                 || !rejectTabSelector() || !validatePaneSelector( true ) ) {
                return result;
            }
            break;
        case CommanderAction::MergePanes:
            if ( !rejectPaneOptions( true, true ) || !rejectTabSelector() ) {
                return result;
            }
            if ( hasPaneId || hasPaneIndex ) {
                paneFailure( QStringLiteral( "%1 accepts only --window-index." ) );
                return result;
            }
            if ( !validatePaneSelector( false ) ) {
                return result;
            }
            break;
        case CommanderAction::MoveTab:
            if ( !rejectPaneOptions( false, true ) ) {
                return result;
            }
            if ( !hasTabId || hasWindowIndex || hasTabIndex ) {
                paneFailure( QStringLiteral( "%1 requires --tab-id and no window or tab index." ) );
                return result;
            }
            if ( ( hasPaneId ? 1 : 0 ) + ( hasPaneIndex ? 1 : 0 ) + ( hasDirection ? 1 : 0 ) != 1 ) {
                paneFailure( QStringLiteral(
                    "%1 requires exactly one of --pane-id, --pane-index or --direction." ) );
                return result;
            }
            request.tabId = tabId;
            break;
        case CommanderAction::PreviewMessage:
        case CommanderAction::SetPreviewDecoder:
        case CommanderAction::RegexEvaluate:
        case CommanderAction::ValueCounts:
        case CommanderAction::GetValueCount:
        case CommanderAction::ExportValueCounts:
        case CommanderAction::ApplyValueCount:
        case CommanderAction::OpenValueCount:
        case CommanderAction::SetValueCounts:
        case CommanderAction::SetRegexLab:
        case CommanderAction::AiAsk:
        case CommanderAction::AiHistory:
        case CommanderAction::AiCancel:
        case CommanderAction::AiDetectLocal:
        case CommanderAction::AiSearch:
        case CommanderAction::ListFormats:
        case CommanderAction::GetFormat:
        case CommanderAction::ValidateFormat:
        case CommanderAction::PutFormat:
        case CommanderAction::AiIndex:
        case CommanderAction::AiSimilar: {
            // ai_history and list_formats take no JSON for the whole list, ai_detect_local none for
            // a first run, ai_index none for the status (of the selected tab).
            const bool noJson = !parser.isSet( "analysis-json" ) && !parser.isSet( jsonFileOption );
            if ( noJson
                 && ( *action == CommanderAction::AiHistory || *action == CommanderAction::AiDetectLocal
                      || *action == CommanderAction::ListFormats ) ) {
                break;
            }
            if ( noJson && *action == CommanderAction::AiIndex ) {
                if ( !validateTabSelector( commanderActionToString( *action ), false, true ) )
                    return result;
                break;
            }
            auto json = readAnalysisJson();
            if ( !json ) return result;
            if ( *action == CommanderAction::SetRegexLab || *action == CommanderAction::SetValueCounts )
                request.definitionPayload = std::move( *json );
            else
                request.analysisArguments = std::move( *json );
            if ( !validateTabSelector( commanderActionToString( *action ), false, true ) ) return result;
            break;
        }
        case CommanderAction::GetAnalysisJob:
        case CommanderAction::GetAnalysisResults:
        case CommanderAction::CancelAnalysisJob:
        case CommanderAction::ReleaseAnalysisJob:
        case CommanderAction::DescribeDataset: {
            // F01h2: a typed request (dataset selection, typed cursor object) is a JSON object, so
            // these operations also take the whole request as --analysis-json / --json-file. The
            // JSON is the request; it is never merged with the flags.
            const bool jobFlags
                = parser.isSet( "job-id" ) || parser.isSet( "cursor" ) || parser.isSet( "page-size" );
            if ( parser.isSet( "analysis-json" ) || parser.isSet( jsonFileOption ) ) {
                if ( jobFlags ) {
                    result.output_message = formatParserError(
                        parser, "Use either --analysis-json/--json-file or --job-id, --cursor and "
                                "--page-size, not both." );
                    return result;
                }
                auto json = readAnalysisJson();
                if ( !json ) return result;
                request.analysisArguments = std::move( *json );
                if ( !validateTabSelector( commanderActionToString( *action ), false, true ) ) return result;
                break;
            }
            if ( *action == CommanderAction::DescribeDataset ) {
                result.output_message = formatParserError(
                    parser, "describe_dataset requires --analysis-json or --json-file with jobId and "
                            "dataset." );
                return result;
            }
            const auto id = parser.value( "job-id" );
            if ( id.isEmpty() || id.size() > 128 ) {
                result.output_message = formatParserError( parser, "An analysis --job-id is required (maximum 128 characters)." );
                return result;
            }
            request.analysisArguments[ "jobId" ] = id;
            if ( *action == CommanderAction::GetAnalysisResults ) {
                if ( parser.isSet( "cursor" ) ) request.analysisArguments[ "cursor" ] = parser.value( "cursor" );
                if ( parser.isSet( "page-size" ) ) {
                    bool valid = false;
                    const auto count = parser.value( "page-size" ).toInt( &valid );
                    if ( !valid ) {
                        result.output_message = formatParserError( parser, "Invalid analysis --page-size." );
                        return result;
                    }
                    request.analysisArguments[ "pageSize" ] = count;
                }
            }
            if ( !validateTabSelector( commanderActionToString( *action ), false, true ) ) return result;
            break;
        }
        case CommanderAction::GetPreviewDecoder:
        case CommanderAction::ShowPreviewDecoderSettings:
            if ( parser.isSet( "analysis-json" ) || parser.isSet( jsonFileOption ) ) {
                result.output_message = formatParserError( parser, "This decoder command does not accept JSON arguments." );
                return result;
            }
            if ( !validateTabSelector( commanderActionToString( *action ), false, true ) ) return result;
            break;
        case CommanderAction::ShowRegexLab:
        case CommanderAction::ShowValueCounts:
        case CommanderAction::GetValueCounts:
        case CommanderAction::GetRegexLab:
        case CommanderAction::ApplyRegexLabPattern:
            if ( !validateTabSelector( commanderActionToString( *action ), false, true ) ) return result;
            break;
        case CommanderAction::GetPlugins:
        case CommanderAction::PluginManage:
        case CommanderAction::InvokePlugin:
        case CommanderAction::GetPluginJob:
        case CommanderAction::CancelPluginJob: {
            request.pluginId = parser.value( "plugin-id" );
            request.pluginOperation = parser.value( "plugin-operation" );
            request.pluginAction = parser.value( "plugin-action" );
            request.pluginJobId = parser.value( "plugin-job-id" );
            if ( parser.isSet( jsonFileOption ) ) {
                QFile pluginJson( parser.value( jsonFileOption ) );
                if ( !pluginJson.open( QIODevice::ReadOnly ) || pluginJson.size() > 1024 * 1024 ) {
                    result.output_message = formatParserError( parser, "Cannot read plugin JSON (maximum 1 MiB)." );
                    return result;
                }
                QJsonParseError pluginJsonError;
                const auto pluginDocument = QJsonDocument::fromJson( pluginJson.readAll(), &pluginJsonError );
                if ( pluginJsonError.error != QJsonParseError::NoError || !pluginDocument.isObject() ) {
                    result.output_message = formatParserError( parser, "Plugin JSON must be an object." );
                    return result;
                }
                request.pluginArguments = pluginDocument.object().toVariantMap();
            }
            if ( request.pluginArguments.contains( "token" ) ) {
                result.output_message = formatParserError(
                    parser, "A personal access token is read only with --token-file or --token-stdin." );
                return result;
            }
            if ( parser.isSet( "token-file" ) || parser.isSet( "token-stdin" ) ) {
                if ( *action != CommanderAction::PluginManage
                     || ( request.pluginOperation != "repository_sign_in"
                          && request.pluginOperation != "github_sign_in" ) ) {
                    result.output_message = formatParserError(
                        parser, "--token-file and --token-stdin apply only to plugin_manage "
                                "--plugin-operation repository_sign_in or github_sign_in." );
                    return result;
                }
                if ( parser.isSet( "token-file" ) && parser.isSet( "token-stdin" ) ) {
                    result.output_message = formatParserError(
                        parser, "Give either --token-file or --token-stdin." );
                    return result;
                }
                constexpr qint64 MaxTokenBytes = 4096;
                QByteArray token;
                if ( parser.isSet( "token-file" ) ) {
                    QFile tokenFile( parser.value( "token-file" ) );
                    if ( !tokenFile.open( QIODevice::ReadOnly ) || tokenFile.size() > MaxTokenBytes ) {
                        result.output_message
                            = formatParserError( parser, "Cannot read the token file." );
                        return result;
                    }
                    token = tokenFile.read( MaxTokenBytes );
                }
                else {
                    QFile input;
                    if ( input.open( stdin, QIODevice::ReadOnly ) ) {
                        token = input.readLine( MaxTokenBytes );
                    }
                }
                token = token.trimmed();
                if ( token.isEmpty() ) {
                    result.output_message
                        = formatParserError( parser, "The personal access token is empty." );
                    return result;
                }
                request.pluginArguments.insert( "token", QString::fromUtf8( token ) );
                for ( auto& byte : token ) {
                    byte = 0;
                }
            }
            if ( *action == CommanderAction::InvokePlugin
                 && !validateTabSelector( "invoke_plugin", false ) ) { return result; }
            break;
        }
        case CommanderAction::OpenPluginView:
            request.pluginId = parser.value( "plugin-id" ).trimmed();
            request.viewId = parser.value( viewIdOption ).trimmed();
            if ( request.pluginId.isEmpty() || request.viewId.isEmpty() ) {
                result.output_message = formatParserError(
                    parser,
                    QStringLiteral( "open_plugin_view requires --plugin-id and --view-id." ) );
                return result;
            }
            if ( !validateTabSelector( commanderActionToString( *action ), false, true ) ) {
                return result;
            }
            break;
        case CommanderAction::GetPluginTooltip:
            request.pluginId = parser.value( "plugin-id" ).trimmed();
            request.viewId = parser.value( viewIdOption ).trimmed();
            request.pluginArguments = {
                { "elementId", parser.value( elementIdOption ).trimmed() },
                { "rowId", parser.value( rowIdOption ).trimmed() },
                { "columnId", parser.value( columnIdOption ).trimmed() },
                { "nodeId", parser.value( nodeIdOption ).trimmed() },
                { "noCache", parser.isSet( noCacheOption ) },
            };
            if ( request.pluginId.isEmpty() || request.viewId.isEmpty()
                 || request.pluginArguments.value( "elementId" ).toString().isEmpty() ) {
                result.output_message = formatParserError(
                    parser, QStringLiteral( "get_plugin_tooltip requires --plugin-id, --view-id "
                                            "and --element-id." ) );
                return result;
            }
            // The view of one window: --window-index chooses it (the active window otherwise).
            if ( hasTabId || hasTabIndex ) {
                result.output_message = formatParserError(
                    parser, QStringLiteral( "get_plugin_tooltip takes --window-index, not a tab." ) );
                return result;
            }
            if ( !validateTabSelector( commanderActionToString( *action ), false, true ) ) {
                return result;
            }
            // E17e: --node-id names a tree node (with an optional --column-id) or a file tree path.
            if ( parser.isSet( nodeIdOption ) && parser.isSet( rowIdOption ) ) {
                result.output_message = formatParserError(
                    parser, QStringLiteral( "--node-id and --row-id exclude each other." ) );
                return result;
            }
            if ( !parser.isSet( nodeIdOption )
                 && parser.isSet( rowIdOption ) != parser.isSet( columnIdOption ) ) {
                result.output_message = formatParserError(
                    parser,
                    QStringLiteral( "--row-id and --column-id name a table cell together." ) );
                return result;
            }
            break;
        case CommanderAction::GetPluginMenus:
        case CommanderAction::TriggerPluginMenu: {
            request.pluginId = parser.value( "plugin-id" ).trimmed();
            const bool get = *action == CommanderAction::GetPluginMenus;
            if ( get ) {
                request.pluginArguments.insert( "location", parser.value( menuLocationOption ).trimmed() );
            }
            else {
                request.pluginArguments.insert( "menuId", parser.value( menuIdOption ).trimmed() );
                request.pluginArguments.insert( "itemId", parser.value( itemIdOption ).trimmed() );
            }
            if ( parser.isSet( linesOption ) ) {
                request.pluginArguments.insert( "lines", parser.value( linesOption ).trimmed() );
            }
            // E17d: an `element` menu names the view, the element and optionally the row.
            request.viewId = parser.value( viewIdOption ).trimmed();
            if ( parser.isSet( elementIdOption ) ) {
                request.pluginArguments.insert( "elementId", parser.value( elementIdOption ).trimmed() );
            }
            if ( parser.isSet( rowIdOption ) ) {
                request.pluginArguments.insert( "rowId", parser.value( rowIdOption ).trimmed() );
            }
            if ( parser.isSet( nodeIdOption ) ) {
                if ( parser.isSet( rowIdOption ) ) {
                    result.output_message = formatParserError(
                        parser, QStringLiteral( "--node-id and --row-id exclude each other." ) );
                    return result;
                }
                request.pluginArguments.insert( "nodeId", parser.value( nodeIdOption ).trimmed() );
            }
            if ( parser.isSet( checkedOption ) ) {
                const auto state = parser.value( checkedOption ).trimmed().toLower();
                if ( get || ( state != "true" && state != "false" ) ) {
                    result.output_message = formatParserError(
                        parser, QStringLiteral( "--checked is true or false, for trigger_plugin_menu." ) );
                    return result;
                }
                request.pluginArguments.insert( "checked", state == "true" );
            }
            if ( get ? request.pluginArguments.value( "location" ).toString().isEmpty()
                     : request.pluginId.isEmpty()
                           || request.pluginArguments.value( "menuId" ).toString().isEmpty()
                           || request.pluginArguments.value( "itemId" ).toString().isEmpty() ) {
                result.output_message = formatParserError(
                    parser, get ? QStringLiteral( "get_plugin_menus requires --location." )
                                : QStringLiteral( "trigger_plugin_menu requires --plugin-id, "
                                                  "--menu-id and --item-id." ) );
                return result;
            }
            if ( parser.isSet( menuIdOption ) && get ) {
                result.output_message = formatParserError(
                    parser, QStringLiteral( "get_plugin_menus takes --location, not --menu-id." ) );
                return result;
            }
            if ( !validateTabSelector( commanderActionToString( *action ), false, true ) ) {
                return result;
            }
            break;
        }
        case CommanderAction::OpenFile:
        case CommanderAction::CloseFile:
            request.filePath = normalizeCommanderFilePath( parser.value( fileOption ) );
            if ( request.filePath.isEmpty() ) {
                result.output_message = formatParserError(
                    parser, QStringLiteral( "--file is required for this action." ) );
                return result;
            }
            break;
        case CommanderAction::OpenUrl:
        case CommanderAction::CloseUrl:
            request.url = normalizeCommanderUrl( parser.value( urlOption ) );
            if ( request.url.isEmpty() ) {
                result.output_message = formatParserError(
                    parser, QStringLiteral( "--url is required for this action." ) );
                return result;
            }
            break;
        case CommanderAction::OpenCom:
        case CommanderAction::CloseCom:
            request.portName = parser.value( portOption ).trimmed();
            if ( request.portName.isEmpty() ) {
                result.output_message = formatParserError(
                    parser, QStringLiteral( "--port is required for this action." ) );
                return result;
            }
            break;
        case CommanderAction::FocusTab:
        case CommanderAction::CloseTab:
            if ( !validateTabSelector( commanderActionToString( *action ), true ) ) {
                return result;
            }
            break;
        case CommanderAction::GetFilters:
            if ( !validateTabSelector( commanderActionToString( *action ), false ) ) {
                return result;
            }
            break;
        case CommanderAction::SetFilter:
            if ( !validateTabSelector( commanderActionToString( *action ), false ) ) {
                return result;
            }

            request.filterId = parser.value( filterIdOption ).trimmed();
            if ( parser.isSet( filterIndexOption ) ) {
                bool ok = false;
                const auto parsedFilterIndex = parser.value( filterIndexOption ).toInt( &ok );
                if ( !ok || parsedFilterIndex < 0 ) {
                    result.output_message = formatParserError(
                        parser, QStringLiteral( "Invalid --filter-index value." ) );
                    return result;
                }
                request.filterIndex = parsedFilterIndex;
            }
            request.filterString = parser.value( filterStringOption );

            {
                int selectors = 0;
                selectors += request.filterId.isEmpty() ? 0 : 1;
                selectors += request.filterIndex ? 1 : 0;
                selectors += request.filterString.isEmpty() ? 0 : 1;
                if ( selectors != 1 ) {
                    result.output_message = formatParserError(
                        parser, QStringLiteral( "set_filter requires exactly one of --filter-id, "
                                                "--filter-index, or --filter-string." ) );
                    return result;
                }
            }
            if ( request.matchMode == QStringLiteral( "whole_line" ) && request.searchUseBoolean ) {
                result.output_message = formatParserError(
                    parser, QStringLiteral( "whole_line match mode cannot use --boolean." ) );
                return result;
            }
            break;
        case CommanderAction::GetActions:
        case CommanderAction::GetResponses:
            break;
        case CommanderAction::CreateAction:
        case CommanderAction::CreateResponse:
            if ( !parser.isSet( jsonFileOption ) ) {
                result.output_message = formatParserError(
                    parser, QStringLiteral( "--json-file is required for this action." ) );
                return result;
            }
            break;
        case CommanderAction::UpdateAction:
        case CommanderAction::DeleteAction:
        case CommanderAction::UpdateResponse:
        case CommanderAction::DeleteResponse:
        case CommanderAction::SendAction:
            if ( *action == CommanderAction::SendAction
                 && !validateTabSelector( commanderActionToString( *action ), false ) ) {
                return result;
            }
            if ( !request.entityId && request.entityKey.isEmpty() ) {
                result.output_message = formatParserError(
                    parser, QStringLiteral( "--id is required for this action." ) );
                return result;
            }
            if ( ( *action == CommanderAction::UpdateAction
                   || *action == CommanderAction::UpdateResponse )
                 && !parser.isSet( jsonFileOption ) ) {
                result.output_message = formatParserError(
                    parser, QStringLiteral( "--json-file is required for this action." ) );
                return result;
            }
            break;
        case CommanderAction::WaitResponse:
            if ( !validateTabSelector( commanderActionToString( *action ), false ) ) {
                return result;
            }
            if ( ( request.entityId || !request.entityKey.isEmpty() ? 1 : 0 )
                     + ( request.entityName.isEmpty() ? 0 : 1 )
                 != 1 ) {
                result.output_message = formatParserError(
                    parser,
                    QStringLiteral( "wait_response requires exactly one of --id or --name." ) );
                return result;
            }
            if ( !request.timeoutMs ) {
                result.output_message = formatParserError(
                    parser, QStringLiteral( "--timeout-ms is required for wait_response." ) );
                return result;
            }
            break;
        case CommanderAction::StartComm:
        case CommanderAction::PlayComm:
        case CommanderAction::PauseComm:
        case CommanderAction::StopComm:
        case CommanderAction::StartNewCommFile:
        case CommanderAction::GetCommStatus:
        case CommanderAction::StartLogging:
        case CommanderAction::StopLogging:
        case CommanderAction::ClearComm:
            if ( !validateTabSelector( commanderActionToString( *action ), false ) ) {
                return result;
            }
            break;
        case CommanderAction::AddComment:
            if ( !validateTabSelector( commanderActionToString( *action ), false ) ) {
                return result;
            }
            request.commentText = request.commentText.trimmed();
            if ( request.commentText.isEmpty() ) {
                result.output_message = formatParserError(
                    parser, QStringLiteral( "--text is required for add_comment." ) );
                return result;
            }
            break;
        case CommanderAction::GetResponseCounter:
        case CommanderAction::ResetResponseCounter:
            if ( !validateTabSelector( commanderActionToString( *action ), false ) ) {
                return result;
            }
            if ( ( request.entityId || !request.entityKey.isEmpty() ? 1 : 0 )
                     + ( request.entityName.isEmpty() ? 0 : 1 ) + ( request.allEntities ? 1 : 0 )
                 != 1 ) {
                result.output_message = formatParserError(
                    parser, QStringLiteral( "%1 requires exactly one of --id, --name, or --all." )
                                .arg( commanderActionToString( *action ) ) );
                return result;
            }
            break;
        case CommanderAction::RunScript:
            // --source chooses the COM tab(s) when no tab selector is given.
            if ( !validateTabSelector( commanderActionToString( *action ), !hasSource ) ) {
                return result;
            }
            if ( request.scriptFilePath.isEmpty() ) {
                result.output_message = formatParserError(
                    parser, QStringLiteral( "--script-file is required for run_script." ) );
                return result;
            }
            break;
        case CommanderAction::RunGlobalScript:
            if ( hasTabId || hasWindowIndex || hasTabIndex || parser.isSet( allOption ) ) {
                result.output_message = formatParserError(
                    parser,
                    QStringLiteral( "run_global_script does not accept tab selectors or --all." ) );
                return result;
            }
            if ( request.scriptFilePath.isEmpty() ) {
                result.output_message = formatParserError(
                    parser, QStringLiteral( "--script-file is required for run_global_script." ) );
                return result;
            }
            break;
        case CommanderAction::RunScenario:
            if ( hasTabId || hasWindowIndex || hasTabIndex || parser.isSet( allOption ) ) {
                result.output_message = formatParserError(
                    parser,
                    QStringLiteral( "run_scenario does not accept tab selectors or --all." ) );
                return result;
            }
            if ( request.scenarioFilePath.isEmpty() ) {
                result.output_message = formatParserError(
                    parser, QStringLiteral( "--scenario-file is required for run_scenario." ) );
                return result;
            }
            break;
        case CommanderAction::RunSuite:
            if ( hasTabId || hasWindowIndex || hasTabIndex || parser.isSet( allOption ) ) {
                result.output_message = formatParserError(
                    parser, QStringLiteral( "run_suite does not accept tab selectors or --all." ) );
                return result;
            }
            if ( request.suiteFilePath.isEmpty() ) {
                result.output_message = formatParserError(
                    parser, QStringLiteral( "--suite-file is required for run_suite." ) );
                return result;
            }
            break;
        case CommanderAction::StopScript:
        case CommanderAction::GetScriptStatus:
        case CommanderAction::GetScriptSubscriptions:
        case CommanderAction::ClearScriptSubscriptions:
            if ( parser.isSet( allOption ) && ( hasTabId || hasWindowIndex || hasTabIndex ) ) {
                result.output_message = formatParserError(
                    parser,
                    QStringLiteral( "Use either a tab selector or --all for this action." ) );
                return result;
            }
            if ( !parser.isSet( allOption )
                 && !validateTabSelector( commanderActionToString( *action ), true ) ) {
                return result;
            }
            break;
        case CommanderAction::StopGlobalScript:
        case CommanderAction::GetGlobalScriptStatus:
        case CommanderAction::GetGlobalScriptSubscriptions:
        case CommanderAction::ClearGlobalScriptSubscriptions:
        case CommanderAction::StopScenarioRun:
        case CommanderAction::GetScenarioStatus:
        case CommanderAction::GetScenarioReport:
            if ( hasTabId || hasWindowIndex || hasTabIndex || parser.isSet( allOption ) ) {
                result.output_message = formatParserError(
                    parser, QStringLiteral( "%1 does not accept tab selectors or --all." )
                                .arg( commanderActionToString( *action ) ) );
                return result;
            }
            break;
        case CommanderAction::CloseKlogg:
        case CommanderAction::CloseAll:
            if ( parser.isSet( prettyOption ) || parser.isSet( searchOption )
                 || parser.isSet( autoRefreshOption ) ) {
                result.output_message = formatParserError(
                    parser,
                    QStringLiteral( "Unsupported options were provided for this action." ) );
                return result;
            }
            break;
        case CommanderAction::Search:
            if ( !validateTabSelector( commanderActionToString( *action ), false ) ) {
                return result;
            }
            request.searchText = parser.value( textOption );
            if ( request.searchText.isEmpty() ) {
                result.output_message = formatParserError(
                    parser, QStringLiteral( "--text is required for search." ) );
                return result;
            }
            request.searchUseRegex = parser.isSet( regexOption );
            request.searchCaseSensitive = parser.isSet( caseSensitiveOption );
            request.searchInverseMatch = parser.isSet( inverseOption );
            request.searchUseBoolean = parser.isSet( booleanOption );
            request.searchAutoRefresh = parser.isSet( autoRefreshOption );
            request.searchKeepResults = parser.isSet( keepResultsOption );
            if ( request.matchMode == QStringLiteral( "whole_line" ) && request.searchUseBoolean ) {
                result.output_message = formatParserError(
                    parser, QStringLiteral( "whole_line match mode cannot use --boolean." ) );
                return result;
            }
            break;
        case CommanderAction::SetFollowMode:
            if ( !validateTabSelector( commanderActionToString( *action ), false ) ) {
                return result;
            }
            request.enabled = parseOptionalBoolean( parser, enabledOption, disabledOption );
            if ( !request.enabled.has_value() ) {
                result.output_message = formatParserError(
                    parser, QStringLiteral( "set_follow_mode requires --enabled or --disabled." ) );
                return result;
            }
            break;
        case CommanderAction::SetActionsEnabled:
        case CommanderAction::SetAutoResponsesEnabled:
            if ( !validateTabSelector( commanderActionToString( *action ), false ) ) {
                LOG_DEBUG << "Rejected tab enablement selectors: action="
                          << commanderActionToString( *action );
                return result;
            }
            request.enabled = parseOptionalBoolean( parser, enabledOption, disabledOption );
            if ( !request.enabled.has_value() ) {
                LOG_DEBUG << "Rejected tab enablement without a state: action="
                          << commanderActionToString( *action );
                result.output_message = formatParserError(
                    parser, QStringLiteral( "%1 requires --enabled or --disabled." )
                                .arg( commanderActionToString( *action ) ) );
                return result;
            }
            LOG_DEBUG << "Parsed tab enablement request: action="
                      << commanderActionToString( *action ) << " enabled=" << *request.enabled
                      << " tab_id=" << request.tabId
                      << " explicit_index=" << request.tabIndex.has_value();
            break;
        case CommanderAction::SelectActionsTab:
            if ( !validateTabSelector( commanderActionToString( *action ), false ) ) {
                LOG_DEBUG << "Rejected Actions destination request with invalid tab selectors";
                return result;
            }
            if ( parser.isSet( enabledOption ) || parser.isSet( disabledOption ) ) {
                LOG_DEBUG << "Rejected Actions destination request with an enabled state";
                result.output_message = formatParserError(
                    parser,
                    QStringLiteral( "select_actions_tab does not accept --enabled or --disabled." ) );
                return result;
            }
            LOG_DEBUG << "Parsed Actions destination request: tab_id=" << request.tabId
                      << " explicit_index=" << request.tabIndex.has_value();
            break;
        case CommanderAction::InvokeAction:
        case CommanderAction::SetUi:
        case CommanderAction::ActivateUi:
            if ( *action == CommanderAction::ActivateUi ) {
                request.searchText = parser.value( textOption );
            }
            request.objectName = parser.value( objectNameOption ).trimmed();
            if ( request.objectName.isEmpty() ) {
                result.output_message = formatParserError(
                    parser, QStringLiteral( "--object-name is required for %1." )
                                .arg( commanderActionToString( *action ) ) );
                return result;
            }
            break;
        case CommanderAction::GetUi:
            request.objectName = parser.value( objectNameOption ).trimmed();
            break;
        case CommanderAction::DumpState:
        case CommanderAction::GetInfo:
            break;
        case CommanderAction::ListReports:
        case CommanderAction::CreateReport:
        case CommanderAction::GetGitHubAccount:
        case CommanderAction::GitHubAccountSignOut:
            if ( hasTabId || hasWindowIndex || hasTabIndex || parser.isSet( allOption ) ) {
                result.output_message = formatParserError(
                    parser, QStringLiteral( "%1 does not accept tab selectors or --all." )
                                .arg( commanderActionToString( *action ) ) );
                return result;
            }
            request.commentText = request.commentText.trimmed();
            break;
        case CommanderAction::GetTerminalState:
        case CommanderAction::GetTerminalScreen:
        case CommanderAction::SetTerminalMode:
        case CommanderAction::ResizeTerminal:
        case CommanderAction::SetTerminalAutomationPermission:
        case CommanderAction::SetTerminalInput:
        case CommanderAction::SetTerminalInputPermission:
        case CommanderAction::SendTerminalKey:
        case CommanderAction::PasteTerminalText:
            // Parsed and validated above, before this switch.
            break;
        case CommanderAction::None:
            break;
        }

        if ( *action == CommanderAction::InvokeAction || *action == CommanderAction::GetUi
             || *action == CommanderAction::SetUi || *action == CommanderAction::ActivateUi
             || *action == CommanderAction::DumpState ) {
            if ( hasTabId || hasTabIndex ) {
                result.output_message = formatParserError(
                    parser, QStringLiteral( "Use only --window-index for this action." ) );
                return result;
            }
            if ( hasWindowIndex ) {
                bool ok = false;
                const int index = parser.value( windowIndexOption ).toInt( &ok );
                if ( !ok || index < 0 ) {
                    result.output_message = formatParserError(
                        parser, QStringLiteral( "Invalid --window-index value." ) );
                    return result;
                }
                request.windowIndex = index;
            }
        }

        if ( *action == CommanderAction::GetFilters ) {
            request.filterId = parser.value( filterIdOption ).trimmed();
            if ( parser.isSet( filterIndexOption ) ) {
                bool ok = false;
                const auto parsedFilterIndex = parser.value( filterIndexOption ).toInt( &ok );
                if ( !ok || parsedFilterIndex < 0 ) {
                    result.output_message = formatParserError(
                        parser, QStringLiteral( "Invalid --filter-index value." ) );
                    return result;
                }
                request.filterIndex = parsedFilterIndex;
            }

            if ( !request.filterId.isEmpty() && request.filterIndex ) {
                result.output_message = formatParserError(
                    parser,
                    QStringLiteral( "Use either --filter-id or --filter-index for get_filters." ) );
                return result;
            }
        }

        if ( *action == CommanderAction::OpenCom ) {
            request.comSettings.portName = request.portName;

            if ( parser.isSet( fileOption ) ) {
                const auto filePath = parser.value( fileOption ).trimmed();
                request.comSettings.filePath
                    = filePath.isEmpty() ? QString{} : normalizeCommanderFilePath( filePath );
            }

            if ( parser.isSet( baudOption ) ) {
                bool ok = false;
                const auto baudRate = parser.value( baudOption ).toInt( &ok );
                if ( !ok || baudRate <= 0 ) {
                    result.output_message
                        = formatParserError( parser, QStringLiteral( "Invalid --baud value." ) );
                    return result;
                }
                request.comSettings.baudRate = baudRate;
            }

            if ( parser.isSet( dataBitsOption ) ) {
                request.comSettings.dataBits = parseDataBits( parser.value( dataBitsOption ) );
                if ( !request.comSettings.dataBits ) {
                    result.output_message = formatParserError(
                        parser, QStringLiteral( "Invalid --data-bits value." ) );
                    return result;
                }
            }

            if ( parser.isSet( parityOption ) ) {
                request.comSettings.parity = parseParity( parser.value( parityOption ) );
                if ( !request.comSettings.parity ) {
                    result.output_message
                        = formatParserError( parser, QStringLiteral( "Invalid --parity value." ) );
                    return result;
                }
            }

            if ( parser.isSet( stopBitsOption ) ) {
                request.comSettings.stopBits = parseStopBits( parser.value( stopBitsOption ) );
                if ( !request.comSettings.stopBits ) {
                    result.output_message = formatParserError(
                        parser, QStringLiteral( "Invalid --stop-bits value." ) );
                    return result;
                }
            }

            if ( parser.isSet( flowControlOption ) ) {
                request.comSettings.flowControl
                    = parseFlowControl( parser.value( flowControlOption ) );
                if ( !request.comSettings.flowControl ) {
                    result.output_message = formatParserError(
                        parser, QStringLiteral( "Invalid --flow-control value." ) );
                    return result;
                }
            }

            request.comSettings.addTimestamps
                = parseOptionalBoolean( parser, timestampsOption, noTimestampsOption );
            request.comSettings.logTransmits
                = parseOptionalBoolean( parser, logTransmitsOption, noLogTransmitsOption );
            request.comSettings.useForActions
                = parseOptionalBoolean( parser, useForActionsOption, noUseForActionsOption );

            if ( parser.isSet( timestampFormatOption ) ) {
                request.comSettings.timestampFormat
                    = parser.value( timestampFormatOption ).trimmed();
                if ( request.comSettings.timestampFormat->isEmpty() ) {
                    result.output_message = formatParserError(
                        parser, QStringLiteral( "Invalid --timestamp-format value." ) );
                    return result;
                }
            }
        }

        if ( *action == CommanderAction::CreateAction || *action == CommanderAction::UpdateAction
             || *action == CommanderAction::CreateResponse
             || *action == CommanderAction::UpdateResponse
             || *action == CommanderAction::SetUi
             || ( *action == CommanderAction::ActivateUi && parser.isSet( jsonFileOption ) ) ) {
            QString errorMessage;
            const auto payload
                = loadJsonObjectFile( parser.value( jsonFileOption ), &errorMessage );
            if ( !payload ) {
                result.output_message = formatParserError( parser, errorMessage );
                return result;
            }
            request.definitionPayload = *payload;
        }

        if ( parser.isSet( approveProcessesOption ) ) {
            if ( *action != CommanderAction::CreateResponse
                 && *action != CommanderAction::UpdateResponse ) {
                result.output_message = formatParserError(
                    parser, QStringLiteral( "--approve-processes is only valid for "
                                            "create_response and update_response." ) );
                return result;
            }
            request.definitionPayload.insert( QStringLiteral( "approve_processes" ), true );
        }

        if ( parser.isSet( paramsJsonFileOption ) ) {
            if ( *action != CommanderAction::SendAction ) {
                result.output_message = formatParserError(
                    parser, QStringLiteral( "--params-json-file is only valid for send_action." ) );
                return result;
            }
            QString errorMessage;
            const auto parameters
                = loadJsonObjectFile( parser.value( paramsJsonFileOption ), &errorMessage );
            if ( !parameters ) {
                result.output_message = formatParserError( parser, errorMessage );
                return result;
            }
            request.actionParameters = *parameters;
        }

        result.request = request;
        return result;
    }
};

#endif
