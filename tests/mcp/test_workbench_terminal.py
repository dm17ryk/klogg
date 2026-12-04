import sys
import threading
import unittest
from pathlib import Path
from unittest import mock

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(Path(__file__).resolve().parent))
sys.path.insert(0, str(ROOT / "src/app/python_runtime"))

from klogg import app  # noqa: E402
from klogg import client  # noqa: E402
from workbench_terminal import error_message  # noqa: E402


class PythonResizeTests(unittest.TestCase):
    def test_dimensions_reach_commander_unchanged(self):
        # A fraction is not truncated: Commander refuses it, as through the CLI and MCP.
        fake = mock.Mock()
        with mock.patch.object(client, "_get_client", return_value=fake):
            app.resize_terminal(1000.9, 24.7, endpoint_id="e", connection_generation="1",
                                tab_id="t")
        fake.command.assert_called_once()
        _, fields = fake.command.call_args
        self.assertEqual(fields["terminal"]["columns"], 1000.9)
        self.assertEqual(fields["terminal"]["rows"], 24.7)


class PythonIdentifierTests(unittest.TestCase):
    def sent(self, **identifiers):
        fake = mock.Mock()
        with mock.patch.object(client, "_get_client", return_value=fake):
            app.terminal_screen(first_cell=40, attachment_id="a", tab_id="t", **identifiers)
        _, fields = fake.command.call_args
        return fields["terminal"]

    def test_integers_become_exact_decimal_strings(self):
        sent = self.sent(connection_generation=2 ** 63 + 1, revision="7")
        self.assertEqual(sent["connection_generation"], "9223372036854775809")
        self.assertEqual(sent["revision"], "7")

    def test_other_values_reach_commander_unchanged_to_be_refused(self):
        # A fraction is never truncated to a matching identifier, as through the CLI and MCP.
        sent = self.sent(connection_generation=1.9, revision=True)
        self.assertEqual(sent["connection_generation"], 1.9)
        self.assertIs(sent["revision"], True)


class RpcEncodingTests(unittest.TestCase):
    def rpc(self):
        # A client without a connection: only what request() and _send_message() use.
        rpc = client._RpcClient.__new__(client._RpcClient)
        rpc._sock = mock.Mock()
        rpc._write_lock = threading.Lock()
        rpc._response_condition = threading.Condition()
        rpc._pending = {}
        rpc._next_id = 1
        rpc._closed = False
        rpc._token = "token"
        return rpc

    def test_non_finite_numbers_fail_at_once_instead_of_waiting_for_a_reply(self):
        # The host cannot parse NaN or Infinity and would never answer.
        rpc = self.rpc()
        for value in (float("nan"), float("inf"), float("-inf")):
            with self.assertRaises(ValueError):
                rpc.request("command", {"action": "resize_terminal", "columns": value})
        rpc._sock.sendall.assert_not_called()
        self.assertEqual(rpc._pending, {})

    def test_notifications_keep_their_encoding(self):
        # A notification waits for no reply; a scenario report with a NaN metric must not turn
        # a passing run into a failed one.
        rpc = self.rpc()
        rpc._send_notification("report_scenario", {"metrics": {"latency_ms": float("inf")}})
        rpc._sock.sendall.assert_called_once()


class TerminalErrorMessageTests(unittest.TestCase):
    def test_cli_message_is_the_first_line_before_the_usage(self):
        stderr = (
            "Terminal columns must be a whole number from 0 to 1000.\n\n"
            "Usage: cilogg command --action <name>\n"
            "  open_com --port <name> ... the endpoint must be a serial port."
        )
        self.assertEqual(
            error_message(stderr), "Terminal columns must be a whole number from 0 to 1000.")

    def test_mcp_prefix_and_windows_line_ends_are_ignored(self):
        error = (
            "Commander failed: Terminal columns must be a whole number from 0 to 1000.\r\n\r\n"
            "Usage: cilogg command --action <name>\r\n"
        )
        self.assertEqual(
            error_message(error), "Terminal columns must be a whole number from 0 to 1000.")

    def test_empty_text_has_no_message(self):
        self.assertEqual(error_message(""), "")
        self.assertEqual(error_message("\n\n"), "")


if __name__ == "__main__":
    unittest.main()
