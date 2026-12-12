# UT03a — armed direct input in the session viewport

Preparation for formal UT03 (plan: [UT03a](../../plans/cilogg-workbench-2026-10-21/slices/UT03a-armed-direct-input.md)).
It builds on the read-only attachment of [UT02a](ut02a-terminal-attachment.md). Formal UT03 stays
planned: there is no inline draft or line mode, no local echo, no IME composition beyond committed
text, no serial line controls and no reply to device queries.

## Rules

- Only checked serial sessions in builds with `KLOGG_SHARED_SERIAL_WRITER` and
  `KLOGG_ENABLE_TERMINAL` (both default OFF). Builds without the terminal answer every command with
  `feature_disabled`.
- Typed bytes reach the device only through the checked writer as Manual writes. Arming uses the
  writer's `ManualArmed` mode: states `disarmed → arming → armed → disarming → disarmed`. Keys and
  texts are refused with `not_armed` until the state is `armed`.
- While `arming`, `armed` or `disarming`, Actions sends, response steps and `sendBytes` are refused
  with `input_armed`; queued automated writes that arming cancels are published as failures with
  that reason.
- **Privacy**: no TX line in the capture file (not even a redacted marker), nothing on
  `dataTransmitted`, and the writer drops a sensitive record's payload when the write retires. The
  activity journal records a typing command's action, origin, target, byte count and result only.
  Debug logs carry ids, lengths and decisions. The device may echo typed bytes on RX.
- **Authorization**: every typing command from a non-GUI origin (CLI, native MCP, Python, scripts
  and scenarios run inside CILogg) needs the session's runtime **input permission**. Only the GUI
  grants it (**Allow automation to type**); `set_terminal_input_permission` from any other origin is
  `permission_denied`. The permission and the armed state are never saved and end with the
  connection, a reconnect, a detach, a switch to `log` and the tab; withdrawing the permission
  disarms. The UT02a display permission never allows typing.

## UT03a1 — session input core

`StreamSession::setTerminalInput`, `setTerminalInputPermission`, `sendTerminalText`,
`sendTerminalKey` and `pasteTerminalText` (`streamsessionterminal.cpp`, `streamsessionwriter.cpp`).
Named keys and pastes are encoded by the model through `TerminalController`; a paste is one write,
line ends become CR, bracketed-paste markers are added only when the device enabled them, more than
one line needs a confirmation (`multiline_confirmation_required`) and more than the model's reply
limit is refused (`paste_limit`), never split.

## UT03a2 — same-viewport input

**Type into device** (`terminalInputArmed`, on the terminal status line as
`terminalInputArmedButton` and in **View**) arms the `TerminalScreenView` the tab already shows.
Armed, the view takes keyboard focus, its frame changes and the status line reads "Input armed:
typing goes to <port>". Printable text is UTF-8; Ctrl+letter sends the C0 control (Ctrl+C is 0x03;
on macOS the physical Control key); Alt+key sends ESC and the key; a multi-line paste asks first.
Generic UI automation (`invoke_action`, `set_ui`, `activate_ui`) cannot operate either control or
send keys into the armed view.

## UT03a3 — shared operations

The GUI controls and the viewport use the same Commander route as automation
(`MainWindow::commanderTerminal`); only the GUI dispatcher sets the `gui` origin.

| Command | Fields (request map `terminal` object / CLI / MCP) |
|---|---|
| `set_terminal_input` | `enabled`; `--enabled`/`--disabled`. Returns the state reached, which can be `arming`. |
| `set_terminal_input_permission` | `enabled`. GUI only: `permission_denied` from every other origin. |
| `send_terminal_key` | `key` + `modifiers` (`--terminal-key`, `--key-modifiers`; `terminal_key`, `key_modifiers`) or `text` (`--terminal-text`; `terminal_text`), exactly one of them. |
| `paste_terminal_text` | `text` and `confirm_multiline` (`--terminal-text`, `--confirm-multiline`). |

Every command needs `endpoint_id` and `connection_generation` (`stale_generation`). `text` is at
most 65536 characters in a request and is sent unchanged (never trimmed). `get_terminal_state`
reports `inputState`, `inputPermitted`, `lastInputRefusal` and `discardedInputBytes`. Failures use
the UT02a envelope with the reasons `not_armed`, `permission_denied`, `stale_generation`,
`input_armed`, `write_refused`, `paste_limit`, `multiline_confirmation_required` and
`invalid_request`. Python: `app.set_terminal_input`, `app.set_terminal_input_permission`,
`app.send_terminal_key`, `app.send_terminal_text`, `app.paste_terminal_text`.

**Parity**: `tests/mcp/workbench_terminal.py` covers discovery, failure envelopes and bounds of all
nine terminal commands across CLI, native MCP and Python. Typing on a live session (automation
refused without the permission while the user has the session armed, then accepted with it) is
covered by the offscreen GUI test `Automation types only with the user's permission` on a fake
serial port; the private host has no serial device.
