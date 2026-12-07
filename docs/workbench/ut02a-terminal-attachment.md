# UT02a — read-only terminal attachment

Preparation for formal UT02 (plan: [UT02a](../../plans/cilogg-workbench-2026-10-21/slices/UT02a-terminal-owner-attachment.md),
issue [#273](https://github.com/dm17ryk/klogg/issues/273)). Formal UT02 stays planned: there is no
canonical raw-event recorder, no derived transcript, no typing and no reply to a device.

## Build flags

| Flag | Default | Meaning |
|---|---|---|
| `KLOGG_SHARED_SERIAL_WRITER` | OFF | The checked writer in the existing serial owner (D01c). |
| `KLOGG_ENABLE_TERMINAL` | OFF | Read-only terminal inspection of checked serial sessions. Configuring it without `KLOGG_SHARED_SERIAL_WRITER` fails. |

Packages are built with both OFF. The Windows x64 CI job's "Qualify checked serial owner" step
turns both ON, builds, runs every CTest group (including the `[UT02a]` cases), and restores and
rebuilds with both OFF before packaging.

## UT02a1 — attachment controller (`src/terminal/terminalcontroller.*`)

`terminal::TerminalController` owns the screen model of one attachment and does no I/O.

- Deliveries carry the endpoint id, connection generation, attachment id, a sequence and an
  attachment-local byte offset (not a capture-file position). They are admitted in order, at most
  64 KiB each, one at a time (one credit). A refused delivery consumes nothing.
- `advance()` feeds at most one model quantum (256 bytes) and acknowledges a delivery only when it is
  fully consumed, or when the projection failed or was closed (the credit is returned once).
- Replies the model would send (cursor reports, device attributes) are discarded and counted as
  `suppressedReplyBytes`.
- Lifecycle `attaching → attached → historical` (connection closed) or `failed`. `complete` is false
  after a model resource limit or reader overflow (`resource_limit`) or a close that dropped admitted
  or queued bytes (`closed_with_pending_bytes`). Pages of a failed projection keep their cells and
  report `ResourceLimit` with that reason.
- Pages are revision-bound (`stale_revision`); every mutation is refused off the owner thread.

## UT02a2 — attachment to the checked serial owner

- **Worker** (`serialreadbridge.h`, `serialcapturereader.cpp`): raw received bytes are admitted for
  the attachment in `onReadyRead`, before the legacy `dataReceived` publication and independent of
  capture timestamps or the logging toggle. The worker keeps at most 8 MiB and 256 chunks for the
  attachment, including the delivery in flight; tiny reads are packed into the newest chunk. When a
  bound would be exceeded the attachment overflows once (one metadata-only notice) and admits
  nothing more; capture, `dataObserved` and Actions continue. Stopping the worker with bytes still
  queued sends one "lost" notice.
- **Session** (`streamsessionterminal.cpp`): `attachTerminal()` needs an open connection
  (`not_connected` otherwise) and starts at the current read position; it is idempotent for the same
  connection. After a reconnect a requested inspection attaches again with an empty screen.
  `detachTerminal()` stops inspection without touching the connection. `terminalStatus()`,
  `terminalScreen()` and `terminalEpoch()` read state; `resizeTerminal()` and
  `setTerminalAutomationPermission()` need the current endpoint id and generation
  (`stale_generation`). An automated resize additionally needs the runtime automation permission
  (`permission_denied`); the permission is never saved and ends with the connection or a detach.
  Nothing here sends bytes, changes capture settings, or changes the Actions/Responses flags.
- Every worker notice and delivery is fenced by generation and attachment id; observers may delete
  the session while terminal work is queued.

## UT02a3 — same-window screen and the shared operations

- **GUI** (terminal builds only): **View > Terminal inspection** and its toolbar button
  (objectName `terminalPresentationSelector`, accessible name "Session presentation") switch the
  serial tab between its log and `TerminalScreenView` (`terminalScreenView`, "Terminal screen") with
  a status line (`terminalInspectionStatus`, "Terminal inspection status"). **Allow automation to
  control terminal display** (`terminalAutomationPermission`) is the runtime permission. The view
  paints plain cell text (no rich text, links or clipboard), leaves concealed cells blank, takes no
  keyboard focus and sends nothing.
- **One route**: the GUI reads state and pages and changes the mode through
  `MainWindow::commanderTerminal`, the same code the CLI, native MCP and Python reach; only the GUI
  dispatcher sets the `gui` origin (a request map cannot set it).
- **Commands**: `get_terminal_state`, `get_terminal_screen`, `set_terminal_mode` (`log`/`inspect`;
  typing modes are `unsupported_mode`), `resize_terminal`, `set_terminal_automation_permission`.
  Request fields travel as the `terminal` object; generations and revisions as decimal strings;
  counts are validated (never clamped); unknown fields are refused. Pages: default 200 cells, at most
  16384 cells and 1 MiB encoded. Failures carry a stable `reason` and the `state`; the CLI prints
  that payload and exits non-zero, native MCP signals an error with the same payload, Python raises
  `KloggError` with it. Builds without the terminal answer every command with `feature_disabled`.
- **Parity**: `tests/mcp/workbench_terminal.py` (`terminal_parity`, tasks G03 and UT02) compares
  discovery, failure envelopes and bound refusals across CLI, native MCP and a Python global script.

## Local evidence

MSVC v145, Qt 6.10.1, RelWithDebInfo, both flags ON:
- `cilogg_terminal_tests`: 39 cases pass (16 `[UT02a][controller]`).
- `cilogg_tests "[UT02a],[D01c-owner],[serial]"`: 73 cases pass, including 8 `[terminal][UT02a][serial]`.
  The 8 session cases were first run with the worker attachment disabled: 8/8 failed at the attach
  wait (RED).
- `tests/packaging/test_shared_serial_writer_gate.py`: 11 tests pass (3 new, RED first).
- UT02a3: `cilogg_tests "[UT02a]"` 11 cases (3 command/CLI cases new) and `cilogg_itests "[UT02a]"`
  3 GUI cases pass on a fake serial port (offscreen).
