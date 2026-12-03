# UT03a — Armed direct input in the session viewport Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:executing-plans for implementation. Write behavioral tests first and observe RED, keep one focused PR per task, and pass the review gate on every head.

**Goal:** In the read-only terminal of a checked serial session (UT02a), let a user deliberately arm input and type into the same viewport. The input reaches the device only through the existing checked writer as Manual writes. While input is armed, and while arming is pending, automated application writes are refused with a visible reason. The same operations are available through Commander, the CLI, native MCP and Python. Automation can type only with a runtime permission that only the GUI user can grant.

**Architecture:** StreamSession stays the connection, policy and writer owner. SerialCaptureWorker stays the device and capture-file owner. The model (`TerminalEmulator::encodeKey`/`encodePaste`, exposed through new `TerminalController` pass-throughs) encodes named keys and pastes. The view's key router encodes printable text and control and Alt combinations. Encoded bytes become `SharedWriter::submit(..., WriteProducer::Manual, ...)` with their own private write metadata. Arming uses the writer's existing `requestMode(WriteMode::ManualArmed)`. The viewport is the UT02a `TerminalScreenView`, with no new dock.

**Spec:** [terminal contract](../11-unified-terminal.md), [UT03](../tasks/UT03.md), [UT02a](UT02a-terminal-owner-attachment.md), [D01b](D01b-shared-writer.md), [D01c](D01c-existing-owner-adapter.md).

## Start condition and authority

- **Start condition:** UT02a3 (PR #287) must have merged. It supplies `TerminalScreenView`, the `log`/`inspect` modes, the terminal command envelope and the GUI-dispatcher origin that this plan builds on. UT02a1 (#274) and UT02a2 (#281) have merged.
- This is independent preparation for formal UT03, like UT02a for UT02. Formal UT02 and UT03 and their F01/D01 dependencies stay open; UT03a does not claim UT03 acceptance.
- Both build flags stay default OFF. Builds without `KLOGG_ENABLE_TERMINAL` refuse every terminal command with `feature_disabled`.
- Only serial sessions on the checked owner. ConPTY, PTY and SSH belong to UT05 to UT08.
- Not in UT03a, recorded as later work:
  - the inline draft in Log mode, line mode and local echo (UT03b);
  - IME composition beyond committed text (UT03b);
  - a scrolled view returning to live and selection that survives RX (UT03b, needs scrollback);
  - serial line controls (UT04);
  - full cross-backend arbitration and privacy policy (UT09);
  - device replies while armed (UT04; they stay suppressed and counted).

## Facts checked in the current code

- `SharedWriter::submit` refuses a producer that does not match the mode (`sharedwriter.cpp:241`): only Manual while ManualArmed, only Automation while Automatic. While a mode change is pending, every submit gets `endpoint_busy` (line 237).
- `requestMode` cancels queued writes and commits once in-flight work resolves (lines 115-119 and 424-428).
- `close` and `resetAfterBackendClosed` restore Automatic.
- A reused request id is a retry or `request_conflict` (lines 226-236).
- Every automated path goes through `StreamSession::submitActionWrite` as `WriteProducer::Automation`: `actionruntime.cpp` sends and response steps (lines 419 and 466), and `StreamSession::sendBytes` (`streamsession.cpp:417`).
- A retired writer record keeps its full request bytes until it expires or is evicted: `settle()` only marks it (`sharedwriter.cpp:100-111`, eviction at 121-136). By default records last 10 minutes, up to 256 (`receiptRetentionMs`, `maximumReceipts`, `communicationtypes.h:17,22`), and `state().retainedBytes` counts them.
- `driveWrites` stops the session when an offered request has no `writeMetadata_` (`streamsessionwriter.cpp:486-490`). It cancels writes whose `ActionWriteStamp.actionsGeneration` is stale (lines 469-473).
- `publishWriteFailures` reports only `Failed`, not `Cancelled` (line 427).
- With `sensitive` set, the capture still gets `[TX] - <redacted>` (`serialcapturewriter.cpp:216-251`) and `dataTransmitted("<redacted>")` is emitted (`streamsessionwriter.cpp:574-581, 613-614`). The receipt payload is `Redacted` only for sensitive requests (`communicationtypes.cpp:428`).
- The Commander ActivityJournal records every non-`get_` request (`kloggapp.h:1619-1671`).
- `actionruntime.cpp:409/460` emits `actionSent` before `submitActionWrite`.

## Decisions

1. **Authorization:**
   - Every input operation from a non-GUI origin needs the session's runtime **input permission**: arming, keys and pastes.
   - Only the GUI dispatcher's internal origin can grant that permission (UT02a: a field set by the dispatcher, never deserialized from a request map).
   - GUI-hosted scripts, scenarios and replays are automation (their origin is `python`/`scenario`), not GUI.
   - The UT02a display permission never allows input.
2. **Permission lifecycle:** the input permission and the armed state are runtime-only and never saved or restored. Both are revoked on close, reconnect (generation change), detach, a switch to `log` mode, and when the session's tab closes. Revoking the permission also disarms.
3. **Arming states:** `disarmed` → `arming` (mode requested, not yet committed) → `armed` → `disarming` → `disarmed`.
   - `set_terminal_input` returns the state reached, which can be `arming`.
   - Keys and pastes are refused with `not_armed` until the state is `armed`.
4. **Visible refusals:**
   - While `arming`/`armed`/`disarming`, `submitActionWrite` maps the writer's refusal to a distinct reason, `input_armed`, at the session layer. Actions windows, response logs and the Commander result show it.
   - Queued automated writes that arming cancels are published as failures with reason `input_armed`, so they are not lost silently. Typed bytes still queued at disarm are reported on the terminal status line with their count.
   - `actionruntime.cpp` emits `actionSent` only after the write is admitted, so observers never see "sent" for a refused write.
5. **Write metadata:**
   - Manual terminal writes get their own `WriteMetadata` kind: no `ActionWriteStamp`, so Actions edits never cancel them, and request ids come from the shared `writeRequestSequence_`.
   - `driveWrites` accepts that kind instead of stopping the session.
   - `sensitive` is set, so receipts are `Redacted`.
6. **Privacy (default):**
   - Typed bytes produce **no TX line at all** in the capture file (not even a redacted marker) and nothing on `dataTransmitted` or other public observers.
   - The ActivityJournal records an input operation's action, origin, byte count and result only: no `text`, key or payload, and the request fields are never mapped to allow-listed journal fields such as `searchText`.
   - Debug categories log ids, lengths and decisions only.
   - Today the writer keeps a retired record's request bytes for its whole receipt retention (up to 10 minutes). Task 1 changes `SharedWriter` so that when a **sensitive** record retires, its payload bytes are dropped. Its receipt, size counters and request id stay. Typed input is always sensitive. A test checks that a retired sensitive record holds no payload and that `retainedBytes` drops by its size, and the existing receipt tests keep passing.
   - The device may still echo typed bytes on RX; the docs say so. An opt-in to log typed input is a later, separate setting.
7. **Encoding:**
   - Named keys (Enter, Backspace, Tab, Escape, arrows, Home, End, Delete) use `encodeKey` through `TerminalController`.
   - Printable text is UTF-8. Ctrl+letter sends the C0 control (`letter & 0x1f`); Ctrl+C is 0x03 and reaches the device. Alt+key sends ESC followed by the key.
   - A paste is one write. Line ends are always converted to CR first. Then the text goes through `encodePaste`, which adds the bracketed-paste markers only when the device has enabled that mode (libvterm tracks it), so no new model query is needed. More than one line needs explicit confirmation. Bounded by the model (`MaxReplyBytes - 32`); larger is refused, never split.
8. **GUI controls** (terminal builds only):
   - A checkable **Type into device** action on the terminal status line and in **View**. objectName `terminalInputArmed`, accessible name "Type into device", its own icon, no default shortcut, enabled only while the screen is attached.
   - While armed, the viewport takes keyboard focus, its frame changes, and the status line reads "Input armed: typing goes to <port>".
   - A second checkable action, **Allow automation to type** (`terminalInputPermission`), grants the input permission.
   - Unarmed, the viewport consumes no keys.

## Public operations (same increment as the GUI)

- `set_terminal_input` (`enabled`): arm or disarm. Needs `endpoint_id` and `connection_generation`; non-GUI origins also need the input permission.
- `set_terminal_input_permission` (`enabled`): refused from every non-GUI origin with `permission_denied`. It exists so the GUI, tests and discovery share one route.
- `send_terminal_key` (`key` with modifiers, or `text`): needs `armed`, `endpoint_id` and `connection_generation`; non-GUI origins also need the input permission.
- `paste_terminal_text` (`text`, `confirm_multiline`): same requirements as `send_terminal_key`.
- `get_terminal_state` gains `inputState` (`disarmed`/`arming`/`armed`/`disarming`), `inputPermitted` and the last input refusal reason.

They fail with stable reasons in the UT02a3 envelope: `not_armed`, `permission_denied`, `stale_generation`, `input_armed`, `write_refused`, `paste_limit` and `multiline_confirmation_required`. Parity cases in `tests/mcp/workbench_terminal.py` include automation key and paste calls refused without the permission while a GUI user has the session armed.

## Tasks

1. **Session input core.**
   - Files: `sharedwriter.h/.cpp` (drop a sensitive record's payload when it retires), `streamsessionterminal.cpp`, `streamsessionwriter.cpp` (manual metadata kind, `input_armed` mapping, cancelled-write publication), `serialcapturewriter.cpp` and `serialcaptureworker.h` (private disposition: no TX capture, no `dataTransmitted`), `actionruntime.cpp` (notify after admission), `terminalcontroller.*` (encode pass-throughs), `kloggapp.h` (journal redaction).
   - Tests first on the fake serial port:
     - armed typing reaches the port exactly once;
     - arming is pending until the mode commits;
     - Actions sends, response steps and `sendBytes` are refused with `input_armed` while arming or armed, and accepted again after disarm;
     - queued automated writes cancelled by arming are reported;
     - an Actions edit does not cancel typed input;
     - stale generation, reconnect, detach and log mode all disarm and revoke;
     - typed bytes are absent from the capture file, `dataTransmitted`, the journal and retired writer records (a writer-level test for the sensitive payload drop as well);
     - `actionSent` is not emitted for a refused write.
2. **Same-viewport input** (`TerminalScreenView`, MainWindow actions): focus only while armed, the key map, ShortcutOverride, committed IME text, paste confirmation, and the cues and names above. GUI tests (offscreen, fake port):
   - `Main viewport types to selected endpoint`
   - `Inspect mode never transmits`
   - `Search never transmits`
   - `Switching presentation preserves generation`
   - `IME commit sends once`
   - `CtrlC reaches terminal`
   - `Multiline paste requires approval`
   - `A newline-free prompt is edited while logs arrive`
3. **Shared operations:** the five operation changes above through Commander, the CLI, native MCP and Python, with the structured failures and the parity cases. Docs (MCP.md, DOCUMENTATION.md, the workbench page) and the ledger.

Each task is one PR with behavioral RED and then GREEN, both flag configurations, and the flags-ON CI gate.

## Verification

- Local MSVC/Qt 6.10.1 builds with both flags ON and with both OFF. Focused tags `[UT03a]` and the existing `[serial]`, `[D01c-owner]`, Actions/Responses and UT02a tests. The full unit and UI suites run before each PR.
- The CI flags-ON gate (Windows x64) runs every CTest group. The parity case runs in the default and the flags-ON configurations.
- No hardware, bench or installed-package evidence is claimed. Native IME and focus on real desktops stay pending until UT12.

## Rollback

Remove the public input operations, then the viewport input, then the session input core. UT02a read-only inspection and Actions/Responses behaviour are unchanged by the rollback. The writer's sensitive-payload drop can stay: it only shortens how long sensitive bytes are kept, and receipts are unchanged.
