import sys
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
