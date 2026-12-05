"""The plan package validator (plans/cilogg-workbench-2026-10-21/validate_plan.py) must fail on a
stale PACKAGE_SHA256.json entry, regenerate it with --update-hashes, and count ticked checkbox
steps as steps. Runs on a temporary copy of the package."""

import json
import re
import shutil
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

PACKAGE = Path(__file__).resolve().parents[2] / "plans" / "cilogg-workbench-2026-10-21"


def validate(root: Path, *extra: str) -> tuple[int, dict]:
    result = subprocess.run(
        [sys.executable, "-I", str(root / "validate_plan.py"), str(root), *extra],
        capture_output=True, text=True, check=False,
    )
    return result.returncode, json.loads(result.stdout)


class ValidatePlanTest(unittest.TestCase):
    def setUp(self):
        # A sibling of the package, so links out of it (../../docs/...) still resolve.
        self.directory = tempfile.TemporaryDirectory(prefix=".plan-test-", dir=PACKAGE.parent)
        self.root = Path(self.directory.name)
        shutil.copytree(PACKAGE, self.root, dirs_exist_ok=True,
                        ignore=shutil.ignore_patterns("__pycache__"))

    def tearDown(self):
        self.directory.cleanup()

    def task_file(self, task_id: str) -> Path:
        return self.root / "tasks" / f"{task_id}.md"

    def test_the_package_in_the_repository_is_valid(self):
        code, result = validate(self.root)
        self.assertEqual(result["issues"], [])
        self.assertEqual(code, 0)

    def test_a_changed_file_without_new_hashes_is_reported(self):
        # What happened to tasks/E16.md, R06.md and U16.md: edited, PACKAGE_SHA256.json not updated.
        task = self.task_file("E16")
        task.write_bytes(task.read_bytes() + b"\nA later note.\n")
        code, result = validate(self.root)
        self.assertEqual(code, 1)
        stale = [issue for issue in result["issues"]
                 if issue.startswith("Stale hash in PACKAGE_SHA256.json: tasks/E16.md (run ")]
        self.assertEqual(len(stale), 1)
        # The hint is runnable from anywhere: the validator's and the package's full paths.
        self.assertIn(str(self.root / "validate_plan.py"), stale[0])
        self.assertTrue(stale[0].endswith(f'"{self.root}" --update-hashes)'))

    def test_crlf_line_endings_are_read_as_the_lf_git_bytes(self):
        # A checkout that ignored .gitattributes is not reported stale.
        task = self.task_file("R06")
        task.write_bytes(task.read_bytes().replace(b"\n", b"\r\n"))
        code, result = validate(self.root)
        self.assertEqual((code, result["issues"]), (0, []))

    def test_a_nested_file_named_like_the_manifest_is_hashed(self):
        (self.root / "slices" / "PACKAGE_SHA256.json").write_bytes(b"{}\n")
        _, result = validate(self.root)
        self.assertIn("PACKAGE_SHA256.json does not list slices/PACKAGE_SHA256.json",
                      result["issues"])

    def test_a_symbolic_link_is_reported(self):
        link = self.root / "tasks" / "LINK.md"
        try:
            link.symlink_to(self.task_file("E16"))
        except OSError:
            self.skipTest("cannot create symbolic links here")
        _, result = validate(self.root)
        self.assertIn("Symbolic link in the package: tasks/LINK.md", result["issues"])

    def test_added_and_removed_files_are_reported(self):
        (self.root / "tasks" / "NEW.md").write_bytes(b"new\n")
        self.task_file("U16").unlink()
        _, result = validate(self.root)
        self.assertIn("PACKAGE_SHA256.json does not list tasks/NEW.md", result["issues"])
        self.assertIn("PACKAGE_SHA256.json lists a missing file tasks/U16.md", result["issues"])

    def test_update_hashes_rewrites_only_what_changed(self):
        before = (self.root / "PACKAGE_SHA256.json").read_bytes()
        task = self.task_file("R06")
        task.write_bytes(task.read_bytes() + b"\nA later note.\n")
        code, result = validate(self.root, "--update-hashes")
        self.assertEqual((code, result["issues"]), (0, []))
        after = (self.root / "PACKAGE_SHA256.json").read_bytes()
        changed = [line for line in after.decode().splitlines()
                   if line not in before.decode().splitlines()]
        self.assertEqual(len(changed), 1)
        self.assertIn('"tasks/R06.md"', changed[0])
        self.assertTrue(after.endswith(b"}\n"))

    def test_ticked_steps_still_count_as_checkable_steps(self):
        # E16 has 13 steps, 11 of them ticked: still a well-formed task.
        task = self.task_file("U16")
        text = task.read_text(encoding="utf-8")
        task.write_bytes(re.sub(r"^(\s*)- \[ \]", r"\1- [x]", text, flags=re.M).encode("utf-8"))
        _, result = validate(self.root, "--update-hashes")
        self.assertNotIn("Too few checkable steps U16", result["issues"])

    def test_a_task_with_fewer_than_three_steps_is_still_reported(self):
        task = self.task_file("U16")
        text = task.read_text(encoding="utf-8")
        steps = list(re.finditer(r"^\s*- \[[ xX]\].*$", text, flags=re.M))
        for step in reversed(steps[2:]):
            text = text[: step.start()] + text[step.end():]
        task.write_bytes(text.encode("utf-8"))
        _, result = validate(self.root, "--update-hashes")
        self.assertIn("Too few checkable steps U16", result["issues"])


if __name__ == "__main__":
    unittest.main()
