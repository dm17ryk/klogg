"""Exercise analysis through public CLI and native MCP against an isolated host.

Uses only the Python standard library. The host uses its own runtime directory
and portable settings; only processes created here are terminated.
"""

import argparse
from contextlib import ExitStack
import json
import logging
import os
from pathlib import Path
import queue
import subprocess
import sys
import threading
import time
import uuid
from typing import Optional

from workbench_contracts import require_operations
from parity_payload import prepare_payload, private_ipc_environment

LOG = logging.getLogger("analysis.parity")


def diagnostic_log_paths(artifacts: Path):
    """Keep writes out of the source directory watched by the native host.

    Native source watches are nonrecursive. A log alongside an opened fixture
    feeds watcher debug messages back into the same watch, starving Commander.
    """
    directory = artifacts / "diagnostics"
    directory.mkdir(exist_ok=True)
    LOG.info("diagnostics_directory path=%s source_directory=%s", directory, artifacts)
    return directory / "host.log", directory / "mcp.log"


# F01h2: one uint64 column for the named group `value` and one string column for the optional
# group, which is absent on every line of the fixture.
CAPTURE_DATASET = {"schemaVersion": 1, "subpattern": 0, "captures": [
    {"capture": "value", "fieldId": "value", "name": "Value", "type": "uint64"},
    {"capture": "optional", "fieldId": "optional", "name": "Optional", "type": "string"},
]}


def canonical(value) -> str:
    """JSON text with sorted keys and no spacing: the only freedom JSON leaves an encoder.

    Integers and floats stay distinct (1 is not 1.0), as do strings and numbers.
    """
    return json.dumps(value, ensure_ascii=False, sort_keys=True, separators=(",", ":"))


def typed_dataset_parity(cli, command, job: str, artifacts: Path) -> None:
    """describe_dataset and typed get_analysis_results through the CLI and native MCP (F01h2).

    For one job each request gives the same payload through both transports, success or
    error. A typed cursor (an object, so both take the request as analysis JSON) issued
    through one transport pages through the other.
    """
    def both(action: str, request: dict, success=True) -> dict:
        through_cli = cli(action, "--analysis-json", json.dumps(request, ensure_ascii=False),
                          success=success)
        through_mcp = command(action, {"analysis_json": request}, success=success)
        assert canonical(through_cli) == canonical(through_mcp), (action, through_cli, through_mcp)
        return through_cli

    descriptor = both("describe_dataset", {"jobId": job, "dataset": CAPTURE_DATASET})
    # Not only equal through both transports: the descriptor of this finished job and spec.
    assert descriptor["state"] == "complete", descriptor
    fields = [column["fieldId"] for column in descriptor["schema"]["columns"]]
    assert len(fields) == 4 and fields[2:] == ["value", "optional"], fields
    whole = both("get_analysis_results", {"jobId": job, "dataset": CAPTURE_DATASET})
    assert "nextCursor" not in whole and [row["rowId"] for row in whole["rows"]] == ["0", "1", "2"], whole
    # One row per page, alternating the transport that carries the cursor.
    pages = []
    request = {"jobId": job, "dataset": CAPTURE_DATASET, "pageSize": 1}
    while True:
        assert len(pages) < 4, "Typed pagination did not end"
        if len(pages) % 2:
            page = cli("get_analysis_results", "--analysis-json", json.dumps(request, ensure_ascii=False))
        else:
            page = command("get_analysis_results", {"analysis_json": request})
        pages.append(page)
        if "nextCursor" not in page:
            break
        request = dict(request, cursor=page["nextCursor"])
    assert [row for page in pages for row in page["rows"]] == whole["rows"], (pages, whole)
    assert "schema" in pages[0] and all("schema" not in page for page in pages[1:]), pages
    # Cursor failures and spec errors are the same typed errors through both transports.
    cursor = pages[0]["nextCursor"]
    other = dict(CAPTURE_DATASET, subpattern=1)
    stale = both("get_analysis_results", {"jobId": job, "dataset": other, "cursor": cursor}, success=False)
    assert stale == {"reason": "stale_cursor", "fieldId": "cursor"}, stale
    forged = dict(cursor, token="forged" + cursor["token"][cursor["token"].index("|"):])
    invalid = both("get_analysis_results", {"jobId": job, "dataset": CAPTURE_DATASET, "cursor": forged}, success=False)
    assert invalid == {"reason": "invalid_cursor", "fieldId": "cursor"}, invalid
    rejected = both("describe_dataset", {"jobId": job, "dataset": dict(CAPTURE_DATASET, subpattern=64)}, success=False)
    assert rejected == {"reason": "invalid_subpattern", "fieldId": "dataset.subpattern"}, rejected
    # The JSON is the whole request; the CLI does not merge it with flags.
    mixed = cli("get_analysis_results", "--job-id", job, "--analysis-json",
                json.dumps({"jobId": job, "dataset": CAPTURE_DATASET}), success=False)
    assert "not both" in mixed.get("error", ""), mixed
    (artifacts / "typed-dataset.json").write_text(
        json.dumps({"descriptor": descriptor, "pages": pages}, ensure_ascii=False, indent=2),
        encoding="utf-8")
    print("PASS: typed capture dataset describe/page parity through CLI and native MCP")


def format_parity(cli, command, artifacts: Path) -> None:
    """list/get/validate/put_format through the CLI and native MCP (F02b).

    Each request gives the same canonical JSON through both transports, success or error, and the
    revision a profile is published at through one transport is what the other one reads.
    """
    profile_id = str(uuid.uuid4())
    profile = {
        "schemaVersion": 1, "id": profile_id, "name": "Parity JSON lines",
        "parser": {"kind": "json", "options": {"requiredKeys": ["ts"]}},
        "fields": [{"fieldId": "ts", "name": "Time", "type": "string"}],
        "roles": {"timestamp": "ts"},
        "samples": [{"text": '{"ts":"1"}', "matches": True}, {"text": "plain", "matches": False}],
    }

    def both(action: str, request: dict, success=True) -> dict:
        through_cli = cli(action, "--analysis-json", json.dumps(request, ensure_ascii=False), success=success)
        through_mcp = command(action, {"analysis_json": request}, success=success)
        assert canonical(through_cli) == canonical(through_mcp), (action, through_cli, through_mcp)
        return through_cli

    validated = both("validate_format", {"format": profile})
    assert validated["valid"] and [s["result"] for s in validated["samples"]] == ["matched", "failed"], validated
    created = cli("put_format", "--analysis-json", json.dumps({"format": profile}))
    assert created == {"id": profile_id, "revision": "1", "published": True, "persisted": True}, created
    # The same content through MCP publishes nothing new.
    unchanged = command("put_format", {"analysis_json": {"format": profile, "expectedRevision": "1"}})
    assert unchanged["revision"] == "1" and not unchanged["published"], unchanged
    edited = dict(profile, description="edited through MCP")
    second = command("put_format", {"analysis_json": {"format": edited, "expectedRevision": "1"}})
    assert second["revision"] == "2" and second["published"], second

    latest = both("get_format", {"id": profile_id})
    assert latest["format"]["revision"] == "2" and latest["format"]["description"] == "edited through MCP", latest
    first = both("get_format", {"id": profile_id, "revision": "1"})
    assert first["format"]["revision"] == "1" and first["format"]["description"] == "", first
    listed = both("list_formats", {})
    assert any(f["id"] == profile_id and f["revision"] == "2" for f in listed["formats"]), listed
    assert canonical(cli("list_formats")) == canonical(listed)

    stale = both("put_format", {"format": dict(profile, description="stale"), "expectedRevision": "1"}, success=False)
    assert stale["reason"] == "revision_conflict" and stale["fieldId"] == "expectedRevision", stale
    unknown = both("put_format", {"format": dict(profile, colour=1)}, success=False)
    assert unknown["reason"] == "unknown_member" and unknown["fieldId"] == "format.colour", unknown
    missing = both("get_format", {"id": profile_id, "revision": "9"}, success=False)
    assert missing["reason"] == "unknown_revision", missing
    (artifacts / "formats.json").write_text(
        json.dumps({"latest": latest, "first": first}, ensure_ascii=False, indent=2), encoding="utf-8")
    print("PASS: format profile list/get/validate/put parity through CLI and native MCP")
    source_format_parity(cli, command, artifacts, profile_id)


def source_format_parity(cli, command, artifacts: Path, profile_id: str) -> None:
    """detect_format, set_source_format and get_source_format on one open file (F02b2).

    The profile published by format_parity (revision 2, requiredKeys ts) is the only json
    profile, so detection on JSON lines selects it. Detection reports; only set_source_format
    changes the tab's choice, and both transports see the same choice.
    """
    directory = artifacts / "formats"
    directory.mkdir(exist_ok=True)
    fixture = directory / "lines.jsonl"
    fixture.write_text("".join('{"ts":"%d"}\n' % i for i in range(20)) + "plain\n", encoding="utf-8")
    source = "file:" + str(fixture)
    cli("open_file", "--file", str(fixture))

    def through_cli(action: str, request=None, success=True) -> dict:
        arguments = ["--source", source]
        if request is not None:
            arguments += ["--analysis-json", json.dumps(request, ensure_ascii=False)]
        return cli(action, *arguments, success=success)

    def through_mcp(action: str, request=None, success=True) -> dict:
        arguments = {"source": source}
        if request is not None:
            arguments["analysis_json"] = request
        return command(action, arguments, success=success)

    def both(action: str, request=None, success=True) -> dict:
        first = through_cli(action, request, success)
        second = through_mcp(action, request, success)
        assert canonical(first) == canonical(second), (action, first, second)
        return first

    deadline = time.monotonic() + 30
    while True:
        detected = through_cli("detect_format", success=None)
        if detected.get("reason") != "source_not_ready":
            break
        assert time.monotonic() < deadline, "Format fixture did not finish loading"
        time.sleep(0.05)
    detected = both("detect_format")
    assert detected["outcome"] == "detected" and detected["confidence"] in ("medium", "high"), detected
    assert detected["selected"] == {"id": profile_id, "revision": "2", "name": "Parity JSON lines"}, detected
    assert detected["current"] is None and detected["source"]["fileName"] == fixture.name, detected
    coverage = detected["coverage"]
    assert coverage["consideredLines"] == 21 and coverage["stoppedBy"] == "none", coverage
    winner = detected["candidates"][0]
    assert winner["matched"] == 20 and winner["failedLines"] == [{"line": 21, "reason": "not_json_object"}], winner
    bounded = both("detect_format", {"maxLines": 5})
    assert bounded["coverage"]["consideredLines"] == 5 and bounded["coverage"]["stoppedBy"] == "max_lines", bounded

    assert both("get_source_format")["format"] is None
    chosen = through_cli("set_source_format", {"id": profile_id, "revision": "1"})
    assert chosen["format"] == {"id": profile_id, "revision": "1", "available": True,
                                "name": "Parity JSON lines", "latestRevision": "2"}, chosen
    assert both("get_source_format")["format"] == chosen["format"]
    # Detection still reports revision 2 and leaves the chosen revision 1 in place.
    again = both("detect_format")
    assert again["selected"]["revision"] == "2" and again["current"] == chosen["format"], again
    assert through_mcp("get_source_format")["format"] == chosen["format"]
    cleared = through_mcp("set_source_format", {"clear": True})
    assert cleared["format"] is None and through_cli("get_source_format")["format"] is None, cleared

    # A tab selector names the tab with or without JSON, whatever tab is current.
    tab = detected["source"]["tabId"]
    other = directory / "other.log"
    other.write_text("not a profile line\n", encoding="utf-8")
    cli("open_file", "--file", str(other))
    by_tab = cli("set_source_format", "--tab-id", tab, "--analysis-json", json.dumps({"id": profile_id}))
    assert by_tab["source"]["tabId"] == tab and by_tab["format"]["revision"] == "2", by_tab
    assert cli("get_source_format", "--tab-id", tab)["format"] == by_tab["format"]
    assert command("get_source_format", {"tab_id": tab})["format"] == by_tab["format"]
    assert cli("get_source_format", "--source", "file:" + str(other))["format"] is None
    sampled = command("detect_format", {"tab_id": tab})
    assert sampled["source"]["tabId"] == tab and sampled["outcome"] == "detected", sampled
    through_cli("set_source_format", {"clear": True})

    past = both("detect_format", {"firstLine": 22}, success=False)
    assert past["reason"] == "invalid_request" and past["fieldId"] == "firstLine", past
    unknown = both("set_source_format", {"id": str(uuid.uuid4())}, success=False)
    assert unknown["reason"] == "unknown_format" and unknown["fieldId"] == "id", unknown
    invalid = both("detect_format", {"maxLines": 0}, success=False)
    assert invalid["reason"] == "invalid_request" and invalid["fieldId"] == "maxLines", invalid
    (artifacts / "source-format.json").write_text(
        json.dumps({"detected": detected, "chosen": chosen}, ensure_ascii=False, indent=2),
        encoding="utf-8")
    print("PASS: detect/set/get_source_format parity through CLI and native MCP")


def wait_for_commander(isolated: Path, environment: dict, host, deadline: float) -> None:
    """A slow readiness probe must not replace the existing absolute startup bound."""
    while True:
        assert host.poll() is None, "Isolated host exited during startup"
        remaining = deadline - time.monotonic()
        assert remaining > 0, "Isolated host exceeded its startup deadline"
        try:
            probe = subprocess.run(
                [str(isolated), "command", "--action", "get_info", "--require-running",
                 "--timeout-ms", "1000"],
                capture_output=True, env=environment, timeout=min(10, remaining),
            )
        except subprocess.TimeoutExpired:
            # subprocess.run kills/reaps this read-only probe before raising.
            LOG.warning("startup_probe_timeout remaining_seconds=%.3f",
                        max(0, deadline - time.monotonic()))
            continue
        if probe.returncode == 0:
            LOG.info("commander_ready remaining_seconds=%.3f", deadline - time.monotonic())
            return
        LOG.debug("startup_probe_not_ready returncode=%s", probe.returncode)
        time.sleep(min(0.05, max(0, deadline - time.monotonic())))


def seed_routing_session(payload: Path, artifacts: Path) -> None:
    """Restore two paused, nonexistent ports; never open a real communication device."""
    settings = ["[General]", "version=2", "", "[Window]", "version=2", r"windows\size=2"]
    captures = artifacts / "captures"
    captures.mkdir(exist_ok=True)
    for index in range(2):
        capture = captures / f"routing-{index}.log"
        capture.write_text(f"Routing fixture {index}\n", encoding="utf-8")
        stream = {"portName": f"CILOGG_TEST_UNAVAILABLE_{uuid.uuid4().hex}",
                  "filePath": capture.as_posix(), "useForActions": True}
        prefix = f"windows\\{index + 1}\\"
        fields = {"id": f"AutoRouting{index}", "OpenFiles\\version": 2,
                  "OpenFiles\\openFiles\\size": 1,
                  "OpenFiles\\openFiles\\1\\fileName": capture.as_posix(),
                  "OpenFiles\\openFiles\\1\\streamContext": json.dumps(stream)}
        settings.extend(prefix + key + "=" + json.dumps(value, ensure_ascii=False)
                        for key, value in fields.items())
    (payload / "cilogg_session.conf").write_text("\n".join(settings) + "\n", encoding="utf-8")


def peak_working_set(pid: int) -> Optional[int]:
    """Return the Windows host peak; other platforms explicitly report unavailable."""
    if os.name != "nt":
        return None
    import ctypes
    from ctypes import wintypes

    class Counters(ctypes.Structure):
        _fields_ = [("cb", wintypes.DWORD), ("faults", wintypes.DWORD)] + [
            (name, ctypes.c_size_t) for name in (
                "peak", "working", "peak_paged", "paged", "peak_nonpaged", "nonpaged",
                "pagefile", "peak_pagefile",
            )
        ]

    kernel = ctypes.WinDLL("kernel32", use_last_error=True)
    psapi = ctypes.WinDLL("psapi", use_last_error=True)
    kernel.OpenProcess.argtypes = (wintypes.DWORD, wintypes.BOOL, wintypes.DWORD)
    kernel.OpenProcess.restype = wintypes.HANDLE
    kernel.CloseHandle.argtypes = (wintypes.HANDLE,)
    psapi.GetProcessMemoryInfo.argtypes = (wintypes.HANDLE, ctypes.POINTER(Counters), wintypes.DWORD)
    handle = kernel.OpenProcess(0x410, False, pid)
    if not handle:
        raise ctypes.WinError(ctypes.get_last_error())
    try:
        counters = Counters()
        counters.cb = ctypes.sizeof(counters)
        if not psapi.GetProcessMemoryInfo(handle, ctypes.byref(counters), counters.cb):
            raise ctypes.WinError(ctypes.get_last_error())
        return counters.peak
    finally:
        kernel.CloseHandle(handle)


def measure_file_analysis(cli, host, artifacts: Path) -> None:
    """Measure a frozen 64 MiB scan, append coexistence and public UI round trips."""
    fixture = artifacts / "throughput.log"
    block = (b"row " + b"x" * 59 + b"\n") * 16384
    with fixture.open("wb") as output:
        for _ in range(64):
            output.write(block)
    frozen_bytes = fixture.stat().st_size
    frozen_lines = 64 * 16384
    cli("open_file", "--file", str(fixture))
    request = json.dumps({"pattern": "this_marker_is_absent", "scope": "whole_file",
                          "limits": {"timeoutMs": 120000}})
    deadline = time.monotonic() + 60
    while True:
        started = time.monotonic()
        result = cli("regex_evaluate", "--analysis-json", request, success=None)
        if "jobId" not in result:
            assert result.get("reason") == "source_not_ready", result
        else:
            job = result["jobId"]
            initial = cli("get_analysis_job", "--job-id", job)
            if int(initial["source"]["indexedBytes"]) == frozen_bytes:
                break
            cli("release_analysis_job", "--job-id", job)
        assert time.monotonic() < deadline, "Benchmark source did not finish indexing"
        time.sleep(0.02)
    peak_before = peak_working_set(host.pid)
    with fixture.open("ab") as output:
        output.write(b"appended\n")
    after_append = cli("get_analysis_job", "--job-id", job)
    appended_while_active = after_append["state"] in ("queued", "running")
    latencies = []
    deadline = time.monotonic() + 140
    while True:
        probe = time.monotonic()
        cli("get_info")
        latencies.append((time.monotonic() - probe) * 1000)
        status = cli("get_analysis_job", "--job-id", job)
        if status["state"] in ("completed", "cancelled", "failed"):
            break
        assert time.monotonic() < deadline, "Benchmark analysis did not terminate"
    elapsed = time.monotonic() - started
    assert status["complete"] and status["scannedLines"] == frozen_lines, status
    assert int(status["source"]["indexedBytes"]) == frozen_bytes, status
    deadline = time.monotonic() + 15
    while not status["newerDataAvailable"]:
        assert time.monotonic() < deadline, "Append publication was not observed"
        status = cli("get_analysis_job", "--job-id", job)
        time.sleep(0.02)
    measurements = {"rawBytes": frozen_bytes, "physicalLines": frozen_lines,
                    "elapsedSecondsIncludingCli": elapsed,
                    "scanMiBPerSecondIncludingCli": frozen_bytes / (1024 * 1024) / elapsed,
                    "appendWhileActive": appended_while_active,
                    "uiCommanderRoundTripMs": latencies,
                    "peakHostWorkingSetBytesBefore": peak_before,
                    "peakHostWorkingSetBytesAfter": peak_working_set(host.pid),
                    "workerMetrics": status["metrics"], "serviceTiming": status["timing"]}
    (artifacts / "measurements.json").write_text(json.dumps(measurements, indent=2), encoding="utf-8")
    cli("release_analysis_job", "--job-id", job)
    print("PASS: frozen-file throughput, append publication and UI round trips measured")


def run(executable: Path, artifacts: Path, auto_responses: bool = False,
        regex_lab: bool = False, measure: bool = False, value_counts: bool = False,
        required_operations=(), verify=None, sdk_smoke=False, setup_payload=None) -> None:
    artifacts.mkdir(parents=True, exist_ok=True)
    host_log_path, mcp_log_path = diagnostic_log_paths(artifacts)
    payload, isolated = prepare_payload(executable, artifacts)
    if setup_payload is not None:
        setup_payload(payload)
    if auto_responses:
        seed_routing_session(payload, artifacts)
    # Normal analysis fixtures skip restoration; routing fixtures explicitly test it.
    environment = dict(os.environ, CILOGG_AUTOMATION="0" if auto_responses else "1", QT_QPA_PLATFORM="offscreen")
    home = artifacts / "settings"
    home.mkdir(exist_ok=True)
    environment.update(APPDATA=str(home), LOCALAPPDATA=str(home), XDG_CONFIG_HOME=str(home))
    host = None
    server = None
    sequence = 0
    replies = queue.Queue()
    resources = ExitStack()

    def cli(action: str, *arguments: str, success=True) -> dict:
        result = subprocess.run(
            [str(isolated), "command", "--action", action, "--require-running", *arguments],
            capture_output=True, encoding="utf-8", env=environment, timeout=45,
        )
        if success is not None:
            assert (result.returncode == 0) == success, (result.returncode, result.stderr, result.stdout)
        if result.returncode != 0 and not result.stdout.strip():
            # Failures without a payload print their message on stderr only.
            return {"error": result.stderr.strip()}
        return json.loads(result.stdout) if result.stdout.strip() else {}

    def send(method: str, params: dict, notification=False) -> dict:
        nonlocal sequence
        sequence += 1
        request = {"jsonrpc": "2.0", "method": method, "params": params}
        if not notification:
            request["id"] = sequence
        server.stdin.write(json.dumps(request, ensure_ascii=False) + "\n")
        server.stdin.flush()
        if notification:
            return {}
        reply = replies.get(timeout=50)
        assert reply is not None, "MCP server exited"
        assert reply.get("id") == sequence, reply
        assert "error" not in reply, reply
        return reply["result"]

    def command(action: str, arguments=None, success=True) -> dict:
        result = send("tools/call", {"name": "cilogg_execute", "arguments": {
            "action": action, "arguments": arguments or {},
        }})
        assert bool(result.get("isError")) != success, result
        content = result["structuredContent"]
        # Failures without a payload carry only the error text.
        return content["payload"] if "payload" in content else content

    def finish(job: str, through_mcp: bool) -> dict:
        deadline = time.monotonic() + 30
        while time.monotonic() < deadline:
            status = command("get_analysis_job", {"job_id": job}) if through_mcp else cli("get_analysis_job", "--job-id", job)
            if status["state"] in ("completed", "cancelled", "failed"):
                return status
            time.sleep(0.02)
        raise AssertionError(f"Analysis did not finish: {job}")

    def rows(job: str, through_mcp: bool) -> list:
        result = []
        cursor = ""
        seen = set()
        deadline = time.monotonic() + 60
        while True:
            assert time.monotonic() < deadline and cursor not in seen, "Pagination stalled"
            seen.add(cursor)
            page = command("get_analysis_results", {"job_id": job, "page_size": 1, "cursor": cursor}) if through_mcp else cli(
                "get_analysis_results", "--job-id", job, "--page-size", "1", "--cursor", cursor)
            result.extend(page["rows"])
            cursor = page["nextCursor"]
            if not cursor:
                return result

    def normalized(values: list) -> list:
        return [{key: value for key, value in row.items() if key not in ("jobId", "requestRevision", "source")} for row in values]

    try:
        environment = resources.enter_context(private_ipc_environment(environment))
        with host_log_path.open("w", encoding="utf-8") as host_log, mcp_log_path.open("w", encoding="utf-8") as mcp_log:
            host_arguments = [str(isolated), "--multi", "-d", "4", "-platform", "offscreen"]
            if not auto_responses:
                host_arguments.append("--new-session")
            else:
                host_arguments.append("--load-session")
            host = subprocess.Popen(host_arguments, env=environment, stdout=host_log, stderr=host_log)
            deadline = time.monotonic() + 40
            # A probe started first can claim the single-instance lock itself.
            # Wait until the host has constructed its IPC server before launching a probe.
            while "Klogg instance" not in host_log_path.read_text(encoding="utf-8", errors="replace"):
                assert host.poll() is None, "Isolated host exited during construction"
                assert time.monotonic() < deadline, "Host did not publish its startup marker"
                time.sleep(0.02)
            if auto_responses:
                # Restoration pumps events before Commander is ready; wait for its completion.
                while "startBackgroundTasks" not in host_log_path.read_text(encoding="utf-8", errors="replace"):
                    assert host.poll() is None, "Routing host exited during restoration"
                    assert time.monotonic() < deadline, "Routing host did not finish restoration"
                    time.sleep(0.02)
            wait_for_commander(isolated, environment, host, deadline)
            server = subprocess.Popen([str(isolated), "mcp", "serve"], env=environment, stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=mcp_log, encoding="utf-8", bufsize=1)

            def read_replies():
                try:
                    for line in server.stdout:
                        replies.put(json.loads(line))
                finally:
                    replies.put(None)

            reader = threading.Thread(target=read_replies, daemon=True)
            reader.start()
            send("initialize", {"protocolVersion": "2025-11-25", "capabilities": {}, "clientInfo": {"name": "analysis-parity", "version": "1"}})
            send("notifications/initialized", {}, notification=True)
            catalog = send("tools/call", {"name": "cilogg_commands", "arguments": {"area": "commander"}})["structuredContent"]
            require_operations(catalog, required_operations)
            (artifacts / "commander-discovery.json").write_text(
                json.dumps(catalog, ensure_ascii=False, indent=2), encoding="utf-8")
            assert all(name in catalog["commander"]["commands"] for name in (
                "regex_evaluate", "get_analysis_job", "get_analysis_results", "describe_dataset",
                "cancel_analysis_job", "release_analysis_job", "set_auto_responses_enabled"))
            # Exercise the public operation without opening any real communication device.
            cli("set_auto_responses_enabled", "--disabled", "--tab-id", "missing-auto-tab", success=False)
            rejected_toggle = send("tools/call", {"name": "cilogg_execute", "arguments": {
                "action": "set_auto_responses_enabled",
                "arguments": {"disabled": True, "tab_id": "missing-auto-tab"},
            }})
            assert rejected_toggle.get("isError") and "error" in rejected_toggle["structuredContent"], rejected_toggle
            if auto_responses:
                def routing_state():
                    windows = cli("get_info")["windows"]
                    assert len(windows) == 2, windows
                    for window in windows:
                        assert len(window["tabs"]) == 1, windows
                        source = window["tabs"][0]["com"]
                        assert source["portName"].startswith("CILOGG_TEST_UNAVAILABLE_"), source
                        assert not source["connected"] and source["paused"], source
                        assert not source["autoResponsesEnabled"] or source["actionsEnabled"], source
                    return {window["windowIndex"]: window for window in windows}

                def flags():
                    return {index: window["tabs"][0]["com"]["autoResponsesEnabled"]
                            for index, window in routing_state().items()}

                deadline = time.monotonic() + 30
                while True:
                    try:
                        windows = routing_state()
                        break
                    except (AssertionError, KeyError) as error:
                        if time.monotonic() >= deadline:
                            raise AssertionError("Two-window routing session did not become ready") from error
                        time.sleep(0.02)
                first, second = sorted(windows)
                assert flags() == {first: True, second: True}
                changed = cli("set_auto_responses_enabled", "--disabled", "--window-index", str(second), "--tab-index", "0")
                assert changed["windowIndex"] == second, changed
                assert flags() == {first: True, second: False}
                changed = command("set_auto_responses_enabled", {"enabled": True, "window_index": second, "tab_index": 0})
                assert changed["windowIndex"] == second, changed
                assert flags() == {first: True, second: True}
                tab = windows[first]["tabs"][0]["tabId"]
                command("set_auto_responses_enabled", {"disabled": True, "tab_id": tab})
                assert flags() == {first: False, second: True}
                cli("set_auto_responses_enabled", "--enabled", "--tab-id", tab)
                cli("set_actions_enabled", "--disabled", "--tab-id", tab)
                assert not routing_state()[first]["tabs"][0]["com"]["actionsEnabled"]
                assert flags() == {first: False, second: True}
                cli("set_actions_enabled", "--enabled", "--tab-id", tab)
                assert routing_state()[first]["tabs"][0]["com"]["actionsEnabled"]
                assert flags() == {first: False, second: True}
                command("set_auto_responses_enabled", {"enabled": True, "tab_id": tab})
                command("set_auto_responses_enabled", {"disabled": True, "tab_id": tab})
                assert routing_state()[first]["tabs"][0]["com"]["actionsEnabled"]
                assert flags() == {first: False, second: True}
                command("set_actions_enabled", {"disabled": True, "tab_id": tab})
                assert not routing_state()[first]["tabs"][0]["com"]["actionsEnabled"]
                assert flags() == {first: False, second: True}
                command("set_auto_responses_enabled", {"enabled": True, "tab_id": tab})
                assert routing_state()[first]["tabs"][0]["com"]["actionsEnabled"]
                assert flags() == {first: True, second: True}
                cli("focus_tab", "--window-index", str(second), "--tab-index", "0")
                deadline = time.monotonic() + 15
                while not routing_state()[second]["isActiveWindow"]:
                    assert time.monotonic() < deadline, "Second routing window did not become active"
                    time.sleep(0.02)
                cli("set_auto_responses_enabled", "--disabled")
                assert flags() == {first: True, second: False}
                command("set_auto_responses_enabled", {"enabled": True})
                assert flags() == {first: True, second: True}
                print("PASS: coupled Actions/responses and two-window CLI/native-MCP routing")
            request = {"scope": "text", "pattern": r"(?<value>\d)(?<optional>x)?", "text": "ANALYSIS_PRIVATE_BODY_SENTINEL שלום 😀1\r\nsecond2\nlast3", "requestRevision": "9007199254740993"}
            request_path = artifacts / "request.json"
            request_path.write_text(json.dumps(request, ensure_ascii=False), encoding="utf-8")
            cli_job = cli("regex_evaluate", "--json-file", str(request_path))["jobId"]
            mcp_job = command("regex_evaluate", {"analysis_json": request})["jobId"]
            for job, mcp in ((cli_job, False), (mcp_job, True)):
                status = finish(job, mcp)
                assert status["complete"] and status["captureBackend"] == "Qt QRegularExpression", status
                assert status["requestRevision"] == request["requestRevision"], status
            cli_rows, mcp_rows = rows(cli_job, False), rows(mcp_job, True)
            assert normalized(cli_rows) == normalized(mcp_rows), (cli_rows, mcp_rows)
            assert [row["lineNumber"] for row in cli_rows] == [1, 2, 3]
            typed_dataset_parity(cli, command, cli_job, artifacts)
            format_parity(cli, command, artifacts)
            if auto_responses and (regex_lab or value_counts):
                # Restoring nonexistent ports deliberately produces warnings. Acknowledge
                # only those fixture dialogs; any other modal remains a test failure.
                deadline = time.monotonic() + 20
                while True:
                    warnings = 0
                    for window_index in sorted(windows, reverse=True):
                        objects = command("get_ui", {"window_index": window_index})["objects"]
                        dialogs = [item for item in objects
                                   if item["className"] == "QMessageBox" and item["visible"]]
                        for dialog in dialogs:
                            assert dialog["windowTitle"] == "COM connection unavailable", dialog
                            warning_text = dialog["properties"]["text"]
                            port = windows[window_index]["tabs"][0]["com"]["portName"]
                            assert warning_text.startswith(f"COM port {port} is unavailable for "), dialog
                            capture = Path(windows[window_index]["tabs"][0]["filePath"])
                            assert capture.resolve().parent == (artifacts / "captures").resolve(), capture
                            assert capture.as_posix() in warning_text.replace("\\", "/"), dialog
                            warnings += 1
                            buttons = [item for item in objects
                                       if item["objectPath"].startswith(dialog["objectPath"] + "/")
                                       and item["className"] == "QPushButton" and item["visible"]
                                       and item["enabled"] and item["activatable"]]
                            assert len(buttons) == 1, buttons
                            acknowledged = send("tools/call", {
                                "name": "cilogg_execute", "arguments": {
                                    "action": "activate_ui", "arguments": {
                                        "window_index": window_index,
                                        "object_name": buttons[0]["objectPath"]}}})
                            if acknowledged.get("isError"):
                                assert "A modal dialog blocks this control" in str(acknowledged), acknowledged
                    if not warnings:
                        break
                    assert time.monotonic() < deadline, "Fixture COM warnings did not close"
                    time.sleep(0.02)
            if regex_lab:
                assert all(name in catalog["commander"]["commands"] for name in (
                    "show_regex_lab", "get_regex_lab", "set_regex_lab", "apply_regex_lab_pattern"))
                cli("show_regex_lab", "--window-index", "0")
                definition = {key: value for key, value in request.items() if key != "requestRevision"}
                command("set_regex_lab", {"window_index": 0, "definition": definition})
                previous_job = cli("get_regex_lab", "--window-index", "0")["jobId"]
                # Activate the real GUI Run control; it must use the same service
                # and produce exact captures equivalent to CLI/native MCP runs.
                command("activate_ui", {"window_index": 0, "object_name": "regexLabRun"})
                deadline = time.monotonic() + 30
                while True:
                    lab_job = cli("get_regex_lab", "--window-index", "0")["jobId"]
                    if lab_job and lab_job != previous_job:
                        break
                    assert time.monotonic() < deadline, "GUI Run did not publish a new analysis job"
                    time.sleep(0.02)
                assert finish(lab_job, True)["complete"]
                assert normalized(rows(lab_job, True)) == normalized(cli_rows)
                invalid = command("set_regex_lab", {"window_index": 0, "definition": {"activateResultIndex": None}}, success=False)
                assert invalid["reason"] == "invalid_result_index", invalid
                # A changed draft is not applicable until a new worker compiles it.
                command("set_regex_lab", {"window_index": 0, "definition": {"pattern": "["}})
                invalid = command("apply_regex_lab_pattern", {"window_index": 0}, success=False)
                assert invalid["reason"] == "pattern_not_validated", invalid
                command("set_regex_lab", {"window_index": 0, "definition": {"operation": "release"}})
                print("PASS: GUI Regex Lab Run, CLI/native-MCP captures, semantic errors and draft guards")
            if measure:
                measure_file_analysis(cli, host, artifacts)
            if value_counts:
                from valuecounts_parity import exercise_counts
                exercise_counts(cli, command, finish, rows, normalized, artifacts)
            if verify is not None:
                verify(cli, command, finish, rows, normalized, catalog, artifacts)
            error = cli("get_analysis_results", "--job-id", cli_job, "--cursor", "invalid", success=False)
            assert error["reason"] == command("get_analysis_results", {"job_id": mcp_job, "cursor": "invalid"}, success=False)["reason"] == "invalid_cursor"
            # Exceeds Windows argv and Linux per-argument limits; MCP must spool JSON.
            large = dict(request, text="a" * 200000, pattern="never")
            large_job = command("regex_evaluate", {"analysis_json": large})["jobId"]
            assert finish(large_job, True)["complete"]
            # Quadratic retries across starting positions avoid a quick per-attempt
            # backtracking limit, leaving work running during CLI/MCP startup.
            cancel = dict(request, text="a" * 100000 + "!",
                          pattern="(*NO_JIT)(*NO_START_OPT)(*NO_AUTO_POSSESS)a+b",
                          limits={"batchTimeoutMs": 30000})
            cancelled = command("regex_evaluate", {"analysis_json": cancel})["jobId"]
            started = time.monotonic()
            command("cancel_analysis_job", {"job_id": cancelled})
            command("cancel_analysis_job", {"job_id": cancelled})
            cancel_status = finish(cancelled, True)
            cancel_seconds = time.monotonic() - started
            assert cancel_status["state"] == "cancelled", cancel_status
            assert cancel_seconds < 10, cancel_seconds  # Includes CLI process startup; service tests enforce <1s.
            for job in (cli_job, mcp_job, large_job, cancelled):
                command("release_analysis_job", {"job_id": job})
                assert command("get_analysis_job", {"job_id": job}, success=False)["reason"] == "job_expired"
            for log in (host_log_path, mcp_log_path):
                assert "ANALYSIS_PRIVATE_BODY_SENTINEL" not in log.read_text(encoding="utf-8", errors="replace"), f"Source body leaked to {log}"
            (artifacts / "result.json").write_text(json.dumps({"passed": True, "rows": normalized(cli_rows), "cancelSeconds": cancel_seconds}, ensure_ascii=False, indent=2), encoding="utf-8")
            print("PASS: CLI/native-MCP identity, captures, paging, errors, large JSON, cancellation and release")
            if sdk_smoke:
                import asyncio
                from importlib.metadata import version
                from smoke_stdio import run as run_sdk_smoke
                from runtime_checks import cancellation, jobs
                import logging

                sdk_artifacts = artifacts / "sdk"
                sdk_artifacts.mkdir()
                for phase, check in (
                    ("smoke", lambda: asyncio.run(run_sdk_smoke(str(isolated), sdk_artifacts, environment))),
                    ("transport-cancellation", lambda: cancellation(str(isolated), sdk_artifacts, environment)),
                    ("background-jobs", lambda: asyncio.run(jobs(str(isolated), sdk_artifacts, environment))),
                ):
                    started = time.monotonic()
                    logging.getLogger("workbench.sdk").info("phase_started phase=%s", phase)
                    check()
                    logging.getLogger("workbench.sdk").info(
                        "phase_completed phase=%s seconds=%.3f", phase, time.monotonic() - started
                    )
                (sdk_artifacts / "runtime-result.json").write_text(
                    json.dumps({"passed": True, "sdkVersion": version("mcp"),
                                "checks": ["jobs", "cancellation", "transport"]}),
                    encoding="utf-8",
                )
    finally:
        cleanup_errors = []
        if server and server.stdin:
            try:
                server.stdin.close()
            except (BrokenPipeError, OSError) as error:
                cleanup_errors.append(str(error))
        for process in (server, host):
            if process:
                try:
                    if process is host and process.poll() is None:
                        process.terminate()
                    try:
                        process.wait(timeout=10)
                    except subprocess.TimeoutExpired:
                        process.kill()
                        process.wait(timeout=10)
                except (OSError, subprocess.TimeoutExpired) as error:
                    cleanup_errors.append(str(error))
        try:
            isolated.unlink(missing_ok=True)
        except OSError as error:
            cleanup_errors.append(str(error))
        try:
            resources.close()
        except OSError as error:
            cleanup_errors.append(str(error))
        if cleanup_errors:
            message = "Smoke cleanup: " + "; ".join(cleanup_errors)
            if sys.exc_info()[0] is None:
                raise RuntimeError(message)
            print(message, file=sys.stderr)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--executable", required=True, type=Path)
    parser.add_argument("--artifacts", required=True, type=Path)
    parser.add_argument("--auto-responses", action="store_true")
    parser.add_argument("--regex-lab", action="store_true", help="Also verify dock commands and GUI Run parity")
    parser.add_argument("--value-counts", action="store_true", help="Verify Value Counts CLI, MCP and GUI parity")
    parser.add_argument("--measure", action="store_true", help="Measure a 64 MiB frozen scan and append coexistence")
    parser.add_argument("--sdk-smoke", action="store_true", help="Run SDK and transport checks inside the private host")
    options = parser.parse_args()
    run(options.executable.resolve(), options.artifacts.resolve(),
        auto_responses=options.auto_responses, regex_lab=options.regex_lab,
        measure=options.measure, value_counts=options.value_counts, sdk_smoke=options.sdk_smoke)
