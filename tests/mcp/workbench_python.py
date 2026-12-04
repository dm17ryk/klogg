"""Python API steps of several parity cases through one global script.

A host keeps one global script binding once it has run, so the cases of one parity task share a
single global script (test_data/workbench/python/g03_driver.py) and queue their steps to it. A
step runs when the case asks for it, in the case's own order, and its failure names the case.
"""

import json
import logging
import os
import time
from pathlib import Path

from workbench_contracts import ParityError

LOG = logging.getLogger("workbench.python")
ROOT = Path(__file__).resolve().parents[2]
DRIVER = ROOT / "test_data/workbench/python/g03_driver.py"
ACTIVE_STATES = ("starting", "running", "stopping")


class PythonSteps:
    def __init__(self, cli, command, artifacts, driver=DRIVER, clock=time.monotonic,
                 sleep=time.sleep):
        self._cli = cli
        self._command = command
        self._queue = Path(artifacts) / "python-steps"
        self._driver = Path(driver)
        self._clock = clock
        self._sleep = sleep
        self._started = False
        self._count = 0

    def _start(self):
        self._queue.mkdir(parents=True, exist_ok=True)
        args = self._queue.parent / "python-steps.args.json"
        args.write_text(json.dumps({"queue": str(self._queue)}), encoding="utf-8")
        self._cli("run_global_script", "--script-file", str(self._driver), "--args-json-file",
                  str(args))
        self._started = True
        LOG.info("python_driver_started queue=%s", self._queue)

    def run(self, script, args, reason, timeout=60):
        """Runs `script` with `args` in the shared global script; raises ParityError(reason...)."""
        if not self._started:
            self._start()
        self._count += 1
        step = self._queue / f"{self._count}.step.json"
        done = self._queue / f"{self._count}.done.json"
        # Written whole, then renamed: the driver never reads half a step.
        partial = self._queue / f"{self._count}.partial"
        partial.write_text(json.dumps({"fixture": str(script), "args": args}), encoding="utf-8")
        os.replace(partial, step)
        deadline = self._clock() + timeout
        while not done.is_file():
            status = self._command("get_global_script_status")
            if status.get("state") not in ACTIVE_STATES:
                LOG.error("python_driver_ended reason=%s status=%s", reason, json.dumps(status))
                raise ParityError(f"{reason}_failed")
            if self._clock() >= deadline:
                LOG.error("python_step_timeout reason=%s", reason)
                raise ParityError(f"{reason}_timeout")
            self._sleep(0.05)
        result = json.loads(done.read_text(encoding="utf-8"))
        if not result.get("ok"):
            LOG.error("python_step_failed reason=%s error=%s", reason, result.get("error"))
            raise ParityError(f"{reason}_failed")

    def close(self):
        if not self._started:
            return
        (self._queue / "stop").write_text("", encoding="utf-8")
        deadline = self._clock() + 20
        while self._command("get_global_script_status").get("state") in ACTIVE_STATES:
            if self._clock() >= deadline:
                self._cli("stop_global_script", success=None)
                break
            self._sleep(0.05)
        self._started = False
