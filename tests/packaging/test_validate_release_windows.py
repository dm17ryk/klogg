import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[2]
VALIDATOR = ROOT / "scripts" / "validate_release_windows.ps1"


@unittest.skipUnless(shutil.which("pwsh"), "PowerShell is required")
class WindowsReleaseValidation(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.root = Path(self.temp.name)
        self.payload = self.root / "payload"
        for name in ("cilogg.exe", "Qt6Sql.dll", "sqldrivers/qsqlite.dll",
                     "python_runtime/klogg/__init__.py", "platforms/qwindows.dll",
                     "Uninstall.exe"):
            path = self.payload / name
            path.parent.mkdir(parents=True, exist_ok=True)
            path.touch()
        for name in ("adb-logcat", "syslog-server"):
            destination = self.payload / "plugins" / name
            shutil.copytree(ROOT / "plugins" / "examples" / name, destination)
            shutil.copy2(ROOT / "plugins" / "sdk" / "python" / "cilogg_plugin.py", destination)

    def package(self, arch, suffix="qt6"):
        directory = self.root / f"packages-windows-{arch}-{suffix}"
        directory.mkdir()
        (directory / f"{arch}-portable.zip").touch()
        (directory / f"{arch}-setup.exe").touch()
        return directory

    def validate(self, arch, fail_install=False):
        command = r"""
function 7z {
    $destination = ($args | Where-Object { $_ -like '-o*' }).Substring(2)
    Get-ChildItem -LiteralPath $env:PAYLOAD | Copy-Item -Destination $destination -Recurse
    $global:LASTEXITCODE = 0
}
function Start-Process {
    param($FilePath, $ArgumentList, [switch]$Wait, [switch]$PassThru)
    Add-Content -LiteralPath $env:PROCESSES -Value $FilePath
    if ($PassThru) {
        $destination = ($ArgumentList | Where-Object { $_ -like '/D=*' }).Substring(3)
        if ($env:FAIL_INSTALL -eq '1') {
            Set-Content -LiteralPath (Join-Path $destination 'cilogg-installer.log') -Value 'helper failed'
            return [pscustomobject]@{ ExitCode = 5 }
        }
        Get-ChildItem -LiteralPath $env:PAYLOAD | Copy-Item -Destination $destination -Recurse
        return [pscustomobject]@{ ExitCode = 0 }
    }
}
& $env:VALIDATOR -Architecture $env:ARCH
"""
        env = dict(os.environ, RUNNER_TEMP=str(self.root), PAYLOAD=str(self.payload),
                   PROCESSES=str(self.root / "processes.txt"), VALIDATOR=str(VALIDATOR),
                   ARCH=arch, FAIL_INSTALL="1" if fail_install else "0")
        return subprocess.run(["pwsh", "-NoProfile", "-NonInteractive", "-Command", command],
                              cwd=self.root, env=env, capture_output=True, text=True)

    def test_selects_each_architecture_and_validates_all_matching_packages(self):
        self.package("x64")
        self.package("x64", "other")
        self.package("arm64")
        for arch in ("x64", "arm64"):
            with self.subTest(arch=arch):
                processes = self.root / "processes.txt"
                processes.unlink(missing_ok=True)
                result = self.validate(arch)
                self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
                lines = processes.read_text().splitlines()
                installers = [line for line in lines if line.endswith("-setup.exe")]
                self.assertEqual(len(installers), 2 if arch == "x64" else 1)
                self.assertTrue(all(f"packages-windows-{arch}-" in line for line in installers))
                self.assertEqual(len(lines), 2 * len(installers))

    def test_missing_architecture_fails(self):
        self.package("x64")
        result = self.validate("arm64")
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("No Windows arm64 package directories found", result.stderr)

    def test_installer_failure_reports_log(self):
        self.package("arm64")
        result = self.validate("arm64", fail_install=True)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("helper failed", result.stdout)
        self.assertIn("exit code 5", result.stderr)


if __name__ == "__main__":
    unittest.main()
