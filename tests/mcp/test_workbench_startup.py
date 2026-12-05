"""Readiness retries stay inside the existing host-startup deadline."""

import subprocess
import sys
import tempfile
import threading
import time
import unittest
from pathlib import Path
from unittest.mock import Mock, patch

import analysis_parity

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from fake_time import fake_time  # noqa: E402


class StartupTests(unittest.TestCase):
    def test_native_diagnostics_are_outside_watched_source_directories(self):
        with tempfile.TemporaryDirectory() as directory:
            artifacts = Path(directory) / "native"
            artifacts.mkdir()
            source = artifacts / "source.log"
            source.write_text("fixture\n", encoding="utf-8")
            host, server = analysis_parity.diagnostic_log_paths(artifacts)
            self.assertNotEqual(host.parent, source.parent)
            self.assertEqual(host.parent, server.parent)
            self.assertEqual(host.parent.parent, artifacts)
            self.assertTrue(host.parent.is_dir())
            for log in (host, server):
                log.write_text("diagnostic\n", encoding="utf-8")
            self.assertEqual(source.read_text(encoding="utf-8"), "fixture\n")

    def check(self, outcomes, budget=40, exited=False, during=None):
        self.assertTrue(callable(getattr(analysis_parity, "wait_for_commander", None)))
        now = [0.0]
        budgets = []
        self.observed_time = now
        self.observed_budgets = budgets
        host = Mock()
        host.poll.return_value = 1 if exited else None
        pending = iter(outcomes)

        def probe(arguments, **kwargs):
            self.assertIn("--require-running", arguments)
            budgets.append(kwargs["timeout"])
            result = next(pending)
            if result == "timeout":
                now[0] += kwargs["timeout"]
                raise subprocess.TimeoutExpired(arguments, kwargs["timeout"])
            return subprocess.CompletedProcess(arguments, result, b"{}", b"not ready")

        # Only this thread sees the fake time: a thread an earlier test left polling with
        # time.sleep advanced it (10.15 s for a 10 s probe, #312).
        with (
            patch.object(analysis_parity.subprocess, "run", side_effect=probe),
            fake_time(
                monotonic=lambda: now[0],
                sleep=lambda delay: now.__setitem__(0, now[0] + delay),
            ),
        ):
            if during:
                during()
            analysis_parity.wait_for_commander(Path("fixture.exe"), {}, host, budget)
            elapsed = now[0]
        return budgets, elapsed

    def test_timed_out_probe_can_recover_without_restarting_the_host(self):
        budgets, elapsed = self.check(["timeout", 0])
        self.assertEqual(budgets, [10, 10])
        self.assertEqual(elapsed, 10)

    def test_other_threads_sleeping_do_not_advance_the_fake_clock(self):
        # #312: a thread polling with time.sleep while the clock is patched must not move it.
        stop = threading.Event()
        slept = threading.Event()

        def poll():
            while not stop.is_set():
                time.sleep(0.05)
                slept.set()

        poller = threading.Thread(target=poll, daemon=True)

        def during():
            poller.start()
            self.assertTrue(slept.wait(5), "the polling thread never slept")

        try:
            budgets, elapsed = self.check(["timeout", 0], during=during)
        finally:
            stop.set()
            poller.join(5)
        self.assertEqual(budgets, [10, 10])
        self.assertEqual(elapsed, 10)

    def test_probe_retries_cannot_extend_the_existing_startup_deadline(self):
        with self.assertRaisesRegex(AssertionError, "startup deadline"):
            self.check(["timeout", "timeout", "timeout"], budget=25)
        self.assertEqual(self.observed_budgets, [10, 10, 5])
        self.assertEqual(self.observed_time, [25])

    def test_exited_host_fails_before_starting_another_probe(self):
        with self.assertRaisesRegex(AssertionError, "host exited"):
            self.check([], exited=True)


if __name__ == "__main__":
    unittest.main()
