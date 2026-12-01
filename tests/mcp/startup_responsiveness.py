"""Gate for dm17ryk/klogg#246: the splash covers startup and the main window appears responsive.

Starts an isolated host (private runtime copy and settings) that restores a session with several
tabs and a large active highlighter set. Its top-level windows are sampled from launch:

* while the splash screen is up, no main window may be visible (shown windows stay transparent
  behind the splash until startup is complete);
* once the main window appears, its GUI thread must answer window messages within a budget for
  the whole watch period (no "(Not Responding)" window after the splash);
* the time from launch to a responsive main window is reported.

Windows only (native platform). Uses only the Python standard library.
"""

import argparse
import ctypes
from ctypes import wintypes
import json
import logging
import os
from pathlib import Path
import subprocess
import sys
import threading
import time
import uuid

from parity_payload import prepare_payload

LOG = logging.getLogger("startup.responsiveness")
TABS = 4
LINES_PER_TAB = 100000
HIGHLIGHTERS = 40
WS_CAPTION = 0x00C00000
WS_EX_LAYERED = 0x00080000
WS_EX_TOPMOST = 0x00000008
GWL_STYLE = -16
GWL_EXSTYLE = -20
WM_NULL = 0x0000
SMTO_ABORTIFHUNG = 0x0002

user32 = ctypes.WinDLL("user32", use_last_error=True) if os.name == "nt" else None
if user32 is not None:
    user32.SendMessageTimeoutW.argtypes = [wintypes.HWND, wintypes.UINT, wintypes.WPARAM,
                                           wintypes.LPARAM, wintypes.UINT, wintypes.UINT,
                                           ctypes.POINTER(ctypes.c_size_t)]
    user32.SendMessageTimeoutW.restype = ctypes.c_ssize_t
    user32.GetWindowLongW.argtypes = [wintypes.HWND, ctypes.c_int]
    user32.GetLayeredWindowAttributes.argtypes = [wintypes.HWND, ctypes.c_void_p,
                                                  ctypes.c_void_p, ctypes.c_void_p]
    user32.GetWindowThreadProcessId.argtypes = [wintypes.HWND, ctypes.POINTER(wintypes.DWORD)]
    user32.IsWindowVisible.argtypes = [wintypes.HWND]


def seed_profile(payload: Path, artifacts: Path) -> None:
    """A session with TABS log files and HIGHLIGHTERS active case-insensitive highlighters."""
    logs = artifacts / "logs"
    logs.mkdir(exist_ok=True)
    session = ["[General]", "version=2", "", "[Window]", "version=2", r"windows\size=1",
               r"windows\1\id=" + json.dumps("StartupGate"),
               r"windows\1\OpenFiles\version=2",
               rf"windows\1\OpenFiles\openFiles\size={TABS}"]
    for index in range(TABS):
        log = logs / f"tab-{index}.log"
        with log.open("w", encoding="utf-8") as output:
            for line in range(LINES_PER_TAB):
                output.write(f"2026-11-30 12:00:{line % 60:02d} module{line % 17} "
                             f"event {line} of tab {index} status=OK value={line * 7}\n")
        session.append(rf"windows\1\OpenFiles\openFiles\{index + 1}\fileName="
                       + json.dumps(log.as_posix()))
    (payload / "cilogg_session.conf").write_text("\n".join(session) + "\n", encoding="utf-8")

    set_id = uuid.uuid4().hex
    config = ["[General]", "version=1", "versionchecker.enabled=false", "loadLastSession=true",
              "", "[HighlighterSetCollection]", "version=2",
              r"sets\size=1", r"sets\1\HighlighterSet\version=3",
              r"sets\1\HighlighterSet\name=Startup gate",
              rf"sets\1\HighlighterSet\id={set_id}",
              rf"sets\1\HighlighterSet\highlighters\size={HIGHLIGHTERS}",
              f"active_sets={set_id}"]
    for index in range(HIGHLIGHTERS):
        prefix = rf"sets\1\HighlighterSet\highlighters\{index + 1}"
        pattern = rf"(word{index}|module{index % 17})\w*\s+(event|status)\W+\d{{1,6}}"
        if index == 0:
            # Shaped like a field user's highlighter (a run of Unicode word classes) whose set
            # took seconds to compile on the GUI thread there.
            pattern = r"(EHCP)|(#" + r"\w" * 25 + ")"
        config += [f"{prefix}\\regexp={pattern}", f"{prefix}\\ignore_case=true",
                   f"{prefix}\\match_only=false", f"{prefix}\\use_regex=true",
                   f"{prefix}\\variate_colors=false", f"{prefix}\\color_variance=15",
                   f"{prefix}\\fore_colour=#ff000000", f"{prefix}\\back_colour=#ffffff00"]
    (payload / "cilogg.conf").write_text("\n".join(config) + "\n", encoding="utf-8")


def top_level_windows(pid: int) -> list:
    """(hwnd, has caption, topmost, alpha) of the visible top-level windows of `pid`."""
    found = []
    callback_type = ctypes.WINFUNCTYPE(wintypes.BOOL, wintypes.HWND, wintypes.LPARAM)

    def visit(hwnd, _):
        owner = wintypes.DWORD()
        user32.GetWindowThreadProcessId(hwnd, ctypes.byref(owner))
        if owner.value == pid and user32.IsWindowVisible(hwnd):
            style = user32.GetWindowLongW(hwnd, GWL_STYLE)
            extended = user32.GetWindowLongW(hwnd, GWL_EXSTYLE)
            alpha = 255
            if extended & WS_EX_LAYERED:
                value, flags = ctypes.c_ubyte(), wintypes.DWORD()
                if user32.GetLayeredWindowAttributes(hwnd, None, ctypes.byref(value),
                                                     ctypes.byref(flags)) and flags.value & 0x2:
                    alpha = value.value
            found.append((hwnd, bool(style & WS_CAPTION), bool(extended & WS_EX_TOPMOST), alpha))
        return True

    user32.EnumWindows(callback_type(visit), 0)
    return found


def message_latency_ms(hwnd, timeout_ms: int) -> float:
    result = ctypes.c_size_t()
    started = time.perf_counter()
    ok = user32.SendMessageTimeoutW(hwnd, WM_NULL, 0, 0, SMTO_ABORTIFHUNG, timeout_ms,
                                    ctypes.byref(result))
    elapsed = (time.perf_counter() - started) * 1000
    return elapsed if ok else max(elapsed, float(timeout_ms))


def run(executable: Path, artifacts: Path, watch_seconds: float, latency_budget_ms: float,
        startup_timeout: float) -> dict:
    artifacts.mkdir(parents=True, exist_ok=True)
    payload, private = prepare_payload(executable, artifacts)
    seed_profile(payload, artifacts)
    settings = artifacts / "settings"
    settings.mkdir(exist_ok=True)
    environment = dict(os.environ, CILOGG_AUTOMATION="0", APPDATA=str(settings),
                       LOCALAPPDATA=str(settings))
    environment.pop("QT_QPA_PLATFORM", None)
    report = {"tabs": TABS, "highlighters": HIGHLIGHTERS, "latencyBudgetMs": latency_budget_ms}
    host_log = artifacts / "host.log"
    with host_log.open("w", encoding="utf-8") as stream:
        started = time.monotonic()
        host = subprocess.Popen([str(private), "-d", "4"], env=environment, stdout=stream,
                                stderr=stream)
        try:
            violations = []
            previous_violation = False
            splash_seen = None
            revealed = None
            main = None
            deadline = started + startup_timeout
            while revealed is None:
                assert host.poll() is None, f"Host exited during startup; see {host_log}"
                assert time.monotonic() < deadline, "No main window appeared within the timeout"
                windows = top_level_windows(host.pid)
                splash_up = any(not caption and topmost for _, caption, topmost, _ in windows)
                shown = [w for w in windows if w[1] and w[3] > 0]
                now = round(time.monotonic() - started, 2)
                if splash_up and splash_seen is None:
                    splash_seen = now
                # Two samples in a row: a window may be visible for an instant before its
                # opacity applies.
                violating = bool(splash_up and shown)
                if violating and previous_violation:
                    violations.append(now)
                previous_violation = violating
                if shown and not splash_up:
                    revealed, main = now, shown[0][0]
                time.sleep(0.05)
            report.update(splashShownS=splash_seen, mainWindowShownS=revealed,
                          shownWhileSplashUpS=violations[:20])
            LOG.info("splash_shown=%s main_window_shown=%s shown_during_splash=%d", splash_seen,
                     revealed, len(violations))

            latencies = []
            watch_end = time.monotonic() + watch_seconds
            while time.monotonic() < watch_end:
                assert host.poll() is None, f"Host exited after startup; see {host_log}"
                latency = message_latency_ms(main, int(max(latency_budget_ms * 3, 3000)))
                latencies.append((round(time.monotonic() - started, 2), round(latency, 1)))
                time.sleep(0.05)
            slowest = max(latency for _, latency in latencies)
            report.update(slowestMessageMs=slowest, samples=len(latencies),
                          slowSamples=[s for s in latencies if s[1] > latency_budget_ms][:20])
            LOG.info("watch_seconds=%s samples=%d slowest_ms=%.1f", watch_seconds,
                     len(latencies), slowest)
        finally:
            if host.poll() is None:
                subprocess.run([str(private), "command", "--action", "close_cilogg"],
                               env=environment, capture_output=True, timeout=60)
                try:
                    host.wait(timeout=30)
                except subprocess.TimeoutExpired:
                    host.kill()
                    host.wait(timeout=30)
    (artifacts / "startup-responsiveness.json").write_text(json.dumps(report, indent=2),
                                                           encoding="utf-8")
    assert splash_seen is not None, "The splash screen was never seen during startup"
    assert not violations, (
        f"A main window was visible while the splash screen was up (at {violations[:5]} s)")
    assert slowest <= latency_budget_ms, (
        f"The main window did not answer for {slowest:.0f} ms after the splash closed "
        f"(budget {latency_budget_ms:.0f} ms): {report['slowSamples']}")
    return report


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--executable", type=Path, required=True)
    parser.add_argument("--artifacts", type=Path, required=True)
    parser.add_argument("--watch-seconds", type=float, default=10)
    parser.add_argument("--latency-budget-ms", type=float, default=1000)
    parser.add_argument("--startup-timeout", type=float, default=180)
    arguments = parser.parse_args()
    if os.name != "nt":
        print("startup_responsiveness.py needs the native Windows platform", file=sys.stderr)
        return 2
    logging.basicConfig(level=logging.INFO, format="%(asctime)s %(name)s %(message)s")
    report = run(arguments.executable, arguments.artifacts, arguments.watch_seconds,
                 arguments.latency_budget_ms, arguments.startup_timeout)
    print(json.dumps({key: value for key, value in report.items() if key != "slowSamples"},
                     indent=2))
    return 0


if __name__ == "__main__":
    sys.exit(main())
