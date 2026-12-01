"""Gate for dm17ryk/klogg#245: a Commander call is a thin client.

`cilogg command --action ...` must only parse its arguments, hand the request to the running
instance and print the reply. Against an isolated host with several open tabs this checks that:

* a call succeeds with a Qt platform plugin that does not exist, so the client process never
  creates a QGuiApplication (no windows, no GUI initialization);
* calls that only talk to the running instance stay within a time budget (median and slowest).
  An isolated host has no configuration packs or plugins, so there the full startup is not much
  slower than the client; the platform check above is what catches a client that starts the GUI;
* without a running instance, a call that needs one fails at once.

Uses only the Python standard library. The host runs from its own runtime copy with private
settings; only processes created here are ended.
"""

import argparse
from contextlib import ExitStack
import json
import logging
import os
from pathlib import Path
import statistics
import subprocess
import sys
import time

from parity_payload import prepare_payload, private_ipc_environment

LOG = logging.getLogger("commander.latency")
# Read-only calls that only talk to the running instance (no COM tab needed).
ACTIONS = ("get_info", "get_actions")
# No Qt build has a platform plugin of this name: creating a QGuiApplication with it aborts.
MISSING_PLATFORM = "cilogg-no-such-platform"
TABS = 4
WARM_UP_CALLS = 3


def command(executable: Path, environment: dict, action: str, timeout: float = 60):
    started = time.perf_counter()
    result = subprocess.run([str(executable), "command", "--action", action, "--require-running"],
                            capture_output=True, encoding="utf-8", errors="replace",
                            env=environment, timeout=timeout)
    return result, (time.perf_counter() - started) * 1000


def wait_for_host(executable: Path, environment: dict, host, host_log: Path) -> None:
    deadline = time.monotonic() + 60
    # A call started before the host's single-instance election could take the instance role
    # itself; "Klogg instance" is logged after the election.
    while "Klogg instance" not in host_log.read_text(encoding="utf-8", errors="replace"):
        assert host.poll() is None, f"Host exited during startup; see {host_log}"
        assert time.monotonic() < deadline, "Host did not log its startup marker"
        time.sleep(0.05)
    while True:
        assert host.poll() is None, f"Host exited during startup; see {host_log}"
        result, _ = command(executable, environment, "get_info")
        if (result.returncode == 0
                and len(json.loads(result.stdout)["windows"][0]["tabs"]) >= TABS
                and "startBackgroundTasks" in host_log.read_text(encoding="utf-8",
                                                                 errors="replace")):
            break
        assert time.monotonic() < deadline, "Host did not open its tabs: " + result.stderr
        time.sleep(0.1)
    # The host's own startup work (indexing the tabs) and the first runs of a new executable (an
    # antivirus scan) are not what is measured.
    for _ in range(WARM_UP_CALLS):
        result, _ = command(executable, environment, "get_info")
        assert result.returncode == 0, result.stderr


def run(executable: Path, artifacts: Path, calls: int, median_budget: float,
        slowest_budget: float) -> dict:
    artifacts.mkdir(parents=True, exist_ok=True)
    payload, private = prepare_payload(executable, artifacts)
    settings = artifacts / "settings"
    settings.mkdir(exist_ok=True)
    logs = []
    for index in range(TABS):
        log = artifacts / f"tab-{index}.log"
        log.write_text("".join(f"line {line} of tab {index}\n" for line in range(20000)),
                       encoding="utf-8")
        logs.append(str(log))
    environment = dict(os.environ, CILOGG_AUTOMATION="1", QT_QPA_PLATFORM="offscreen",
                       APPDATA=str(settings), LOCALAPPDATA=str(settings),
                       XDG_CONFIG_HOME=str(settings), HOME=str(settings))
    report = {"calls": calls, "medianBudgetMs": median_budget, "slowestBudgetMs": slowest_budget}
    with ExitStack() as resources:
        environment = resources.enter_context(private_ipc_environment(environment))

        # No instance yet: a call that needs one fails, and fails fast.
        result, elapsed = command(private, environment, "get_info")
        assert result.returncode != 0, "A call without a running instance succeeded"
        assert "No running CILogg instance" in result.stderr, result.stderr
        report["noInstanceMs"] = round(elapsed, 1)
        LOG.info("no_instance returncode=%s elapsed_ms=%.1f", result.returncode, elapsed)

        host_log = artifacts / "host.log"
        stream = resources.enter_context(host_log.open("w", encoding="utf-8"))
        host = subprocess.Popen([str(private), "--multi", "--new-session", "-d", "4", *logs],
                                env=environment, stdout=stream, stderr=stream)

        def stop_host() -> None:
            if host.poll() is None:
                command(private, environment, "close_cilogg")
            try:
                host.wait(timeout=20)
            except subprocess.TimeoutExpired:
                host.kill()
                host.wait(timeout=20)

        resources.callback(stop_host)
        wait_for_host(private, environment, host, host_log)

        # The client never creates a QGuiApplication: an unusable platform plugin is harmless.
        thin = dict(environment, QT_QPA_PLATFORM=MISSING_PLATFORM)
        # A regressed client aborts (or, on Windows, may show Qt's fatal-error box until the
        # timeout ends it); either way the call fails.
        try:
            result, elapsed = command(private, thin, "get_info", timeout=30)
        except subprocess.TimeoutExpired as error:
            raise AssertionError("A Commander call initialized the GUI (it hung without a Qt "
                                 "platform plugin)") from error
        assert result.returncode == 0, (
            "A Commander call initialized the GUI (it needed a Qt platform plugin): "
            + result.stderr)
        LOG.info("missing_platform_call elapsed_ms=%.1f", elapsed)

        timings = {}
        for action in ACTIONS:
            samples = []
            for _ in range(calls):
                result, elapsed = command(private, environment, action)
                assert result.returncode == 0, f"{action} failed: {result.stderr}"
                json.loads(result.stdout)
                samples.append(round(elapsed, 1))
            timings[action] = {"samplesMs": samples, "medianMs": statistics.median(samples),
                               "slowestMs": max(samples)}
            LOG.info("action=%s median_ms=%.1f slowest_ms=%.1f", action,
                     statistics.median(samples), max(samples))
        report["actions"] = timings
    (artifacts / "commander-latency.json").write_text(json.dumps(report, indent=2),
                                                      encoding="utf-8")
    for action, timing in timings.items():
        assert timing["medianMs"] <= median_budget, (
            f"{action}: median {timing['medianMs']} ms exceeds {median_budget} ms")
        assert timing["slowestMs"] <= slowest_budget, (
            f"{action}: slowest {timing['slowestMs']} ms exceeds {slowest_budget} ms")
    return report


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--executable", type=Path, required=True)
    parser.add_argument("--artifacts", type=Path, required=True)
    parser.add_argument("--calls", type=int, default=10)
    parser.add_argument("--median-budget-ms", type=float, default=800)
    parser.add_argument("--slowest-budget-ms", type=float, default=2000)
    arguments = parser.parse_args()
    logging.basicConfig(level=logging.INFO, format="%(asctime)s %(name)s %(message)s")
    report = run(arguments.executable, arguments.artifacts, arguments.calls,
                 arguments.median_budget_ms, arguments.slowest_budget_ms)
    print(json.dumps(report["actions"], indent=2))
    return 0


if __name__ == "__main__":
    sys.exit(main())
