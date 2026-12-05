import json
import runpy
import sys
import tempfile
import threading
import types
import unittest
from pathlib import Path
from unittest import mock

sys.path.insert(0, str(Path(__file__).resolve().parent))

from workbench_contracts import ParityError  # noqa: E402
from workbench_python import DRIVER, PythonSteps  # noqa: E402

WRITE_OUTPUT = '''
import json
from klogg import app
args = app.script_args()
open(args["output"], "w", encoding="utf-8").write(json.dumps({"value": args["value"]}))
'''

FAIL = '''
raise RuntimeError("step failed on purpose")
'''


class FakeHost:
    """Runs the real driver in a thread, as a host runs one global script."""

    def __init__(self):
        self.global_runs = 0
        self.thread = None
        self.state = "idle"

    def cli(self, action, *arguments, success=True):
        if action == "stop_global_script":
            return {}
        self.global_runs += 1
        if self.thread is not None:
            raise AssertionError("A global Python script is already configured or running.")
        args = json.loads(Path(arguments[arguments.index("--args-json-file") + 1])
                          .read_text(encoding="utf-8"))
        fake_app = types.SimpleNamespace(script_args=lambda: args)
        klogg = types.ModuleType("klogg")
        klogg.app = fake_app

        def run():
            # Like the host: a script that raises ends as failed, not as running.
            try:
                with mock.patch.dict(sys.modules, {"klogg": klogg}):
                    runpy.run_path(str(DRIVER), run_name="__main__")
                self.state = "finished"
            except BaseException:
                self.state = "failed"
                raise

        self.state = "running"
        self.thread = threading.Thread(target=run, daemon=True)
        self.thread.start()
        return {}

    def command(self, action, arguments=None, success=True):
        assert action == "get_global_script_status"
        return {"state": self.state}


class PythonStepsTests(unittest.TestCase):
    def setUp(self):
        self.directory = tempfile.TemporaryDirectory()
        self.root = Path(self.directory.name)
        self.addCleanup(self.directory.cleanup)
        self.host = FakeHost()
        self.steps = PythonSteps(self.host.cli, self.host.command, self.root / "artifacts")
        self.addCleanup(self.steps.close)

    def script(self, name, text):
        path = self.root / name
        path.write_text(text, encoding="utf-8")
        return path

    def test_cases_share_one_global_script_in_their_own_order(self):
        writer = self.script("writer.py", WRITE_OUTPUT)
        first, second = self.root / "first.json", self.root / "second.json"
        self.steps.run(writer, {"output": str(first), "value": 1}, "pane_script")
        self.assertEqual(json.loads(first.read_text(encoding="utf-8")), {"value": 1})
        self.steps.run(writer, {"output": str(second), "value": 2}, "terminal_script")
        self.assertEqual(json.loads(second.read_text(encoding="utf-8")), {"value": 2})
        self.assertEqual(self.host.global_runs, 1)
        self.steps.close()
        self.host.thread.join(5)
        self.assertFalse(self.host.thread.is_alive())

    def test_a_failed_step_names_its_case_and_the_driver_keeps_serving(self):
        with self.assertRaises(ParityError) as raised:
            self.steps.run(self.script("fail.py", FAIL), {}, "pane_script")
        self.assertEqual(str(raised.exception), "pane_script_failed")
        output = self.root / "after.json"
        self.steps.run(self.script("writer.py", WRITE_OUTPUT), {"output": str(output), "value": 3},
                       "terminal_script")
        self.assertTrue(output.is_file())

    def test_an_ended_driver_fails_the_step_at_once(self):
        self.host.cli("run_global_script", "--args-json-file",
                      str(self._args({"queue": str(self.root / "elsewhere")})))
        self.host.state = "failed"
        self.steps._started = True
        self.steps._queue.mkdir(parents=True)
        with self.assertRaises(ParityError) as raised:
            self.steps.run(self.script("writer.py", WRITE_OUTPUT), {}, "terminal_script",
                           timeout=5)
        self.assertEqual(str(raised.exception), "terminal_script_failed")
        (self.root / "elsewhere").mkdir(exist_ok=True)
        (self.root / "elsewhere" / "stop").write_text("", encoding="utf-8")

    def _args(self, payload):
        path = self.root / "args.json"
        path.write_text(json.dumps(payload), encoding="utf-8")
        return path


if __name__ == "__main__":
    unittest.main()
