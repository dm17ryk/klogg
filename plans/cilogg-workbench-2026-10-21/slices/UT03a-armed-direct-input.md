# UT03a — Armed direct input in the session viewport Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:executing-plans for implementation. Write behavioral tests first and observe RED, keep one focused PR per task, and pass the review gate on every head.

**Goal:** In the read-only terminal of a checked serial session (UT02a), let a user deliberately arm input and type into the same viewport. The input reaches the device only through the existing checked writer as Manual writes. While input is armed, automated Actions/Responses writes are refused. The same arming and input operations are available through Commander, the CLI, native MCP and Python.

**Architecture:** StreamSession stays the connection, policy and writer owner. SerialCaptureWorker stays the device and capture-file owner. TerminalController keeps the screen and encodes keys and pastes with its existing `encodeKey` and `encodePaste`. It still never writes. Input is a new session operation that turns encoded bytes into `SharedWriter::submit(..., WriteProducer::Manual, ...)`. Arming uses the writer's existing `requestMode(WriteMode::ManualArmed)`. That mode already refuses Automation producers and cancels the writes queued before it. The viewport is the UT02a `TerminalScreenView`, with no new dock.

**Spec:** [terminal contract](../11-unified-terminal.md), [UT03](../tasks/UT03.md), [UT02a](UT02a-terminal-owner-attachment.md) (merged as #274, #281 and the UT02a3 PR), [D01b](D01b-shared-writer.md), [D01c](D01c-existing-owner-adapter.md).

## Authority and boundaries

- This is independent preparation for formal UT03, like UT02a for UT02. Formal UT02 (canonical raw events, derived transcript) and its F01/D01 dependencies stay open. UT03a does not claim UT03 acceptance.
- Both build flags stay default OFF. Builds without `KLOGG_ENABLE_TERMINAL` keep refusing every terminal command with `feature_disabled`.
- Only serial sessions on the checked owner. ConPTY, PTY and SSH belong to UT05 to UT08.
- Not in UT03a, recorded as later work:
  - the inline draft in Log mode, line mode and local echo (UT03b);
  - IME composition beyond committed text (UT03b);
  - a scrolled view returning to live and selection that survives RX (UT03b, needs scrollback);
  - serial line controls such as break, DTR and RTS (UT04);
  - full arbitration and privacy policy across backends (UT09);
  - device replies (cursor reports) sent while armed (UT04; replies stay suppressed and counted).

## Decisions to verify before edits

1. Confirm the writer contract by reading `sharedwriter.cpp`:
   - In `ManualArmed` mode, `submit` accepts only `WriteProducer::Manual`, and Automation submissions are refused.
   - `requestMode` cancels queued writes and commits the mode once in-flight work is resolved.
   - `close` returns the writer to Automatic.

   Test these through the session; do not add a second gate in the Actions code.
2. Find every automated write path (Actions sends, response steps, scenarios and scripts through `submitActionWrite`, the transport sink). Prove each one is refused while armed, with a visible reason and not silent loss. A manual GUI Actions send while armed is refused too: arming means only the terminal writes.
3. Capture policy for typed bytes. The default is that terminal input is never written to the capture file and never published to `dataTransmitted` or other public observers (spec: private input stays out of logs by default). The device may still echo it on RX, and the docs say so. If an opt-in to log typed input is wanted, it is a separate, later setting.
4. Arming is runtime-only and per connection:
   - It is never saved, never restored and never implied by Actions or Responses flags or by the UT02a display permission.
   - It is revoked when the connection closes, on reconnect, on detach, when the session switches to log mode, and when the GUI loses the session tab.
   - Arming from automation needs a separate runtime input permission, granted only in the GUI for that connection. The UT02a display permission does not allow typing.

## Runtime contract

- **States:**
  - `inspect` (UT02a, read-only).
  - `inspect` + armed (input enabled). Arming needs an attached, current-generation terminal and an open connection.
  - Disarming returns the writer to Automatic, so automated writes are accepted again.
- **Keys:** printable text is UTF-8 encoded; the named keys (Enter, Backspace, Tab, Escape, arrows, Home, End, Delete) go through `encodeKey`. Ctrl+letter combinations send the control code; Ctrl+C reaches the device. Shortcuts the viewport handles while armed take priority over MainWindow shortcuts (ShortcutOverride). Unarmed, the viewport consumes no keys.
- **Paste:** single-line paste is sent as one write (bracketed when the device enabled bracketed paste). Multi-line paste needs an explicit confirmation showing the line count and byte size. Paste is bounded to `MaxReplyBytes - 32` by the model; larger is refused, not split.
- **Writes:**
  - Each key or paste is one logical write request with the current endpoint and generation (`stale_generation` after a reconnect).
  - Bounded by the writer limits: 1 MiB per logical write, 8 MiB pending.
  - A write that cannot be admitted is shown in the status line with its reason. Nothing is retried silently.
  - Receipts follow D01 semantics.
- **Echo:** no local echo. The screen shows what the device sends back.
- **Visibility:** the status line shows "Input armed: typing goes to <port>" while armed. The viewport frame changes and its accessible description says so.

## Public operations (same increment as the GUI)

These are proposed names, frozen in Task 1 by tests and reconciled with the UT02a3 commands:
- `set_terminal_input`: arm or disarm. Needs `endpoint_id` and `connection_generation`. Automation callers also need the runtime input permission.
- `set_terminal_input_permission`: the GUI-only grant for automation input. Commander refuses it from every non-GUI origin with `permission_denied`.
- `send_terminal_key`: one key with modifiers, or `text` for printable input.
- `paste_terminal_text`: text, with `confirm_multiline: true` required for more than one line.

All of them need an armed session, except arming itself. They return the write receipt id and the input state, and they fail with stable reasons in the UT02a3 envelope: `not_armed`, `permission_denied`, `stale_generation`, `write_refused`, `paste_limit` and `multiline_confirmation_required`. Python and MCP parity cases go in `tests/mcp/workbench_terminal.py`.

## Tasks

1. **Session input core** (`streamsessionterminal.cpp`, `sharedwriter` usage only):
   - arm and disarm through `requestMode`;
   - `submitTerminalInput(epoch, bytes)` as a Manual producer;
   - revocation on close, reconnect, detach and log mode;
   - every automated path refused while armed;
   - typed bytes neither captured nor published.

   Write tests first on the fake serial port: armed typing reaches the port exactly once; Actions and response sends are refused while armed and accepted again after disarm; a stale generation is refused; reconnect disarms; nothing typed appears in the capture file or `dataTransmitted`.
2. **Same-viewport input** (`TerminalScreenView`): takes focus only while armed; handles the key map, ShortcutOverride and committed IME text; has the paste confirmation and the status/frame cues. GUI tests (offscreen, fake port), from the UT03 card where they apply:
   - `Main viewport types to selected endpoint`
   - `Inspect mode never transmits`
   - `Search never transmits`
   - `Switching presentation preserves generation`
   - `IME commit sends once`
   - `CtrlC reaches terminal`
   - `Multiline paste requires approval`
3. **Shared operations:** the four commands above through Commander, the CLI, native MCP and Python, with the structured failures and parity cases (including automation without the GUI grant being refused). Docs (MCP.md, DOCUMENTATION.md, the workbench page) and the ledger.

Each task is one PR with behavioral RED and then GREEN, both flag configurations, and the flags-ON CI gate.

## Verification

- Local MSVC/Qt 6.10.1 builds with both flags ON and with both OFF. Focused tags `[UT03a]` and the existing `[serial]`, `[D01c-owner]`, Actions/Responses and UT02a tests. The full unit and UI suites run before each PR.
- The CI flags-ON gate (Windows x64) runs every CTest group. The parity case runs in the default and the flags-ON configurations.
- No hardware, bench or installed-package evidence is claimed. Native IME and focus on real desktops stay pending until UT12.

## Rollback

Remove the public input operations, then the viewport input, then the session input core. UT02a read-only inspection, the checked writer and Actions/Responses behaviour are unchanged by the rollback.
