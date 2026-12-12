"""U15: the public Python command route and the U15 parity case registration."""

import os
import sys
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(Path(__file__).resolve().parent))
sys.path.insert(0, str(ROOT / "src/app/python_runtime"))

import workbench_parity  # noqa: E402
from klogg import app  # noqa: E402
from klogg.client import _commander_request  # noqa: E402


class PythonCommandRouteTests(unittest.TestCase):
    def test_cli_and_mcp_names_become_commander_fields(self):
        self.assertEqual(
            _commander_request("invoke_plugin", {
                "plugin_id": "p", "plugin_action": "a", "source": "all",
                "definition": {"x": 1}, "window_index": 0, "tab_id": None}),
            {"pluginId": "p", "pluginAction": "a", "source": "all",
             "pluginArguments": {"x": 1}, "windowIndex": 0})
        self.assertEqual(
            _commander_request("set_regex_lab", {"definition": {"source": "tab:t1"},
                                                 "window_index": 1}),
            {"definitionPayload": {"source": "tab:t1"}, "windowIndex": 1})
        self.assertEqual(
            _commander_request("preview_message", {"analysis_json": '{"line": 2}',
                                                   "source": "file:/a.log"}),
            {"analysisArguments": {"line": 2}, "source": "file:" + os.path.abspath("/a.log")})
        self.assertEqual(
            _commander_request("search", {"text": "ERROR", "source": "all", "wait": True,
                                          "timeout_ms": 500, "regex": True,
                                          "match_mode": "whole_word"}),
            {"searchText": "ERROR", "source": "all", "wait": True, "timeoutMs": 500,
             "searchUseRegex": True, "match_mode": "whole_word"})
        self.assertEqual(
            _commander_request("get_analysis_results", {"job_id": "j", "page_size": 5,
                                                        "cursor": ""}),
            {"analysisArguments": {"jobId": "j", "pageSize": 5, "cursor": ""}})
        # F01h2: a typed request carries an object dataset and an object cursor, as separate
        # arguments or whole as analysis_json, never both.
        typed = {"jobId": "j", "dataset": {"subpattern": 0, "captures": ["v"]},
                 "cursor": {"kind": "cursor", "token": "t"}}
        self.assertEqual(
            _commander_request("get_analysis_results", {
                "job_id": "j", "dataset": typed["dataset"], "cursor": typed["cursor"]}),
            {"analysisArguments": typed})
        self.assertEqual(
            _commander_request("get_analysis_results", {"analysis_json": typed, "tab_id": "t1"}),
            {"analysisArguments": typed, "tabId": "t1"})
        self.assertEqual(
            _commander_request("describe_dataset", {"analysis_json": '{"jobId": "j", "dataset": {}}'}),
            {"analysisArguments": {"jobId": "j", "dataset": {}}})
        for action in ("get_analysis_results", "get_analysis_job", "cancel_analysis_job",
                       "release_analysis_job", "describe_dataset"):
            with self.subTest(action=action), self.assertRaises(ValueError):
                _commander_request(action, {"analysis_json": typed, "job_id": "j"})
        self.assertEqual(
            _commander_request("cancel_analysis_job", {"analysis_json": {"jobId": "j"}}),
            {"analysisArguments": {"jobId": "j"}})
        # F02b: the format commands carry their request as analysis JSON.
        for action in ("list_formats", "get_format", "validate_format", "put_format"):
            with self.subTest(action=action):
                self.assertEqual(
                    _commander_request(action, {"analysis_json": {"id": "x"}}),
                    {"analysisArguments": {"id": "x"}})
        # F02b2: the tab-bound format commands take analysis JSON and a source.
        for action in ("detect_format", "set_source_format", "get_source_format"):
            with self.subTest(action=action):
                self.assertEqual(
                    _commander_request(action, {"analysis_json": {"id": "x"}, "source": "tab:t2"}),
                    {"analysisArguments": {"id": "x"}, "source": "tab:t2"})
        self.assertEqual(
            _commander_request("run_script", {"script_file": "s.py", "source": "tab:t2"}),
            {"scriptFilePath": os.path.abspath("s.py"), "source": "tab:t2"})
        self.assertEqual(_commander_request("add_comment", {"text": "note"}),
                         {"commentText": "note"})
        # Commander field names pass through unchanged.
        self.assertEqual(_commander_request("open_plugin_view", {"viewId": "main"}),
                         {"viewId": "main"})
        with self.assertRaises(ValueError):
            _commander_request("set_value_counts", {"definition": [1]})

    def test_relative_paths_are_made_absolute_in_the_caller(self):
        # The GUI would resolve a relative path in its own working directory (as the CLI avoids).
        absolute = os.path.abspath("logs/rel.log")
        self.assertEqual(_commander_request("open_file", {"file": "logs/rel.log"}),
                         {"filePath": absolute})
        self.assertEqual(_commander_request("search", {"text": "x", "source": "file:logs/rel.log"}),
                         {"searchText": "x", "source": "file:" + absolute})
        self.assertEqual(
            _commander_request("run_global_script", {"script_file": "a.py",
                                                     "args_json_file": "a.json"}),
            {"scriptFilePath": os.path.abspath("a.py"),
             "argsJsonFilePath": os.path.abspath("a.json")})
        # Commander field names are normalized too; other sources and absolute paths are kept.
        self.assertEqual(_commander_request("open_file", {"filePath": absolute}),
                         {"filePath": absolute})
        self.assertEqual(_commander_request("search", {"text": "x", "source": "tab:t1"}),
                         {"searchText": "x", "source": "tab:t1"})
        self.assertEqual(_commander_request("search", {"text": "x", "source": "all"}),
                         {"searchText": "x", "source": "all"})

    def test_public_calls_exist(self):
        for name in ("command", "set_regex_lab", "set_value_counts"):
            self.assertTrue(callable(getattr(app, name)), name)

    def test_success_code_from_the_host_is_not_an_error(self):
        # The host sends commanderResultCodeToString() codes: "success", "invalid_request", ...
        from klogg.client import _RpcClient
        from klogg.exceptions import KloggError

        client = _RpcClient.__new__(_RpcClient)
        replies = iter([
            {"code": "success", "payload": {"windows": []}},
            {"code": "invalid_request", "message": "bad", "payload": {"reason": "invalid_source"}},
        ])
        client.request = lambda method, params=None: next(replies)
        self.assertEqual(client.command("get_info"), {"windows": []})
        with self.assertRaises(KloggError) as raised:
            client.command("search", source="window")
        self.assertEqual(raised.exception.payload["reason"], "invalid_source")
        self.assertEqual(raised.exception.code, "invalid_request")


class U15RegistryTests(unittest.TestCase):
    def test_u15_cases_cover_python_and_tools(self):
        cases = workbench_parity.select_cases("U15")
        self.assertEqual([case["id"] for case in cases],
                         ["u15_python_source_parity", "u15b_sources"])
        self.assertEqual({case["kind"] for case in cases}, {"u15-docks", "u15b-sources"})
        tools = cases[1]["operations"]
        for operation in ("search", "preview_message", "invoke_plugin", "open_plugin_view",
                          "run_script", "run_global_script", "get_ui"):
            self.assertIn(operation, tools)


if __name__ == "__main__":
    unittest.main()
