"""#261 Ask AI parity: CLI and native MCP preview, send and read the same answer.

The private host is configured with a local endpoint provider that points at a loopback
OpenAI-compatible server started here, so the real HTTP provider runs and the exact request body
can be checked: redaction happens before anything is sent.

#311 local setup help: both transports report the same detection, which finds that server (the
configured address) with its model, and its probes send no log data.
"""

import json
import logging
import threading
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

from workbench_contracts import ParityError, compare_json

LOG = logging.getLogger("workbench.ai")
OPERATIONS = ("open_file", "close_tab", "get_info", "ai_ask", "ai_history", "ai_cancel",
              "ai_detect_local", "ai_search")
ANSWER = "The connection to the server failed at [L2]; the next line [L3] is a retry."
# #340: the answer to a search request is a proposal, as a model would write it.
SEARCH_ANSWER = ('Here it is:\n```json\n{"pattern": "connect .* failed", "regex": true, '
                 '"explanation": "Failed connections."}\n```')
SECRET_IP = "192.168.7.20"


class _Endpoint:
    server = None
    requests = []
    probes = []  # requests other than a chat completion (the local setup detection)


class _Handler(BaseHTTPRequestHandler):
    def _reply(self, status, reply):
        data = json.dumps(reply).encode("utf-8")
        self.send_response(status)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(data)))
        self.end_headers()
        self.wfile.write(data)

    def do_GET(self):  # noqa: N802 - http.server API
        _Endpoint.probes.append({"method": "GET", "path": self.path})
        if self.path == "/v1/models":
            self._reply(200, {"object": "list",
                              "data": [{"id": "fake-model", "object": "model"}]})
        else:
            self._reply(404, {"error": "not found"})

    def do_POST(self):  # noqa: N802 - http.server API
        length = int(self.headers.get("Content-Length", "0"))
        body = json.loads(self.rfile.read(length).decode("utf-8"))
        if self.path != "/v1/chat/completions":
            _Endpoint.probes.append({"method": "POST", "path": self.path, "body": body})
            self._reply(404, {"error": "not found"})
            return
        _Endpoint.requests.append({"path": self.path, "body": body})
        system = " ".join(str(message.get("content", "")) for message in body.get("messages", [])
                          if message.get("role") == "system")
        content = SEARCH_ANSWER if "one CILogg search" in system else ANSWER
        reply = {
            "model": body.get("model", ""),
            "choices": [{"message": {"role": "assistant", "content": content},
                         "finish_reason": "stop"}],
            "usage": {"prompt_tokens": 10, "completion_tokens": 10},
        }
        self._reply(200, reply)

    def log_message(self, *arguments):
        LOG.debug("endpoint %s", arguments)


def install_ai_endpoint(payload):
    """Start the loopback endpoint and point the private host's AI settings at it."""
    server = ThreadingHTTPServer(("127.0.0.1", 0), _Handler)
    threading.Thread(target=server.serve_forever, daemon=True).start()
    _Endpoint.server = server
    port = server.server_address[1]
    with (payload / "cilogg.conf").open("a", encoding="utf-8") as config:
        config.write(
            "[ai]\nprovider=local\n"
            f"localBaseUrl=http://127.0.0.1:{port}/v1\n"
            "localProtocol=openai\nlocalModel=fake-model\nprivateMode=true\n"
        )
    LOG.info("ai_endpoint_started port=%d", port)


def exercise_ai(cli, command, catalog, artifacts):
    commands = catalog["commander"]["commands"]
    for name in OPERATIONS:
        if name not in commands:
            raise ParityError(f"ai_operation_missing: {name}")
    if _Endpoint.server is None:
        raise ParityError("ai_endpoint_missing")

    log = artifacts / "ai-capture.log"
    log.write_text(
        "boot ok\n"
        f"connect {SECRET_IP} failed password=hunter2\n"
        "retry connect\n",
        encoding="utf-8",
    )
    cli("open_file", "--file", str(log))
    tab = None
    deadline = time.monotonic() + 15
    while tab is None:
        tabs = [t for w in command("get_info")["windows"] for t in w["tabs"]
                if t["filePath"] and t["filePath"].endswith("ai-capture.log")]
        tab = tabs[0]["tabId"] if tabs else None
        if tab is None:
            if time.monotonic() > deadline:
                raise ParityError("ai_tab_not_opened")
            time.sleep(0.05)
    try:
        request = {"question": "What failed?", "scope": "tab"}
        path = artifacts / "ai-ask-request.json"
        path.write_text(json.dumps(request), encoding="utf-8")

        # The preview waits for the index; both transports see the same text and size.
        deadline = time.monotonic() + 15
        while True:
            through_cli = cli("ai_ask", "--json-file", str(path), "--tab-id", tab)
            if through_cli.get("sentLines") == 3 or time.monotonic() > deadline:
                break
            time.sleep(0.1)
        through_mcp = command("ai_ask", {"analysis_json": request, "tab_id": tab})
        compare_json(through_cli, through_mcp, "$.preview")
        if through_cli["sentLines"] != 3 or through_cli["partial"]:
            raise ParityError(f"ai_preview_scope: {through_cli}")
        if SECRET_IP in through_cli["text"] or "<IP>" not in through_cli["text"]:
            raise ParityError("ai_preview_not_redacted")
        if _Endpoint.requests:
            raise ParityError("ai_preview_sent_data")

        # A send must carry its preview's digest: without one nothing goes out.
        refused = command("ai_ask", {"analysis_json": dict(request, send=True), "tab_id": tab},
                          success=False)
        if refused.get("reason") != "digest_required" or _Endpoint.requests:
            raise ParityError(f"ai_send_without_digest: {refused}")

        sent = cli("ai_ask", "--analysis-json",
                   json.dumps(dict(request, send=True, digest=through_cli["digest"])),
                   "--tab-id", tab)
        entry_id = sent["id"]
        deadline = time.monotonic() + 30
        while True:
            entry = command("ai_history", {"analysis_json": {"id": entry_id}})["entry"]
            if entry["state"] != "running":
                break
            if time.monotonic() > deadline:
                raise ParityError("ai_answer_timeout")
            time.sleep(0.05)
        if entry["state"] != "completed":
            raise ParityError(f"ai_answer_failed: {entry.get('error')}")
        compare_json([2, 3], entry["citedLines"], "$.citedLines")
        compare_json(ANSWER, entry["answer"], "$.answer")
        compare_json(
            entry, cli("ai_history", "--analysis-json", json.dumps({"id": entry_id}))["entry"],
            "$.history",
        )

        if len(_Endpoint.requests) != 1:
            raise ParityError(f"ai_request_count: {len(_Endpoint.requests)}")
        captured = _Endpoint.requests[0]
        user = captured["body"]["messages"][-1]["content"]
        if SECRET_IP in user or "hunter2" in user or "<IP>" not in user:
            raise ParityError("ai_request_not_redacted")
        compare_json("fake-model", captured["body"]["model"], "$.model")

        listed = command("ai_history", {})
        if listed["entries"][0]["id"] != entry_id:
            raise ParityError("ai_history_order")
        for transport in ("cli", "mcp"):
            if transport == "cli":
                refused = cli("ai_cancel", "--analysis-json", json.dumps({"id": entry_id}),
                              success=False)
            else:
                refused = command("ai_cancel", {"analysis_json": {"id": entry_id}},
                                  success=False)
            if refused.get("reason") != "not_running":
                raise ParityError(f"ai_cancel_refusal: {transport} {refused}")
        proposal = _exercise_search(cli, command, tab)
        detected = _exercise_detect_local(cli, command)
        return {"id": "ai-ask", "passed": True, "citedLines": entry["citedLines"],
                "sentLines": through_cli["sentLines"], "bytes": through_cli["bytes"],
                "detectedServers": len(detected["servers"]),
                "searchMatches": proposal["sampleMatches"]}
    finally:
        command("close_tab", {"tab_id": tab})


def _exercise_search(cli, command, tab):
    """#340: ai_search previews like ai_ask (its own digest), and the stored proposal is the
    model's search, checked on the sent lines; nothing is searched."""
    request = {"question": "failed connections", "scope": "tab"}
    through_cli = cli("ai_search", "--analysis-json", json.dumps(request), "--tab-id", tab)
    through_mcp = command("ai_search", {"analysis_json": request, "tab_id": tab})
    compare_json(through_cli, through_mcp, "$.search_preview")
    if SECRET_IP in through_cli["text"] or through_cli["sentLines"] != 3:
        raise ParityError(f"ai_search_preview: {through_cli}")
    ask_digest = cli("ai_ask", "--analysis-json",
                     json.dumps({"question": "failed connections", "scope": "tab"}),
                     "--tab-id", tab)["digest"]
    if ask_digest == through_cli["digest"]:
        raise ParityError("ai_search_digest_same_as_ask")
    before = len(_Endpoint.requests)
    refused = command("ai_search", {"analysis_json": dict(request, send=True, digest=ask_digest),
                                    "tab_id": tab}, success=False)
    if refused.get("reason") != "preview_changed" or len(_Endpoint.requests) != before:
        raise ParityError(f"ai_search_sent_with_ask_digest: {refused}")

    sent = command("ai_search", {"analysis_json": dict(request, send=True,
                                                       digest=through_cli["digest"]),
                                 "tab_id": tab})
    entry_id = sent["id"]
    deadline = time.monotonic() + 30
    while True:
        entry = cli("ai_history", "--analysis-json", json.dumps({"id": entry_id}))["entry"]
        if entry["state"] != "running":
            break
        if time.monotonic() > deadline:
            raise ParityError("ai_search_timeout")
        time.sleep(0.05)
    if entry["state"] != "completed" or entry["kind"] != "search":
        raise ParityError(f"ai_search_failed: {entry.get('error')}")
    compare_json(entry, command("ai_history", {"analysis_json": {"id": entry_id}})["entry"],
                 "$.search_history")
    proposal = entry["proposal"]
    compare_json("connect .* failed", proposal["pattern"], "$.proposal.pattern")
    compare_json(True, proposal["valid"], "$.proposal.valid")
    compare_json([2], proposal["matchedLines"], "$.proposal.matchedLines")
    if entry["inputTokens"] != 10 or entry["elapsedMs"] < 0:
        raise ParityError(f"ai_search_usage: {entry}")
    body = _Endpoint.requests[-1]["body"]
    user = body["messages"][-1]["content"]
    if SECRET_IP in user or "Find: failed connections" not in user:
        raise ParityError("ai_search_request")
    return proposal


def _exercise_detect_local(cli, command):
    """#311: one detection, read through both transports; it finds the configured endpoint."""
    started = cli("ai_detect_local", "--analysis-json", json.dumps({"refresh": True}))
    if started["state"] not in ("running", "done"):
        raise ParityError(f"ai_detect_not_started: {started}")
    deadline = time.monotonic() + 30
    while True:
        through_mcp = command("ai_detect_local", {})
        if through_mcp["state"] == "done":
            break
        if time.monotonic() > deadline:
            raise ParityError("ai_detect_timeout")
        time.sleep(0.05)
    # A finished detection is reported, not repeated, until refresh asks for a new one.
    through_cli = cli("ai_detect_local")
    compare_json(through_mcp, through_cli, "$.detect")
    if through_cli["started"]:
        raise ParityError("ai_detect_restarted")

    base_url = f"http://127.0.0.1:{_Endpoint.server.server_address[1]}"
    found = [s for s in through_cli["servers"] if s["baseUrl"] == base_url]
    if not found:
        raise ParityError(f"ai_detect_missing_endpoint: {through_cli['servers']}")
    server = found[0]
    compare_json("fake-model", server["suggestedModel"], "$.suggestedModel")
    compare_json(False, server["identified"], "$.identified")
    if through_cli["machine"]["ramBytes"] <= 0:
        raise ParityError(f"ai_detect_machine: {through_cli['machine']}")
    # Detection reads model lists and asks one empty question set; nothing else is sent.
    posts = [probe for probe in _Endpoint.probes if probe["method"] == "POST"]
    for probe in posts:
        if probe["path"] != "/v1/systemone" or probe["body"]:
            raise ParityError(f"ai_detect_sent_data: {probe}")
    # The endpoint claims no engine, so the colibri check must have run (once per detection).
    if not posts:
        raise ParityError("ai_detect_no_decision_probe")
    return through_cli
