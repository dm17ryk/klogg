"""Parity driver: one global script serves the Python steps of several cases in turn.

A host keeps one global script binding once it has run (run_global_script then refuses another
script), so cases that check the Python API in the same host queue their steps here instead of
starting their own global script. The arguments name a queue directory:

  <queue>/<n>.step.json  {"fixture": <path>, "args": {...}} renamed into place by the harness
  <queue>/<n>.done.json  {"ok": bool, "error": str} written here once the step ran
  <queue>/stop           ends the driver

Each fixture sees its own arguments through app.script_args() and writes its own output file.
"""

import json
import os
import runpy
import time
import traceback
from pathlib import Path

from klogg import app

IDLE_LIMIT_SECONDS = 900

queue = Path(app.script_args()["queue"])
ran = set()
idle_since = time.monotonic()
try:
    while not (queue / "stop").exists():
        steps = sorted((path for path in queue.glob("*.step.json") if path.name not in ran),
                       key=lambda path: int(path.name.split(".")[0]))
        if not steps:
            if time.monotonic() - idle_since > IDLE_LIMIT_SECONDS:
                break
            time.sleep(0.05)
            continue
        for path in steps:
            ran.add(path.name)
            step = json.loads(path.read_text(encoding="utf-8"))
            result = {"ok": True, "error": ""}
            try:
                # An instance attribute shadows Application.script_args for this step.
                app.script_args = lambda step=step: step["args"]
                runpy.run_path(step["fixture"], run_name="__main__")
            except BaseException as error:  # noqa: BLE001 - a failed step must not end the driver
                # The three-argument form: the host's Python may be 3.9.
                result = {"ok": False, "error": "".join(
                    traceback.format_exception(type(error), error, error.__traceback__))}
            finally:
                vars(app).pop("script_args", None)
            done = queue / path.name.replace(".step.json", ".done.json")
            # Written whole, then renamed: the harness never reads half a result.
            partial = done.with_suffix(".partial")
            partial.write_text(json.dumps(result), encoding="utf-8")
            os.replace(partial, done)
        idle_since = time.monotonic()
finally:
    vars(app).pop("script_args", None)
