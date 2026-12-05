"""Private framed-stdio adapter for a persistent real TShark/Lua preview session.

Only the native host supplies trusted tool/script configuration. Capture frame
timestamps and offsets describe an engine buffer, never a log source or event.
The host must own a process group/job before writing the first request.
"""

import argparse
import base64
import binascii
import hashlib
import json
import logging
import os
from pathlib import Path
import re
import struct
import subprocess
import sys
import tempfile
import threading
import time

# -I -S deliberately omits the script directory. Resources are materialized
# together by the native host; source-tree execution retains the same imports.
sys.path.insert(0, str(Path(__file__).resolve().parent))
from message_decoder_wire import (
    ProofError,
    fields_named,
    hexdump,
    normalize_pdml_prefix,
    validate_dissector,
)

if not (Path(__file__).resolve().parent / "workbench_process.py").is_file():
    sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "benchmarks"))
from workbench_process import ProcessOwner

LOG = logging.getLogger("cilogg.decoder.preview")
REQUEST_LIMIT = 256 * 1024
# The response body's limit (#183): 1 MiB unless the request chooses another within
# [RESPONSE_LIMIT_MIN, RESPONSE_LIMIT_MAX], so a large assembled message fits whole.
RESPONSE_LIMIT = 1024 * 1024
RESPONSE_LIMIT_MIN = 128 * 1024
RESPONSE_LIMIT_MAX = 4 * 1024 * 1024
# Rows of a result: a tree with more is cut at this many rows and says so.
FIELD_LIMIT = 2048
PAYLOAD_LIMIT = 64 * 1024
# The PDML the worker reads from TShark for one message, in bytes and items (transport metadata
# included). A tree past either keeps what was read, in preorder, and its result is cut and names
# the limit (#198): pdml_byte_limit or pdml_item_limit. TsharkPreviewClient mirrors these.
PDML_LIMIT = 4 * 1024 * 1024
PDML_NODE_LIMIT = 8192
# Lua in a session profile: the user's 8 scripts and the configuration packs' files together
# (at most 8 per pack), 32 in total (docs/plugin-repositories.md 4.3).
USER_LUA_LIMIT = 8
PACK_LUA_LIMIT = 8
PROFILE_LUA_LIMIT = 32
LUA_FILE_LIMIT = 1024 * 1024
STDERR_LIMIT = 64 * 1024
# Issue #268: the budget a request that starts the session may choose (`startTimeoutMs`) for that
# request: a cold TShark loading its Lua can take far longer than a decode on a warm one.
START_TIMEOUT_LIMIT_MS = 60000
# The end of the tools' diagnostics a failed result carries (Lua errors), in characters and lines.
DIAGNOSTIC_TAIL_CHARS = 2048
DIAGNOSTIC_TAIL_LINES = 20
# The stages of a request, as a failed result names the one it failed in, and the key of each
# stage's time in a result's `timings`.
STAGES = ("session_start", "bridge", "decode")
STAGE_TIMINGS = {"session_start": "startMs", "bridge": "bridgeMs", "decode": "decodeMs"}
# A tree's depth in items (the host shows rows up to depth 32).
PDML_DEPTH_LIMIT = 32
PACKET_START = b"<packet>"
PACKET_END = b"</packet>"
# The `limit` of a tree cut at a PDML limit (#198), and its result's reason.
PDML_ITEMS = {"name": "pdmlItems", "reason": "pdml_item_limit", "maximum": PDML_NODE_LIMIT}
PDML_BYTES = {"name": "pdmlBytes", "reason": "pdml_byte_limit", "maximum": PDML_LIMIT}
ORIGIN = "engine_data_source_unresolved"


def remaining(deadline):
    value = deadline - time.monotonic()
    if value <= 0:
        raise ProofError("execution_timeout")
    return value


def operation_before(operation, deadline):
    """A blocked pipe cannot hold the protocol thread beyond its deadline.

    A timed-out operation is fatal to the channel. The native host then reaps
    its group/job, releasing blocked readers/writers and any Lua descendants.
    """
    done = threading.Event()
    result = []

    def run():
        try:
            result.append((True, operation()))
        except (ProofError, OSError, ValueError) as error:
            result.append((False, error))
        finally:
            done.set()

    threading.Thread(target=run, daemon=True).start()
    try:
        wait_seconds = remaining(deadline)
    except ProofError:
        # Starting the writer can exhaust the budget on a busy host. Keep the
        # same explicit timeout diagnostic as a pipe that expires during wait.
        LOG.warning("preview_pipe_timeout")
        raise
    if not done.wait(wait_seconds):
        LOG.warning("preview_pipe_timeout")
        raise ProofError("execution_timeout")
    if not result[0][0]:
        if isinstance(result[0][1], ProofError):
            raise result[0][1]
        raise ProofError("engine_io_error") from result[0][1]
    return result[0][1]


def write_before(stream, data, deadline):
    def write():
        view = memoryview(data)
        while view:
            count = stream.write(view)
            if count is None or count <= 0:
                raise OSError("pipe write made no progress")
            view = view[count:]
        stream.flush()

    operation_before(write, deadline)


def read_exact(stream, size):
    chunks = bytearray()
    while len(chunks) < size:
        block = stream.read(size - len(chunks))
        if not block:
            raise ProofError("invalid_frame")
        chunks.extend(block)
    return bytes(chunks)


def unique_object(pairs):
    result = {}
    for name, value in pairs:
        if name in result:
            raise ProofError("invalid_json")
        result[name] = value
    return result


def invalid_constant(_):
    raise ProofError("invalid_json")


def read_frame(stream):
    first = stream.read(1)  # Idle warm sessions are allowed to wait for input.
    if not first:
        return None
    deadline = time.monotonic() + 10
    header = first + operation_before(lambda: read_exact(stream, 3), deadline)
    size = struct.unpack(">I", header)[0]
    if not 0 < size <= REQUEST_LIMIT:
        raise ProofError("request_limit")
    data = operation_before(lambda: read_exact(stream, size), deadline)
    try:
        value = json.loads(
            data.decode("utf-8"), object_pairs_hook=unique_object, parse_constant=invalid_constant
        )
    except (ValueError, UnicodeError, RecursionError) as error:
        raise ProofError("invalid_json") from error
    if type(value) is not dict:
        raise ProofError("invalid_request")
    return value


def encode_frame(value, limit=RESPONSE_LIMIT):
    data = json.dumps(value, ensure_ascii=True, separators=(",", ":"), allow_nan=False).encode(
        "ascii"
    )
    if not 0 < len(data) <= limit:
        raise ProofError("response_limit")
    return struct.pack(">I", len(data)) + data


def byte_limit(maximum, shown, total, needed, tree=None):
    """What a result cut off at its byte limit says about it (#183): the limit, the rows shown
    and in the tree, and the bytes the whole result needed. `tree` names the PDML limit that cut
    the tree first (#198); `total` is then the rows the worker read."""
    limit = {"name": "bytes", "maximum": maximum, "shownRows": shown, "totalRows": total,
             "neededBytes": needed}
    if tree:
        limit["tree"] = tree
    return limit


def _fit_response(response, limit=RESPONSE_LIMIT, describe_limit=True):
    """Retain an exact preorder row prefix within the compact ASCII body cap `limit`. With
    `describe_limit`, a cut result names its limit (#183); a result contract without that
    object (a Python decoder's) budgets none of its bytes."""
    total = len(response["fields"])
    try:
        frame = encode_frame(response, limit)
    except ProofError:
        needed = len(json.dumps(response, ensure_ascii=True, separators=(",", ":"),
                                allow_nan=False))
        # A tree already cut at the row limit counts its rows, not the rows rendered; one cut at
        # a PDML limit counts the rows read and names that limit (#198).
        earlier = response.get("limit", {})
        rows = earlier.get("totalRows", earlier.get("readRows", total))
        tree = earlier["name"] if "readRows" in earlier else None
        fitted = dict(response)
        fitted.pop("limit", None)
        fitted.update(complete=False, limited=True, reason="response_limit", fields=[])
        if describe_limit:
            # The row count is a placeholder with the most digits it can have; the final count
            # only shrinks the body.
            fitted["limit"] = byte_limit(limit, total, rows, needed, tree)
        # Empty-array brackets and all final limited-result metadata are already
        # counted. A whole row replaces no brackets; only subsequent rows add a comma.
        used = len(encode_frame(fitted, limit)) - 4
        for field in response["fields"]:
            try:
                size = len(encode_frame(field, limit)) - 4
            except ProofError:
                break  # No truncation or skipping of an oversized row.
            size += bool(fitted["fields"])
            if used + size > limit:
                break
            fitted["fields"].append(field)
            used += size
        if describe_limit:
            fitted["limit"] = byte_limit(limit, len(fitted["fields"]), rows, needed, tree)
        frame = encode_frame(fitted, limit)  # Authoritative final cap check.
        result = fitted
    else:
        result = response
    LOG.debug(
        "preview_response_budget retained=%d total=%d bytes=%d cap=%d",
        len(result["fields"]), total, len(frame) - 4, limit,
    )
    return result


def write_frame(stream, value):
    # Public helper also used by portable tests and native fixture drivers.
    frame = encode_frame(value, REQUEST_LIMIT)
    write_before(stream, frame, time.monotonic() + 1)


def validate_pack_lua(packs):
    """Configuration pack Lua (docs/plugin-repositories.md 4.3): a list of
    {"id", "files"} in pack ID order, at most 8 files per pack. Returns all files."""
    if type(packs) is not list or len(packs) > PROFILE_LUA_LIMIT:
        raise ProofError("input_limit")
    files = []
    seen = set()
    for pack in packs:
        if type(pack) is not dict or set(pack) != {"id", "files"}:
            raise ProofError("invalid_profile")
        if (
            type(pack["id"]) is not str
            or not re.fullmatch(r"[a-z0-9][a-z0-9._-]{0,127}", pack["id"])
            or pack["id"] in seen
        ):
            raise ProofError("invalid_profile")
        seen.add(pack["id"])
        if type(pack["files"]) is not list or not 1 <= len(pack["files"]) <= PACK_LUA_LIMIT:
            raise ProofError("input_limit")
        files.extend(pack["files"])
    return files


def lua_string(text):
    """A Lua string literal for any text: bytes outside printable ASCII, quotes and
    backslashes become three-digit decimal escapes (valid in Lua 5.1 to 5.4)."""
    parts = []
    for byte in text.encode("utf-8"):
        character = chr(byte)
        if 32 <= byte < 127 and character not in '"\\':
            parts.append(character)
        else:
            parts.append("\\%03d" % byte)
    return '"' + "".join(parts) + '"'


def pack_loader(pack_id, files):
    """A loader that runs one pack's files, in order, in one environment of their own whose
    reads fall back to the global table, so two packs never overwrite each other's globals
    while the Wireshark API stays reachable. `files` are (copy path, display name) pairs."""
    entries = "\n".join(
        "  { %s, %s }," % (lua_string(str(path)), lua_string(name)) for path, name in files
    )
    return (
        "-- Generated by CILogg: the Lua files of configuration pack %s.\n"
        "local environment = setmetatable({}, { __index = _G })\n"
        "local files = {\n%s\n}\n"
        "for _, file in ipairs(files) do\n"
        '  local handle = assert(io.open(file[1], "rb"))\n'
        '  local source = handle:read("*a")\n'
        "  handle:close()\n"
        "  local chunk, message\n"
        "  if setfenv then\n"
        '    chunk, message = loadstring(source, "@" .. file[2])\n'
        "    if chunk then setfenv(chunk, environment) end\n"
        "  else\n"
        '    chunk, message = load(source, "@" .. file[2], "t", environment)\n'
        "  end\n"
        "  if not chunk then error(message, 0) end\n"
        "  chunk()\n"
        "end\n" % (pack_id, entries)
    )


def validate_request(value):
    keys = {"version", "id", "op", "profile", "payloadBase64", "timeoutMs"}
    # `responseLimit`: the result's byte limit this request chooses (#183). `startTimeoutMs`: the
    # budget of a request that starts the session (#268).
    if (
        type(value) is not dict
        or not keys <= set(value)
        or not set(value) - keys <= {"responseLimit", "startTimeoutMs"}
    ):
        raise ProofError("invalid_request")
    if type(value["version"]) is not int or value["version"] != 1:
        raise ProofError("unsupported_version")
    if type(value["id"]) is not str or not re.fullmatch(r"[A-Za-z0-9_.:-]{1,128}", value["id"]):
        raise ProofError("invalid_id")
    if value["op"] != "evaluate" or type(value["op"]) is not str:
        raise ProofError("invalid_operation")
    if type(value["timeoutMs"]) is not int or not 1 <= value["timeoutMs"] <= 10000:
        raise ProofError("invalid_limits")
    limit = value.get("responseLimit", RESPONSE_LIMIT)
    if type(limit) is not int or not RESPONSE_LIMIT_MIN <= limit <= RESPONSE_LIMIT_MAX:
        raise ProofError("invalid_limits")
    start = value.get("startTimeoutMs", value["timeoutMs"])
    if type(start) is not int or not 1 <= start <= START_TIMEOUT_LIMIT_MS:
        raise ProofError("invalid_limits")
    profile = value["profile"]
    base_keys = {"tshark", "text2pcap", "lua", "dissector", "protocol"}
    if type(profile) is not dict or set(profile) not in (base_keys, base_keys | {"packLua"}):
        raise ProofError("invalid_profile")
    if type(profile["lua"]) is not list or len(profile["lua"]) > USER_LUA_LIMIT:
        raise ProofError("input_limit")
    pack_files = validate_pack_lua(profile.get("packLua", []))
    if len(profile["lua"]) + len(pack_files) > PROFILE_LUA_LIMIT:
        raise ProofError("input_limit")
    for path in [profile["tshark"], profile["text2pcap"]] + profile["lua"] + pack_files:
        if (
            type(path) is not str
            or not path
            or len(path) > 32768
            or "\x00" in path
            or not Path(path).is_absolute()
        ):
            raise ProofError("invalid_profile")
        if not Path(path).is_file():
            raise ProofError("input_missing")
    validate_dissector(profile["dissector"])
    if (
        type(profile["protocol"]) is not str
        or len(profile["protocol"]) > 128
        or "\x00" in profile["protocol"]
    ):
        raise ProofError("invalid_profile")
    encoded = value["payloadBase64"]
    if type(encoded) is not str or len(encoded) > 4 * ((PAYLOAD_LIMIT + 2) // 3):
        raise ProofError("input_limit")
    try:
        payload = base64.b64decode(encoded, validate=True)
    except (ValueError, binascii.Error) as error:
        raise ProofError("invalid_payload") from error
    if base64.b64encode(payload).decode("ascii") != encoded:
        raise ProofError("invalid_payload")
    if not 0 < len(payload) <= PAYLOAD_LIMIT:
        raise ProofError("input_limit")
    return payload


def response_base(identity, profile):
    return {
        "version": 1,
        "id": identity,
        "backend": "tshark_lua",
        "state": "failed",
        "reason": "",
        "available": False,
        "complete": False,
        "limited": False,
        "previewName": profile.get("protocol") or profile.get("dissector", ""),
        "offsetSpace": ORIGIN,
        "messageCompleteness": "not_reported",
        "messageIntegrity": "not_reported",
        "fields": [],
    }


# Transport metadata, including synthetic capture timestamps, is not part of a result.
TRANSPORT_NAMES = {"frame", "geninfo", "exported_pdu"}


def count_rows(packets):
    """The rows the tree has: what render_fields shows without its row limit (#183)."""

    def count(node):
        if node["attributes"].get("name") in TRANSPORT_NAMES:
            return 0
        return (node["kind"] != "packet") + sum(count(child) for child in node["children"])

    return sum(count(packet) for packet in packets)


# Items without a field of their own: a Lua TreeItem added with a text label, and legacy text.
TEXT_ONLY_NAMES = {"", "_ws.lua.text", "text"}
# Wireshark marks a label it cut off with this after the field's name, and a value it cut off
# with an ellipsis at its end.
TRUNCATED_LABEL = " […]"
ELLIPSIS = "…"


def display_columns(kind, attr):
    """A row's columns as Wireshark shows the item (#181): Name, the dissector's display text as
    Value (its showname after "label: "), Raw (the raw bytes, or else the raw show value), Pos and
    Size. A text-only item is named by its text; a protocol keeps its showname;
    a label Wireshark cut off keeps the whole raw show value."""
    name = attr.get("name", "")
    show, showname = attr.get("show"), attr.get("showname")
    text_only = kind != "proto" and name in TEXT_ONLY_NAMES and bool(showname or show)
    if text_only:
        name, value = showname or show, ""
    elif kind == "proto" or showname is None or ": " not in showname:
        value = show if show is not None else showname or ""
    else:
        # Wireshark marks a label it cut with " […]" right after the field's name ("Name […]: ..."),
        # and a value it cut with "…" after a prefix of the value. The same text elsewhere is the
        # dissector's own (appended text).
        label, value = showname.split(": ", 1)
        cut_value = (
            bool(show) and value.endswith(ELLIPSIS) and show != value
            and show.startswith(value[:-1])
        )
        if show and (label.endswith(TRUNCATED_LABEL) or cut_value):
            value = show
    # The raw bytes, or else the raw show value; a text-only item's text is its name already.
    raw = attr.get("value")
    if raw is None:
        raw = "" if text_only else show or ""
    return [name, value, raw, attr.get("pos", ""), attr.get("size", "")]


def render_fields(packets, limit=FIELD_LIMIT):
    result = []
    limited = False

    def visit(node, depth):
        nonlocal limited
        if node["attributes"].get("name") in TRANSPORT_NAMES:
            return
        if node["kind"] != "packet":
            if len(result) == limit:
                limited = True
                return
            attr = node["attributes"]
            result.append(
                {
                    "columns": display_columns(node["kind"], attr),
                    "depth": depth,
                    "attributes": attr,
                    "positionOrigin": ORIGIN,
                    "id": node["id"],
                }
            )
            depth += 1
        for child in node["children"]:
            visit(child, depth)

    for packet in packets:
        visit(packet, 0)
    return result, limited


class EngineProcess:
    """Continuously drain two pipes with strict retained-byte bounds."""

    def __init__(self, owner, arguments, cwd, env, framed=False):
        # `framed`: the engine's PDML stream, read packet by packet and cut at PDML_LIMIT (#198).
        self.framed = framed
        self.process = owner.spawn(
            [str(arg) for arg in arguments],
            cwd=cwd,
            env=env,
            stdin=subprocess.PIPE,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            bufsize=0,
        )
        self.buffers = [bytearray(), bytearray()]
        self.eof = [False, False]
        self.failure = None
        # A packet cut at PDML_LIMIT (#198): its kept bytes, and while the rest is still read,
        # the last bytes that could begin its end tag.
        self.cut = None
        self.discarding = False
        self.tail = b""
        self.condition = threading.Condition()
        self.readers = []
        for index, stream in enumerate((self.process.stdout, self.process.stderr)):
            reader = threading.Thread(target=self.drain, args=(index, stream), daemon=True)
            reader.start()
            self.readers.append(reader)
        LOG.debug(
            "preview_process_started pid=%d tool=%s", self.process.pid, Path(arguments[0]).name
        )

    def drain(self, index, stream):
        try:
            while True:
                block = stream.read(16384)
                with self.condition:
                    if not block:
                        self.eof[index] = True
                        self.condition.notify_all()
                        return
                    if index == 0 and self.framed:
                        self.take_pdml(block)
                    elif index == 0 and len(self.buffers[0]) + len(block) > PDML_LIMIT:
                        # A tool's output (text2pcap, tshark -G) past the limit fails.
                        self.failure = "output_limit"
                        self.condition.notify_all()
                        return
                    elif index == 0:
                        self.buffers[0].extend(block)
                    elif len(self.buffers[1]) + len(block) > STDERR_LIMIT:
                        # Its own reason (#198): the diagnostics, not the PDML, passed a limit.
                        self.failure = "diagnostic_limit"
                        self.condition.notify_all()
                        return
                    else:
                        self.buffers[1].extend(block)
                    self.condition.notify_all()
        except (OSError, ValueError):
            with self.condition:
                self.failure = "engine_read_error"
                self.condition.notify_all()

    def take_pdml(self, block):
        """Keep at most PDML_LIMIT bytes of a packet (#198). A packet past it keeps its first
        PDML_LIMIT bytes as `cut`; the rest is read and dropped up to its end, so the engine stays
        in step for the next packet. Called with the condition held."""
        buffer = self.buffers[0]
        if self.discarding:
            window = self.tail + block
            end = window.find(PACKET_END)
            if end < 0:
                self.tail = window[-(len(PACKET_END) - 1):]
                return
            self.discarding, self.tail = False, b""
            block = window[end + len(PACKET_END):]
        buffer.extend(block)
        if len(buffer) <= PDML_LIMIT:
            return
        # The limit counts the packet's bytes from `<packet>` to its end tag, so the session's
        # PDML header before the first packet does not count (review of #204).
        start = max(buffer.find(PACKET_START), 0)
        if len(buffer) - start <= PDML_LIMIT:
            return
        end = buffer.find(PACKET_END, start)
        if 0 <= end and end + len(PACKET_END) - start <= PDML_LIMIT:
            return  # A whole packet within the limit; what follows it is at most `</pdml>`.
        self.cut = bytes(buffer[: start + PDML_LIMIT])
        if end < 0:
            self.tail = bytes(buffer[-(len(PACKET_END) - 1):])
            self.discarding = True
            buffer.clear()
        else:
            del buffer[: end + len(PACKET_END)]
        LOG.warning("preview_pdml_byte_limit limit=%d", PDML_LIMIT)

    def check(self):
        if self.failure:
            raise ProofError(self.failure)
        diagnostics = bytes(self.buffers[1]).lower()
        if b"lua error" in diagnostics or b"error during loading" in diagnostics:
            raise ProofError("lua_failure")

    def finished(self, deadline):
        self.process.stdin.close()
        with self.condition:
            while not all(self.eof):
                self.check()
                self.condition.wait(min(0.02, remaining(deadline)))
            self.check()
        try:
            code = self.process.wait(timeout=remaining(deadline))
        except subprocess.TimeoutExpired as error:
            raise ProofError("execution_timeout") from error
        if code:
            raise ProofError("engine_failure")
        return bytes(self.buffers[0])

    def packet(self, deadline):
        """The next packet's PDML and whether it was cut at PDML_LIMIT (#198). A cut packet is
        returned once the engine has written all of it, so the next one starts in step."""
        with self.condition:
            while True:
                self.check()
                cut = self.cut is not None and not self.discarding
                buffer = self.cut if cut else self.buffers[0]
                start = buffer.find(b"<packet>")
                end = len(buffer) if cut else buffer.find(PACKET_END)
                if start >= 0 and end >= start:
                    prefix = bytes(buffer[:start])
                    if prefix.strip() and (
                        len(prefix) > 8192
                        or b"<pdml " not in prefix
                        or b"<!DOCTYPE" in prefix.upper()
                        or b"<!ENTITY" in prefix.upper()
                    ):
                        raise ProofError("invalid_pdml")
                    if cut:
                        self.cut = None
                        return b"<pdml>" + buffer[start:], True
                    packet = bytes(buffer[start : end + len(PACKET_END)])
                    del buffer[: end + len(PACKET_END)]
                    return b"<pdml>" + packet + b"</pdml>", False
                if cut:
                    raise ProofError("invalid_pdml")  # No packet in the PDML read.
                if self.eof[0] or self.process.poll() is not None:
                    raise ProofError("engine_failure")
                self.condition.wait(min(0.02, remaining(deadline)))

    def close_streams(self):
        for reader in self.readers:
            reader.join(timeout=1)
        for stream in (self.process.stdout, self.process.stderr):
            stream.close()


def diagnostic_tail(data):
    """The end of a tool's diagnostics as text (#268): its last lines, without control characters
    other than tabs and line ends, at most DIAGNOSTIC_TAIL_CHARS characters."""
    text = bytes(data).decode("utf-8", "replace").replace("\r\n", "\n").replace("\r", "\n")
    text = "".join(c for c in text if c in "\n\t" or (c.isprintable() and c != "\x7f"))
    lines = [line.rstrip() for line in text.split("\n") if line.strip()]
    return "\n".join(lines[-DIAGNOSTIC_TAIL_LINES:])[-DIAGNOSTIC_TAIL_CHARS:]


def capture_record(data):
    """Accept exactly one classic-PCAP named Exported-PDU record from text2pcap."""
    if len(data) < 40 or len(data) > PAYLOAD_LIMIT + 65536:
        raise ProofError("invalid_capture")
    endian = {b"\xd4\xc3\xb2\xa1": "<", b"\xa1\xb2\xc3\xd4": ">"}.get(data[:4])
    if not endian:
        raise ProofError("invalid_capture")
    major, minor, _, _, snaplen, linktype = struct.unpack(endian + "HHIIII", data[4:24])
    _, _, captured, original = struct.unpack(endian + "IIII", data[24:40])
    if (
        (major, minor) != (2, 4)
        or linktype != 252
        or captured != original
        or captured > snaplen
        or len(data) != 40 + captured
    ):
        raise ProofError("invalid_capture")
    # The engine stream has a fixed byte order. Convert only record framing;
    # the actual Exported-PDU bytes remain verbatim text2pcap output.
    record = struct.pack("<IIII", 0, 0, captured, original) + data[40:]
    header = struct.pack("<IHHIIII", 0xA1B2C3D4, 2, 4, 0, 0, 262144, 252)
    return header, record


class PreviewWorker:
    def __init__(self, workspace=None):
        self.temporary = tempfile.TemporaryDirectory(prefix="preview-", dir=workspace)
        self.root = Path(self.temporary.name).resolve()
        self.owner = ProcessOwner(inherit_group=True)
        self.engine = None
        self.processes = []
        self.identity = None
        self.scripts = []
        self.script_hashes = []
        # Issue #268: where the current request is, for its result: the deadline it runs to, the
        # stage, when that stage began, the stages' times, and the diagnostics of the last tool
        # that failed.
        self.deadline = None
        self.stage = STAGES[0]
        self.stage_started = time.monotonic()
        self.timings = {}
        self.tool_diagnostics = b""
        self.engine_mark = 0
        self.env = os.environ.copy()
        for name in list(self.env):
            if name.startswith(("WIRESHARK_", "LUA_")):
                del self.env[name]
        # Wireshark's personal and global folders, Lua plugins included, all point into the
        # session's folder (start() checks it with `tshark -G folders`): a copy of a pack's
        # dissector in the user's own Wireshark plugins never loads next to the pack's (#268).
        for name, relative in (
            ("WIRESHARK_CONFIG_DIR", "config"),
            ("WIRESHARK_PLUGIN_DIR", "plugins"),
            ("APPDATA", "appdata"),
            ("LOCALAPPDATA", "localappdata"),
            ("HOME", "home"),
            ("USERPROFILE", "home"),
            ("XDG_CONFIG_HOME", "xdg-config"),
            ("XDG_DATA_HOME", "xdg-data"),
            ("XDG_CACHE_HOME", "xdg-cache"),
        ):
            path = self.root / relative
            path.mkdir(exist_ok=True)
            self.env[name] = str(path)

    def command(self, arguments, deadline):
        child = EngineProcess(self.owner, arguments, self.root, self.env)
        self.processes.append(child)
        try:
            return child.finished(deadline)
        except ProofError:
            # What the tool said, for the failed result (#268).
            with child.condition:
                self.tool_diagnostics = bytes(child.buffers[1])
            raise
        finally:
            if child.process.poll() is not None:
                child.close_streams()
                self.processes.remove(child)
                self.owner.processes.remove(child.process)

    def copy_script(self, original, path, deadline):
        remaining(deadline)
        with Path(original).open("rb") as source:
            body = source.read(LUA_FILE_LIMIT + 1)
        if len(body) > LUA_FILE_LIMIT:
            raise ProofError("input_limit")
        path.write_bytes(body)
        self.script_hashes.append(hashlib.sha256(body).hexdigest())

    def start(self, profile, deadline):
        packs = profile.get("packLua", [])
        identity = (
            profile["tshark"],
            profile["text2pcap"],
            tuple(profile["lua"]),
            tuple((pack["id"], tuple(pack["files"])) for pack in packs),
        )
        if self.identity is not None:
            if identity != self.identity:
                raise ProofError("session_configuration_changed")
            LOG.debug("preview_session_reused pid=%d", self.engine.process.pid)
            return
        self.identity = identity
        # Packs load in ID order, each through its own loader, then the user's scripts. Only the
        # copies run, so a file changed later is not picked up by this session.
        for pack_index, pack in enumerate(packs):
            folder = self.root / f"pack-{pack_index}"
            folder.mkdir()
            copies = []
            for index, original in enumerate(pack["files"]):
                path = folder / f"{index}.lua"
                self.copy_script(original, path, deadline)
                copies.append((path, pack["id"] + "/" + Path(original).name))
            loader = self.root / f"pack-{pack_index}-loader.lua"
            loader.write_text(pack_loader(pack["id"], copies), encoding="utf-8")
            self.scripts.append(loader)
        for index, original in enumerate(profile["lua"]):
            path = self.root / f"selected-{index}.lua"
            self.copy_script(original, path, deadline)
            self.scripts.append(path)
        folders = self.command([profile["tshark"], "-G", "folders"], deadline)
        reported = {
            line.split("\t", 1)[0].split(":", 1)[0].strip(): line.split("\t", 1)[1].strip()
            for line in folders.decode("utf-8").splitlines()
            if "\t" in line
        }
        isolated = {
            "Personal configuration",
            "Personal Plugins",
            "Global Plugins",
            "Personal Lua Plugins",
            "Global Lua Plugins",
        }
        if not isolated.issubset(reported) or not all(
            self.root in Path(reported[name]).resolve().parents for name in isolated
        ):
            raise ProofError("plugin_isolation_unverified")
        LOG.debug(
            "preview_plugin_isolation_verified folders=%d scripts=%d",
            len(isolated),
            len(self.scripts),
        )
        extension = [part for path in self.scripts for part in ("-X", "lua_script:" + str(path))]
        self.engine = EngineProcess(
            self.owner,
            [profile["tshark"], "-n", *extension, "-l", "-r", "-", "-T", "pdml"],
            self.root,
            self.env,
            framed=True,
        )
        self.processes.append(self.engine)

    def enter(self, stage):
        """Ends the current stage's time, added to that stage's total, and begins `stage` (#268).
        A stage can come back: a cold session's first packet is still its start."""
        now = time.monotonic()
        key = STAGE_TIMINGS[self.stage]
        self.timings[key] = self.timings.get(key, 0) + int((now - self.stage_started) * 1000)
        self.stage, self.stage_started = stage, now

    def failure_details(self):
        """The stage a failed request was in, the stages' times up to the failure and the end of
        what TShark (or the tool that failed) wrote to stderr (#268)."""
        timings = dict(self.timings)
        key = STAGE_TIMINGS[self.stage]
        timings[key] = timings.get(key, 0) + int((time.monotonic() - self.stage_started) * 1000)
        # What TShark wrote during this request only (review of #285): its stderr buffer holds the
        # whole session's; a failure of text2pcap shows only text2pcap's own.
        engine = b""
        if self.engine is not None and self.stage != STAGES[1]:
            with self.engine.condition:
                whole = bytes(self.engine.buffers[1])
            engine = whole[self.engine_mark:]
            # EngineProcess.check() fails on a Lua error anywhere in the session's stderr; one that
            # arrived just before this request's mark is still the one that failed it.
            # (The mark can also fall inside its message: what this request read lacks the marker.)
            markers = (b"lua error", b"error during loading")
            if not any(m in engine.lower() for m in markers) and any(
                m in whole.lower() for m in markers
            ):
                engine = whole
        return {
            "stage": self.stage,
            "timings": timings,
            "diagnostics": diagnostic_tail(self.tool_diagnostics or engine),
        }

    def evaluate(self, request):
        started = time.monotonic()
        self.deadline, self.tool_diagnostics = None, b""
        # Where this request's TShark diagnostics begin; a cold session's start them all.
        self.engine_mark = 0
        if self.engine is not None:
            with self.engine.condition:
                self.engine_mark = len(self.engine.buffers[1])
        self.stage, self.stage_started = STAGES[0], started
        self.timings = {"coldStart": self.engine is None}
        payload = validate_request(request)
        # A request that starts the session runs to its start budget when that is longer (#268):
        # Python, TShark and its Lua starting cold can take many seconds on a busy computer.
        budget = request["timeoutMs"]
        if self.engine is None:
            budget = max(budget, request.get("startTimeoutMs", budget))
        deadline = started + budget / 1000
        self.deadline = deadline
        profile = request["profile"]
        self.start(profile, deadline)
        self.enter(STAGES[1])
        dump = self.root / "input.hex"
        capture = self.root / "input.pcap"
        dump.write_text(hexdump(payload, PAYLOAD_LIMIT), encoding="ascii")
        capture.unlink(missing_ok=True)
        self.command(
            [
                profile["text2pcap"],
                "-q",
                "-F",
                "pcap",
                "-m",
                "262144",
                "-P",
                profile["dissector"],
                dump,
                capture,
            ],
            deadline,
        )
        if not capture.is_file() or capture.stat().st_size > PAYLOAD_LIMIT + 65536:
            raise ProofError("bridge_output_limit")
        header, record = capture_record(capture.read_bytes())
        # TShark loads its Lua while it reads its first packet: on a cold session that wait (and a
        # Lua error it reports) belongs to the session's start, not to the decode (review of #285).
        first_packet = self.timings.get("coldStart", False)
        self.enter(STAGES[0] if first_packet else STAGES[2])
        if not getattr(self, "header_written", False):
            record = header + record
            self.header_written = True
        write_before(self.engine.process.stdin, record, deadline)
        data, bytes_cut = self.engine.packet(deadline)
        if first_packet:
            self.enter(STAGES[2])
        packets, items_cut = normalize_pdml_prefix(
            data, node_limit=PDML_NODE_LIMIT, depth_limit=PDML_DEPTH_LIMIT, whole=not bytes_cut
        )
        # The PDML limit that cut the tree (#198): the item limit falls within the bytes read.
        pdml_cut = PDML_ITEMS if items_cut else PDML_BYTES if bytes_cut else None
        if len(packets) != 1:
            raise ProofError("invalid_pdml")
        if fields_named(packets, "_ws.lua.error") or any(
            "lua error" in node["attributes"].get("show", "").lower()
            for node in fields_named(packets, "_ws.expert.message")
        ):
            raise ProofError("lua_failure")
        tree = packets
        fields, limited = render_fields(tree)
        if not fields:
            if pdml_cut:
                raise ProofError(pdml_cut["reason"])  # The PDML read ends before a row.
            # Missing entrypoints can leave only the real engine's transport
            # envelope. This is absence of decoded output, not a protocol-name
            # comparison: an alias may legitimately emit differently named nodes.
            LOG.warning("preview_no_decoded_fields id=%s", request["id"])
            raise ProofError("dissector_not_dispatched")
        if profile["protocol"]:

            def selected_protocols(nodes):
                selected = []
                for node in nodes:
                    if node["attributes"].get("name") in {"frame", "geninfo", "exported_pdu"}:
                        continue
                    if (
                        node["kind"] == "proto"
                        and node["attributes"].get("name") == profile["protocol"]
                    ):
                        # Keep each selected subtree once, including any nested
                        # occurrence of the same protocol already in that tree.
                        selected.append(node)
                    else:
                        selected.extend(selected_protocols(node["children"]))
                return selected

            tree = selected_protocols(packets)
            if not tree:
                if pdml_cut:
                    # The protocol may follow the cut: no row to show in the part read.
                    raise ProofError(pdml_cut["reason"])
                LOG.warning("preview_protocol_not_found id=%s", request["id"])
                raise ProofError("protocol_not_found")
            fields, limited = render_fields(tree)
            selected = tree
            LOG.debug("preview_protocol_selected id=%s subtrees=%d", request["id"], len(selected))
        else:
            LOG.debug("preview_all_decoded_fields_selected id=%s", request["id"])
        response = response_base(request["id"], profile)
        cut = bool(limited or pdml_cut)
        response.update(
            state="completed",
            available=True,
            complete=not cut,
            limited=cut,
            reason=pdml_cut["reason"] if pdml_cut else "rendered_field_limit" if limited else "",
            fields=fields,
            enginePid=self.engine.process.pid,
            scriptSha256=self.script_hashes,
        )
        if pdml_cut:
            # A tree past what the worker reads (#198): its whole size is not known, only the
            # rows in the part read.
            response["limit"] = {"name": pdml_cut["name"], "maximum": pdml_cut["maximum"],
                                 "shownRows": len(fields), "readRows": count_rows(tree)}
        elif limited:
            # Which limit cut the tree, and by how much (#183).
            response["limit"] = {"name": "rows", "maximum": FIELD_LIMIT,
                                 "shownRows": len(fields), "totalRows": count_rows(tree)}
        self.enter(STAGES[2])
        response["timings"] = dict(self.timings)
        response = _fit_response(response, request.get("responseLimit", RESPONSE_LIMIT))
        remaining(deadline)
        LOG.info(
            "preview_evaluated id=%s pid=%d payload_bytes=%d fields=%d limited=%s timings=%s",
            request["id"],
            self.engine.process.pid,
            len(payload),
            len(response["fields"]),
            response["limited"],
            json.dumps(response["timings"], sort_keys=True),
        )
        return response

    def close(self):
        try:
            self.owner.close()
        finally:
            for child in self.processes:
                child.close_streams()
            self.temporary.cleanup()
        LOG.debug("preview_session_closed")


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--workspace", type=Path)
    args = parser.parse_args(argv)
    logging.basicConfig(level=logging.DEBUG, format="%(levelname)s %(name)s %(message)s")
    worker = PreviewWorker(args.workspace)
    try:
        while True:
            request = None
            try:
                request = read_frame(sys.stdin.buffer)
                if request is None:
                    return 0
                started = time.monotonic()
                response = worker.evaluate(request)
            except (ProofError, OSError, ValueError, RecursionError) as error:
                reason = str(error) if isinstance(error, ProofError) else "engine_io_error"
                LOG.warning("preview_channel_failed reason=%s", reason)
                identity = request.get("id", "") if type(request) is dict else ""
                if type(identity) is str and re.fullmatch(r"[A-Za-z0-9_.:-]{1,128}", identity):
                    response = response_base(identity, {})
                    response["reason"] = reason
                    # Where it failed, after how long, and what TShark said (#268).
                    details = worker.failure_details()
                    LOG.warning(
                        "preview_failure_details stage=%s timings=%s diagnostic_chars=%d",
                        details["stage"],
                        json.dumps(details["timings"], sort_keys=True),
                        len(details["diagnostics"]),
                    )
                    response.update(details)
                    response["limited"] = reason in {
                        "request_limit",
                        "response_limit",
                        "input_limit",
                        "output_limit",
                        "pdml_item_limit",
                        "pdml_byte_limit",
                        "depth_limit",
                        "diagnostic_limit",
                        "bridge_output_limit",
                    }
                    write_before(sys.stdout.buffer, encode_frame(response), time.monotonic() + 1)
                return 1  # Fatal: host must reap/reset the entire channel group.
            write_before(
                sys.stdout.buffer,
                encode_frame(response, request.get("responseLimit", RESPONSE_LIMIT)),
                # A request that started the session runs to its start budget (#268).
                worker.deadline or started + request["timeoutMs"] / 1000,
            )
    finally:
        worker.close()


if __name__ == "__main__":
    try:
        raise SystemExit(main())
    except (ProofError, OSError, ValueError) as error:
        LOG.error(
            "preview_worker_failed reason=%s",
            str(error) if isinstance(error, ProofError) else "worker_io_error",
        )
        raise SystemExit(1)
