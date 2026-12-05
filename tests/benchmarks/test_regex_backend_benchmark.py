"""Regex backend benchmark (#260): corpus, alternating timed runs, output oracle and table."""

import json
import sys
import tempfile
import textwrap
import unittest
from pathlib import Path
from types import SimpleNamespace

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "scripts/benchmarks"))
import regex_backend_benchmark as bench

# A stand-in for cilogg_grep: prints the lines containing the last -e pattern (as a literal), or
# with LIE set prints one line too many, so the old/new output oracle can be checked.
FAKE_GREP = textwrap.dedent(
    """
    import os, re, sys
    args = sys.argv[1:]
    pattern = args[args.index("-e") + 1]
    with open(args[-1], encoding="ascii") as log:
        hits = [line for line in log if pattern in line]
    if os.environ.get("LIE") == os.path.basename(__file__):
        hits.append("extra\\n")
    if os.environ.get("SWAP") == os.path.basename(__file__):
        hits = ["different\\n"] + hits[1:] if hits else ["different\\n"]
    sys.stdout.write("".join(hits))
    """
)


class RegexBackendBenchmarkTest(unittest.TestCase):
    def setUp(self):
        self.directory = tempfile.TemporaryDirectory()
        self.root = Path(self.directory.name)
        self.log = self.root / "bench.log"
        bench.generate(self.log, 500, seed=260)
        for name in ("old.py", "new.py"):
            (self.root / name).write_text(FAKE_GREP, encoding="utf-8")

    def tearDown(self):
        self.directory.cleanup()

    def options(self, **overrides):
        values = dict(old=str(self.root / "old.py"), new=str(self.root / "new.py"),
                      log=str(self.log), rounds=3, label="test-platform",
                      output=str(self.root / "result.json"))
        values.update(overrides)
        return SimpleNamespace(**values)

    def test_generated_log_is_deterministic(self):
        again = self.root / "again.log"
        bench.generate(again, 500, seed=260)
        self.assertEqual(self.log.read_bytes(), again.read_bytes())
        self.assertEqual(len(self.log.read_text(encoding="ascii").splitlines()), 500)

    def test_run_records_every_round_for_both_builds(self):
        bench.run(self.options())
        result = json.loads((self.root / "result.json").read_text(encoding="utf-8"))
        self.assertEqual(result["label"], "test-platform")
        self.assertEqual(len(result["cases"]), len(bench.CASES))
        for case in result["cases"]:
            self.assertEqual(len(case["old"]), 3)
            self.assertEqual(len(case["new"]), 3)
        literal = next(case for case in result["cases"] if case["name"] == "no-match literal")
        self.assertEqual(literal["outputLines"], 0)
        literal_pattern = dict(bench.CASES)["literal"][-1]
        expected = sum(literal_pattern in line for line in self.log.read_text().splitlines())
        literal = next(case for case in result["cases"] if case["name"] == "literal")
        self.assertEqual(literal["outputLines"], expected)
        self.assertEqual(len(literal["outputSha256"]), 64)

    def assert_run_rejected(self, variable):
        import os
        os.environ[variable] = "new.py"
        try:
            with self.assertRaisesRegex(RuntimeError, "or different lines"):
                bench.run(self.options())
        finally:
            del os.environ[variable]

    def test_builds_printing_more_lines_fail_the_run(self):
        self.assert_run_rejected("LIE")

    def test_builds_printing_other_lines_of_the_same_count_fail_the_run(self):
        self.assert_run_rejected("SWAP")

    def test_a_build_that_cannot_start_reports_its_error_output(self):
        # #293: a missing shared library made cilogg_grep exit 127, and the log only showed
        # the code. The error now carries what the build printed on stderr.
        broken = self.root / "broken.py"
        broken.write_text(
            "import sys\n"
            "sys.stderr.write('cilogg_grep: error while loading shared libraries: "
            "libOpenGL.so.0: cannot open shared object file\\n')\n"
            "sys.exit(127)\n",
            encoding="utf-8",
        )
        with self.assertRaisesRegex(RuntimeError, r"exited with 127[\s\S]*libOpenGL\.so\.0"):
            bench.run(self.options(old=str(broken)))

    def test_report_shows_median_spread_and_change(self):
        result = {
            "label": "linux-x64", "rounds": 3, "log": {"bytes": 2_000_000},
            "cases": [{"name": "literal", "outputLines": 7,
                       "old": [1.0, 2.0, 3.0], "new": [1.5, 1.0, 0.5]}],
        }
        path = self.root / "r.json"
        path.write_text(json.dumps(result), encoding="utf-8")
        from contextlib import redirect_stdout
        from io import StringIO
        out = StringIO()
        with redirect_stdout(out):
            bench.report([str(path)])
        row = next(line for line in out.getvalue().splitlines() if "literal" in line)
        self.assertIn("| 2.000 (1.000-3.000) | 1.000 (0.500-1.500) | -50.0% |", row)


if __name__ == "__main__":
    unittest.main()
