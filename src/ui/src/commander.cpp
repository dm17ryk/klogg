#include "commander.h"

#include <QCoreApplication>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonParseError>
#include <QSaveFile>
#include <QTimer>
#include <QUrl>

#include "serialcaptureworker.h"
#include "log.h"

namespace {
template <typename Enum>
void insertOptionalEnum( QVariantMap& map, const QString& key, const std::optional<Enum>& value )
{
    if ( value ) {
        map.insert( key, static_cast<int>( *value ) );
    }
}

template <typename Enum>
std::optional<Enum> optionalEnumFromMap( const QVariantMap& map, const QString& key )
{
    const auto it = map.find( key );
    if ( it == map.end() ) {
        return std::nullopt;
    }

    bool ok = false;
    const auto rawValue = it->toInt( &ok );
    if ( !ok ) {
        return std::nullopt;
    }

    return static_cast<Enum>( rawValue );
}

void setError( QString* errorMessage, const QString& message )
{
    if ( errorMessage != nullptr ) {
        *errorMessage = message;
    }
}
} // namespace

QString commanderActionToString( CommanderAction action )
{
    switch ( action ) {
    case CommanderAction::OpenFile:
        return QStringLiteral( "open_file" );
    case CommanderAction::OpenUrl:
        return QStringLiteral( "open_url" );
    case CommanderAction::OpenCom:
        return QStringLiteral( "open_com" );
    case CommanderAction::CloseFile:
        return QStringLiteral( "close_file" );
    case CommanderAction::CloseUrl:
        return QStringLiteral( "close_url" );
    case CommanderAction::CloseCom:
        return QStringLiteral( "close_com" );
    case CommanderAction::CloseKlogg:
        return QStringLiteral( "close_cilogg" );
    case CommanderAction::CloseAll:
        return QStringLiteral( "close_all" );
    case CommanderAction::GetInfo:
        return QStringLiteral( "get_info" );
    case CommanderAction::GetFilters:
        return QStringLiteral( "get_filters" );
    case CommanderAction::GetActions:
        return QStringLiteral( "get_actions" );
    case CommanderAction::GetResponses:
        return QStringLiteral( "get_responses" );
    case CommanderAction::CreateAction:
        return QStringLiteral( "create_action" );
    case CommanderAction::UpdateAction:
        return QStringLiteral( "update_action" );
    case CommanderAction::DeleteAction:
        return QStringLiteral( "delete_action" );
    case CommanderAction::CreateResponse:
        return QStringLiteral( "create_response" );
    case CommanderAction::UpdateResponse:
        return QStringLiteral( "update_response" );
    case CommanderAction::DeleteResponse:
        return QStringLiteral( "delete_response" );
    case CommanderAction::SendAction:
        return QStringLiteral( "send_action" );
    case CommanderAction::WaitResponse:
        return QStringLiteral( "wait_response" );
    case CommanderAction::StartComm:
        return QStringLiteral( "start_comm" );
    case CommanderAction::PlayComm:
        return QStringLiteral( "play_comm" );
    case CommanderAction::PauseComm:
        return QStringLiteral( "pause_comm" );
    case CommanderAction::StopComm:
        return QStringLiteral( "stop_comm" );
    case CommanderAction::StartNewCommFile:
        return QStringLiteral( "start_new_comm_file" );
    case CommanderAction::GetCommStatus:
        return QStringLiteral( "get_comm_status" );
    case CommanderAction::StartLogging:
        return QStringLiteral( "start_logging" );
    case CommanderAction::StopLogging:
        return QStringLiteral( "stop_logging" );
    case CommanderAction::AddComment:
        return QStringLiteral( "add_comment" );
    case CommanderAction::GetResponseCounter:
        return QStringLiteral( "get_response_counter" );
    case CommanderAction::ResetResponseCounter:
        return QStringLiteral( "reset_response_counter" );
    case CommanderAction::ClearComm:
        return QStringLiteral( "clear_comm" );
    case CommanderAction::RunScript:
        return QStringLiteral( "run_script" );
    case CommanderAction::RunGlobalScript:
        return QStringLiteral( "run_global_script" );
    case CommanderAction::RunScenario:
        return QStringLiteral( "run_scenario" );
    case CommanderAction::RunSuite:
        return QStringLiteral( "run_suite" );
    case CommanderAction::StopScript:
        return QStringLiteral( "stop_script" );
    case CommanderAction::StopGlobalScript:
        return QStringLiteral( "stop_global_script" );
    case CommanderAction::StopScenarioRun:
        return QStringLiteral( "stop_scenario_run" );
    case CommanderAction::GetScriptStatus:
        return QStringLiteral( "get_script_status" );
    case CommanderAction::GetGlobalScriptStatus:
        return QStringLiteral( "get_global_script_status" );
    case CommanderAction::GetScenarioStatus:
        return QStringLiteral( "get_scenario_status" );
    case CommanderAction::GetScriptSubscriptions:
        return QStringLiteral( "get_script_subscriptions" );
    case CommanderAction::GetGlobalScriptSubscriptions:
        return QStringLiteral( "get_global_script_subscriptions" );
    case CommanderAction::ClearScriptSubscriptions:
        return QStringLiteral( "clear_script_subscriptions" );
    case CommanderAction::ClearGlobalScriptSubscriptions:
        return QStringLiteral( "clear_global_script_subscriptions" );
    case CommanderAction::GetScenarioReport:
        return QStringLiteral( "get_scenario_report" );
    case CommanderAction::FocusTab:
        return QStringLiteral( "focus_tab" );
    case CommanderAction::SetFilter:
        return QStringLiteral( "set_filter" );
    case CommanderAction::CloseTab:
        return QStringLiteral( "close_tab" );
    case CommanderAction::Search:
        return QStringLiteral( "search" );
    case CommanderAction::SetFollowMode:
        return QStringLiteral( "set_follow_mode" );
    case CommanderAction::InvokeAction:
        return QStringLiteral( "invoke_action" );
    case CommanderAction::GetUi:
        return QStringLiteral( "get_ui" );
    case CommanderAction::SetUi:
        return QStringLiteral( "set_ui" );
    case CommanderAction::ActivateUi:
        return QStringLiteral( "activate_ui" );
    case CommanderAction::DumpState:
        return QStringLiteral( "dump_state" );
    case CommanderAction::GetPlugins:
        return QStringLiteral( "get_plugins" );
    case CommanderAction::PluginManage:
        return QStringLiteral( "plugin_manage" );
    case CommanderAction::InvokePlugin:
        return QStringLiteral( "invoke_plugin" );
    case CommanderAction::GetPluginJob:
        return QStringLiteral( "get_plugin_job" );
    case CommanderAction::CancelPluginJob:
        return QStringLiteral( "cancel_plugin_job" );
    case CommanderAction::OpenPluginView:
        return QStringLiteral( "open_plugin_view" );
    case CommanderAction::GetPluginTooltip:
        return QStringLiteral( "get_plugin_tooltip" );
    case CommanderAction::GetPluginMenus:
        return QStringLiteral( "get_plugin_menus" );
    case CommanderAction::TriggerPluginMenu:
        return QStringLiteral( "trigger_plugin_menu" );
    case CommanderAction::GetTerminalState:
        return QStringLiteral( "get_terminal_state" );
    case CommanderAction::GetTerminalScreen:
        return QStringLiteral( "get_terminal_screen" );
    case CommanderAction::SetTerminalMode:
        return QStringLiteral( "set_terminal_mode" );
    case CommanderAction::ResizeTerminal:
        return QStringLiteral( "resize_terminal" );
    case CommanderAction::SetTerminalAutomationPermission:
        return QStringLiteral( "set_terminal_automation_permission" );
    case CommanderAction::SetTerminalInput:
        return QStringLiteral( "set_terminal_input" );
    case CommanderAction::SetTerminalInputPermission:
        return QStringLiteral( "set_terminal_input_permission" );
    case CommanderAction::SendTerminalKey:
        return QStringLiteral( "send_terminal_key" );
    case CommanderAction::PasteTerminalText:
        return QStringLiteral( "paste_terminal_text" );
    case CommanderAction::SetActionsEnabled:
        return QStringLiteral( "set_actions_enabled" );
    case CommanderAction::SetAutoResponsesEnabled:
        return QStringLiteral( "set_auto_responses_enabled" );
    case CommanderAction::SelectActionsTab:
        return QStringLiteral( "select_actions_tab" );
    case CommanderAction::PreviewMessage: return QStringLiteral( "preview_message" );
    case CommanderAction::GetPreviewDecoder: return QStringLiteral( "get_preview_decoder" );
    case CommanderAction::SetPreviewDecoder: return QStringLiteral( "set_preview_decoder" );
    case CommanderAction::ShowPreviewDecoderSettings: return QStringLiteral( "show_preview_decoder_settings" );
    case CommanderAction::RegexEvaluate: return QStringLiteral( "regex_evaluate" );
    case CommanderAction::ValueCounts: return QStringLiteral( "value_counts" );
    case CommanderAction::GetValueCount: return QStringLiteral( "get_value_count" );
    case CommanderAction::ExportValueCounts: return QStringLiteral( "export_value_counts" );
    case CommanderAction::ApplyValueCount: return QStringLiteral( "apply_value_count" );
    case CommanderAction::OpenValueCount: return QStringLiteral( "open_value_count" );
    case CommanderAction::ShowValueCounts: return QStringLiteral( "show_value_counts" );
    case CommanderAction::GetValueCounts: return QStringLiteral( "get_value_counts" );
    case CommanderAction::SetValueCounts: return QStringLiteral( "set_value_counts" );
    case CommanderAction::GetAnalysisJob: return QStringLiteral( "get_analysis_job" );
    case CommanderAction::GetAnalysisResults: return QStringLiteral( "get_analysis_results" );
    case CommanderAction::DescribeDataset: return QStringLiteral( "describe_dataset" );
    case CommanderAction::ListFormats: return QStringLiteral( "list_formats" );
    case CommanderAction::GetFormat: return QStringLiteral( "get_format" );
    case CommanderAction::ValidateFormat: return QStringLiteral( "validate_format" );
    case CommanderAction::PutFormat: return QStringLiteral( "put_format" );
    case CommanderAction::CancelAnalysisJob: return QStringLiteral( "cancel_analysis_job" );
    case CommanderAction::ReleaseAnalysisJob: return QStringLiteral( "release_analysis_job" );
    case CommanderAction::ShowRegexLab: return QStringLiteral( "show_regex_lab" );
    case CommanderAction::GetRegexLab: return QStringLiteral( "get_regex_lab" );
    case CommanderAction::SetRegexLab: return QStringLiteral( "set_regex_lab" );
    case CommanderAction::ApplyRegexLabPattern: return QStringLiteral( "apply_regex_lab_pattern" );
    case CommanderAction::AiAsk: return QStringLiteral( "ai_ask" );
    case CommanderAction::AiHistory: return QStringLiteral( "ai_history" );
    case CommanderAction::AiCancel: return QStringLiteral( "ai_cancel" );
    case CommanderAction::AiDetectLocal: return QStringLiteral( "ai_detect_local" );
    case CommanderAction::AiSearch: return QStringLiteral( "ai_search" );
    case CommanderAction::GetGitHubAccount: return QStringLiteral( "get_github_account" );
    case CommanderAction::GitHubAccountSignOut: return QStringLiteral( "github_account_sign_out" );
    case CommanderAction::AiIndex: return QStringLiteral( "ai_index" );
    case CommanderAction::AiSimilar: return QStringLiteral( "ai_similar" );
    case CommanderAction::ListReports: return QStringLiteral( "list_reports" );
    case CommanderAction::CreateReport: return QStringLiteral( "create_report" );
    case CommanderAction::SplitPane:
        return QStringLiteral( "split_pane" );
    case CommanderAction::FocusPane:
        return QStringLiteral( "focus_pane" );
    case CommanderAction::ClosePane:
        return QStringLiteral( "close_pane" );
    case CommanderAction::MergePanes:
        return QStringLiteral( "merge_panes" );
    case CommanderAction::MoveTab:
        return QStringLiteral( "move_tab" );
    case CommanderAction::None:
    default:
        return {};
    }
}

std::optional<CommanderAction> commanderActionFromString( const QString& action )
{
    const auto lab = action.trimmed().toLower();
    if ( lab == "preview_message" ) return CommanderAction::PreviewMessage;
    if ( lab == "get_preview_decoder" ) return CommanderAction::GetPreviewDecoder;
    if ( lab == "set_preview_decoder" ) return CommanderAction::SetPreviewDecoder;
    if ( lab == "show_preview_decoder_settings" ) return CommanderAction::ShowPreviewDecoderSettings;
    if ( lab == "value_counts" ) return CommanderAction::ValueCounts;
    if ( lab == "get_value_count" ) return CommanderAction::GetValueCount;
    if ( lab == "export_value_counts" ) return CommanderAction::ExportValueCounts;
    if ( lab == "apply_value_count" ) return CommanderAction::ApplyValueCount;
    if ( lab == "open_value_count" ) return CommanderAction::OpenValueCount;
    if ( lab == "show_value_counts" ) return CommanderAction::ShowValueCounts;
    if ( lab == "get_value_counts" ) return CommanderAction::GetValueCounts;
    if ( lab == "set_value_counts" ) return CommanderAction::SetValueCounts;
    if ( lab == "show_regex_lab" ) return CommanderAction::ShowRegexLab;
    if ( lab == "get_regex_lab" ) return CommanderAction::GetRegexLab;
    if ( lab == "set_regex_lab" ) return CommanderAction::SetRegexLab;
    if ( lab == "apply_regex_lab_pattern" ) return CommanderAction::ApplyRegexLabPattern;
    if ( lab == "ai_ask" ) return CommanderAction::AiAsk;
    if ( lab == "ai_history" ) return CommanderAction::AiHistory;
    if ( lab == "ai_cancel" ) return CommanderAction::AiCancel;
    if ( lab == "ai_detect_local" ) return CommanderAction::AiDetectLocal;
    if ( lab == "ai_search" ) return CommanderAction::AiSearch;
    if ( lab == "ai_index" ) return CommanderAction::AiIndex;
    if ( lab == "ai_similar" ) return CommanderAction::AiSimilar;
    const auto normalized = action.trimmed().toLower();
    if ( normalized == "regex_evaluate" ) return CommanderAction::RegexEvaluate;
    if ( normalized == "get_analysis_job" ) return CommanderAction::GetAnalysisJob;
    if ( normalized == "get_analysis_results" ) return CommanderAction::GetAnalysisResults;
    if ( normalized == "describe_dataset" ) return CommanderAction::DescribeDataset;
    if ( normalized == "list_formats" ) return CommanderAction::ListFormats;
    if ( normalized == "get_format" ) return CommanderAction::GetFormat;
    if ( normalized == "validate_format" ) return CommanderAction::ValidateFormat;
    if ( normalized == "put_format" ) return CommanderAction::PutFormat;
    if ( normalized == "cancel_analysis_job" ) return CommanderAction::CancelAnalysisJob;
    if ( normalized == "release_analysis_job" ) return CommanderAction::ReleaseAnalysisJob;
    if ( normalized == "get_plugins" ) { return CommanderAction::GetPlugins; }
    if ( normalized == "plugin_manage" ) { return CommanderAction::PluginManage; }
    if ( normalized == "invoke_plugin" ) { return CommanderAction::InvokePlugin; }
    if ( normalized == "get_plugin_job" ) { return CommanderAction::GetPluginJob; }
    if ( normalized == "cancel_plugin_job" ) { return CommanderAction::CancelPluginJob; }
    if ( normalized == "open_plugin_view" ) {
        return CommanderAction::OpenPluginView;
    }
    if ( normalized == "get_plugin_tooltip" ) {
        return CommanderAction::GetPluginTooltip;
    }
    if ( normalized == "get_plugin_menus" ) {
        return CommanderAction::GetPluginMenus;
    }
    if ( normalized == "trigger_plugin_menu" ) {
        return CommanderAction::TriggerPluginMenu;
    }
    for ( const auto terminalAction :
          { CommanderAction::GetTerminalState, CommanderAction::GetTerminalScreen,
            CommanderAction::SetTerminalMode, CommanderAction::ResizeTerminal,
            CommanderAction::SetTerminalAutomationPermission, CommanderAction::SetTerminalInput,
            CommanderAction::SetTerminalInputPermission, CommanderAction::SendTerminalKey,
            CommanderAction::PasteTerminalText } ) {
        if ( normalized == commanderActionToString( terminalAction ) )
            return terminalAction;
    }
    if ( normalized == "get_github_account" ) { return CommanderAction::GetGitHubAccount; }
    if ( normalized == "github_account_sign_out" ) { return CommanderAction::GitHubAccountSignOut; }
    if ( normalized == "list_reports" ) { return CommanderAction::ListReports; }
    if ( normalized == "create_report" ) { return CommanderAction::CreateReport; }
    if ( normalized == QStringLiteral( "open_file" ) ) {
        return CommanderAction::OpenFile;
    }
    if ( normalized == QStringLiteral( "open_url" ) ) {
        return CommanderAction::OpenUrl;
    }
    if ( normalized == QStringLiteral( "open_com" ) ) {
        return CommanderAction::OpenCom;
    }
    if ( normalized == QStringLiteral( "close_file" ) ) {
        return CommanderAction::CloseFile;
    }
    if ( normalized == QStringLiteral( "close_url" ) ) {
        return CommanderAction::CloseUrl;
    }
    if ( normalized == QStringLiteral( "close_com" ) ) {
        return CommanderAction::CloseCom;
    }
    if ( normalized == QStringLiteral( "close_cilogg" )
         || normalized == QStringLiteral( "close_klogg" ) ) {
        return CommanderAction::CloseKlogg;
    }
    if ( normalized == QStringLiteral( "close_all" ) ) {
        return CommanderAction::CloseAll;
    }
    if ( normalized == QStringLiteral( "get_info" ) ) {
        return CommanderAction::GetInfo;
    }
    if ( normalized == QStringLiteral( "get_filters" ) ) {
        return CommanderAction::GetFilters;
    }
    if ( normalized == QStringLiteral( "get_actions" ) ) {
        return CommanderAction::GetActions;
    }
    if ( normalized == QStringLiteral( "get_responses" ) ) {
        return CommanderAction::GetResponses;
    }
    if ( normalized == QStringLiteral( "create_action" ) ) {
        return CommanderAction::CreateAction;
    }
    if ( normalized == QStringLiteral( "update_action" ) ) {
        return CommanderAction::UpdateAction;
    }
    if ( normalized == QStringLiteral( "delete_action" ) ) {
        return CommanderAction::DeleteAction;
    }
    if ( normalized == QStringLiteral( "create_response" ) ) {
        return CommanderAction::CreateResponse;
    }
    if ( normalized == QStringLiteral( "update_response" ) ) {
        return CommanderAction::UpdateResponse;
    }
    if ( normalized == QStringLiteral( "delete_response" ) ) {
        return CommanderAction::DeleteResponse;
    }
    if ( normalized == QStringLiteral( "send_action" ) ) {
        return CommanderAction::SendAction;
    }
    if ( normalized == QStringLiteral( "set_actions_enabled" ) ) {
        return CommanderAction::SetActionsEnabled;
    }
    if ( normalized == QStringLiteral( "set_auto_responses_enabled" ) ) {
        return CommanderAction::SetAutoResponsesEnabled;
    }
    if ( normalized == QStringLiteral( "select_actions_tab" ) ) {
        return CommanderAction::SelectActionsTab;
    }
    if ( normalized == QStringLiteral( "wait_response" ) ) {
        return CommanderAction::WaitResponse;
    }
    if ( normalized == QStringLiteral( "start_comm" ) ) {
        return CommanderAction::StartComm;
    }
    if ( normalized == QStringLiteral( "play_comm" ) ) {
        return CommanderAction::PlayComm;
    }
    if ( normalized == QStringLiteral( "pause_comm" ) ) {
        return CommanderAction::PauseComm;
    }
    if ( normalized == QStringLiteral( "stop_comm" ) ) {
        return CommanderAction::StopComm;
    }
    if ( normalized == QStringLiteral( "start_new_comm_file" ) ) {
        return CommanderAction::StartNewCommFile;
    }
    if ( normalized == QStringLiteral( "get_comm_status" ) ) {
        return CommanderAction::GetCommStatus;
    }
    if ( normalized == QStringLiteral( "start_logging" ) ) {
        return CommanderAction::StartLogging;
    }
    if ( normalized == QStringLiteral( "stop_logging" ) ) {
        return CommanderAction::StopLogging;
    }
    if ( normalized == QStringLiteral( "add_comment" ) ) {
        return CommanderAction::AddComment;
    }
    if ( normalized == QStringLiteral( "get_response_counter" ) ) {
        return CommanderAction::GetResponseCounter;
    }
    if ( normalized == QStringLiteral( "reset_response_counter" ) ) {
        return CommanderAction::ResetResponseCounter;
    }
    if ( normalized == QStringLiteral( "clear_comm" ) ) {
        return CommanderAction::ClearComm;
    }
    if ( normalized == QStringLiteral( "run_script" ) ) {
        return CommanderAction::RunScript;
    }
    if ( normalized == QStringLiteral( "run_global_script" ) ) {
        return CommanderAction::RunGlobalScript;
    }
    if ( normalized == QStringLiteral( "run_scenario" ) ) {
        return CommanderAction::RunScenario;
    }
    if ( normalized == QStringLiteral( "run_suite" ) ) {
        return CommanderAction::RunSuite;
    }
    if ( normalized == QStringLiteral( "stop_script" ) ) {
        return CommanderAction::StopScript;
    }
    if ( normalized == QStringLiteral( "stop_global_script" ) ) {
        return CommanderAction::StopGlobalScript;
    }
    if ( normalized == QStringLiteral( "stop_scenario_run" ) ) {
        return CommanderAction::StopScenarioRun;
    }
    if ( normalized == QStringLiteral( "get_script_status" ) ) {
        return CommanderAction::GetScriptStatus;
    }
    if ( normalized == QStringLiteral( "get_global_script_status" ) ) {
        return CommanderAction::GetGlobalScriptStatus;
    }
    if ( normalized == QStringLiteral( "get_scenario_status" ) ) {
        return CommanderAction::GetScenarioStatus;
    }
    if ( normalized == QStringLiteral( "get_script_subscriptions" ) ) {
        return CommanderAction::GetScriptSubscriptions;
    }
    if ( normalized == QStringLiteral( "get_global_script_subscriptions" ) ) {
        return CommanderAction::GetGlobalScriptSubscriptions;
    }
    if ( normalized == QStringLiteral( "clear_script_subscriptions" ) ) {
        return CommanderAction::ClearScriptSubscriptions;
    }
    if ( normalized == QStringLiteral( "clear_global_script_subscriptions" ) ) {
        return CommanderAction::ClearGlobalScriptSubscriptions;
    }
    if ( normalized == QStringLiteral( "get_scenario_report" ) ) {
        return CommanderAction::GetScenarioReport;
    }
    if ( normalized == QStringLiteral( "focus_tab" ) ) {
        return CommanderAction::FocusTab;
    }
    if ( normalized == QStringLiteral( "set_filter" ) ) {
        return CommanderAction::SetFilter;
    }
    if ( normalized == QStringLiteral( "close_tab" ) ) {
        return CommanderAction::CloseTab;
    }
    if ( normalized == QStringLiteral( "search" ) ) {
        return CommanderAction::Search;
    }
    if ( normalized == QStringLiteral( "set_follow_mode" ) ) {
        return CommanderAction::SetFollowMode;
    }
    if ( normalized == QStringLiteral( "invoke_action" ) ) {
        return CommanderAction::InvokeAction;
    }
    if ( normalized == QStringLiteral( "get_ui" ) ) {
        return CommanderAction::GetUi;
    }
    if ( normalized == QStringLiteral( "set_ui" ) ) {
        return CommanderAction::SetUi;
    }
    if ( normalized == QStringLiteral( "activate_ui" ) ) {
        return CommanderAction::ActivateUi;
    }
    if ( normalized == QStringLiteral( "dump_state" ) ) {
        return CommanderAction::DumpState;
    }
    if ( normalized == QStringLiteral( "split_pane" ) ) {
        return CommanderAction::SplitPane;
    }
    if ( normalized == QStringLiteral( "focus_pane" ) ) {
        return CommanderAction::FocusPane;
    }
    if ( normalized == QStringLiteral( "close_pane" ) ) {
        return CommanderAction::ClosePane;
    }
    if ( normalized == QStringLiteral( "merge_panes" ) ) {
        return CommanderAction::MergePanes;
    }
    if ( normalized == QStringLiteral( "move_tab" ) ) {
        return CommanderAction::MoveTab;
    }

    return std::nullopt;
}

QString commanderResultCodeToString( CommanderResultCode code )
{
    switch ( code ) {
    case CommanderResultCode::Success:
        return QStringLiteral( "success" );
    case CommanderResultCode::InvalidRequest:
        return QStringLiteral( "invalid_request" );
    case CommanderResultCode::NotFound:
        return QStringLiteral( "not_found" );
    case CommanderResultCode::ExecutionFailed:
        return QStringLiteral( "execution_failed" );
    case CommanderResultCode::TransportError:
        return QStringLiteral( "transport_error" );
    default:
        return QStringLiteral( "execution_failed" );
    }
}

QString normalizeCommanderFilePath( const QString& path )
{
    const auto trimmed = path.trimmed();
    if ( trimmed.isEmpty() ) {
        return {};
    }

    return QFileInfo{ trimmed }.absoluteFilePath();
}

QString normalizeCommanderUrl( const QString& urlString )
{
    const auto trimmed = urlString.trimmed();
    if ( trimmed.isEmpty() ) {
        return {};
    }

    auto url = QUrl::fromUserInput( trimmed );
    if ( !url.isValid() || url.isEmpty() ) {
        return {};
    }

    url = url.adjusted( QUrl::NormalizePathSegments );
    return url.toString( QUrl::FullyEncoded );
}

bool isCommanderOpenAction( CommanderAction action )
{
    return action == CommanderAction::OpenFile || action == CommanderAction::OpenUrl
           || action == CommanderAction::OpenCom;
}

bool isCommanderAnalysisAction( CommanderAction action )
{
    return action == CommanderAction::GetPreviewDecoder || action == CommanderAction::SetPreviewDecoder
        || action == CommanderAction::ShowPreviewDecoderSettings
        || action == CommanderAction::PreviewMessage || action == CommanderAction::ValueCounts || action == CommanderAction::GetValueCount
        || action == CommanderAction::ExportValueCounts || action == CommanderAction::ApplyValueCount
        || action == CommanderAction::OpenValueCount || action == CommanderAction::ShowValueCounts
        || action == CommanderAction::GetValueCounts || action == CommanderAction::SetValueCounts
        || action == CommanderAction::RegexEvaluate || action == CommanderAction::GetAnalysisJob
        || action == CommanderAction::GetAnalysisResults || action == CommanderAction::CancelAnalysisJob
        || action == CommanderAction::ReleaseAnalysisJob || action == CommanderAction::DescribeDataset
        || action == CommanderAction::ListFormats || action == CommanderAction::GetFormat
        || action == CommanderAction::ValidateFormat || action == CommanderAction::PutFormat
        || action == CommanderAction::ShowRegexLab || action == CommanderAction::GetRegexLab
        || action == CommanderAction::SetRegexLab || action == CommanderAction::ApplyRegexLabPattern
        || action == CommanderAction::AiAsk || action == CommanderAction::AiHistory
        || action == CommanderAction::AiCancel || action == CommanderAction::AiDetectLocal
        || action == CommanderAction::AiSearch || action == CommanderAction::AiIndex
        || action == CommanderAction::AiSimilar;
}

std::optional<AnalysisSource> AnalysisSource::parse( const QString& text, QString* errorMessage )
{
    const auto value = text.trimmed();
    AnalysisSource source;
    if ( value.isEmpty() || value == QLatin1String( "focused" ) ) {
        return source;
    }
    if ( value == QLatin1String( "all" ) ) {
        source.kind = Kind::AllOpen;
        return source;
    }
    if ( value.startsWith( QLatin1String( "tab:" ) ) && value.size() > 4 ) {
        source.kind = Kind::Tab;
        source.tabId = value.mid( 4 );
        return source;
    }
    if ( value.startsWith( QLatin1String( "file:" ) ) && value.size() > 5 ) {
        source.kind = Kind::File;
        source.filePath = value.mid( 5 );
        return source;
    }
    if ( errorMessage ) {
        *errorMessage = QCoreApplication::translate(
                            "AnalysisSource",
                            "Unknown source \"%1\"; use focused, all, tab:<id> or file:<path>." )
                            .arg( value );
    }
    return std::nullopt;
}

QString AnalysisSource::toString() const
{
    switch ( kind ) {
    case Kind::Focused:
        return QStringLiteral( "focused" );
    case Kind::AllOpen:
        return QStringLiteral( "all" );
    case Kind::Tab:
        return QStringLiteral( "tab:" ) + tabId;
    case Kind::File:
        return QStringLiteral( "file:" ) + filePath;
    }
    return QStringLiteral( "focused" );
}

bool commanderActionAcceptsSource( CommanderAction action )
{
    return action == CommanderAction::InvokePlugin || action == CommanderAction::OpenPluginView
           || action == CommanderAction::RunScript || action == CommanderAction::PreviewMessage
           || action == CommanderAction::Search;
}

bool hasCommanderTabSelector( const CommanderRequest& request )
{
    return !request.tabId.isEmpty() || request.tabIndex.has_value();
}

bool isCommanderPaneAction( CommanderAction action )
{
    return action == CommanderAction::SplitPane || action == CommanderAction::FocusPane
           || action == CommanderAction::ClosePane || action == CommanderAction::MergePanes
           || action == CommanderAction::MoveTab;
}

bool isCommanderTerminalAction( CommanderAction action )
{
    return action == CommanderAction::GetTerminalState
           || action == CommanderAction::GetTerminalScreen
           || action == CommanderAction::SetTerminalMode
           || action == CommanderAction::ResizeTerminal
           || action == CommanderAction::SetTerminalAutomationPermission
           || isCommanderTerminalInputAction( action );
}

bool isCommanderTerminalInputAction( CommanderAction action )
{
    return action == CommanderAction::SetTerminalInput
           || action == CommanderAction::SetTerminalInputPermission
           || action == CommanderAction::SendTerminalKey
           || action == CommanderAction::PasteTerminalText;
}

QVariantMap commanderTerminalInputJournal( const CommanderRequest& request,
                                           const CommanderResult& result )
{
    QVariantMap entry{ { QStringLiteral( "action" ), commanderActionToString( request.action ) },
                       { QStringLiteral( "origin" ), request.origin },
                       { QStringLiteral( "ok" ), result.ok() } };
    if ( !request.tabId.isEmpty() )
        entry.insert( QStringLiteral( "tabId" ), request.tabId );
    if ( request.windowIndex )
        entry.insert( QStringLiteral( "windowIndex" ), *request.windowIndex );
    if ( request.tabIndex )
        entry.insert( QStringLiteral( "tabIndex" ), *request.tabIndex );
    if ( request.enabled )
        entry.insert( QStringLiteral( "enabled" ), *request.enabled );
    // How much was asked to be sent, never what.
    if ( !request.terminal.text.isEmpty() )
        entry.insert( QStringLiteral( "inputBytes" ), request.terminal.text.toUtf8().size() );
    const auto reason = result.payload.value( QStringLiteral( "reason" ) ).toString();
    if ( !result.ok() && !reason.isEmpty() )
        entry.insert( QStringLiteral( "reason" ), reason );
    return entry;
}

QVariantMap commanderTerminalFieldsToVariantMap( const CommanderTerminalFields& fields )
{
    QVariantMap map;
    if ( !fields.mode.isEmpty() )
        map.insert( QStringLiteral( "mode" ), fields.mode );
    if ( !fields.endpointId.isEmpty() )
        map.insert( QStringLiteral( "endpoint_id" ), fields.endpointId );
    if ( fields.connectionGeneration )
        map.insert( QStringLiteral( "connection_generation" ),
                    QString::number( *fields.connectionGeneration ) );
    if ( !fields.attachmentId.isEmpty() )
        map.insert( QStringLiteral( "attachment_id" ), fields.attachmentId );
    if ( fields.revision )
        map.insert( QStringLiteral( "revision" ), QString::number( *fields.revision ) );
    if ( fields.firstCell )
        map.insert( QStringLiteral( "first_cell" ), *fields.firstCell );
    if ( fields.cellCount )
        map.insert( QStringLiteral( "cell_count" ), *fields.cellCount );
    if ( fields.columns )
        map.insert( QStringLiteral( "columns" ), *fields.columns );
    if ( fields.rows )
        map.insert( QStringLiteral( "rows" ), *fields.rows );
    if ( !fields.key.isEmpty() )
        map.insert( QStringLiteral( "key" ), fields.key );
    QStringList modifiers;
    if ( fields.shift )
        modifiers.append( QStringLiteral( "shift" ) );
    if ( fields.control )
        modifiers.append( QStringLiteral( "control" ) );
    if ( fields.alt )
        modifiers.append( QStringLiteral( "alt" ) );
    if ( !modifiers.isEmpty() )
        map.insert( QStringLiteral( "modifiers" ), modifiers.join( QLatin1Char( '+' ) ) );
    if ( !fields.text.isEmpty() )
        map.insert( QStringLiteral( "text" ), fields.text );
    if ( fields.confirmMultiline )
        map.insert( QStringLiteral( "confirm_multiline" ), true );
    return map;
}

namespace {
// A decimal string of an unsigned 64-bit value; JSON numbers are refused because they lose
// precision above 2^53.
std::optional<quint64> parseTerminalIdentifier( const QVariant& value )
{
    if ( value.userType() != QMetaType::QString )
        return std::nullopt;
    const auto text = value.toString();
    if ( text.isEmpty() || text.size() > 20 )
        return std::nullopt;
    for ( const auto character : text ) {
        if ( character < QLatin1Char( '0' ) || character > QLatin1Char( '9' ) )
            return std::nullopt;
    }
    bool ok = false;
    const auto parsed = text.toULongLong( &ok );
    if ( !ok )
        return std::nullopt;
    return parsed;
}
// A whole number in 0..maximum: an integer value, or a JSON number without a fraction.
std::optional<int> parseTerminalCount( const QVariant& value, int maximum )
{
    const auto type = value.userType();
    if ( type == QMetaType::Int || type == QMetaType::LongLong || type == QMetaType::UInt
         || type == QMetaType::ULongLong ) {
        bool ok = false;
        const auto parsed = value.toLongLong( &ok );
        if ( ok && parsed >= 0 && parsed <= maximum )
            return int( parsed );
        return std::nullopt;
    }
    if ( type == QMetaType::Double ) {
        const auto parsed = value.toDouble();
        if ( parsed >= 0 && parsed <= maximum && parsed == double( qint64( parsed ) ) )
            return int( parsed );
    }
    return std::nullopt;
}
} // namespace

std::optional<CommanderTerminalFields>
commanderTerminalFieldsFromVariantMap( const QVariantMap& map, QString* errorMessage )
{
    static const QStringList known
        = { QStringLiteral( "mode" ),       QStringLiteral( "endpoint_id" ),
            QStringLiteral( "connection_generation" ),
            QStringLiteral( "attachment_id" ), QStringLiteral( "revision" ),
            QStringLiteral( "first_cell" ), QStringLiteral( "cell_count" ),
            QStringLiteral( "columns" ),    QStringLiteral( "rows" ),
            QStringLiteral( "key" ),        QStringLiteral( "modifiers" ),
            QStringLiteral( "text" ),       QStringLiteral( "confirm_multiline" ) };
    const auto fail = [ errorMessage ]( const QString& message ) {
        if ( errorMessage )
            *errorMessage = message;
        return std::optional<CommanderTerminalFields>{};
    };
    for ( auto it = map.cbegin(); it != map.cend(); ++it ) {
        if ( !known.contains( it.key() ) )
            return fail( QStringLiteral( "Unknown terminal field %1." ).arg( it.key() ) );
    }
    CommanderTerminalFields fields;
    const auto text = [ &map ]( const char* key, QString* target ) {
        const auto value = map.value( QLatin1String( key ) );
        if ( !value.isValid() )
            return true;
        if ( value.userType() != QMetaType::QString || value.toString().size() > 256 )
            return false;
        *target = value.toString().trimmed();
        return true;
    };
    if ( !text( "mode", &fields.mode ) || !text( "endpoint_id", &fields.endpointId )
         || !text( "attachment_id", &fields.attachmentId ) )
        return fail(
            QStringLiteral( "Terminal mode, endpoint_id and attachment_id must be strings." ) );
    fields.mode = fields.mode.toLower();
    struct Identifier {
        const char* key;
        std::optional<quint64>* target;
    };
    for ( const auto& identifier : { Identifier{ "connection_generation", &fields.connectionGeneration },
                                     Identifier{ "revision", &fields.revision } } ) {
        const auto value = map.value( QLatin1String( identifier.key ) );
        if ( !value.isValid() )
            continue;
        *identifier.target = parseTerminalIdentifier( value );
        if ( !*identifier.target )
            return fail( QStringLiteral( "Terminal %1 must be a decimal string." )
                             .arg( QLatin1String( identifier.key ) ) );
    }
    struct Count {
        const char* key;
        std::optional<int>* target;
        int maximum;
    };
    for ( const auto& count : { Count{ "first_cell", &fields.firstCell, 1000 * 500 },
                                Count{ "cell_count", &fields.cellCount, 16384 },
                                Count{ "columns", &fields.columns, 1000 },
                                Count{ "rows", &fields.rows, 500 } } ) {
        const auto value = map.value( QLatin1String( count.key ) );
        if ( !value.isValid() )
            continue;
        *count.target = parseTerminalCount( value, count.maximum );
        if ( !*count.target )
            return fail( QStringLiteral( "Terminal %1 must be a whole number from 0 to %2." )
                             .arg( QLatin1String( count.key ) )
                             .arg( count.maximum ) );
    }

    // UT03a input. Named keys and modifiers are a closed set; the text is kept exactly.
    static const QStringList keys
        = { QStringLiteral( "enter" ), QStringLiteral( "backspace" ), QStringLiteral( "tab" ),
            QStringLiteral( "escape" ), QStringLiteral( "up" ),       QStringLiteral( "down" ),
            QStringLiteral( "left" ),  QStringLiteral( "right" ),    QStringLiteral( "home" ),
            QStringLiteral( "end" ),   QStringLiteral( "delete" ) };
    if ( !text( "key", &fields.key ) )
        return fail( QStringLiteral( "Terminal key must be a string." ) );
    fields.key = fields.key.toLower();
    if ( !fields.key.isEmpty() && !keys.contains( fields.key ) )
        return fail( QStringLiteral( "Terminal key must be one of %1." )
                         .arg( keys.join( QStringLiteral( ", " ) ) ) );
    QString modifiers;
    if ( !text( "modifiers", &modifiers ) )
        return fail( QStringLiteral( "Terminal modifiers must be a string." ) );
    for ( const auto& part :
          modifiers.toLower().replace( QLatin1Char( ',' ), QLatin1Char( '+' ) )
              .split( QLatin1Char( '+' ), Qt::SkipEmptyParts ) ) {
        const auto name = part.trimmed();
        if ( name == QLatin1String( "shift" ) )
            fields.shift = true;
        else if ( name == QLatin1String( "control" ) || name == QLatin1String( "ctrl" ) )
            fields.control = true;
        else if ( name == QLatin1String( "alt" ) )
            fields.alt = true;
        else
            return fail( QStringLiteral( "Terminal modifiers must be shift, control or alt, "
                                         "joined by '+'." ) );
    }
    const auto textValue = map.value( QStringLiteral( "text" ) );
    if ( textValue.isValid() ) {
        if ( textValue.userType() != QMetaType::QString
             || textValue.toString().size() > CommanderTerminalFields::MaxTextLength )
            return fail( QStringLiteral( "Terminal text must be a string of at most %1 "
                                         "characters." )
                             .arg( CommanderTerminalFields::MaxTextLength ) );
        fields.text = textValue.toString();
    }
    const auto confirm = map.value( QStringLiteral( "confirm_multiline" ) );
    if ( confirm.isValid() ) {
        if ( confirm.userType() != QMetaType::Bool )
            return fail( QStringLiteral( "Terminal confirm_multiline must be true or false." ) );
        fields.confirmMultiline = confirm.toBool();
    }
    return fields;
}

QString commanderCliOrigin()
{
    return qEnvironmentVariable( "CILOGG_COMMANDER_ORIGIN" ) == CommanderOriginMcp
               ? CommanderOriginMcp
               : CommanderOriginCli;
}

QVariantMap commanderRequestToVariantMap( const CommanderRequest& request )
{
    QVariantMap map;
    map.insert( QStringLiteral( "action" ), commanderActionToString( request.action ) );
    // Carried from a CLI process to the primary instance. commanderRequestFromVariantMap never
    // reads it: each receiving transport decides the origin itself.
    if ( !request.origin.isEmpty() )
        map.insert( QStringLiteral( "origin" ), request.origin );
    map.insert( QStringLiteral( "pluginId" ), request.pluginId );
    map.insert( QStringLiteral( "pluginOperation" ), request.pluginOperation );
    map.insert( QStringLiteral( "pluginAction" ), request.pluginAction );
    map.insert( QStringLiteral( "pluginJobId" ), request.pluginJobId );
    map.insert( QStringLiteral( "pluginArguments" ), request.pluginArguments );
    if ( !request.viewId.isEmpty() )
        map.insert( QStringLiteral( "viewId" ), request.viewId );
    if ( !request.source.isEmpty() )
        map.insert( QStringLiteral( "source" ), request.source );
    if ( !request.analysisArguments.isEmpty() ) map.insert( QStringLiteral( "analysisArguments" ), request.analysisArguments );

    if ( !request.filePath.isEmpty() ) {
        map.insert( QStringLiteral( "filePath" ), request.filePath );
    }
    if ( !request.url.isEmpty() ) {
        map.insert( QStringLiteral( "url" ), request.url );
    }
    if ( !request.portName.isEmpty() ) {
        map.insert( QStringLiteral( "portName" ), request.portName );
    }
    if ( !request.tabId.isEmpty() ) {
        map.insert( QStringLiteral( "tabId" ), request.tabId );
    }
    if ( !request.filterId.isEmpty() ) {
        map.insert( QStringLiteral( "filterId" ), request.filterId );
    }
    if ( !request.filterString.isEmpty() ) {
        map.insert( QStringLiteral( "filterString" ), request.filterString );
    }
    if ( !request.searchText.isEmpty() ) {
        map.insert( QStringLiteral( "searchText" ), request.searchText );
    }
    if ( !request.objectName.isEmpty() ) {
        map.insert( QStringLiteral( "objectName" ), request.objectName );
    }
    if ( !request.entityName.isEmpty() ) {
        map.insert( QStringLiteral( "entityName" ), request.entityName );
    }
    if ( !request.commentText.isEmpty() ) {
        map.insert( QStringLiteral( "commentText" ), request.commentText );
    }
    if ( !request.scriptFilePath.isEmpty() ) {
        map.insert( QStringLiteral( "scriptFilePath" ), request.scriptFilePath );
    }
    if ( !request.argsJsonFilePath.isEmpty() ) {
        map.insert( QStringLiteral( "argsJsonFilePath" ), request.argsJsonFilePath );
    }
    if ( !request.scenarioFilePath.isEmpty() ) {
        map.insert( QStringLiteral( "scenarioFilePath" ), request.scenarioFilePath );
    }
    if ( !request.suiteFilePath.isEmpty() ) {
        map.insert( QStringLiteral( "suiteFilePath" ), request.suiteFilePath );
    }
    if ( request.windowIndex ) {
        map.insert( QStringLiteral( "windowIndex" ), *request.windowIndex );
    }
    if ( request.tabIndex ) {
        map.insert( QStringLiteral( "tabIndex" ), *request.tabIndex );
    }
    if ( !request.paneId.isEmpty() ) {
        map.insert( QStringLiteral( "paneId" ), request.paneId );
    }
    if ( request.paneIndex ) {
        map.insert( QStringLiteral( "paneIndex" ), *request.paneIndex );
    }
    if ( !request.paneDirection.isEmpty() ) {
        map.insert( QStringLiteral( "paneDirection" ), request.paneDirection );
    }
    if ( !request.paneTabs.isEmpty() ) {
        map.insert( QStringLiteral( "paneTabs" ), request.paneTabs );
    }
    if ( !request.terminal.isEmpty() ) {
        map.insert( QStringLiteral( "terminal" ),
                    commanderTerminalFieldsToVariantMap( request.terminal ) );
    }
    if ( request.filterIndex ) {
        map.insert( QStringLiteral( "filterIndex" ), *request.filterIndex );
    }
    if ( request.entityId ) {
        map.insert( QStringLiteral( "entityId" ), *request.entityId );
    }
    if ( !request.entityKey.isEmpty() ) {
        map.insert( QStringLiteral( "entityKey" ), request.entityKey );
    }
    if ( request.timeoutMs ) {
        map.insert( QStringLiteral( "timeoutMs" ), *request.timeoutMs );
    }
    if ( request.beforeContext != 0 ) {
        map.insert( QStringLiteral( "before_context" ),
                    QVariant::fromValue( request.beforeContext ) );
    }
    if ( request.afterContext != 0 ) {
        map.insert( QStringLiteral( "after_context" ),
                    QVariant::fromValue( request.afterContext ) );
    }
    if ( request.maxMatches ) {
        map.insert( QStringLiteral( "max_matches" ), QVariant::fromValue( *request.maxMatches ) );
    }
    if ( request.matchMode != QStringLiteral( "contains" ) ) {
        map.insert( QStringLiteral( "match_mode" ), request.matchMode );
    }
    if ( request.allEntities ) {
        map.insert( QStringLiteral( "allEntities" ), true );
    }
    if ( request.timestampComment ) {
        map.insert( QStringLiteral( "timestampComment" ), true );
    }
    if ( request.followFile ) {
        map.insert( QStringLiteral( "followFile" ), true );
    }
    if ( request.predefinedFilters ) {
        map.insert( QStringLiteral( "predefinedFilters" ), true );
    }
    if ( request.prettyOutput ) {
        map.insert( QStringLiteral( "prettyOutput" ), true );
    }
    if ( request.runSearch ) {
        map.insert( QStringLiteral( "runSearch" ), true );
    }
    if ( request.rearmAutoRefresh ) {
        map.insert( QStringLiteral( "rearmAutoRefresh" ), true );
    }
    if ( request.enabled ) {
        map.insert( QStringLiteral( "enabled" ), *request.enabled );
    }
    if ( request.searchUseRegex ) {
        map.insert( QStringLiteral( "searchUseRegex" ), true );
    }
    if ( request.searchCaseSensitive ) {
        map.insert( QStringLiteral( "searchCaseSensitive" ), true );
    }
    if ( request.searchInverseMatch ) {
        map.insert( QStringLiteral( "searchInverseMatch" ), true );
    }
    if ( request.searchUseBoolean ) {
        map.insert( QStringLiteral( "searchUseBoolean" ), true );
    }
    if ( request.searchAutoRefresh ) {
        map.insert( QStringLiteral( "searchAutoRefresh" ), true );
    }
    if ( request.searchKeepResults ) {
        map.insert( QStringLiteral( "searchKeepResults" ), true );
    }
    if ( request.waitForCompletion ) {
        map.insert( QStringLiteral( "wait" ), true );
    }

    QVariantMap comMap;
    if ( !request.comSettings.portName.isEmpty() ) {
        comMap.insert( QStringLiteral( "portName" ), request.comSettings.portName );
    }
    if ( request.comSettings.filePath ) {
        comMap.insert( QStringLiteral( "filePath" ), *request.comSettings.filePath );
    }
    if ( request.comSettings.baudRate ) {
        comMap.insert( QStringLiteral( "baudRate" ), *request.comSettings.baudRate );
    }
    insertOptionalEnum( comMap, QStringLiteral( "dataBits" ), request.comSettings.dataBits );
    insertOptionalEnum( comMap, QStringLiteral( "parity" ), request.comSettings.parity );
    insertOptionalEnum( comMap, QStringLiteral( "stopBits" ), request.comSettings.stopBits );
    insertOptionalEnum( comMap, QStringLiteral( "flowControl" ), request.comSettings.flowControl );
    if ( request.comSettings.addTimestamps ) {
        comMap.insert( QStringLiteral( "addTimestamps" ), *request.comSettings.addTimestamps );
    }
    if ( request.comSettings.timestampFormat ) {
        comMap.insert( QStringLiteral( "timestampFormat" ), *request.comSettings.timestampFormat );
    }
    if ( request.comSettings.logTransmits ) {
        comMap.insert( QStringLiteral( "logTransmits" ), *request.comSettings.logTransmits );
    }
    if ( request.comSettings.useForActions ) {
        comMap.insert( QStringLiteral( "useForActions" ), *request.comSettings.useForActions );
    }
    if ( !comMap.isEmpty() ) {
        map.insert( QStringLiteral( "comSettings" ), comMap );
    }
    if ( !request.definitionPayload.isEmpty() ) {
        map.insert( QStringLiteral( "definitionPayload" ), request.definitionPayload );
    }
    if ( !request.actionParameters.isEmpty() ) {
        map.insert( QStringLiteral( "actionParameters" ), request.actionParameters );
    }

    return map;
}

std::optional<CommanderRequest> commanderRequestFromVariantMap( const QVariantMap& map,
                                                                QString* errorMessage )
{
    const auto action
        = commanderActionFromString( map.value( QStringLiteral( "action" ) ).toString() );
    if ( !action ) {
        setError( errorMessage, QStringLiteral( "Invalid or missing commander action." ) );
        return std::nullopt;
    }

    CommanderRequest request;
    request.action = *action;
    request.pluginId = map.value( QStringLiteral( "pluginId" ) ).toString();
    request.pluginOperation = map.value( QStringLiteral( "pluginOperation" ) ).toString();
    request.pluginAction = map.value( QStringLiteral( "pluginAction" ) ).toString();
    request.pluginJobId = map.value( QStringLiteral( "pluginJobId" ) ).toString();
    request.pluginArguments = map.value( QStringLiteral( "pluginArguments" ) ).toMap();
    request.viewId = map.value( QStringLiteral( "viewId" ) ).toString();
    if ( request.action == CommanderAction::GetPluginTooltip ) {
        // Python scripts and scenarios name the tooltip target as request fields (element_id
        // becomes elementId); the CLI puts it into pluginArguments.
        for ( const auto* key : { "elementId", "rowId", "columnId", "nodeId", "noCache" } ) {
            const QString name = QLatin1String( key );
            if ( map.contains( name ) && !request.pluginArguments.contains( name ) ) {
                request.pluginArguments.insert( name, map.value( name ) );
            }
        }
    }
    if ( request.action == CommanderAction::GetPluginMenus
         || request.action == CommanderAction::TriggerPluginMenu ) {
        // E17b: the same folding for the menu operations; `lines` may also be a list. E17d:
        // `element` menus name the view element and its row.
        for ( const auto* key : { "location", "menuId", "itemId", "lines", "checked", "elementId",
                                  "rowId", "nodeId" } ) {
            const QString name = QLatin1String( key );
            if ( map.contains( name ) && !request.pluginArguments.contains( name ) ) {
                request.pluginArguments.insert( name, map.value( name ) );
            }
        }
        const auto lines = request.pluginArguments.value( QStringLiteral( "lines" ) );
        if ( lines.userType() == QMetaType::QVariantList ) {
            QStringList parts;
            for ( const auto& part : lines.toList() ) {
                parts.append( part.toString() );
            }
            request.pluginArguments.insert( QStringLiteral( "lines" ), parts.join( ',' ) );
        }
    }
    if ( map.contains( QStringLiteral( "source" ) )
         && map.value( QStringLiteral( "source" ) ).userType() != QMetaType::QString ) {
        setError( errorMessage, QStringLiteral( "The commander source must be a string." ) );
        return std::nullopt;
    }
    request.source = map.value( QStringLiteral( "source" ) ).toString();
    if ( map.contains( "analysisArguments" ) && map.value( "analysisArguments" ).userType() != QMetaType::QVariantMap ) {
        setError( errorMessage, "Analysis arguments must be an object." );
        return std::nullopt;
    }
    request.analysisArguments = map.value( "analysisArguments" ).toMap();
    request.filePath = map.value( QStringLiteral( "filePath" ) ).toString();
    request.url = map.value( QStringLiteral( "url" ) ).toString();
    request.portName = map.value( QStringLiteral( "portName" ) ).toString();
    request.tabId = map.value( QStringLiteral( "tabId" ) ).toString();
    request.filterId = map.value( QStringLiteral( "filterId" ) ).toString();
    request.filterString = map.value( QStringLiteral( "filterString" ) ).toString();
    request.searchText = map.value( QStringLiteral( "searchText" ) ).toString();
    request.objectName = map.value( QStringLiteral( "objectName" ) ).toString();
    request.entityName = map.value( QStringLiteral( "entityName" ) ).toString();
    request.commentText = map.value( QStringLiteral( "commentText" ) ).toString();
    request.scriptFilePath = map.value( QStringLiteral( "scriptFilePath" ) ).toString();
    request.argsJsonFilePath = map.value( QStringLiteral( "argsJsonFilePath" ) ).toString();
    request.scenarioFilePath = map.value( QStringLiteral( "scenarioFilePath" ) ).toString();
    request.suiteFilePath = map.value( QStringLiteral( "suiteFilePath" ) ).toString();
    request.allEntities = map.value( QStringLiteral( "allEntities" ) ).toBool();
    request.timestampComment = map.value( QStringLiteral( "timestampComment" ) ).toBool();
    request.followFile = map.value( QStringLiteral( "followFile" ) ).toBool();
    request.predefinedFilters = map.value( QStringLiteral( "predefinedFilters" ) ).toBool();
    request.prettyOutput = map.value( QStringLiteral( "prettyOutput" ) ).toBool();
    request.runSearch = map.value( QStringLiteral( "runSearch" ) ).toBool();
    request.rearmAutoRefresh = map.value( QStringLiteral( "rearmAutoRefresh" ) ).toBool();
    request.waitForCompletion = map.value( QStringLiteral( "wait" ) ).toBool();
    request.searchUseRegex = map.value( QStringLiteral( "searchUseRegex" ) ).toBool();
    request.searchCaseSensitive = map.value( QStringLiteral( "searchCaseSensitive" ) ).toBool();
    request.searchInverseMatch = map.value( QStringLiteral( "searchInverseMatch" ) ).toBool();
    request.searchUseBoolean = map.value( QStringLiteral( "searchUseBoolean" ) ).toBool();
    request.searchAutoRefresh = map.value( QStringLiteral( "searchAutoRefresh" ) ).toBool();
    request.searchKeepResults = map.value( QStringLiteral( "searchKeepResults" ) ).toBool();

    const auto valueFor = [ &map ]( const QString& snakeCase, const QString& camelCase ) {
        return map.contains( snakeCase ) ? map.value( snakeCase ) : map.value( camelCase );
    };
    const auto parseNonnegative
        = [ & ]( const QString& snakeCase, const QString& camelCase, uint64_t* value ) -> bool {
        const auto rawValue = valueFor( snakeCase, camelCase );
        if ( !rawValue.isValid() || rawValue.isNull() ) {
            return true;
        }
        bool ok = false;
        const auto parsed = rawValue.toULongLong( &ok );
        if ( !ok ) {
            setError( errorMessage,
                      QStringLiteral( "Invalid commander %1 value." ).arg( snakeCase ) );
            return false;
        }
        *value = parsed;
        return true;
    };

    if ( !parseNonnegative( QStringLiteral( "before_context" ), QStringLiteral( "beforeContext" ),
                            &request.beforeContext )
         || !parseNonnegative( QStringLiteral( "after_context" ), QStringLiteral( "afterContext" ),
                               &request.afterContext ) ) {
        return std::nullopt;
    }

    const auto rawMaxMatches
        = valueFor( QStringLiteral( "max_matches" ), QStringLiteral( "maxMatches" ) );
    if ( rawMaxMatches.isValid() && !rawMaxMatches.isNull() ) {
        bool ok = false;
        const auto value = rawMaxMatches.toULongLong( &ok );
        if ( !ok ) {
            setError( errorMessage, QStringLiteral( "Invalid commander max_matches value." ) );
            return std::nullopt;
        }
        request.maxMatches = value;
    }

    const auto rawMatchMode
        = valueFor( QStringLiteral( "match_mode" ), QStringLiteral( "matchMode" ) ).toString();
    if ( !rawMatchMode.isEmpty() ) {
        request.matchMode = rawMatchMode.trimmed().toLower();
    }
    if ( request.matchMode != QStringLiteral( "contains" )
         && request.matchMode != QStringLiteral( "whole_word" )
         && request.matchMode != QStringLiteral( "whole_line" ) ) {
        setError( errorMessage, QStringLiteral( "Invalid commander match_mode value." ) );
        return std::nullopt;
    }
    if ( request.matchMode == QStringLiteral( "whole_line" ) && request.searchUseBoolean ) {
        setError(
            errorMessage,
            QStringLiteral( "whole_line match mode cannot be combined with Boolean search." ) );
        return std::nullopt;
    }

    const auto enabledIt = map.find( QStringLiteral( "enabled" ) );
    if ( enabledIt != map.end() ) {
        request.enabled = enabledIt->toBool();
    }

    const auto windowIndexIt = map.find( QStringLiteral( "windowIndex" ) );
    if ( windowIndexIt != map.end() ) {
        bool ok = false;
        const auto value = windowIndexIt->toInt( &ok );
        if ( !ok ) {
            setError( errorMessage, QStringLiteral( "Invalid commander window index." ) );
            return std::nullopt;
        }
        request.windowIndex = value;
    }

    const auto tabIndexIt = map.find( QStringLiteral( "tabIndex" ) );
    if ( tabIndexIt != map.end() ) {
        bool ok = false;
        const auto value = tabIndexIt->toInt( &ok );
        if ( !ok ) {
            setError( errorMessage, QStringLiteral( "Invalid commander tab index." ) );
            return std::nullopt;
        }
        request.tabIndex = value;
    }

    if ( map.contains( QStringLiteral( "terminal" ) ) ) {
        const auto value = map.value( QStringLiteral( "terminal" ) );
        if ( value.userType() != QMetaType::QVariantMap ) {
            setError( errorMessage, QStringLiteral( "The terminal fields must be an object." ) );
            return std::nullopt;
        }
        QString terminalError;
        const auto fields = commanderTerminalFieldsFromVariantMap( value.toMap(), &terminalError );
        if ( !fields ) {
            setError( errorMessage, terminalError );
            return std::nullopt;
        }
        request.terminal = *fields;
    }

    request.paneId = map.value( QStringLiteral( "paneId" ) ).toString().trimmed();
    request.paneDirection
        = map.value( QStringLiteral( "paneDirection" ) ).toString().trimmed().toLower();
    request.paneTabs = map.value( QStringLiteral( "paneTabs" ) ).toString().trimmed().toLower();
    const auto paneIndexIt = map.find( QStringLiteral( "paneIndex" ) );
    if ( paneIndexIt != map.end() ) {
        bool ok = false;
        const auto value = paneIndexIt->toInt( &ok );
        if ( !ok ) {
            setError( errorMessage, QStringLiteral( "Invalid commander pane index." ) );
            return std::nullopt;
        }
        request.paneIndex = value;
    }

    const auto filterIndexIt = map.find( QStringLiteral( "filterIndex" ) );
    if ( filterIndexIt != map.end() ) {
        bool ok = false;
        const auto value = filterIndexIt->toInt( &ok );
        if ( !ok ) {
            setError( errorMessage, QStringLiteral( "Invalid commander filter index." ) );
            return std::nullopt;
        }
        request.filterIndex = value;
    }

    // An entity id is a number, or a configuration pack's "<pack-id>/<local-id>" (E16c3), given
    // as entityKey or as entityId itself.
    const auto entityIdIt = map.find( QStringLiteral( "entityId" ) );
    if ( entityIdIt != map.end() ) {
        bool ok = false;
        const auto value = entityIdIt->toInt( &ok );
        if ( ok ) {
            request.entityId = value;
        }
        else if ( entityIdIt->typeId() == QMetaType::QString
                  && entityIdIt->toString().contains( QLatin1Char( '/' ) ) ) {
            request.entityKey = entityIdIt->toString();
        }
        else {
            setError( errorMessage, QStringLiteral( "Invalid commander entity id." ) );
            return std::nullopt;
        }
    }
    const auto entityKey = map.value( QStringLiteral( "entityKey" ) ).toString();
    if ( !entityKey.isEmpty() ) {
        if ( request.entityId || !request.entityKey.isEmpty() ) {
            setError(
                errorMessage,
                QStringLiteral( "Give a commander entity as entityId or entityKey, not both." ) );
            return std::nullopt;
        }
        request.entityKey = entityKey;
    }

    const auto timeoutMsIt = map.find( QStringLiteral( "timeoutMs" ) );
    if ( timeoutMsIt != map.end() ) {
        bool ok = false;
        const auto value = timeoutMsIt->toInt( &ok );
        if ( !ok ) {
            setError( errorMessage, QStringLiteral( "Invalid commander timeout." ) );
            return std::nullopt;
        }
        request.timeoutMs = value;
    }

    const auto comSettingsValue = map.value( QStringLiteral( "comSettings" ) );
    if ( comSettingsValue.canConvert<QVariantMap>() ) {
        const auto comMap = comSettingsValue.toMap();
        request.comSettings.portName = comMap.value( QStringLiteral( "portName" ) ).toString();

        const auto filePathIt = comMap.find( QStringLiteral( "filePath" ) );
        if ( filePathIt != comMap.end() ) {
            request.comSettings.filePath = filePathIt->toString();
        }

        const auto baudRateIt = comMap.find( QStringLiteral( "baudRate" ) );
        if ( baudRateIt != comMap.end() ) {
            bool ok = false;
            const auto baudRate = baudRateIt->toInt( &ok );
            if ( !ok ) {
                setError( errorMessage, QStringLiteral( "Invalid COM baud rate." ) );
                return std::nullopt;
            }
            request.comSettings.baudRate = baudRate;
        }

        request.comSettings.dataBits
            = optionalEnumFromMap<QSerialPort::DataBits>( comMap, QStringLiteral( "dataBits" ) );
        request.comSettings.parity
            = optionalEnumFromMap<QSerialPort::Parity>( comMap, QStringLiteral( "parity" ) );
        request.comSettings.stopBits
            = optionalEnumFromMap<QSerialPort::StopBits>( comMap, QStringLiteral( "stopBits" ) );
        request.comSettings.flowControl = optionalEnumFromMap<QSerialPort::FlowControl>(
            comMap, QStringLiteral( "flowControl" ) );

        const auto addTimestampsIt = comMap.find( QStringLiteral( "addTimestamps" ) );
        if ( addTimestampsIt != comMap.end() ) {
            request.comSettings.addTimestamps = addTimestampsIt->toBool();
        }

        const auto timestampFormatIt = comMap.find( QStringLiteral( "timestampFormat" ) );
        if ( timestampFormatIt != comMap.end() ) {
            request.comSettings.timestampFormat = timestampFormatIt->toString();
        }

        const auto logTransmitsIt = comMap.find( QStringLiteral( "logTransmits" ) );
        if ( logTransmitsIt != comMap.end() ) {
            request.comSettings.logTransmits = logTransmitsIt->toBool();
        }

        const auto useForActionsIt = comMap.find( QStringLiteral( "useForActions" ) );
        if ( useForActionsIt != comMap.end() ) {
            request.comSettings.useForActions = useForActionsIt->toBool();
        }
    }

    const auto definitionPayloadIt = map.find( QStringLiteral( "definitionPayload" ) );
    if ( definitionPayloadIt != map.end() ) {
        if ( !definitionPayloadIt->canConvert<QVariantMap>() ) {
            setError( errorMessage, QStringLiteral( "Invalid commander definition payload." ) );
            return std::nullopt;
        }
        request.definitionPayload = definitionPayloadIt->toMap();
    }

    const auto actionParametersIt = map.find( QStringLiteral( "actionParameters" ) );
    if ( actionParametersIt != map.end() ) {
        if ( actionParametersIt->metaType().id() != QMetaType::QVariantMap ) {
            setError( errorMessage,
                      QStringLiteral( "Invalid commander action parameters object." ) );
            return std::nullopt;
        }
        request.actionParameters = actionParametersIt->toMap();
    }

    return request;
}

QVariantMap commanderResultToVariantMap( const CommanderResult& result )
{
    QVariantMap map;
    map.insert( QStringLiteral( "code" ), commanderResultCodeToString( result.code ) );
    map.insert( QStringLiteral( "message" ), result.message );
    if ( !result.payload.isEmpty() ) {
        map.insert( QStringLiteral( "payload" ), result.payload );
    }
    return map;
}

std::optional<CommanderResult> commanderResultFromVariantMap( const QVariantMap& map,
                                                              QString* errorMessage )
{
    const auto codeString = map.value( QStringLiteral( "code" ) ).toString().trimmed().toLower();
    CommanderResultCode code = CommanderResultCode::ExecutionFailed;
    if ( codeString == QStringLiteral( "success" ) ) {
        code = CommanderResultCode::Success;
    }
    else if ( codeString == QStringLiteral( "invalid_request" ) ) {
        code = CommanderResultCode::InvalidRequest;
    }
    else if ( codeString == QStringLiteral( "not_found" ) ) {
        code = CommanderResultCode::NotFound;
    }
    else if ( codeString == QStringLiteral( "execution_failed" ) ) {
        code = CommanderResultCode::ExecutionFailed;
    }
    else if ( codeString == QStringLiteral( "transport_error" ) ) {
        code = CommanderResultCode::TransportError;
    }
    else {
        setError( errorMessage, QStringLiteral( "Invalid commander result code." ) );
        return std::nullopt;
    }

    CommanderResult result;
    result.code = code;
    result.message = map.value( QStringLiteral( "message" ) ).toString();
    const auto payloadIt = map.find( QStringLiteral( "payload" ) );
    if ( payloadIt != map.end() ) {
        if ( !payloadIt->canConvert<QVariantMap>() ) {
            setError( errorMessage, QStringLiteral( "Invalid commander result payload." ) );
            return std::nullopt;
        }
        result.payload = payloadIt->toMap();
    }
    return result;
}

bool writeCommanderResult( const QString& resultPath, const CommanderResult& result )
{
    QSaveFile resultFile{ resultPath };
    if ( !resultFile.open( QIODevice::WriteOnly ) ) {
        return false;
    }

    const auto payload = QJsonDocument::fromVariant( commanderResultToVariantMap( result ) )
                             .toJson( QJsonDocument::Compact );
    const auto written = resultFile.write( payload );
    if ( written != payload.size() ) {
        resultFile.cancelWriting();
        return false;
    }

    return resultFile.commit();
}

std::optional<CommanderResult> readCommanderResult( const QString& resultPath,
                                                    QString* errorMessage )
{
    QFile resultFile{ resultPath };
    if ( !resultFile.open( QIODevice::ReadOnly ) ) {
        setError( errorMessage, resultFile.errorString() );
        return std::nullopt;
    }

    const auto payload = resultFile.readAll();
    resultFile.close();

    QJsonParseError parseError;
    const auto document = QJsonDocument::fromJson( payload, &parseError );
    if ( parseError.error != QJsonParseError::NoError || !document.isObject() ) {
        setError( errorMessage, QStringLiteral( "Invalid commander response payload." ) );
        return std::nullopt;
    }

    return commanderResultFromVariantMap( document.toVariant().toMap(), errorMessage );
}

std::optional<CommanderResult> waitForCommanderResult( const QString& resultPath, int timeoutMs,
                                                      QString* errorMessage )
{
    std::optional<CommanderResult> result;
    QString lastError;
    bool loggedRetry = false;
    QEventLoop loop;
    QTimer pollTimer;
    QTimer deadline;
    pollTimer.setInterval( 20 );
    deadline.setSingleShot( true );
    const auto tryRead = [&]() {
        if ( !QFileInfo::exists( resultPath ) ) {
            return;
        }
        result = readCommanderResult( resultPath, &lastError );
        if ( result ) {
            loop.quit();
        }
        else if ( !loggedRetry ) {
            loggedRetry = true;
            LOG_DEBUG << "Commander response not readable yet: " << lastError.toStdString();
        }
    };
    QObject::connect( &pollTimer, &QTimer::timeout, &loop, tryRead );
    QObject::connect( &deadline, &QTimer::timeout, &loop, &QEventLoop::quit );
    tryRead();
    if ( !result && timeoutMs > 0 ) {
        pollTimer.start();
        deadline.start( timeoutMs );
        loop.exec( QEventLoop::ExcludeUserInputEvents );
    }
    if ( !result ) {
        setError( errorMessage, lastError.isEmpty()
                                   ? QStringLiteral( "Timed out waiting for commander response." )
                                   : lastError );
        LOG_WARNING << "Commander response deadline expired: " << lastError.toStdString();
    }
    else {
        setError( errorMessage, {} );
        LOG_DEBUG << "Commander response consumed; retried=" << loggedRetry;
    }
    return result;
}

CommanderResult commanderSuccess( const QString& message, const QVariantMap& payload )
{
    return { CommanderResultCode::Success, message, payload };
}

CommanderResult commanderFailure( CommanderResultCode code, const QString& message )
{
    return { code, message, {} };
}
