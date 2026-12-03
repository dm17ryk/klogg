import unittest

from workbench_terminal import error_message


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
