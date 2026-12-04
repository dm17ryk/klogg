"""Compare the regex backend (Hyperscan / Vectorscan) of two CILogg builds (#260).

Runs cilogg_grep, which indexes a file and runs the same search as the CILogg filter, on a
generated log with several pattern kinds. Old and new builds alternate within each round so
runner drift affects both equally. Reports the median and spread (min-max) of the wall time per
case and the median change.

  regex_backend_benchmark.py generate --output log.txt --rows 2000000
  regex_backend_benchmark.py run --old OLD_GREP --new NEW_GREP --log log.txt --rounds 7 \
      --label linux-x64-hyperscan --output result.json
  regex_backend_benchmark.py report result1.json [result2.json ...] > table.md
"""

import argparse
import hashlib
import json
import os
import platform
import random
import statistics
import subprocess
import sys
import time
from pathlib import Path

# (name, cilogg_grep arguments before the file). Each kind stresses a different engine path.
# The patterns are selective (at most a few percent of the lines) so that the scan, not printing
# the matches, dominates the time.
CASES = [
    ("literal", ["-e", " ERROR auth: read failed: eof"]),
    ("no-match literal", ["-e", "WORKBENCH_NO_SUCH_TOKEN"]),
    ("alternation", ["-e", "cache (failed|pending) for key k99"]),
    ("character classes", ["-e", r"user=[a-j]{6}0[0-9] id=[0-9]{7} "]),
    ("anchored", ["-e", r"^2026-11-0[1-3] 0[0-2]:[0-9:.]+ WARN "]),
    ("whole word", ["-w", "-e", "unreachable"]),
    ("dot-star", ["-e", "connect.*port 80[0-9][0-9].*closed"]),
]

LEVELS = ["INFO", "INFO", "INFO", "DEBUG", "WARN", "ERROR"]
COMPONENTS = ["net", "db", "auth", "ui", "scheduler", "cache", "io"]
MESSAGES = [
    "connect to {host} port {port} {state}",
    "user={user} id={id} session {sid} {state}",
    "request {sid} took {ms} ms",
    "read failed: {err}",
    "cache {state} for key k{id}",
]
ERRORS = ["timeout", "connection refused", "reset by peer", "host unreachable", "eof"]
STATES = ["opened", "closed", "pending", "ok", "failed"]


def generate(path, rows, seed):
    rng = random.Random(seed)
    with open(path, "w", encoding="ascii", newline="\n") as out:
        for row in range(rows):
            level = rng.choice(LEVELS)
            message = rng.choice(MESSAGES).format(
                host=f"10.0.{rng.randrange(256)}.{rng.randrange(256)}",
                port=rng.randrange(1, 65536),
                state=rng.choice(STATES),
                user="".join(rng.choice("abcdefghij") for _ in range(6)) + f"{rng.randrange(100):02d}",
                id=rng.randrange(10**7),
                sid=f"{rng.getrandbits(32):08x}",
                ms=rng.randrange(5000),
                err=rng.choice(ERRORS),
            )
            out.write(
                f"2026-11-{1 + row % 28:02d} {row % 24:02d}:{row % 60:02d}:{row % 60:02d}."
                f"{row % 1000:03d} {level} {rng.choice(COMPONENTS)}: {message}\n"
            )


def command_for(grep):
    """A .py stand-in (tests) runs through this Python, anything else directly."""
    grep = Path(grep)
    return [sys.executable, str(grep)] if grep.suffix.lower() == ".py" else [str(grep)]


def check_output(grep, args, log):
    """Untimed run: (line count, SHA-256) of what the build prints for the case."""
    result = subprocess.run(
        [*command_for(grep), *args, str(log)],
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        check=False,
    )
    if result.returncode != 0:
        # The tail of stderr says why (e.g. a shared library the loader could not find, #293).
        errors = result.stderr.decode("utf-8", "replace").strip()[-2000:]
        raise RuntimeError(
            f"{grep} {' '.join(args)} exited with {result.returncode}"
            + (f":\n{errors}" if errors else "")
        )
    return result.stdout.count(b"\n"), hashlib.sha256(result.stdout).hexdigest()


def time_case(grep, args, log):
    """Timed run with the output discarded, so printing matches is not measured."""
    started = time.perf_counter()
    result = subprocess.run(
        [*command_for(grep), *args, str(log)],
        stdout=subprocess.DEVNULL,
        stderr=subprocess.DEVNULL,
        check=False,
    )
    elapsed = time.perf_counter() - started
    if result.returncode != 0:
        raise RuntimeError(f"{grep} {' '.join(args)} exited with {result.returncode}")
    return elapsed


def run(options):
    builds = {"old": Path(options.old), "new": Path(options.new)}
    samples = {name: {"old": [], "new": []} for name, _ in CASES}
    outputs = {name: {} for name, _ in CASES}
    # One untimed run per build and case: it warms the file cache and the dynamic loader, and
    # both builds must print exactly the same lines (content, not only the count).
    for name, args in CASES:
        for side, grep in builds.items():
            outputs[name][side] = check_output(grep, args, options.log)
        if outputs[name]["old"] != outputs[name]["new"]:
            raise RuntimeError(
                f"{name}: old printed {outputs[name]['old'][0]} lines, "
                f"new {outputs[name]['new'][0]}, or different lines"
            )
    for round_index in range(options.rounds):
        order = ["old", "new"] if round_index % 2 == 0 else ["new", "old"]
        for name, args in CASES:
            for side in order:
                samples[name][side].append(time_case(builds[side], args, options.log))
    matches = {name: {"old": outputs[name]["old"][0]} for name in outputs}
    result = {
        "label": options.label,
        "machine": {"system": platform.system(), "machine": platform.machine(),
                    "cpus": os.cpu_count()},
        "log": {"path": str(options.log), "bytes": Path(options.log).stat().st_size},
        "rounds": options.rounds,
        "cases": [
            {"name": name, "args": args, "outputLines": matches[name]["old"],
             "outputSha256": outputs[name]["old"][1],
             "old": samples[name]["old"], "new": samples[name]["new"]}
            for name, args in CASES
        ],
    }
    Path(options.output).write_text(json.dumps(result, indent=2), encoding="utf-8")


def report(paths):
    lines = [
        "| Platform | Case | Output lines | Old median s (min-max) | New median s (min-max) | Change |",
        "|---|---|---:|---:|---:|---:|",
    ]
    for path in paths:
        result = json.loads(Path(path).read_text(encoding="utf-8"))
        for case in result["cases"]:
            old, new = statistics.median(case["old"]), statistics.median(case["new"])
            change = (new - old) / old * 100 if old else 0.0
            lines.append(
                f"| {result['label']} | {case['name']} | {case['outputLines']} "
                f"| {old:.3f} ({min(case['old']):.3f}-{max(case['old']):.3f}) "
                f"| {new:.3f} ({min(case['new']):.3f}-{max(case['new']):.3f}) "
                f"| {change:+.1f}% |"
            )
        lines.append("")
    first = json.loads(Path(paths[0]).read_text(encoding="utf-8")) if paths else None
    if first:
        lines.append(
            f"{first['rounds']} rounds per case and build (old and new alternate), after one "
            f"untimed run that checks both builds print the same lines; log of "
            f"{first['log']['bytes'] / 1e6:.0f} MB. Wall time of cilogg_grep (indexing plus "
            "search) with its output discarded; the no-match case shows the indexing floor."
        )
    print("\n".join(lines))


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    commands = parser.add_subparsers(dest="command", required=True)
    gen = commands.add_parser("generate")
    gen.add_argument("--output", required=True)
    gen.add_argument("--rows", type=int, default=2_000_000)
    gen.add_argument("--seed", type=int, default=260)
    bench = commands.add_parser("run")
    bench.add_argument("--old", required=True)
    bench.add_argument("--new", required=True)
    bench.add_argument("--log", required=True)
    bench.add_argument("--rounds", type=int, default=7)
    bench.add_argument("--label", required=True)
    bench.add_argument("--output", required=True)
    rep = commands.add_parser("report")
    rep.add_argument("results", nargs="+")
    options = parser.parse_args()
    if options.command == "generate":
        generate(options.output, options.rows, options.seed)
    elif options.command == "run":
        if options.rounds < 3:
            parser.error("--rounds must be at least 3 for a median and spread")
        run(options)
    else:
        report(options.results)
    return 0


if __name__ == "__main__":
    sys.exit(main())
