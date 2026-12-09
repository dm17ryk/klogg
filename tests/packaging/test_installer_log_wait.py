"""#301: the Windows installer test reads the MCP server supervisor's log, which a slow runner may
not have written yet when the update ends. The helpers in installer_log_wait.ps1 must read a missing
or empty log as '' under Set-StrictMode -Version Latest, and must wait (boundedly) for a server
start, then watch a full window after it, instead of failing after a fixed 3 s.

Durations are measured inside PowerShell around the helper call, so PowerShell's own start-up time
does not count."""

import json
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

HERE = Path(__file__).resolve().parent
HELPERS = HERE / "installer_log_wait.ps1"
PWSH = shutil.which("pwsh")


def run_pwsh(script: str) -> dict:
    """Runs script after dot-sourcing the helpers under strict mode; it must print one JSON object."""
    command = (
        "$ErrorActionPreference = 'Stop'; Set-StrictMode -Version Latest; "
        f". '{HELPERS}'; {script}"
    )
    result = subprocess.run(
        [PWSH, "-NoProfile", "-NonInteractive", "-Command", command],
        capture_output=True, text=True, timeout=120, check=False,
    )
    if result.returncode != 0:
        raise AssertionError(f"pwsh failed ({result.returncode}):\n{result.stdout}\n{result.stderr}")
    return json.loads(result.stdout)


def timed_wait(log: Path, offset: int, minimum: float, deadline: float, writer: str = "") -> dict:
    """Wait-SupervisorStarts timed with a Stopwatch; writer, if given, is a script block body that a
    thread job runs at the same time (it appends to the log, $using:log)."""
    job = (f"$log = '{log}'; $job = Start-ThreadJob {{ {writer} }}; " if writer else "")
    return run_pwsh(
        job
        + "$clock = [Diagnostics.Stopwatch]::StartNew(); "
        + f"$w = Wait-SupervisorStarts '{log}' {offset} -minimumSeconds {minimum} "
        + f"-deadlineSeconds {deadline}; $seconds = $clock.Elapsed.TotalSeconds; "
        + ("Receive-Job $job -Wait -AutoRemoveJob | Out-Null; " if writer else "")
        + "@{ started = $w.Started; failed = $w.Failed; after = $w.After; seconds = $seconds } "
        + "| ConvertTo-Json -Compress"
    )


@unittest.skipUnless(PWSH, "PowerShell 7 (pwsh) is not installed")
class InstallerLogWaitTest(unittest.TestCase):
    def setUp(self):
        self.directory = tempfile.TemporaryDirectory()
        self.log = Path(self.directory.name) / "supervisor.log"

    def tearDown(self):
        self.directory.cleanup()

    def test_missing_and_empty_logs_read_as_empty_text(self):
        # The failure of #301: (Get-Content -Raw).Length on an empty file under strict mode.
        missing = run_pwsh(f"@{{ length = (Read-LogText '{self.log}').Length }} | ConvertTo-Json -Compress")
        self.assertEqual(missing["length"], 0)
        self.log.write_bytes(b"")
        empty = run_pwsh(f"@{{ length = (Read-LogText '{self.log}').Length }} | ConvertTo-Json -Compress")
        self.assertEqual(empty["length"], 0)
        self.log.write_bytes(b"a started b\n")
        text = run_pwsh(f"@{{ text = Read-LogText '{self.log}' }} | ConvertTo-Json -Compress")
        self.assertEqual(text["text"], "a started b\n")

    def test_an_offset_past_a_shorter_later_read_gives_empty_text(self):
        # #348: an earlier read of the log can be longer than a later one; slicing the later read
        # at the earlier length must give '' instead of throwing ArgumentOutOfRange.
        result = run_pwsh(
            "@{ inside = Get-LogTextSince 'abc started d' 4; at = Get-LogTextSince 'abc' 3; "
            "past = Get-LogTextSince 'abc' 10; negative = Get-LogTextSince 'abc' -1 } "
            "| ConvertTo-Json -Compress")
        self.assertEqual(result, {"inside": "started d", "at": "", "past": "", "negative": "abc"})

    def test_a_late_first_start_is_watched_for_the_full_window(self):
        # The first start comes 1 s into the watch, a start fails 1 s after it; with a 2 s window
        # the watch lasts until at least 3 s and sees the failure.
        self.log.write_bytes(b"")
        result = timed_wait(
            self.log, 0, minimum=2, deadline=30,
            writer="Start-Sleep -Seconds 1; "
                   "[IO.File]::AppendAllText($using:log, \"t1 server-1 started pid=1`n\"); "
                   "Start-Sleep -Seconds 1; "
                   "[IO.File]::AppendAllText($using:log, \"t2 server-2 start-failed error=5`n\")")
        self.assertEqual((result["started"], result["failed"]), (1, 1))
        self.assertGreaterEqual(result["seconds"], 2.9)
        self.assertLess(result["seconds"], 10)

    def test_a_first_start_just_before_the_deadline_still_gets_the_full_window(self):
        # The deadline (1 s) bounds only the wait for the first start: a start at 0.8 s is watched
        # for the whole 2 s window after it, and a failure at 2.3 s is counted.
        self.log.write_bytes(b"")
        result = timed_wait(
            self.log, 0, minimum=2, deadline=1,
            writer="Start-Sleep -Milliseconds 800; "
                   "[IO.File]::AppendAllText($using:log, \"t1 server-1 started pid=1`n\"); "
                   "Start-Sleep -Milliseconds 1500; "
                   "[IO.File]::AppendAllText($using:log, \"t2 server-2 start-failed error=5`n\")")
        self.assertEqual((result["started"], result["failed"]), (1, 1))
        self.assertGreaterEqual(result["seconds"], 2.7)
        self.assertLess(result["seconds"], 10)

    def test_counts_only_what_follows_the_offset_and_reports_failed_starts(self):
        before = b"t0 server-1 started pid=1\n"
        self.log.write_bytes(before + b"t2 server-2 start-failed error=5\nt3 server-2 started pid=3\n")
        result = timed_wait(self.log, len(before), minimum=0, deadline=5)
        self.assertEqual((result["started"], result["failed"]), (1, 1))

    def test_gives_up_at_the_deadline_when_no_server_starts(self):
        # A supervisor that never logs still fails the installer test, after the bounded wait, and
        # the wait ends at the deadline, not long after it.
        result = timed_wait(self.log, 0, minimum=0, deadline=2)
        self.assertEqual((result["started"], result["failed"], result["after"]), (0, 0, ""))
        self.assertGreaterEqual(result["seconds"], 2)
        self.assertLess(result["seconds"], 4)


if __name__ == "__main__":
    unittest.main()
