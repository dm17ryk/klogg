"""Terminal commands through CLI, native MCP and the Python API (UT02a, UT03a input).

The private host has no serial device, so the case compares what every transport can
reach without one: discovery of the nine commands and their options, the structured
failure envelope on a file tab (the same stable reason through all three transports:
``feature_disabled`` in a build without the terminal, ``not_a_session`` with it), and
argument validation that refuses one-over values instead of clamping them. Live screens
and typing (automation refused without the user's input permission while the user has the
session armed, then accepted with it) are covered by the C++ session and GUI tests on a fake
serial port.
"""

import json
import logging
import time
from pathlib import Path

from workbench_contracts import ParityError, compare_json
from workbench_python import PythonSteps

LOG = logging.getLogger("workbench.terminal")
OPERATIONS = (
    "get_terminal_state",
    "get_terminal_screen",
    "set_terminal_mode",
    "resize_terminal",
    "set_terminal_automation_permission",
    "set_terminal_input",
    "set_terminal_input_permission",
    "send_terminal_key",
    "paste_terminal_text",
)
# Every command except the two reads names the connection it acts on.
EPOCH_OPERATIONS = OPERATIONS[2:]
OPTIONS = (
    "terminal_mode",
    "endpoint_id",
    "connection_generation",
    "attachment_id",
    "screen_revision",
    "first_cell",
    "cell_count",
    "columns",
    "rows",
    "terminal_key",
    "key_modifiers",
    "terminal_text",
    "confirm_multiline",
)
REASONS = ("feature_disabled", "not_a_session")
EPOCH = {"endpoint_id": "no-such-endpoint", "connection_generation": "18446744073709551615"}

# Runs inside CILogg as a global script; it reports what the Python API raised.
PYTHON_SCRIPT = '''
import json
from klogg import KloggError, app

args = app.script_args()
tab = args["tabId"]
epoch = {"endpoint_id": "no-such-endpoint", "connection_generation": 18446744073709551615}
calls = {
    "get_terminal_state": lambda: app.terminal_state(tab_id=tab),
    "get_terminal_screen": lambda: app.terminal_screen(tab_id=tab),
    "set_terminal_mode": lambda: app.set_terminal_mode("inspect", tab_id=tab, **epoch),
    "resize_terminal": lambda: app.resize_terminal(80, 24, tab_id=tab, **epoch),
    "set_terminal_automation_permission":
        lambda: app.set_terminal_automation_permission(True, tab_id=tab, **epoch),
    "set_terminal_input": lambda: app.set_terminal_input(True, tab_id=tab, **epoch),
    "set_terminal_input_permission":
        lambda: app.set_terminal_input_permission(True, tab_id=tab, **epoch),
    "send_terminal_key":
        lambda: app.send_terminal_key("left", modifiers=["control"], tab_id=tab, **epoch),
    "paste_terminal_text":
        lambda: app.paste_terminal_text("one\\ntwo", confirm_multiline=True, tab_id=tab, **epoch),
}
report = {}
for name, call in calls.items():
    try:
        report[name] = {"unexpectedSuccess": call()}
    except KloggError as error:
        report[name] = {"code": error.code, "payload": error.payload}
    except Exception as error:  # Reported to the parity runner, which fails the case.
        report[name] = {"error": repr(error)}
with open(args["output"], "w", encoding="utf-8") as handle:
    json.dump(report, handle)
'''


def cli_arguments(action, tab):
    arguments = ["--tab-id", tab]
    if action in EPOCH_OPERATIONS:
        arguments += ["--endpoint-id", EPOCH["endpoint_id"],
                      "--connection-generation", EPOCH["connection_generation"]]
    if action == "set_terminal_mode":
        arguments += ["--terminal-mode", "inspect"]
    if action == "resize_terminal":
        arguments += ["--columns", "80", "--rows", "24"]
    if action in ("set_terminal_automation_permission", "set_terminal_input",
                  "set_terminal_input_permission"):
        arguments += ["--enabled"]
    if action == "send_terminal_key":
        arguments += ["--terminal-key", "left", "--key-modifiers", "control"]
    if action == "paste_terminal_text":
        arguments += ["--terminal-text=one\ntwo", "--confirm-multiline"]
    return arguments


def mcp_arguments(action, tab):
    arguments = {"tab_id": tab}
    if action in EPOCH_OPERATIONS:
        arguments.update(EPOCH)
    if action == "set_terminal_mode":
        arguments["terminal_mode"] = "inspect"
    if action == "resize_terminal":
        arguments.update({"columns": 80, "rows": 24})
    if action in ("set_terminal_automation_permission", "set_terminal_input",
                  "set_terminal_input_permission"):
        arguments["enabled"] = True
    if action == "send_terminal_key":
        arguments.update({"terminal_key": "left", "key_modifiers": "control"})
    if action == "paste_terminal_text":
        arguments.update({"terminal_text": "one\ntwo", "confirm_multiline": True})
    return arguments


def wait_value(read, accept, reason, timeout=60):
    deadline = time.monotonic() + timeout
    while True:
        value = read()
        if accept(value):
            return value
        if time.monotonic() >= deadline:
            LOG.error("terminal_wait_failed reason=%s", reason)
            raise ParityError(reason)
        time.sleep(0.05)


def error_message(text):
    """The message of a Commander failure: its first line, without the usage text after it."""
    for line in text.splitlines():
        line = line.strip()
        if line.startswith("Commander failed:"):
            line = line[len("Commander failed:"):].strip()
        if line:
            return line
    return ""


def exercise_terminal(cli, command, catalog, artifacts, python=None):
    """`python` runs the Python step in a global script shared with the task's other cases."""
    own_python = python is None
    python = python or PythonSteps(cli, command, artifacts)
    commands = catalog["commander"]["commands"]
    options = catalog["commander"]["options"]
    for name in OPERATIONS:
        if name not in commands:
            raise ParityError(f"terminal_operation_missing: {name}")
    for name in OPTIONS:
        if name not in options:
            raise ParityError(f"terminal_option_missing: {name}")

    path = artifacts / "terminal-file.log"
    path.write_bytes(b"a plain log file\n")
    tab = None
    result = None
    try:
        command("open_file", {"file": str(path)})

        def find_tab():
            info = command("get_info")
            for window in info.get("windows", []):
                for entry in window.get("tabs", []):
                    if entry.get("filePath") and str(path.resolve()).lower() == str(
                            Path(entry["filePath"]).resolve()).lower():
                        return entry["tabId"]
            return None

        tab = wait_value(find_tab, bool, "terminal_tab_not_opened")

        reasons = {}
        for action in OPERATIONS:
            through_cli = cli(action, *cli_arguments(action, tab), success=False)
            through_mcp = command(action, mcp_arguments(action, tab), success=False)
            for transport, payload in (("cli", through_cli), ("mcp", through_mcp)):
                if payload.get("reason") not in REASONS:
                    LOG.error("terminal_failure_envelope transport=%s payload=%s", transport,
                              json.dumps(payload))
                    raise ParityError(f"terminal_failure_envelope: {transport} {action}")
            compare_json(through_cli, through_mcp, f"$.{action}")
            reasons[action] = through_cli["reason"]
        if len(set(reasons.values())) != 1:
            raise ParityError("terminal_reasons_differ")
        reason = next(iter(reasons.values()))

        # One over a bound is refused by every transport, never clamped.
        # The CLI prints the message first and its usage text after it.
        cli_error = error_message(cli(
            "resize_terminal", "--tab-id", tab, "--columns", "1001", "--rows", "24",
            "--endpoint-id", EPOCH["endpoint_id"], "--connection-generation",
            EPOCH["connection_generation"], success=False).get("error", ""))
        mcp_error = error_message(command("resize_terminal", dict(
            mcp_arguments("resize_terminal", tab), columns=1001), success=False).get("error", ""))
        if not cli_error.startswith("Terminal columns") or cli_error != mcp_error:
            LOG.error("terminal_bound_mismatch cli=%r mcp=%r", cli_error, mcp_error)
            raise ParityError("terminal_bound_mismatch")

        # The same commands through the Python API of a global script.
        script = artifacts / "terminal-script.py"
        script.write_text(PYTHON_SCRIPT, encoding="utf-8")
        output = artifacts / "terminal-script-result.json"
        python.run(script, {"tabId": tab, "output": str(output)}, "terminal_script")
        if not output.is_file():
            raise ParityError("terminal_script_failed")
        report = json.loads(output.read_text(encoding="utf-8"))
        for action in OPERATIONS:
            entry = report.get(action, {})
            if entry.get("payload", {}).get("reason") != reason:
                LOG.error("terminal_python_mismatch action=%s entry=%s", action, json.dumps(entry))
                raise ParityError(f"terminal_python_mismatch: {action}")
        result = {
            "id": "terminal_parity",
            "passed": True,
            "operations": list(OPERATIONS),
            "reason": reason,
            "transports": ["cli", "native-mcp", "python"],
            "scope": "discovery, structured failures and validation; live screens are covered "
                     "by the C++ fake-port session and GUI tests",
        }
        LOG.info("terminal_case_completed reason=%s", reason)
    finally:
        if tab:
            try:
                command("close_tab", {"tab_id": tab})
            except (RuntimeError, AssertionError, OSError, KeyError) as error:
                LOG.error("terminal_cleanup_failed reason=%s", error)
        if own_python:
            python.close()
    (artifacts / "terminal-result.json").write_text(
        json.dumps(result, ensure_ascii=False, indent=2), encoding="utf-8")
    return result
