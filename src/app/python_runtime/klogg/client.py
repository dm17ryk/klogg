from __future__ import annotations

import base64
import json
import os
import socket
import threading
import time
import traceback
from collections import deque
from dataclasses import dataclass
from typing import Any, Callable, Deque, Dict, List, Mapping, Optional, Tuple, Union

from .exceptions import KloggError


def _load_script_args() -> Any:
    path = os.environ.get("CILOGG_SCRIPT_ARGS_JSON_FILE", "")
    if not path:
        return None
    with open(path, "r", encoding="utf-8") as handle:
        return json.load(handle)


def _set_script_args(value: Any) -> None:
    _get_client()._script_args = value


@dataclass
class ReceiveEvent:
    tab_id: str
    window_index: int
    tab_index: int
    file_path: str
    port_name: str
    text: str
    raw_bytes: bytes
    hex_string: str
    timestamp: str
    display_name: str = ""
    window_id: str = ""


@dataclass
class ResponseEvent:
    tab_id: str
    window_index: int
    tab_index: int
    file_path: str
    port_name: str
    matched_text: str
    raw_bytes: bytes
    hex_string: str
    timestamp: str
    response_id: int
    response_name: str
    counter: int
    display_name: str = ""
    window_id: str = ""


@dataclass
class SendEvent:
    tab_id: str
    window_index: int
    tab_index: int
    file_path: str
    port_name: str
    text: str
    raw_bytes: bytes
    hex_string: str
    timestamp: str
    display_name: str = ""
    window_id: str = ""


@dataclass
class ActionSendEvent:
    tab_id: str
    window_index: int
    tab_index: int
    file_path: str
    port_name: str
    text: str
    raw_bytes: bytes
    hex_string: str
    timestamp: str
    action_id: int
    action_name: str
    step_index: int = -1
    display_name: str = ""
    window_id: str = ""


@dataclass
class TabLifecycleEvent:
    tab_id: str
    window_index: int
    tab_index: int
    file_path: str
    display_name: str
    window_id: str
    source_type: str
    port_name: str
    timestamp: str
    event_type: str


@dataclass
class CommLifecycleEvent:
    tab_id: str
    window_index: int
    tab_index: int
    file_path: str
    display_name: str
    window_id: str
    source_type: str
    port_name: str
    timestamp: str
    event_type: str


class _RpcClient:
    MAX_EVENT_QUEUE = 1000

    def __init__(self) -> None:
        port = os.environ.get("CILOGG_SCRIPT_PORT", "")
        token = os.environ.get("CILOGG_SCRIPT_TOKEN", "")
        if not port or not token:
            raise RuntimeError("klogg scripting environment is not initialized")

        self._token = token
        self._sock = socket.create_connection(("127.0.0.1", int(port)))
        self._reader = self._sock.makefile("r", encoding="utf-8", newline="\n")
        self._next_id = 1
        self._script_args = _load_script_args()
        self._write_lock = threading.Lock()
        self._response_condition = threading.Condition()
        self._event_condition = threading.Condition()
        self._pending: Dict[int, Optional[Dict[str, Any]]] = {}
        self._event_queue: Deque[Dict[str, Any]] = deque()
        self._closed = False
        self._local_stop_requested = False
        self._dropped_events = 0
        self._receive_handlers: Dict[str, List[Callable[[ReceiveEvent], Any]]] = {}
        self._response_handlers: Dict[str, List[Tuple[Callable[[ResponseEvent], Any], Optional[int], str]]] = {}
        self._send_handlers: Dict[str, List[Callable[[SendEvent], Any]]] = {}
        self._action_send_handlers: Dict[str, List[Tuple[Callable[[ActionSendEvent], Any], Optional[int], str]]] = {}
        self._app_receive_handlers: List[Tuple[Callable[[ReceiveEvent], Any], str, str]] = []
        self._app_response_handlers: List[Tuple[Callable[[ResponseEvent], Any], Optional[int], str, str, str]] = []
        self._app_send_handlers: List[Tuple[Callable[[SendEvent], Any], str, str]] = []
        self._app_action_send_handlers: List[Tuple[Callable[[ActionSendEvent], Any], Optional[int], str, str, str]] = []
        self._tab_open_handlers: List[Callable[[TabLifecycleEvent], Any]] = []
        self._tab_close_handlers: List[Callable[[TabLifecycleEvent], Any]] = []
        self._comm_start_handlers: List[Callable[[CommLifecycleEvent], Any]] = []
        self._comm_stop_handlers: List[Callable[[CommLifecycleEvent], Any]] = []
        self._timers: Dict[int, Dict[str, Any]] = {}
        self._next_timer_id = 1
        self._reader_thread = threading.Thread(target=self._reader_loop, name="cilogg-rpc-reader", daemon=True)
        self._reader_thread.start()

    @property
    def script_args(self) -> Any:
        return self._script_args

    def _send_message(self, payload: Dict[str, Any], strict: bool = False) -> None:
        # `strict` (requests): the host cannot parse NaN or Infinity and would never answer, so
        # such a value raises ValueError here instead of leaving the caller waiting. A
        # notification waits for nothing and keeps the lenient encoding.
        raw = json.dumps(payload, separators=(",", ":"), allow_nan=not strict)
        with self._write_lock:
            self._sock.sendall(raw.encode("utf-8") + b"\n")

    def _send_notification(self, method: str, params: Optional[Dict[str, Any]] = None) -> None:
        try:
            self._send_message(
                {
                    "token": self._token,
                    "method": method,
                    "params": params or {},
                    "notification": True,
                }
            )
        except OSError:
            pass

    def _reader_loop(self) -> None:
        try:
            while True:
                line = self._reader.readline()
                if not line:
                    break

                payload = json.loads(line)
                if "id" in payload:
                    request_id = int(payload["id"])
                    with self._response_condition:
                        self._pending[request_id] = payload
                        self._response_condition.notify_all()
                    continue

                if payload.get("type") == "event":
                    self._queue_event(payload.get("event", {}))
        finally:
            self._closed = True
            with self._response_condition:
                self._response_condition.notify_all()
            with self._event_condition:
                self._event_condition.notify_all()

    def _queue_event(self, event: Dict[str, Any]) -> None:
        with self._event_condition:
            if len(self._event_queue) >= self.MAX_EVENT_QUEUE:
                self._event_queue.popleft()
                self._dropped_events += 1
                self._send_notification("report_event_stats", {"droppedEvents": self._dropped_events})
            self._event_queue.append(event)
            self._event_condition.notify_all()

    def request(self, method: str, params: Optional[Dict[str, Any]] = None) -> Dict[str, Any]:
        request_id = self._next_id
        self._next_id += 1
        with self._response_condition:
            self._pending[request_id] = None

        try:
            self._send_message(
                {
                    "id": request_id,
                    "token": self._token,
                    "method": method,
                    "params": params or {},
                },
                strict=True,
            )
        except BaseException:
            with self._response_condition:
                self._pending.pop(request_id, None)
            raise

        with self._response_condition:
            while self._pending.get(request_id) is None and not self._closed:
                self._response_condition.wait()
            response = self._pending.pop(request_id, None)

        if response is None:
            raise RuntimeError("klogg RPC connection closed")
        if not response.get("ok", False):
            raise RuntimeError(response.get("error", "unknown RPC error"))
        return response.get("result", {})

    def command(self, action: str, **request: Any) -> Dict[str, Any]:
        result = self.request("command", {"action": action, **request})
        # CILogg reports result codes in snake case ("success", "not_found", ...).
        code = str(result.get("code", "execution_failed"))
        if code.lower() != "success":
            raise KloggError(code, result.get("message", ""), result.get("payload", {}))
        return result.get("payload", {})

    def is_stop_requested(self) -> bool:
        if self._closed:
            return True
        result = self.request("is_stop_requested")
        return bool(result.get("stopRequested", False))

    def subscribe_event(
        self,
        selector: Dict[str, Any],
        event_type: str,
        *,
        response_id: Optional[int] = None,
        response_name: Optional[str] = None,
        action_id: Optional[int] = None,
        action_name: Optional[str] = None,
    ) -> Dict[str, Any]:
        payload = dict(selector)
        payload["eventType"] = event_type
        if response_id is not None:
            payload["responseId"] = int(response_id)
        if response_name:
            payload["responseName"] = response_name
        if action_id is not None:
            payload["actionId"] = int(action_id)
        if action_name:
            payload["actionName"] = action_name
        return self.request("subscribe_event", payload)

    def clear_event_handlers(self, selector: Dict[str, Any]) -> None:
        self.request("clear_event_handlers", dict(selector))

    def register_receive_handler(self, tab_id: str, handler: Callable[[ReceiveEvent], Any]) -> None:
        self._receive_handlers.setdefault(tab_id, []).append(handler)

    def register_response_handler(
        self,
        tab_id: str,
        handler: Callable[[ResponseEvent], Any],
        *,
        response_id: Optional[int] = None,
        response_name: str = "",
    ) -> None:
        self._response_handlers.setdefault(tab_id, []).append((handler, response_id, response_name))

    def clear_local_handlers(self, tab_id: str) -> None:
        self._receive_handlers.pop(tab_id, None)
        self._response_handlers.pop(tab_id, None)
        self._send_handlers.pop(tab_id, None)
        self._action_send_handlers.pop(tab_id, None)

    def clear_app_handlers(self) -> None:
        self._app_receive_handlers.clear()
        self._app_response_handlers.clear()
        self._app_send_handlers.clear()
        self._app_action_send_handlers.clear()
        self._tab_open_handlers.clear()
        self._tab_close_handlers.clear()
        self._comm_start_handlers.clear()
        self._comm_stop_handlers.clear()

    def register_send_handler(self, tab_id: str, handler: Callable[[SendEvent], Any]) -> None:
        self._send_handlers.setdefault(tab_id, []).append(handler)

    def register_action_send_handler(
        self,
        tab_id: str,
        handler: Callable[[ActionSendEvent], Any],
        *,
        action_id: Optional[int] = None,
        action_name: str = "",
    ) -> None:
        self._action_send_handlers.setdefault(tab_id, []).append((handler, action_id, action_name))

    def register_app_receive_handler(
        self, handler: Callable[[ReceiveEvent], Any], *, tab_id: str = "", port_name: str = ""
    ) -> None:
        self._app_receive_handlers.append((handler, tab_id, port_name))

    def register_app_response_handler(
        self,
        handler: Callable[[ResponseEvent], Any],
        *,
        response_id: Optional[int] = None,
        response_name: str = "",
        tab_id: str = "",
        port_name: str = "",
    ) -> None:
        self._app_response_handlers.append((handler, response_id, response_name, tab_id, port_name))

    def register_app_send_handler(
        self, handler: Callable[[SendEvent], Any], *, tab_id: str = "", port_name: str = ""
    ) -> None:
        self._app_send_handlers.append((handler, tab_id, port_name))

    def register_app_action_send_handler(
        self,
        handler: Callable[[ActionSendEvent], Any],
        *,
        action_id: Optional[int] = None,
        action_name: str = "",
        tab_id: str = "",
        port_name: str = "",
    ) -> None:
        self._app_action_send_handlers.append((handler, action_id, action_name, tab_id, port_name))

    def register_tab_open_handler(self, handler: Callable[[TabLifecycleEvent], Any]) -> None:
        self._tab_open_handlers.append(handler)

    def register_tab_close_handler(self, handler: Callable[[TabLifecycleEvent], Any]) -> None:
        self._tab_close_handlers.append(handler)

    def register_comm_start_handler(self, handler: Callable[[CommLifecycleEvent], Any]) -> None:
        self._comm_start_handlers.append(handler)

    def register_comm_stop_handler(self, handler: Callable[[CommLifecycleEvent], Any]) -> None:
        self._comm_stop_handlers.append(handler)

    def set_timeout(self, handler: Callable[[], Any], delay_ms: int) -> int:
        timer_id = self._next_timer_id
        self._next_timer_id += 1
        with self._event_condition:
            self._timers[timer_id] = {
                "handler": handler,
                "interval_ms": max(0, int(delay_ms)),
                "repeat": False,
                "next_run": time.monotonic() + (max(0, int(delay_ms)) / 1000.0),
            }
            self._event_condition.notify_all()
        return timer_id

    def set_interval(self, handler: Callable[[], Any], interval_ms: int) -> int:
        timer_id = self._next_timer_id
        self._next_timer_id += 1
        interval = max(1, int(interval_ms))
        with self._event_condition:
            self._timers[timer_id] = {
                "handler": handler,
                "interval_ms": interval,
                "repeat": True,
                "next_run": time.monotonic() + (interval / 1000.0),
            }
            self._event_condition.notify_all()
        return timer_id

    def clear_timer(self, timer_id: int) -> None:
        with self._event_condition:
            self._timers.pop(int(timer_id), None)
            self._event_condition.notify_all()

    def run(self) -> None:
        self._local_stop_requested = False
        self._send_notification("set_dispatch_state", {"state": "dispatching"})
        try:
            while not self._local_stop_requested:
                timer_handler: Optional[Callable[[], Any]] = None
                event: Optional[Dict[str, Any]] = None
                with self._event_condition:
                    while not self._event_queue and not self._closed and not self._local_stop_requested:
                        now = time.monotonic()
                        due_timer = None
                        for timer_id, timer in list(self._timers.items()):
                            if timer["next_run"] <= now:
                                due_timer = (timer_id, timer)
                                break
                        if due_timer is not None:
                            timer_id, timer = due_timer
                            timer_handler = timer["handler"]
                            if timer["repeat"]:
                                timer["next_run"] = time.monotonic() + (timer["interval_ms"] / 1000.0)
                            else:
                                self._timers.pop(timer_id, None)
                            break

                        next_due = None
                        for timer in self._timers.values():
                            candidate = max(0.0, timer["next_run"] - now)
                            next_due = candidate if next_due is None else min(next_due, candidate)
                        self._event_condition.wait(timeout=0.2 if next_due is None else min(0.2, next_due))

                    if self._local_stop_requested:
                        break

                    if timer_handler is not None:
                        pass
                    elif self._event_queue:
                        event = self._event_queue.popleft()
                    elif self._closed:
                        break
                    else:
                        continue

                if timer_handler is not None:
                    self._invoke_handler(lambda _ignored: timer_handler(), None)
                elif event is not None:
                    self._dispatch_event(event)
        finally:
            self._send_notification("set_dispatch_state", {"state": "idle"})
            self._local_stop_requested = False

    def stop(self) -> None:
        self._local_stop_requested = True
        with self._event_condition:
            self._event_condition.notify_all()

    def _dispatch_event(self, payload: Dict[str, Any]) -> None:
        event_type = payload.get("eventType", "")
        tab_id = payload.get("tabId", "")
        if event_type == "receive":
            event = ReceiveEvent(
                tab_id=tab_id,
                window_index=int(payload.get("windowIndex", -1)),
                tab_index=int(payload.get("tabIndex", -1)),
                file_path=payload.get("filePath", ""),
                port_name=payload.get("portName", ""),
                text=payload.get("text", ""),
                raw_bytes=base64.b64decode(payload.get("rawBase64", "") or b""),
                hex_string=payload.get("hexString", ""),
                timestamp=payload.get("timestamp", ""),
                display_name=payload.get("displayName", ""),
                window_id=payload.get("windowId", ""),
            )
            handlers = list(self._receive_handlers.get(tab_id, []))
            for handler in handlers:
                self._invoke_handler(handler, event)
            for handler, expected_tab_id, expected_port_name in list(self._app_receive_handlers):
                if expected_tab_id and expected_tab_id != event.tab_id:
                    continue
                if expected_port_name and expected_port_name.lower() != event.port_name.lower():
                    continue
                self._invoke_handler(handler, event)
            return

        if event_type == "response":
            event = ResponseEvent(
                tab_id=tab_id,
                window_index=int(payload.get("windowIndex", -1)),
                tab_index=int(payload.get("tabIndex", -1)),
                file_path=payload.get("filePath", ""),
                port_name=payload.get("portName", ""),
                matched_text=payload.get("matchedText", ""),
                raw_bytes=base64.b64decode(payload.get("rawBase64", "") or b""),
                hex_string=payload.get("hexString", ""),
                timestamp=payload.get("timestamp", ""),
                response_id=int(payload.get("responseId", 0)),
                response_name=payload.get("responseName", ""),
                counter=int(payload.get("counter", 0)),
                display_name=payload.get("displayName", ""),
                window_id=payload.get("windowId", ""),
            )
            handlers = list(self._response_handlers.get(tab_id, []))
            for handler, expected_id, expected_name in handlers:
                if expected_id is not None and expected_id != event.response_id:
                    continue
                if expected_name and expected_name.lower() != event.response_name.lower():
                    continue
                self._invoke_handler(handler, event)
            for handler, expected_id, expected_name, expected_tab_id, expected_port_name in list(self._app_response_handlers):
                if expected_id is not None and expected_id != event.response_id:
                    continue
                if expected_name and expected_name.lower() != event.response_name.lower():
                    continue
                if expected_tab_id and expected_tab_id != event.tab_id:
                    continue
                if expected_port_name and expected_port_name.lower() != event.port_name.lower():
                    continue
                self._invoke_handler(handler, event)
            return

        if event_type == "tx":
            event = SendEvent(
                tab_id=tab_id,
                window_index=int(payload.get("windowIndex", -1)),
                tab_index=int(payload.get("tabIndex", -1)),
                file_path=payload.get("filePath", ""),
                port_name=payload.get("portName", ""),
                text=payload.get("text", ""),
                raw_bytes=base64.b64decode(payload.get("rawBase64", "") or b""),
                hex_string=payload.get("hexString", ""),
                timestamp=payload.get("timestamp", ""),
                display_name=payload.get("displayName", ""),
                window_id=payload.get("windowId", ""),
            )
            handlers = list(self._send_handlers.get(tab_id, []))
            for handler in handlers:
                self._invoke_handler(handler, event)
            for handler, expected_tab_id, expected_port_name in list(self._app_send_handlers):
                if expected_tab_id and expected_tab_id != event.tab_id:
                    continue
                if expected_port_name and expected_port_name.lower() != event.port_name.lower():
                    continue
                self._invoke_handler(handler, event)
            return

        if event_type == "action_send":
            event = ActionSendEvent(
                tab_id=tab_id,
                window_index=int(payload.get("windowIndex", -1)),
                tab_index=int(payload.get("tabIndex", -1)),
                file_path=payload.get("filePath", ""),
                port_name=payload.get("portName", ""),
                text=payload.get("text", ""),
                raw_bytes=base64.b64decode(payload.get("rawBase64", "") or b""),
                hex_string=payload.get("hexString", ""),
                timestamp=payload.get("timestamp", ""),
                action_id=int(payload.get("actionId", 0)),
                action_name=payload.get("actionName", ""),
                step_index=int(payload.get("stepIndex", -1)),
                display_name=payload.get("displayName", ""),
                window_id=payload.get("windowId", ""),
            )
            handlers = list(self._action_send_handlers.get(tab_id, []))
            for handler, expected_id, expected_name in handlers:
                if expected_id is not None and expected_id != event.action_id:
                    continue
                if expected_name and expected_name.lower() != event.action_name.lower():
                    continue
                self._invoke_handler(handler, event)
            for handler, expected_id, expected_name, expected_tab_id, expected_port_name in list(self._app_action_send_handlers):
                if expected_id is not None and expected_id != event.action_id:
                    continue
                if expected_name and expected_name.lower() != event.action_name.lower():
                    continue
                if expected_tab_id and expected_tab_id != event.tab_id:
                    continue
                if expected_port_name and expected_port_name.lower() != event.port_name.lower():
                    continue
                self._invoke_handler(handler, event)
            return

        if event_type in ("tab_open", "tab_close"):
            event = TabLifecycleEvent(
                tab_id=tab_id,
                window_index=int(payload.get("windowIndex", -1)),
                tab_index=int(payload.get("tabIndex", -1)),
                file_path=payload.get("filePath", ""),
                display_name=payload.get("displayName", ""),
                window_id=payload.get("windowId", ""),
                source_type=payload.get("sourceType", ""),
                port_name=payload.get("portName", ""),
                timestamp=payload.get("timestamp", ""),
                event_type=event_type,
            )
            handlers = self._tab_open_handlers if event_type == "tab_open" else self._tab_close_handlers
            for handler in list(handlers):
                self._invoke_handler(handler, event)
            return

        if event_type in ("comm_start", "comm_stop"):
            event = CommLifecycleEvent(
                tab_id=tab_id,
                window_index=int(payload.get("windowIndex", -1)),
                tab_index=int(payload.get("tabIndex", -1)),
                file_path=payload.get("filePath", ""),
                display_name=payload.get("displayName", ""),
                window_id=payload.get("windowId", ""),
                source_type=payload.get("sourceType", ""),
                port_name=payload.get("portName", ""),
                timestamp=payload.get("timestamp", ""),
                event_type=event_type,
            )
            handlers = self._comm_start_handlers if event_type == "comm_start" else self._comm_stop_handlers
            for handler in list(handlers):
                self._invoke_handler(handler, event)
            return
            
    def _invoke_handler(self, handler: Callable[[Any], Any], event: Any) -> None:
        try:
            handler(event)
        except BaseException:
            self._send_notification("report_callback_error", {"error": traceback.format_exc().strip()})
            raise


_CLIENT: Optional[_RpcClient] = None


def _get_client() -> _RpcClient:
    global _CLIENT
    if _CLIENT is None:
        _CLIENT = _RpcClient()
    return _CLIENT


_PANE_DIRECTIONS = ("right", "down")
_PANE_TABS = ("close", "move")


def _entity(value: Union[int, str]) -> Dict[str, Any]:
    """An action or response id: a number, or an enabled configuration pack's item as
    "<pack-id>/<local-id>" (the same on every PC; its run-time id may differ)."""
    if isinstance(value, str) and "/" in value:
        return {"entityKey": value}
    return {"entityId": int(value)}


def _with_approval(definition: Dict[str, Any], approve_processes: bool) -> Dict[str, Any]:
    """A response definition with "approve_processes": true when asked (#259b); the caller's
    dict is not changed."""
    if not approve_processes:
        return definition
    return {**definition, "approve_processes": True}


def _pane_selector(pane_id: Optional[str], window_index: Optional[int],
                   pane_index: Optional[int]) -> Dict[str, Any]:
    """A pane by id (any window) or by layout-order index in a window (the active one by default)."""
    selector: Dict[str, Any] = {}
    if pane_id:
        selector["paneId"] = pane_id
    if window_index is not None:
        selector["windowIndex"] = int(window_index)
    if pane_index is not None:
        selector["paneIndex"] = int(pane_index)
    return selector


def _check_direction(direction: str) -> str:
    if direction not in _PANE_DIRECTIONS:
        raise ValueError("direction must be 'right' or 'down'")
    return direction


class TabRef:
    def __init__(self, tab_id: Optional[str] = None, window_index: Optional[int] = None,
                 tab_index: Optional[int] = None) -> None:
        self._selector: Dict[str, Any] = {}
        if tab_id:
            self._selector["tabId"] = tab_id
        if window_index is not None:
            self._selector["windowIndex"] = int(window_index)
        if tab_index is not None:
            self._selector["tabIndex"] = int(tab_index)

    @classmethod
    def from_info(cls, tab_info: Dict[str, Any], window_index: int) -> "TabRef":
        return cls(tab_id=tab_info.get("tabId"),
                   window_index=window_index,
                   tab_index=tab_info.get("tabIndex"))

    def _update_selector(self, info: Dict[str, Any]) -> None:
        tab_id = info.get("tabId")
        if tab_id:
            self._selector["tabId"] = tab_id
        if info.get("windowIndex") is not None:
            self._selector["windowIndex"] = int(info["windowIndex"])
        if info.get("tabIndex") is not None:
            self._selector["tabIndex"] = int(info["tabIndex"])

    def _ensure_tab_id(self) -> str:
        tab_id = self._selector.get("tabId", "")
        if tab_id:
            return tab_id
        info = self.info()
        self._update_selector(info)
        tab_id = self._selector.get("tabId", "")
        if not tab_id:
            raise KloggError("NotFound", "Tab was not found", {})
        return str(tab_id)

    def info(self) -> Dict[str, Any]:
        info = _get_client().command("get_info")
        for window in info.get("windows", []):
            for tab in window.get("tabs", []):
                if self._selector.get("tabId") and tab.get("tabId") == self._selector["tabId"]:
                    return tab
                if (
                    self._selector.get("windowIndex") == window.get("windowIndex")
                    and self._selector.get("tabIndex") == tab.get("tabIndex")
                ):
                    return tab
        raise KloggError("NotFound", "Tab was not found", {})

    def _command(self, action: str, **extra: Any) -> Dict[str, Any]:
        payload = dict(self._selector)
        payload.update(extra)
        return _get_client().command(action, **payload)

    def send_action(self, action_id: Union[int, str],
                    parameters: Optional[Mapping[str, Any]] = None) -> Dict[str, Any]:
        request: Dict[str, Any] = _entity(action_id)
        if parameters is not None:
            request["actionParameters"] = dict(parameters)
        return self._command("send_action", **request)

    def wait_response(self, *, response_id: Optional[Union[int, str]] = None,
                      name: Optional[str] = None, timeout_ms: int = 1000) -> Dict[str, Any]:
        request: Dict[str, Any] = {"timeoutMs": int(timeout_ms)}
        if response_id is not None:
            request.update(_entity(response_id))
        if name:
            request["entityName"] = name
        return self._command("wait_response", **request)

    def start_comm(self) -> Dict[str, Any]:
        return self._command("start_comm")

    def stop_comm(self) -> Dict[str, Any]:
        return self._command("stop_comm")

    def get_comm_status(self) -> Dict[str, Any]:
        return self._command("get_comm_status")

    def start_logging(self) -> Dict[str, Any]:
        return self._command("start_logging")

    def stop_logging(self) -> Dict[str, Any]:
        return self._command("stop_logging")

    def add_comment(self, text: str, *, timestamp: bool = False) -> Dict[str, Any]:
        return self._command("add_comment", commentText=text, timestampComment=bool(timestamp))

    def get_response_counter(self, *, response_id: Optional[Union[int, str]] = None,
                             name: Optional[str] = None, all: bool = False) -> Dict[str, Any]:
        payload: Dict[str, Any] = {}
        if response_id is not None:
            payload.update(_entity(response_id))
        if name:
            payload["entityName"] = name
        if all:
            payload["allEntities"] = True
        return self._command("get_response_counter", **payload)

    def reset_response_counter(self, *, response_id: Optional[Union[int, str]] = None,
                               name: Optional[str] = None, all: bool = False) -> Dict[str, Any]:
        payload: Dict[str, Any] = {}
        if response_id is not None:
            payload.update(_entity(response_id))
        if name:
            payload["entityName"] = name
        if all:
            payload["allEntities"] = True
        return self._command("reset_response_counter", **payload)

    def get_filters(self, *, predefined: bool = False) -> Dict[str, Any]:
        return self._command("get_filters", predefinedFilters=bool(predefined))

    def set_filter(self, *, filter_id: Optional[str] = None, filter_index: Optional[int] = None,
                   filter_string: Optional[str] = None, predefined: bool = False,
                   search: bool = False, auto_refresh: bool = False,
                   before_context: int = 0, after_context: int = 0,
                   max_matches: Optional[int] = None,
                   match_mode: str = "contains") -> Dict[str, Any]:
        if before_context < 0 or after_context < 0:
            raise ValueError("before_context and after_context must be nonnegative")
        if max_matches is not None and max_matches < 0:
            raise ValueError("max_matches must be nonnegative or None")
        if match_mode not in {"contains", "whole_word", "whole_line"}:
            raise ValueError("match_mode must be contains, whole_word, or whole_line")

        payload: Dict[str, Any] = {
            "predefinedFilters": bool(predefined),
            "runSearch": bool(search or auto_refresh),
            "rearmAutoRefresh": bool(auto_refresh),
            "before_context": int(before_context),
            "after_context": int(after_context),
            "match_mode": match_mode,
        }
        if max_matches is not None:
            payload["max_matches"] = int(max_matches)
        if filter_id:
            payload["filterId"] = filter_id
        if filter_index is not None:
            payload["filterIndex"] = int(filter_index)
        if filter_string:
            payload["filterString"] = filter_string
        return self._command("set_filter", **payload)

    def clear_comm(self) -> Dict[str, Any]:
        return self._command("clear_comm")

    def move_to_pane(self, *, pane_id: Optional[str] = None, pane_index: Optional[int] = None,
                     direction: Optional[str] = None) -> Dict[str, Any]:
        """Move this tab to another pane of its window, or to a new pane ("right" or "down").

        The tab keeps its id, connection, actions and scripts; see Application.move_tab.
        """
        return app.move_tab(self._ensure_tab_id(), pane_id=pane_id, pane_index=pane_index,
                            direction=direction)

    def on_receive(self, handler: Callable[[ReceiveEvent], Any]) -> None:
        resolved = _get_client().subscribe_event(self._selector, "receive")
        self._update_selector(resolved)
        _get_client().register_receive_handler(str(resolved.get("tabId", "")), handler)

    def on_response(self, handler: Callable[[ResponseEvent], Any], *,
                    response_id: Optional[int] = None, name: Optional[str] = None) -> None:
        resolved = _get_client().subscribe_event(
            self._selector, "response", response_id=response_id, response_name=name
        )
        self._update_selector(resolved)
        _get_client().register_response_handler(
            str(resolved.get("tabId", "")), handler, response_id=response_id, response_name=name or ""
        )

    def clear_event_handlers(self) -> None:
        _get_client().clear_event_handlers(self._selector)
        _get_client().clear_local_handlers(self._ensure_tab_id())

    def on_send(self, handler: Callable[[SendEvent], Any]) -> None:
        resolved = _get_client().subscribe_event(self._selector, "tx")
        self._update_selector(resolved)
        _get_client().register_send_handler(str(resolved.get("tabId", "")), handler)

    def on_action_send(self, handler: Callable[[ActionSendEvent], Any], *,
                       action_id: Optional[int] = None, name: Optional[str] = None) -> None:
        resolved = _get_client().subscribe_event(
            self._selector, "action_send", action_id=action_id, action_name=name
        )
        self._update_selector(resolved)
        _get_client().register_action_send_handler(
            str(resolved.get("tabId", "")), handler, action_id=action_id, action_name=name or ""
        )


# The JSON payload of an action: plugin arguments, analysis arguments or a definition, as the
# CLI's --json-file / --analysis-json and native MCP's `definition` / `analysis_json` use it.
_PLUGIN_JSON_ACTIONS = frozenset({"invoke_plugin", "plugin_manage"})
_ANALYSIS_JSON_ACTIONS = frozenset({
    "preview_message", "set_preview_decoder", "regex_evaluate", "value_counts",
    "get_value_count", "export_value_counts", "apply_value_count", "open_value_count",
    "ai_ask", "ai_history", "ai_cancel", "ai_detect_local", "ai_search", "ai_index",
    "ai_similar", "list_formats", "get_format", "validate_format", "put_format",
})
_ANALYSIS_JOB_ACTIONS = frozenset({
    "get_analysis_job", "get_analysis_results", "cancel_analysis_job", "release_analysis_job",
    "describe_dataset",
})
# Job request members accepted as separate arguments. A typed request (an object `dataset` or a
# typed cursor object) may also come whole as `analysis_json`, as the CLI takes it; the two forms
# are never merged (F01h2).
_ANALYSIS_JOB_FIELDS = ("job_id", "cursor", "page_size", "dataset")
# CLI / native MCP argument names whose Commander field is not their camelCase form.
_COMMANDER_ALIASES = {
    "id": "entityId",
    "name": "entityName",
    "file": "filePath",
    "port": "portName",
    "script_file": "scriptFilePath",
    "args_json_file": "argsJsonFilePath",
    "scenario_file": "scenarioFilePath",
    "suite_file": "suiteFilePath",
    "regex": "searchUseRegex",
    "case_sensitive": "searchCaseSensitive",
    "inverse": "searchInverseMatch",
    "boolean": "searchUseBoolean",
    "keep_results": "searchKeepResults",
    "all": "allEntities",
    "timestamp": "timestampComment",
    "predefined": "predefinedFilters",
    "follow": "followFile",
    "pretty": "prettyOutput",
}
# Keys the Commander request reads in snake_case.
_SNAKE_CASE_FIELDS = frozenset({"before_context", "after_context", "max_matches", "match_mode"})
# Commander fields that hold a file or folder path. Like the CLI, a relative path is made
# absolute in the caller's working directory: the GUI would resolve it in its own.
_PATH_FIELDS = frozenset({
    "filePath", "scriptFilePath", "argsJsonFilePath", "scenarioFilePath", "suiteFilePath",
    "deviceMapFilePath", "reportDirPath", "outputDirPath",
})


def _absolute_path(value: Any) -> Any:
    if not isinstance(value, str):
        return value
    trimmed = value.strip()
    return os.path.abspath(trimmed) if trimmed else ""


def _absolute_source(value: Any) -> Any:
    """The path of a ``file:<path>`` source is made absolute, as the CLI does."""
    if isinstance(value, str) and value.strip().startswith("file:"):
        path = value.strip()[len("file:"):]
        if path.strip():
            return "file:" + os.path.abspath(path.strip())
    return value


def _camel_case(name: str) -> str:
    head, *rest = name.split("_")
    return head + "".join(part[:1].upper() + part[1:] for part in rest)


def _commander_request(action: str, request: Mapping[str, Any]) -> Dict[str, Any]:
    """Translate CLI / native MCP argument names into a Commander request.

    Commander field names (``tabId``, ``definitionPayload``...) pass through unchanged.
    """
    result: Dict[str, Any] = {}
    if action in _ANALYSIS_JOB_ACTIONS:
        given = {key for key, value in request.items() if value is not None}
        if given & {"definition", "analysis_json", "json"} and given & set(_ANALYSIS_JOB_FIELDS):
            raise ValueError(
                f"{action}: pass the request either as analysis_json or as "
                f"{', '.join(_ANALYSIS_JOB_FIELDS)}, not both")
    for key, value in request.items():
        if value is None:
            continue
        if key in ("definition", "analysis_json", "json"):
            if isinstance(value, str):
                value = json.loads(value)
            if not isinstance(value, Mapping):
                raise ValueError(f"{key} must be a JSON object")
            if action in _PLUGIN_JSON_ACTIONS:
                result["pluginArguments"] = dict(value)
            elif action in _ANALYSIS_JSON_ACTIONS or action in _ANALYSIS_JOB_ACTIONS:
                result["analysisArguments"] = dict(value)
            else:
                result["definitionPayload"] = dict(value)
        elif action in _ANALYSIS_JOB_ACTIONS and key in _ANALYSIS_JOB_FIELDS:
            result.setdefault("analysisArguments", {})[_camel_case(key)] = value
        elif key == "text":
            result["commentText" if action == "add_comment" else "searchText"] = value
        elif key == "auto_refresh":
            if action == "set_filter":
                result["rearmAutoRefresh"] = bool(value)
                result["runSearch"] = result.get("runSearch", False) or bool(value)
            else:
                result["searchAutoRefresh"] = bool(value)
        elif key == "search":
            result["runSearch"] = bool(value)
        elif key in ("enabled", "disabled"):
            result["enabled"] = bool(value) if key == "enabled" else not bool(value)
        elif key in _COMMANDER_ALIASES:
            result[_COMMANDER_ALIASES[key]] = value
        elif key in _SNAKE_CASE_FIELDS or "_" not in key:
            result[key] = value
        else:
            result[_camel_case(key)] = value
    for field in _PATH_FIELDS & result.keys():
        result[field] = _absolute_path(result[field])
    if "source" in result:
        result["source"] = _absolute_source(result["source"])
    return result


class Application:
    def command(self, action: str, **request: Any) -> Dict[str, Any]:
        """Run a Commander action: the same route as the CLI and native MCP.

        Arguments use the CLI / native MCP names (``tab_id``, ``window_index``,
        ``plugin_id``, ``definition``, ``analysis_json``, ``source``...) or Commander
        field names. ``source`` chooses what a tab-bound tool works on: ``"focused"``,
        ``"all"``, ``"tab:<id>"`` or ``"file:<path>"``; an explicit tab selector wins.
        Returns the result payload; raises KloggError when Commander reports a failure.
        """
        return _get_client().command(action, **_commander_request(action, request))

    def set_regex_lab(self, definition: Mapping[str, Any], *,
                      window_index: Optional[int] = None) -> Dict[str, Any]:
        """Set (and with ``"operation": "run"`` run) the Regex Lab dock of a window."""
        return self.command("set_regex_lab", definition=definition, window_index=window_index)

    def set_value_counts(self, definition: Mapping[str, Any], *,
                         window_index: Optional[int] = None) -> Dict[str, Any]:
        """Set (and with ``"operation": "run"`` run) the Value Counts dock of a window."""
        return self.command("set_value_counts", definition=definition, window_index=window_index)

    def get_info(self) -> Dict[str, Any]:
        return _get_client().command("get_info")

    def get_actions(self) -> List[Dict[str, Any]]:
        return _get_client().command("get_actions").get("actions", [])

    def get_responses(self) -> List[Dict[str, Any]]:
        return _get_client().command("get_responses").get("responses", [])

    def tabs(self) -> List[TabRef]:
        result: List[TabRef] = []
        info = self.get_info()
        for window in info.get("windows", []):
            window_index = window.get("windowIndex")
            for tab in window.get("tabs", []):
                result.append(TabRef.from_info(tab, window_index))
        return result

    def live_tabs(self) -> List[TabRef]:
        result: List[TabRef] = []
        info = self.get_info()
        for window in info.get("windows", []):
            window_index = window.get("windowIndex")
            for tab in window.get("tabs", []):
                if tab.get("sourceType") != "com":
                    continue
                com_info = tab.get("com", {})
                if not com_info.get("connected", False):
                    continue
                result.append(TabRef.from_info(tab, window_index))
        return result

    def find_tabs(self, *, port_name: Optional[str] = None, source_type: Optional[str] = None) -> List[TabRef]:
        result: List[TabRef] = []
        requested_port = (port_name or "").lower()
        for tab in self.tabs():
            info = tab.info()
            if source_type and info.get("sourceType") != source_type:
                continue
            com_info = info.get("com", {})
            if requested_port and com_info.get("portName", "").lower() != requested_port:
                continue
            result.append(tab)
        return result

    def current_tab(self) -> TabRef:
        info = self.get_info()
        for window in info.get("windows", []):
            if not window.get("isActiveWindow", False):
                continue
            current_tab_id = window.get("currentTabId")
            current_tab_index = window.get("currentTabIndex")
            if current_tab_id:
                return TabRef(tab_id=current_tab_id)
            if current_tab_index is not None:
                return TabRef(window_index=window.get("windowIndex"), tab_index=current_tab_index)
        raise KloggError("NotFound", "No active tab was found", {})

    def tab(self, *, tab_id: Optional[str] = None,
            window_index: Optional[int] = None, tab_index: Optional[int] = None) -> TabRef:
        return TabRef(tab_id=tab_id, window_index=window_index, tab_index=tab_index)

    # Split panes. Pane indices count panes in layout order within a window; without a
    # window_index the active window is used. Each call returns the window's panes after it.

    def panes(self, window_index: Optional[int] = None) -> List[Dict[str, Any]]:
        """The panes of a window (the active window by default), as get_info reports them."""
        for window in self.get_info().get("windows", []):
            if window_index is None:
                selected = bool(window.get("isActiveWindow", False))
            else:
                selected = window.get("windowIndex") == int(window_index)
            if selected:
                return list(window.get("panes", []))
        raise KloggError("not_found", "Window was not found", {})

    def split_pane(self, direction: str = "right", *, pane_id: Optional[str] = None,
                   window_index: Optional[int] = None, pane_index: Optional[int] = None,
                   tab_id: Optional[str] = None) -> Dict[str, Any]:
        """Open a new pane right of or below a pane (the active pane by default).

        The pane is named by pane_id, by window_index/pane_index, or by a tab_id it holds.
        """
        request = _pane_selector(pane_id, window_index, pane_index)
        if tab_id:
            request["tabId"] = tab_id
        request["paneDirection"] = _check_direction(direction)
        return _get_client().command("split_pane", **request)

    def focus_pane(self, *, pane_id: Optional[str] = None, window_index: Optional[int] = None,
                   pane_index: Optional[int] = None) -> Dict[str, Any]:
        """Make a pane active; its current tab becomes the focused tab."""
        return _get_client().command(
            "focus_pane", **_pane_selector(pane_id, window_index, pane_index)
        )

    def close_pane(self, *, pane_id: Optional[str] = None, window_index: Optional[int] = None,
                   pane_index: Optional[int] = None, tabs: Optional[str] = None) -> Dict[str, Any]:
        """Close a pane. A pane with tabs needs tabs="close" or tabs="move" (to the neighbour)."""
        request = _pane_selector(pane_id, window_index, pane_index)
        if tabs is not None:
            if tabs not in _PANE_TABS:
                raise ValueError("tabs must be 'close' or 'move'")
            request["paneTabs"] = tabs
        return _get_client().command("close_pane", **request)

    def merge_panes(self, *, window_index: Optional[int] = None) -> Dict[str, Any]:
        """Move every tab of a window back into one pane, keeping their order."""
        request: Dict[str, Any] = {}
        if window_index is not None:
            request["windowIndex"] = int(window_index)
        return _get_client().command("merge_panes", **request)

    def move_tab(self, tab_id: str, *, pane_id: Optional[str] = None,
                 pane_index: Optional[int] = None,
                 direction: Optional[str] = None) -> Dict[str, Any]:
        """Move a tab to a pane of its window (pane_id or pane_index) or to a new pane (direction).

        The tab keeps its id, connection, actions and scripts.
        """
        destinations = sum(value is not None for value in (pane_id, pane_index, direction))
        if not tab_id or destinations != 1:
            raise ValueError("move_tab needs a tab_id and exactly one of pane_id, pane_index or direction")
        request: Dict[str, Any] = {"tabId": tab_id}
        if pane_id is not None:
            request["paneId"] = pane_id
        if pane_index is not None:
            request["paneIndex"] = int(pane_index)
        if direction is not None:
            request["paneDirection"] = _check_direction(direction)
        return _get_client().command("move_tab", **request)

    # Read-only terminal inspection of a serial session tab (UT02a). The tab is the active one
    # unless tab_id or window_index/tab_index names it. Mutations need the endpoint_id and
    # connection_generation from terminal_state() and, for set_terminal_mode and
    # resize_terminal, the session's runtime automation permission. Failures raise KloggError
    # whose payload carries a stable "reason" and the current "state".

    @staticmethod
    def _terminal_request(tab_id: Optional[str], window_index: Optional[int],
                          tab_index: Optional[int], **fields: Any) -> Dict[str, Any]:
        request: Dict[str, Any] = dict(TabRef(tab_id, window_index, tab_index)._selector)
        terminal = {key: value for key, value in fields.items() if value is not None}
        for key in ("connection_generation", "revision"):
            value = terminal.get(key)
            # Decimal strings keep 64-bit identifiers exact through JSON. Only a real integer is
            # converted; any other value (a fraction, a bool) reaches Commander unchanged and is
            # refused there, as through the CLI and MCP, instead of being truncated to a match.
            if isinstance(value, int) and not isinstance(value, bool):
                terminal[key] = str(value)
        if terminal:
            request["terminal"] = terminal
        return request

    def terminal_state(self, *, tab_id: Optional[str] = None, window_index: Optional[int] = None,
                       tab_index: Optional[int] = None) -> Dict[str, Any]:
        """Mode, endpoint id, connection generation, permission and attachment of a session tab."""
        return _get_client().command(
            "get_terminal_state", **self._terminal_request(tab_id, window_index, tab_index))

    def terminal_screen(self, *, first_cell: int = 0, cell_count: Optional[int] = None,
                        attachment_id: Optional[str] = None,
                        connection_generation: Optional[Union[int, str]] = None,
                        revision: Optional[Union[int, str]] = None, tab_id: Optional[str] = None,
                        window_index: Optional[int] = None,
                        tab_index: Optional[int] = None) -> Dict[str, Any]:
        """One page of screen cells. A next page passes the first page's attachment_id,
        connection_generation and revision (KloggError reason stale_revision if it changed)."""
        return _get_client().command("get_terminal_screen", **self._terminal_request(
            tab_id, window_index, tab_index, first_cell=first_cell or None, cell_count=cell_count,
            attachment_id=attachment_id, connection_generation=connection_generation,
            revision=revision))

    def set_terminal_mode(self, mode: str, *, endpoint_id: str,
                          connection_generation: Union[int, str], tab_id: Optional[str] = None,
                          window_index: Optional[int] = None,
                          tab_index: Optional[int] = None) -> Dict[str, Any]:
        """Switch the session tab between "log" and read-only "inspect"."""
        return _get_client().command("set_terminal_mode", **self._terminal_request(
            tab_id, window_index, tab_index, mode=mode, endpoint_id=endpoint_id,
            connection_generation=connection_generation))

    def resize_terminal(self, columns: int, rows: int, *, endpoint_id: str,
                        connection_generation: Union[int, str], tab_id: Optional[str] = None,
                        window_index: Optional[int] = None,
                        tab_index: Optional[int] = None) -> Dict[str, Any]:
        """Resize the terminal screen (1 to 1000 columns, 1 to 500 rows). The values go to
        Commander unchanged, so a fraction is refused as through the CLI and MCP."""
        return _get_client().command("resize_terminal", **self._terminal_request(
            tab_id, window_index, tab_index, columns=columns, rows=rows,
            endpoint_id=endpoint_id, connection_generation=connection_generation))

    def set_terminal_automation_permission(self, enabled: bool, *, endpoint_id: str,
                                           connection_generation: Union[int, str],
                                           tab_id: Optional[str] = None,
                                           window_index: Optional[int] = None,
                                           tab_index: Optional[int] = None) -> Dict[str, Any]:
        """Allow or withdraw automation display changes until the connection ends (never saved;
        it never allows typing or sending)."""
        request = self._terminal_request(tab_id, window_index, tab_index, endpoint_id=endpoint_id,
                                         connection_generation=connection_generation)
        request["enabled"] = bool(enabled)
        return _get_client().command("set_terminal_automation_permission", **request)

    # Typing into the device (UT03a). Every call needs the session's input permission, which
    # only the user grants in the GUI ("Allow automation to type"); without it KloggError has
    # reason "permission_denied". Keys and texts also need the armed state ("not_armed"). Typed
    # bytes never reach the capture file or the activity journal; the device may echo them.

    def set_terminal_input(self, enabled: bool, *, endpoint_id: str,
                           connection_generation: Union[int, str], tab_id: Optional[str] = None,
                           window_index: Optional[int] = None,
                           tab_index: Optional[int] = None) -> Dict[str, Any]:
        """Arm or disarm typing. The returned state's inputState can still be "arming"."""
        request = self._terminal_request(tab_id, window_index, tab_index, endpoint_id=endpoint_id,
                                         connection_generation=connection_generation)
        request["enabled"] = bool(enabled)
        return _get_client().command("set_terminal_input", **request)

    def set_terminal_input_permission(self, enabled: bool, *, endpoint_id: str,
                                      connection_generation: Union[int, str],
                                      tab_id: Optional[str] = None,
                                      window_index: Optional[int] = None,
                                      tab_index: Optional[int] = None) -> Dict[str, Any]:
        """Always refused ("permission_denied"): only the user grants the input permission. It
        exists so that every transport shares one route."""
        request = self._terminal_request(tab_id, window_index, tab_index, endpoint_id=endpoint_id,
                                         connection_generation=connection_generation)
        request["enabled"] = bool(enabled)
        return _get_client().command("set_terminal_input_permission", **request)

    def send_terminal_key(self, key: str, *, modifiers: Optional[List[str]] = None,
                          endpoint_id: str, connection_generation: Union[int, str],
                          tab_id: Optional[str] = None, window_index: Optional[int] = None,
                          tab_index: Optional[int] = None) -> Dict[str, Any]:
        """Send one named key: enter, backspace, tab, escape, up, down, left, right, home, end or
        delete, with optional modifiers from shift, control and alt."""
        return _get_client().command("send_terminal_key", **self._terminal_request(
            tab_id, window_index, tab_index, key=key,
            modifiers="+".join(modifiers) if modifiers else None, endpoint_id=endpoint_id,
            connection_generation=connection_generation))

    def send_terminal_text(self, text: str, *, endpoint_id: str,
                           connection_generation: Union[int, str], tab_id: Optional[str] = None,
                           window_index: Optional[int] = None,
                           tab_index: Optional[int] = None) -> Dict[str, Any]:
        """Send text as typed, unchanged (UTF-8; control characters such as "\\x03" included)."""
        return _get_client().command("send_terminal_key", **self._terminal_request(
            tab_id, window_index, tab_index, text=text, endpoint_id=endpoint_id,
            connection_generation=connection_generation))

    def paste_terminal_text(self, text: str, *, confirm_multiline: bool = False,
                            endpoint_id: str, connection_generation: Union[int, str],
                            tab_id: Optional[str] = None, window_index: Optional[int] = None,
                            tab_index: Optional[int] = None) -> Dict[str, Any]:
        """Paste text as one write: line ends become CR. More than one line needs
        confirm_multiline=True ("multiline_confirmation_required"); a paste longer than the
        terminal allows is refused ("paste_limit"), never split."""
        return _get_client().command("paste_terminal_text", **self._terminal_request(
            tab_id, window_index, tab_index, text=text,
            confirm_multiline=True if confirm_multiline else None, endpoint_id=endpoint_id,
            connection_generation=connection_generation))

    def create_action(self, definition: Dict[str, Any]) -> Dict[str, Any]:
        return _get_client().command("create_action", definitionPayload=definition)

    def update_action(self, action_id: Union[int, str],
                      definition: Dict[str, Any]) -> Dict[str, Any]:
        return _get_client().command("update_action", **_entity(action_id),
                                     definitionPayload=definition)

    def delete_action(self, action_id: Union[int, str]) -> Dict[str, Any]:
        return _get_client().command("delete_action", **_entity(action_id))

    # approve_processes (#259b): allow the programs the response's process steps start; without
    # it such a response runs none of its steps until they are approved (Edit Response asks).
    def create_response(self, definition: Dict[str, Any],
                        approve_processes: bool = False) -> Dict[str, Any]:
        return _get_client().command("create_response",
                                     definitionPayload=_with_approval(definition,
                                                                      approve_processes))

    def update_response(self, response_id: Union[int, str],
                        definition: Dict[str, Any],
                        approve_processes: bool = False) -> Dict[str, Any]:
        return _get_client().command("update_response", **_entity(response_id),
                                     definitionPayload=_with_approval(definition,
                                                                      approve_processes))

    def delete_response(self, response_id: Union[int, str]) -> Dict[str, Any]:
        return _get_client().command("delete_response", **_entity(response_id))

    def run_action_crud(self, operation: str, **kwargs: Any) -> Dict[str, Any]:
        return _get_client().command(f"{operation}_action", **kwargs)

    def run_response_crud(self, operation: str, **kwargs: Any) -> Dict[str, Any]:
        return _get_client().command(f"{operation}_response", **kwargs)

    def script_args(self) -> Any:
        return _get_client().script_args

    def on_receive(
        self, handler: Callable[[ReceiveEvent], Any], *, tab_id: Optional[str] = None,
        port_name: Optional[str] = None
    ) -> None:
        selector: Dict[str, Any] = {}
        if tab_id:
            selector["tabId"] = tab_id
        if port_name:
            selector["portName"] = port_name
        _get_client().subscribe_event(selector, "receive")
        _get_client().register_app_receive_handler(
            handler, tab_id=tab_id or "", port_name=port_name or ""
        )

    def on_response(
        self, handler: Callable[[ResponseEvent], Any], *, response_id: Optional[int] = None,
        name: Optional[str] = None, tab_id: Optional[str] = None, port_name: Optional[str] = None
    ) -> None:
        selector: Dict[str, Any] = {}
        if tab_id:
            selector["tabId"] = tab_id
        if port_name:
            selector["portName"] = port_name
        _get_client().subscribe_event(
            selector,
            "response",
            response_id=response_id,
            response_name=name,
        )
        _get_client().register_app_response_handler(
            handler,
            response_id=response_id,
            response_name=name or "",
            tab_id=tab_id or "",
            port_name=port_name or "",
        )

    def on_send(
        self, handler: Callable[[SendEvent], Any], *, tab_id: Optional[str] = None,
        port_name: Optional[str] = None
    ) -> None:
        selector: Dict[str, Any] = {}
        if tab_id:
            selector["tabId"] = tab_id
        if port_name:
            selector["portName"] = port_name
        _get_client().subscribe_event(selector, "tx")
        _get_client().register_app_send_handler(
            handler, tab_id=tab_id or "", port_name=port_name or ""
        )

    def on_action_send(
        self, handler: Callable[[ActionSendEvent], Any], *, action_id: Optional[int] = None,
        name: Optional[str] = None, tab_id: Optional[str] = None, port_name: Optional[str] = None
    ) -> None:
        selector: Dict[str, Any] = {}
        if tab_id:
            selector["tabId"] = tab_id
        if port_name:
            selector["portName"] = port_name
        _get_client().subscribe_event(
            selector,
            "action_send",
            action_id=action_id,
            action_name=name,
        )
        _get_client().register_app_action_send_handler(
            handler,
            action_id=action_id,
            action_name=name or "",
            tab_id=tab_id or "",
            port_name=port_name or "",
        )

    def on_tab_open(self, handler: Callable[[TabLifecycleEvent], Any]) -> None:
        _get_client().subscribe_event({}, "tab_open")
        _get_client().register_tab_open_handler(handler)

    def on_tab_close(self, handler: Callable[[TabLifecycleEvent], Any]) -> None:
        _get_client().subscribe_event({}, "tab_close")
        _get_client().register_tab_close_handler(handler)

    def on_comm_start(self, handler: Callable[[CommLifecycleEvent], Any]) -> None:
        _get_client().subscribe_event({}, "comm_start")
        _get_client().register_comm_start_handler(handler)

    def on_comm_stop(self, handler: Callable[[CommLifecycleEvent], Any]) -> None:
        _get_client().subscribe_event({}, "comm_stop")
        _get_client().register_comm_stop_handler(handler)

    def clear_event_handlers(self) -> None:
        _get_client().clear_event_handlers({})
        _get_client().clear_app_handlers()


app = Application()


def sleep_ms(milliseconds: int) -> None:
    time.sleep(max(0, milliseconds) / 1000.0)


def is_stop_requested() -> bool:
    return _get_client().is_stop_requested()


def run() -> None:
    _get_client().run()


def stop() -> None:
    _get_client().stop()


def set_timeout(handler: Callable[[], Any], delay_ms: int) -> int:
    return _get_client().set_timeout(handler, delay_ms)


def set_interval(handler: Callable[[], Any], interval_ms: int) -> int:
    return _get_client().set_interval(handler, interval_ms)


def clear_timer(timer_id: int) -> None:
    _get_client().clear_timer(timer_id)


def log(message: Any) -> None:
    print(f"[klogg] {message}", flush=True)
