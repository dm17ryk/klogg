"""#301: the Windows installer test reads the MCP server supervisor's log, which a slow runner may
not have written yet when the update ends. The helpers in installer_log_wait.ps1 must read a missing
or empty log as '' under Set-StrictMode -Version Latest, and must wait (boundedly) for a server
start instead of failing after a fixed 3 s."""

import json
import shutil
import subprocess
import tempfile
import threading
import time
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
        self.log.write_text("", encoding="utf-8")
        empty = run_pwsh(f"@{{ length = (Read-LogText '{self.log}').Length }} | ConvertTo-Json -Compress")
        self.assertEqual(empty["length"], 0)
        self.log.write_bytes(b"a started b\n")
        text = run_pwsh(f"@{{ text = Read-LogText '{self.log}' }} | ConvertTo-Json -Compress")
        self.assertEqual(text["text"], "a started b\n")

    def test_a_late_first_start_is_watched_for_the_full_window(self):
        # The first start comes late (about 3 s in), and a start fails 1 s after it. The watch must
        # last the full 2 s window after that first start and see the failure, not return at once.
        self.log.write_bytes(b"")

        def write_late():
            time.sleep(3)
            with self.log.open("ab") as log:
                log.write(b"t1 server-1 started pid=1\n")
            time.sleep(1)
            with self.log.open("ab") as log:
                log.write(b"t2 server-2 start-failed error=5\n")

        writer = threading.Thread(target=write_late)
        writer.start()
        began = time.monotonic()
        result = run_pwsh(
            f"$w = Wait-SupervisorStarts '{self.log}' 0 -minimumSeconds 2 -deadlineSeconds 30; "
            "@{ started = $w.Started; failed = $w.Failed } | ConvertTo-Json -Compress"
        )
        writer.join()
        self.assertEqual(result, {"started": 1, "failed": 1})
        self.assertLess(time.monotonic() - began, 25)

    def test_counts_only_what_follows_the_offset_and_reports_failed_starts(self):
        before = "t0 server-1 started pid=1\n"
        self.log.write_text(before + "t2 server-2 start-failed error=5\nt3 server-2 started pid=3\n",
                            encoding="utf-8")
        result = run_pwsh(
            f"$w = Wait-SupervisorStarts '{self.log}' {len(before)} -minimumSeconds 0 -deadlineSeconds 5; "
            "@{ started = $w.Started; failed = $w.Failed } | ConvertTo-Json -Compress"
        )
        self.assertEqual(result, {"started": 1, "failed": 1})

    def test_gives_up_at_the_deadline_when_no_server_starts(self):
        # A supervisor that never logs still fails the installer test, after the bounded wait.
        began = time.monotonic()
        result = run_pwsh(
            f"$w = Wait-SupervisorStarts '{self.log}' 0 -minimumSeconds 0 -deadlineSeconds 2; "
            "@{ started = $w.Started; failed = $w.Failed; after = $w.After } | ConvertTo-Json -Compress"
        )
        self.assertEqual(result, {"started": 0, "failed": 0, "after": ""})
        self.assertGreaterEqual(time.monotonic() - began, 2)


if __name__ == "__main__":
    unittest.main()
