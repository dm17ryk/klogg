# CILogg user guide

**From the first error to a repeatable investigation.** Browse large logs, capture
live sources, inspect patterns, and automate the workflow.

[Download](https://github.com/dm17ryk/klogg/releases) ·
[Project overview](README.md) · [CLI & MCP](MCP.md) · [Build from source](BUILD.md)

**[Explore the screenshot gallery →](docs/screenshots.md)** — ten views captured
from the normal installed Windows application, build 26.04.2.1078.

![CILogg dark workspace with the full log above filtered warnings and errors](docs/images/workspace.jpg)

## Choose your workflow

| I want to… | Start here |
| --- | --- |
| Find errors in an existing log | [Your first investigation](#your-first-investigation) |
| Follow a growing log | [Browsing changing log files](#browsing-changing-log-files) |
| Inspect regex groups before applying a filter | [Regex Lab](docs/regex-lab.md) |
| Find the most frequent captured values | [Value Counts](docs/value-counts.md) |
| Capture serial output and send commands | [Serial capture and device commands](#serial-capture-and-device-commands) |
| Receive Android logcat or UDP syslog | [Live sources and plugins](#live-sources-and-plugins) |
| Control CILogg from scripts or an AI assistant | [CLI and MCP automation](#cli-and-mcp-automation) |

## Table of Contents

1. [Getting started](#getting-started)
1. [Your first investigation](#your-first-investigation)
1. [Feature guides](#feature-guides)
1. [Plugins: packing, repositories and updates](#plugins-packing-repositories-and-updates)
1. [Exploring log files](#exploring-log-files)
1. [Settings](#settings)
1. [Crash reporting](#crash-reporting)
1. [Keyboard commands](#keyboard-commands)
1. [Mouse navigation](#mouse-navigation)
1. [Command line options](#command-line-options)


## Getting started

*CILogg* can be started from the command line, optionally passing the
file to open as an argument, or via the desktop environment's menu or
file association. If no file name is passed, *CILogg* will initially open
the most recent file.

The main window is divided into three parts: the top displays the log
file. The bottom part, called the "filtered view", displays the results of
the search. The line separating the two contains the regular expression
used as a filter.

Entering a new regular expression or a simple search term will update
the bottom view, displaying the results of the search. The lines
matching the search criteria are listed in order in the results, and are
marked with a red circle in both windows.

## Your first investigation

Try the same data shown in the screenshots:

1. Open the included [sample device log](docs/examples/device-session.txt) using
   **File → Open** or drag it into CILogg. It contains 120 synthetic records.
2. Enter `ERROR|WARN` in the search field, choose regular expression mode, and run
   the search. The filtered view shows 30 warning/error lines with the original
   log still available above it.
3. Open **Tools → Regex Lab**. Use the current file as the source, keep the sample
   scope, and try `(?<level>INFO|DEBUG|WARN|ERROR)\s+\[(?<service>[^\] ]+)`.
   Run it to inspect the named `level` and `service` groups.
4. Open **Tools → Value Counts**, use `(?<level>INFO|DEBUG|WARN|ERROR)` as the
   pattern and `level` as the capture. Run against the current file's sample to
   see `INFO` occur 70 times, `DEBUG` and `WARN` 20 times each, and `ERROR` 10 times.
5. Select a count row to apply that value as a search, navigate to its first
   occurrence, or export the result as CSV. See the
   [Value Counts guide](docs/value-counts.md) for the exact controls and limits.

### Inspect patterns with Regex Lab

![Regex Lab beside the sample log, showing named captures and evaluation results](docs/images/regex-lab-showcase.jpg)

Use a sample for a quick experiment, a selection for a focused investigation, or
an explicit whole-file snapshot for a broader scan. Results expose captures and
source locations; status reports completion and any partial-result reason.
[Read the Regex Lab guide →](docs/regex-lab.md)

### Discover recurring values

![Value Counts beside the sample log, ranking severity values and percentages](docs/images/value-counts-showcase.jpg)

Count a regex capture such as a severity, device ID, or error code. Inspect the
distribution, filter on a selected value, navigate back to the log, or export CSV.
Runs use snapshots; rerun after new data arrives.
[Read the Value Counts guide →](docs/value-counts.md)

## Feature guides

### Serial capture and device commands

Open a COM port from the **File** menu to capture serial output into a log tab.
Use actions for reusable transmitted commands and automatic responses to react
to incoming lines. Typed parameters let a command definition guide data entry.
Sending an action yourself (its **Send** button, a menu, or Commander `send_action`)
transmits it at once; the action's delay only postpones automatic sends made by
responses.

| Reusable commands | Automatic responses |
| --- | --- |
| [![Actions window with reusable device commands](docs/images/actions-showcase.jpg)](docs/images/actions-showcase.jpg) | [![Responses window with enabled match rules](docs/images/responses-showcase.jpg)](docs/images/responses-showcase.jpg) |

The response editor links an incoming match to a sequence of actions and delays:

[![Response editor showing a Gateway ready trigger and linked action steps](docs/images/response-editor-showcase.jpg)](docs/images/response-editor-showcase.jpg)

Each step of a response is either a **Saved action** (an action of the Actions window, with its
parameter bindings) or an **Inline action** (a string or hex sequence typed in the step itself,
with `${name}` and `${1}` replaced by the match's captures). Steps of both kinds mix in any order,
and each has its own delay, counted from the previous step. **Add** in the response editor works
even before any action exists: such a step can only be inline. A response that cannot run every
step (a saved action is gone, or its pack is disabled) sends nothing, its inline steps included.

In the actions JSON (`response.steps`, Commander, CLI `--json-file`, MCP and Python) a step is
`{"kind": "action", "action_id": 3, "delay_ms": 100}` (no `kind` means `action`) or
`{"kind": "inline", "action": {"type": "string", "value": "PING\r\n"}, "delay_ms": 250}`. A step's
`delay_ms`, of any kind, is a whole number of milliseconds from 0: Commander, the CLI, MCP and
Python refuse anything else (`"500"` as text, a fraction, a negative number, `null`), and the
actions file warns about it and reads it as 0. Leave `delay_ms` out for no delay. The older
`response.action` (one inline action, sent first) still loads, as the first inline step with no
delay. A response whose only inline step is that first step is still written in the older form, in
an actions file of `version` 4 that older CILogg reads; a file with any other inline step is written
as `version` 5.

A step can also **Run program** (`"kind": "process"`, `version` 5): it starts a program directly,
never through a shell (unless the program is one), with its arguments as a list:

```json
{"kind": "process", "program": "C:/Tools/notify.exe", "arguments": ["${port}", "got ${1}"],
 "working_directory": "", "wait": true, "timeout_ms": 30000, "capture": true,
 "capture_stderr": false, "filter": {"pattern": "^OK (\\d+)", "invert": false,
 "case_insensitive": false, "group": "1"}, "stop_on_failure": false,
 "output_tab": "Process output", "output_marker": false, "delay_ms": 0}
```

- In each argument, `${line}` (the matched line), `${match}` (the matched text; for a hex match, the matched bytes as Latin-1 text), `${1}`.. and
  named captures, `${port}` (the tab's port or source), `${tab}` (the tab's capture file name) and
  `${timestamp}` (local time, ISO 8601) are replaced, and after a process step that waits its
  `${output}` and `${exit_code}` (below). Each argument stays one argument, spaces
  included. A placeholder with no value runs nothing. Edit Response takes one argument per line;
  arguments that form cannot show (an empty one, or one with a line break, from a file or
  Commander) are shown quoted and read only, with a note, and kept exactly as they are when the
  step is saved.
- The **program** and the **working directory** are used as written and may hold no placeholder
  (`${...}`): the log never chooses what runs. The program may hold no quote (`"`) either: CILogg
  quotes the path itself, so remove the quotes around a path copied with "Copy as path". Nor may
  it hold a colon other than its drive's (`C:\Tools\x.exe`, `C:x.exe`, `\\?\C:\Tools\x.exe`):
  `C:\x\notes.txt:run.bat` names an NTFS stream, which Windows runs as a file of its own, so such
  a program is refused. Nor may the program or the working directory hold a control character,
  an invisible format character (such as U+202E, which reverses the text shown) or whitespace
  other than a plain space (a tab, a line break, a non-breaking space, U+2028, ...): CILogg quotes
  a program only when it holds a space, and Windows ends the program at a tab as at a space (and
  the whole command line at a NUL), so `C:\x\run.bat<TAB>x` would run `run.bat`.
- The program must be a **plain path**: it may not end in `\`, `/` or a `.` or `..` part, nor
  hold an empty part (`C:\x\\run.bat`; the leading `\\` of a network path or of a `\\?\` prefix is
  not one), or a part that ends in a dot or a space (`run.bat.`, `C:\a.\tool.exe`, `run.bat .`).
  Windows changes such a path before it opens the file (it drops the trailing dots and spaces,
  folds `.` and `..`, merges the separators), so `C:\x\run.bat\.` would run `run.bat` while the
  name CILogg checks is empty. A `.` or `..` folder before the file name only moves the folder, so
  it is allowed (`./run.sh`, `../bin/tool`, `C:\x\..\cmd.exe`, which is cmd.exe), except after a
  `\\?\` or `\\.\` prefix. With these refused, the file name CILogg checks is the one Windows
  opens. Spaces around the whole program are ignored; spaces inside a path are fine
  (`C:\Program Files\tool.exe`). The working directory keeps its own, looser rule (no
  placeholder, no control character): Windows and the other systems only change into it, so its
  shape decides nothing about which program runs.
- **cmd.exe** (`cmd`, `cmd.exe`, any folder, any case) and a **batch file** (`.bat` or `.cmd`, which
  runs through cmd.exe) read their own command line by rules QProcess does not quote for, so their
  arguments may hold no placeholder: text from the log such as `" & calc & "` or `%VAR%` could run
  other commands. `C:cmd.exe` (drive-relative) is still cmd.exe. `cmd.exe` with fixed arguments
  is allowed.
- **A step the rules refuse keeps its whole response from running.** Edit Response, the pack
  checks and the schema refuse such a step (each rule above, by one rule). The actions file keeps
  it as it is written, with a warning in the log (the load and the import log every warning of
  the file): left out, the response's other steps (a send of `ERASE` that a backup program was
  meant to guard, say) would run on every match, and the next save would delete the step for
  good. A step without a program, or with a field this CILogg does not know or cannot read, is
  kept as written too, and so is (#322) a step whose `kind` this CILogg does not know (a later
  version's, or a typo): the warning names the kind. Such a response runs **none of its steps**,
  earlier ones included, whatever **Stop on failure** says and whatever its approval: it is logged
  once (`process_refused` in the journal, with the step and the reason), as a response that is not
  allowed is. The Responses window marks it "[cannot run: a step is refused]" and its tooltip says
  why; Edit Response shows the step and saves the response only once the step is fixed (a step
  of an unknown kind cannot be edited there, only deleted). Saving any other response writes the
  kept step back exactly as the file had it.
- **What you type or send is checked strictly; a file is kept as it is.** Commander, CLI, Python
  and MCP `create_response` / `update_response`, **Apply** in **Edit as JSON…**, a pack
  response's form and the pack edit prompt read a process step with the same reader as the
  actions file, so a step means the same in each. A property it does not know (in the step or in
  its `filter`) or one of the wrong type is an error that names it, and nothing is saved or
  approved: a string where `true`/`false` belongs (`"wait": "false"`, `"output_marker": "yes"`), a
  `timeout_ms` that is not a whole number from 0 (`"abc"`, `"5000"`), arguments that are not all
  strings (`["a", 5]`), a program that is not text, an `output_tab` that is not a tab name. Write `5000`, not `"5000"`. Only the actions file is lenient, as
  above: it keeps such a step as written, with a warning. **Edit as JSON…** opens whatever the
  form holds, a refused step included, so the step can be fixed there; **Apply** checks the text,
  and **OK** checks the form.
- Just before a program starts, CILogg **resolves it to the file that will run** and starts that
  file by its absolute path, so what was checked is what runs. On Windows it looks for it as
  Windows does (checked against CreateProcess itself): a bare name or a relative path (`tool`,
  `sub\tool.exe`) is looked for in CILogg's folder, the current folder (unless
  `NoDefaultCurrentDirectoryInExePath` is set and the program holds no `\`; `/` counts as `\`, as
  QProcess passes it), the system folders, the Windows folder and then `PATH`, with `.exe` added
  when its name has no extension (and nothing else: `notify` is never `notify.bat`, and `sub\tool`
  never a file named `tool`). A program with a drive, a leading `\`, a network path or a leading
  `.\` or `..\` is that one file, against the current folder; without an extension it is the file
  as written when there is one, else the file with `.exe`. The working directory plays no part.
  On Linux and macOS a name without `/` is looked up in `PATH`, and a path with `/` (`./run.sh`,
  `../bin/tool`) is relative to the working directory; on macOS an application bundle
  (`Tool.app`) runs its executable, as QProcess runs it. The resolved file, and the file it links
  to, are checked again for cmd.exe or a batch file (a link named `tool.exe` to `cmd.exe` takes no
  placeholder argument either; this check is Windows only, where batch files run through
  cmd.exe), and the step fails without starting anything (`process_failed`, `refused`). A program
  that is not found fails its step as a failed start (`process_failed`, "failed to start"). The
  journal's `process_started` entry and the step's summary entry (`process_exited` /
  `process_failed`) name the file (`resolvedProgram`).
- **The approval covers the command as written, not the file it finds**, as a command typed in a
  shell does. A change of `PATH`, or a `tool.exe` put into CILogg's folder or the current folder,
  makes `tool.exe` another file, and it runs under the same approval. Use an **absolute program
  path** (`C:\Tools\tool.exe`) for a program that matters; the journal records which file ran.
- A program that treats an argument as code, such as `powershell -Command ${line}` or
  `python -c ${line}`, runs the log's text as code: that is what such a template does, by design,
  and approving the response approves it. Pass the text as data instead (for example a script file
  that reads it as an argument: `python notify.py ${line}`).
- **Wait for exit** (`wait`, default on): the next step starts after the program exits; after
  `timeout_ms` (default 30000, 0 for no limit, counted from the start) it is killed and the step
  fails. Off: the run goes on as soon as the program started. Starting never blocks CILogg: the run
  goes on from the program's start or its failure to start.
- A failed start (for example a program that does not exist), an exit code other than 0, or a
  timeout is a failure: it is logged (debug log and the diagnostic activity journal,
  `process_failed`) and ends the run only with **Stop on failure** (`stop_on_failure`).
- **Capture output** (`capture`, stdout; `capture_stderr` adds stderr): the lines the **Filter**
  keeps go to the **Responses log** as they come (below). An empty pattern keeps every line;
  `invert` keeps the lines it does not match; `group` (a number from 0 or a name) keeps only that
  capture group's text. Without capture the output is discarded. A run holds the last 1000 kept
  lines of each step; the earlier ones are counted. The diagnostic activity journal gets one
  entry per step when it ends (`process_exited` / `process_failed`): the kept and dropped line
  counts (`keptLines`, `droppedLines`), the exit code and the last 5 kept lines, each cut to 200
  characters (`lastLines`), so a chatty program does not push the crash-diagnostics history out
  of the journal.
- **Responses log.** The Responses window shows, under the responses, what automatic responses
  did as it happens: each run (fired, skipped while its program still runs, not run and why),
  each step (a send, a program started, its exit code and its kept and dropped line counts, a
  failure and whether the run stops) and every output line a step kept. It keeps the last 5000
  entries in memory (an entry is one line, cut to 1000 characters) and is not saved; **Clear**
  empties it. Each entry also goes to the debug log: an output line at DEBUG level, the rest at
  INFO.
- **Where the kept lines also go** (only while the output is captured; Edit Response: **Kept
  output**):
  - **Output tab** (`output_tab`): the name of a CILogg tab the kept lines are written to; empty
    (the default) for none. Edit Response offers no tab, the **"Process output"** tab (the name
    `Process output`) or a **named tab** (at most 100 characters, not only spaces, no control or
    invisible format character). The tab is a file CILogg writes and follows, as a COM capture
    is: `<name>_<date>_<time>.log` (characters a file name may not hold become `_`), made on the
    first write to that name from a capture file in a run of CILogg, in the folder of the capture
    file of the tab whose line fired; the window that shows that tab opens it. Every step that
    names the same tab (any letter case) from the same capture file writes to the same file: each
    program's lines come between a line saying which response and step started it and a line with
    how it ended. Each capture file gets its own: two boards writing to "Process output" get a
    file each, beside their own captures, and a reconnect, which starts a new capture file, starts
    a new tab file too. CILogg follows at most 64 such files at once (past that, the one written
    to longest ago gets a new file on its next write), and a file that was deleted is made again
    on the next write. The tabs CILogg opened for them are bounded the same way: when CILogg stops
    following a file (past the 64, or because it was deleted), it closes the tab it opened of it,
    unless that tab is the one its pane shows (in any pane of the window, active or not), which
    stays open and stops following; a tab you
    opened yourself is left as it is, and a file that is open already is shown in its tab, never
    opened twice. CILogg also never keeps more than 64 tabs it opened this way: opening one more
    closes (or stops following) the one it opened longest ago. Lines are written in
    batches about every 100 ms. Closing the tab does not stop the writes; open the file again to
    see them. A write that fails (a full disk, a quota, a file that cannot be opened) is not
    shown as written: it is logged as a warning in the debug log and once in the Responses log
    (naming the tab and the file) until the file can be written again, which the Responses log
    also says. Its lines are kept, the last 5000 of them, and written again every 2 seconds and
    with each later write to the tab; when lines were dropped past those 5000, the file gets one
    line saying how many. Past the 64, when no tab is idle, a tab whose file cannot be written is
    forgotten, with the lines it kept, so the bound holds.
  - **Marker** (`output_marker`): the kept lines are added to the tab whose line fired, as
    markers (lines of the capture file, as `add_comment` adds them), each after
    `[<response name> step <n>] `. After a program that is waited for, they come in one block
    when it ends: its kept lines and how it ended, or when there are more than 20 lines or more
    than 2000 characters, a summary (how it ended, the line count) with the last 5 lines. After
    one that is not waited for, its first 20 lines come as they arrive, then how it ended (and how
    many lines were not shown). Each marker line is cut to 500 characters.
- **`${output}` and `${exit_code}`.** The steps after a process step that **waits** can use its
  `${output}` (its kept lines joined with a line break; past 8192 characters only the last ones,
  from the first whole line among them, so a program's command line stays within the 32767
  characters Windows allows) and its `${exit_code}` (the code it exited with; `-1` when
  it was refused, did not start, timed out or crashed). Several `${output}` arguments can still
  add up to more than Windows allows: a program whose command line, counted with room for its
  quoting (each argument twice its length plus 2, plus the program and the spaces), would pass
  32000 characters is not started. That step fails as a refused program does (its `${exit_code}`
  is `-1`, and the run stops only with **Stop on failure**), on every platform, so a response
  behaves the same everywhere. They work in a later program's arguments
  (each still one argument; cmd.exe and batch files still take no placeholder, and the program
  and the working directory none at all), in an inline step's payload, and in a saved action
  step's parameter bindings (`${output}` in a capture or expression binding); they never become
  parameters by themselves. A step gets them from the nearest process step before it, and only
  when that step waits: after a step that does not wait (or before any process step) they are
  unknown placeholders, as any other, so a program argument with one refuses the whole response
  and an inline payload sends it as written. With **Stop on failure** off, the steps after a
  failed program still run and see its `${exit_code}`. A named capture called `output` or
  `exit_code` keeps its own value, as named captures do over the other built-in placeholders.
  When the response fires, a step after a waiting step is only checked for placeholders without
  a value (one refuses the whole response); it is resolved with the real values when its turn
  comes, and an expression binding that uses `${output}` or `${exit_code}` (or a parameter that
  does) is evaluated only then, so `int(${output})` works after a program that prints a number.
  Every other expression binding is evaluated when the response fires, so one that cannot
  evaluate (say `int(${1})` with a capture that is not a number) refuses the whole response
  before any program starts. That includes one whose `${output}` or `${exit_code}` is a named
  capture of the match: its value is known then, so `int(${output})` with a capture `output`
  of `abc` refuses the whole response before anything is sent or started.
- The program belongs to the tab: a new match never kills it, and turning automatic responses off
  (or a new connection, or a pack change) stops only the run's further steps, not the program.
  Closing the tab ends it. **Skip if still running** (`response.skip_if_running`) makes a match
  start no run while a program an earlier run started on that tab still runs.
- **Approval.** A response runs its programs only after you allowed exactly those programs,
  arguments and working directories: **Edit Response** asks when you save a response whose
  programs are new or changed, showing each full command (program, arguments, working directory;
  each argument in quotes, with `\` and `"` escaped and a line break, a tab or another control
  character shown as `\n`, `\t` or `\xNN`, an invisible format character as `\uNNNN` or, outside
  the Basic Multilingual Plane, `\UNNNNNNNN` (a tag character U+E0041 is `\U000E0041`), and every
  space kept as typed, so one argument cannot pass for two or for another line);
  No saves it, but it runs none of its steps until you allow them. The approval is stored only once
  the response is saved; a save that fails stores none. **Duplicate** and **Copy to My Responses**
  keep the approval when the source's programs were allowed (for a pack's response: the pack was
  trusted with those exact commands); otherwise they ask the same question. A response that is not allowed
  is logged once (debug log and `process_not_approved` in the journal), not on every line it
  matches, until an approval is given or the configuration is loaded again. An approval belongs to
  the response's id: deleting the response, or an import or a reload that no longer has it, removes
  it, so a later response that gets the same id is asked about again. A reload of an actions file
  CILogg cannot read removes no approval. The approval is checked when the response fires and
  again just before each program starts: a run that waits on a step's delay when its response is
  deleted, its approval removed (or its pack's trust), or its programs changed without a new
  approval starts nothing and stops there, its later steps included (`process_not_approved`,
  `reason` `approval_revoked`, in the journal), whatever **Stop on failure** says.
  Each name a program question shows (a pack's, its responses') is escaped as the commands are, so
  a name with a line break cannot forge or hide a line of the question.
  Commander `create_response` / `update_response` take `"approve_processes": true` in the payload
  (CLI `--approve-processes`, Python `create_response(definition, approve_processes=True)`, MCP
  through `cilogg_execute`); without it such a response does not run until it is approved. The
  Responses window marks these responses "[starts programs]" and lists the programs in the
  tooltip. A configuration pack's responses with programs are asked about by the pack trust prompt
  (see [Configuration packs](docs/plugin-repositories.md)): when the pack is enabled, before a
  local folder or ZIP replaces an enabled pack (its programs are read from the package), and after
  any install or update of an enabled pack brings programs that are not allowed yet. Editing a
  pack's response (its form, the text editor, History or Reset to Pack Version) asks again when
  the programs it starts changed.

- [Commander and serial workflows](README.md#commander-automation)
- [Routing actions across multiple serial tabs](docs/multiple-action-tabs.md)
- [Automatic response controls and counters](docs/automatic-responses.md)
- [Exporting actions, responses, and highlighters](CONFIGURATION_EXPORTS.md)

Pause communication to release a port temporarily, then resume the same capture
tab. CLI equivalents are `pause_comm` and `play_comm`; a running GUI is required.

Experimental builds with the terminal option add **View > Terminal inspection** (also on the
toolbar): the serial tab shows a read-only terminal screen of the bytes it receives, including
prompts without a newline, in place of its log. Switch back at any time; the log, search and
history are unchanged. The device's queries are not answered (the status line counts them).
**Allow automation to control terminal display** lets CLI, MCP and Python switch or resize that
screen until the connection ends.

To type into the device, turn on **Type into device** (on the terminal status line and in
**View**). The screen then takes the keyboard and its status line reads "Input armed: typing goes
to <port>"; keys, Ctrl+C, Alt+key and pastes (Ctrl+Shift+V or Shift+Insert) go to the device at
once, and a paste of several lines asks first. Turn it off to give the keys back. While typing is
on, Actions, response steps and scripts cannot write to that port. Typed bytes are not written to
the capture file (the device may still echo them). **Allow automation to type** lets CLI, MCP and
Python arm typing and type as well, until the connection ends; nothing else can grant it. See
[MCP coverage](MCP.md#terminal-inspection-and-typing-experimental).

### Live sources and plugins

Open **Plugins → Manage Plugins…** to configure the bundled **ADB Logcat** and
**Syslog Server** sources. Android capture requires an ADB executable and device;
UDP Syslog defaults to the local machine. Both sources feed ordinary searchable
log tabs. Plugins run in separate processes with the current user's permissions.

![Installed plugin manager with bundled ADB Logcat and Syslog Server](docs/images/plugins-showcase.jpg)

[View the Syslog encoding, output, severity, and sender settings →](docs/images/syslog-settings-showcase.jpg)

- [Plugin repositories: packing, publishing and installing](#plugins-packing-repositories-and-updates)
- [Plugin installation, configuration, and SDK](docs/plugin-sdk.md)
- [ADB devices, filters, and capture](plugins/examples/adb-logcat/README.md)
- [Syslog listener, sender restrictions, and formats](plugins/examples/syslog-server/README.md)

### CLI and MCP automation

Commander controls a running CILogg session. The native MCP server exposes command
discovery, session inspection, GUI controls, and CLI modes to local stdio clients.
See [MCP setup and coverage](MCP.md) for automatic client installation and generated
Codex/Claude Code skills, and [command-line usage](README.md#command-line-usage)
for scripting examples.

Python scripts and scenarios support repeatable workflows. Headless scenario runs
and remote lab controller/agent/operator modes are listed in the
[CLI command reference](README.md#main-commands-and-options); use each command's
`--help` to discover its current options.

![Script Runner with global and per-tab script controls](docs/images/script-runner-showcase.jpg)

The Script Runner view above shows its configuration and status controls before a
script is selected. Choose a script and optional JSON arguments to begin.

Tools that work on a tab (Regex Lab, Value Counts, plugin actions and views, Script
Runner, Preview and search) choose their source the same way: the focused tab, a tab
of any window, a file, or all open tabs. See
[choosing what a tool works on](docs/source-picker.md).

### More investigation tools

- [Discontiguous row selections](docs/discontiguous-selection.md)
- [Highlight rules](#using-highlighters) and [quick color labels](#color-labels)
- [Scratchpad transformations](#scratchpad)
- [Analysis commands and result paging](docs/analysis-commands.md)

### Ask AI

Ask an AI model about what you see: *"summarise this tab"*, *"why did the connection drop
at 22:58?"*, *"what is this message?"*. Ask AI appears only after you choose a provider in
[Settings > AI](#ai); with the provider *Off* there is no menu entry and nothing is ever sent.

Right-click selected lines and choose **Ask AI about selected lines...**, or open
**Tools > Ask AI**. Pick what the question is about:

*   **Selected lines** of the main or a filtered view
*   **Visible lines** of the main view
*   **Whole tab**
*   **Search results** (the lines that matched the current search)

**Preview** shows exactly what would be sent before anything leaves CILogg: the tab, how many
of the scope's lines are included, the size in bytes, what was redacted, the provider, and the
full text with line numbers. **Send** is the only way to send it.

Privacy:

*   **Redaction runs first.** IPv4/IPv6 and MAC addresses, ICCID, IMEI, phone numbers,
    e-mail addresses and secrets (`password=`, `token=`, `api_key=`, `Bearer ...`) are replaced
    by placeholders such as `<IP>` or `<SECRET>`. Choose the rules and add your own regular
    expressions in Settings > AI > What Ask AI sends.
*   **Size cap.** A scope larger than the cap (default 200 KB) is cut at the cap; the preview
    and the answer say *partial* and which lines were sent.
*   **Never send this tab.** Tick it in the Ask AI panel and the tab is refused until you untick
    it (kept with the session).
*   With a local endpoint provider and private mode, requests never leave the PC.

The answer cites the lines it relies on, e.g. `[L42]`; click a citation to jump to that line.
Every question is kept in the panel's history with its scope, redaction profile, provider,
model, answer and cited lines, so you can read it again later without another request. Ask AI
never changes the log.

**Find lines.** Switch the panel's *Mode* to **Find lines** and describe what you are looking
for, e.g. *"the socket closes right after a failed TCP send"*. The model sees the sample lines
of the scope (by default the visible lines, so it learns the log's format) under the same
preview, redaction and size rules, and proposes one CILogg search: the pattern, whether it is a
regular expression, plain text or a boolean combination, case, exclude and match mode, with a
short explanation. CILogg compiles the proposal with its own search engine and tries it on the
lines that were sent, so the panel shows whether it is valid and which of those lines it
matches. Nothing is searched until you choose: **Open in Regex Lab** puts it in the
[Regex Lab](docs/regex-lab.md) draft for the same tab (run it there, check the results, then Apply),
and **Search** runs it as the tab's search, keeping the tab's context lines, match limit and
refresh options. A proposal that does not compile is shown with the engine's message and cannot
be run; an answer that holds no proposal at all is stored as failed, and the panel shows what the
model wrote.

Every entry also records how long the provider took and the tokens it reported, so the speed of
a local model can be compared run by run.

**Similar lines.** Find the lines that mean the same thing as a line or a description, even when
the words differ (*"connection lost"* also finds *"socket closed by peer"*). It needs an
**embedding model** in Settings > AI > Similar lines, e.g. `nomic-embed-text` served by Ollama or
LM Studio; the address is the local endpoint's unless you set another one, and with private mode
on only an address on this PC is accepted. Without an embedding model the feature is off and
nothing is sent.

Switch the panel's *Mode* to **Similar lines** and press **Build index**. CILogg reads the file in
the background, redacts every line with the Ask AI rules, groups lines that differ only in
numbers, hex values and spacing, and sends each distinct text once to the embedding model. The
panel shows the progress (lines read, texts embedded) and can stop the build. The index is kept
on this PC (one file per log, compact 8-bit vectors), so opening the same file again finds it;
if the file, its display encoding, the hiding of ANSI colour sequences or the embedding model
changed, the panel says the index is out
of date. A file with more than 100,000 distinct texts is indexed partially, and so is one with
lines larger than 8 MiB (they are not read); the index says so. Stopping a rebuild keeps the
previous index.

Type a line or a description and press **Send**, or right-click a line and choose **Find similar
lines...**. The result lists the closest texts with their similarity score and links to the lines
that hold them; it is kept in the history like any answer. The query is redacted the same way.
**Delete index** removes the index of the tab's file, and **Delete all vector indexes** in
Settings > AI removes them all.

The same operations are commands, so scripts and MCP clients do exactly what the panel does:

| Command | JSON (`--analysis-json` / `--json-file`, MCP `analysis_json`) | Result |
|---|---|---|
| `ai_ask` | `question`, `scope` (`selection`, `visible`, `tab`, `search`), `send` (`true` or `false`, default `false`), `digest` (required with `send`) | Without `send`: the preview, including `text` and its `digest`. With `send` and the preview's `digest`: the history `id` (state `running`). |
| `ai_search` | `question` (what to find), `scope` (default `visible`), `send`, `digest`, as `ai_ask` | Find lines: as `ai_ask`; a search preview has its own `digest`. The entry's `proposal` holds `pattern`, `regex`, `boolean`, `caseSensitive`, `exclude`, `matchMode`, `explanation`, `valid`, `validationError`, `sampleLines`, `sampleMatches` and `matchedLines`. Run it with `set_regex_lab` or `search`. |
| `ai_index` | optional `action` (`status`, `build`, `cancel`, `delete`; default `status`), or `deleteAll` (`true`) | The vector index of the tab's file: `state` (`none`, `building`, `ready`, `stale`, `failed`, `cancelled`), with the build `phase` and progress (`scannedLines`, `texts`, `embeddedTexts`) or the stored index (`texts`, `totalLines`, `partial`, `indexModel`, `builtUtc`, `buildMs`, `staleReason`). `deleteAll` returns the number `deleted`. |
| `ai_similar` | `text`, or `line` (1-based) to use that line's text; `limit` (1-200, default 50) | Similar lines: the history `id`. The entry (`kind` `similar`) holds `similar.hits`, each with `text`, `score`, `lineCount` and up to 20 `lines`. Refused with `index_missing`, `index_stale` or `index_building` until the index is ready, with `line_too_large` for a line larger than 64 KiB, with `query_too_long` for a `text` longer than 65536 characters (it is refused, not cut, so a cut never splits a secret before redaction), and with `source_unavailable` while the tab reloads its file. |
| `ai_history` | optional `id`, or `limit` (1-200) | One `entry` (with `kind` `ask`, `search` or `similar`, `elapsedMs`, `inputTokens`, `outputTokens`), or `entries` newest first |
| `ai_cancel` | `id` | Cancels a running ask, search or similar-lines query |
| `ai_detect_local` | optional `refresh` (`true` searches again) | Local setup help: `state` (`running`, `done`), the local `servers` found, `machine` and model `recommendations` (see [AI](#ai)) |

A send always follows a preview: pass the preview's `digest`, and the send is refused
(`preview_changed`) if the lines, the redaction or the provider changed since. A send without a
digest is refused (`digest_required`).

```
cilogg command --action ai_ask --analysis-json '{"question":"What failed?","scope":"tab"}'
cilogg command --action ai_ask --analysis-json '{"question":"What failed?","scope":"tab","send":true,"digest":"<digest>"}'
cilogg command --action ai_history --analysis-json '{"id":"<id>"}'
cilogg command --action ai_search --analysis-json '{"question":"failed TCP sends","scope":"visible"}'
cilogg command --action ai_index --analysis-json '{"action":"build"}'
cilogg command --action ai_similar --analysis-json '{"text":"connection lost","limit":20}'
```

<a name="plugin-repositories-guide"></a>

## Plugins: packing, repositories and updates

CILogg installs plugins from **plugin repositories**. A repository is a `plugins.json` catalog
at an HTTPS address, with the plugin packages (ZIP files) it names. You can use several
repositories at once: the CILogg examples on GitHub, a repository of your team, your own.
Open this guide from **Help → Plugin Repositories Guide** or from **How to…** on the
Repositories tab of the Plugins and Packs window.

### 1. Pack a plugin

A package is a folder, or a ZIP of it, with `plugin.json` at its root and the program beside
it. Packages cannot contain links, `..` paths, absolute paths or Windows device names such as
`CON`.

- `plugin.json` names the plugin: `id` (lowercase letters, digits, `.`, `_`, `-`), `name`,
  `version`, `protocol_version: 1`, the `executable` (a path inside the package, or `python`
  with the script in `arguments`) and its `capabilities`. The
  [plugin SDK](docs/plugin-sdk.md) describes every field and the protocol.
- `version` follows [Semantic Versioning 2.0.0](https://semver.org): `1.4.0`,
  `2.0.0-beta.1`. Raise it for every change you publish: a published version never changes,
  and CILogg updates only to a higher version.
- Optional keys that repositories show: `description`, `homepage`, `license`, `released`,
  and `min_host_version` (the oldest CILogg version that can use the plugin, such as `26.5`).

Build the ZIPs and the catalog with `scripts/plugins/build_catalog.py` from the CILogg source
tree (Python 3.9 or newer, nothing else to install):

```text
python scripts/plugins/build_catalog.py --package my-plugin --os windows --arch x86_64 \
    --exclude "tests/**" --catalog site --base-url https://example.com/cilogg
```

It writes `site/packages/<id>-<version>.zip` and `site/plugins.json` with each package's
SHA-256 and address. The ZIPs are reproducible (fixed timestamps, stored entries, LF line
endings in text files). The `executable` named in `plugin.json` keeps its execute permission;
on Linux and macOS so does every file with an execute bit, so build packages of native
programs there. Use `--os any --arch any` (the default) for a plugin that runs
everywhere, such as a pure-Python plugin; list each platform for native programs. Rebuilding
an unchanged plugin changes nothing, and a changed plugin with the same version is refused.
For several packages, list them in a `sources.json` file and pass `--sources sources.json`.

**Configuration packs** are packages without a program: `"kind": "config-pack"` and a `content`
object that lists preview definitions (`previews.json` format), Lua files for TShark, Python
decoders and their decoder routes, predefined filters (the file **Export** in the Predefined
Filters dialog writes), highlighter sets (the file **Export** in the Highlighters dialog writes)
and actions with automatic responses (the file **Export** in the Actions window writes). They
install, update, enable and remove like plugins, from the same repositories; build
them with `--os any --arch any`. Pack previews appear in the previews dialog with the pack's name,
and **Copy to My Previews** makes your own copy. A preview routed to a pack's Python decoder is
decoded by that decoder's `decode(payload, context)`; the preview pane shows `python_decoder` and
the decoder with its pack's name, and **Add Python decoder** in Preview Decoder Settings routes a
preview of yours to one of them. Pack filters appear in the predefined filter list as "<name> (<pack>)" and in
the Predefined Filters dialog after yours, read only: **Copy to My Filters** makes your own copy
(it replaces the pack's), **Edit…** edits the pack's filter in place, and **Packs…** opens the
Plugins and Packs window. Pack highlighter sets work the same way: the Highlighters menu lists
them as "<name> (<pack>)" and you turn them on and off like your own (which sets are on stays your
choice, also across pack updates); the Highlighters dialog shows them after yours, read only, with
**Copy to My Highlighters**, **Edit…** (the pack's set in the same set editor as yours, saved in the
pack, with **History…**, **Reset to Pack Version** and **Edit as Text…**) and **Packs…**. Pack actions and automatic responses follow
yours in the Actions and Responses windows as "<name> (<pack>)", read only: **Copy to My Actions**
and **Copy to My Responses** make your own copies (a response's copy brings the actions it runs),
**Edit** opens the pack's item in the same **Edit Action** or **Edit Response** form as your own
and saves your change in the pack (kept when the pack is updated; the form also has **History…**
and **Reset to Pack Version**), and **Packs…** opens the Plugins and Packs window. Both forms, for
your items and the packs', have **Edit as JSON…**: the item as JSON text, in the built-in editor or
an external one (**Open in External Editor**, then **Reload From External Editor**); **Apply**
loads the text into the form, and **OK** saves it. Every
pack response starts **off**, because it sends to your device without a click: turn one on with
its **Enabled** box, or all of a pack's with **Turn On All…**, which lists them first. Your
responses are matched first, then the packs'. In scripts, scenarios, the CLI and Commander a pack
item is also named `<pack-id>/<local-id>` (for example `--id org.cilogg.example.protocol-pack/1`),
which is the same on every PC. CILogg asks before it enables a pack with
Lua or Python, because that code runs on your computer. The
[plugin SDK](docs/plugin-sdk.md#configuration-packs) describes the format;
[plugins/examples/protocol-pack](plugins/examples/protocol-pack) (Lua) and
[plugins/examples/python-decoder-pack](plugins/examples/python-decoder-pack) (Python) are complete
examples.

**Editing a pack in place.** Select a pack preview in the previews dialog and click **Edit…**, or
select the pack on the Installed tab and click **Pack Files…** to edit any of its previews, blocks,
filters, highlighter sets or Lua and Python files. Items open in a text editor (JSON for previews and blocks) with **Open in
External Editor**, **History…** (every saved version, with **Revert to This Version**) and **Reset
to Pack Version**. The Installed tab shows "Edited locally (n)". Your edits survive updates: a
new version is merged with them, and only when the new version changes the same field you changed
does CILogg ask. The **merge window** lists each conflicting field with the installed value,
yours and the new one; choose **Keep Mine**, **Take Theirs**, **Edit…** or, for a preview,
**Keep Both** (the new version stays the pack's, and once it is installed yours is copied to
your own previews as "<name> (mine)"), or decide for all rows at once. Lua and Python files get a three-pane merge
with an editable result, per-conflict buttons and **Open in External Merge Tool…** (Beyond
Compare, KDiff3, WinMerge, Meld, P4Merge or any command with `$BASE`, `$LOCAL`, `$REMOTE` and
`$MERGED`). Nothing changes until **Apply**; **Cancel** keeps the installed version and your
edits. An automatic update that would need a merge is not installed: a notice says so, and the
pack shows "Update to X needs a merge" until you click **Update**. From the CLI, MCP or Python an
update with conflicts fails and lists them; run it again with `"strategy": "keep_mine"` or
`"take_theirs"`, or with `resolutions`. CILogg keeps each pack's history in a small local store;
you never need Git.

**Sending your changes back.** For a pack you edited, **View Changes…** on the Installed tab lists
what differs from the installed version, item by item, and the whole patch. **Export Changes…**
writes either a **Patch…** (a `.patch` file the pack's maintainer applies with `git apply
changes.patch` in the pack's folder of the source repository) or a **Pack with a Raised
Version…** (the pack with your changes, for example 1.0.0 becomes 1.0.1, as a zip to install or
publish). From the CLI, MCP or Python: `pack_changes` and `pack_export_changes`.

**Share your changes as a pull request.** When a pack's catalog entry names the repository it is
authored in (its maintainer adds `source_repository` to the package in `sources.json`), **Propose
Changes…** on the Installed tab does the rest:
- It reads the pack in that repository, merges your changes onto it and shows what it will do:
  the repository, a new branch `cilogg/<you>/<pack>-<date>`, the changed items, and a title and
  description you can edit.
- After **Propose**, it writes one commit with the changed pack files on that branch and opens a
  pull request, then shows its link. The version is not raised; the maintainer raises it when
  publishing.
- It works for GitHub and Azure DevOps repositories. For GitHub, sign in when asked, through the
  Git Credential Manager or with a fine-grained personal access token that has Contents and Pull
  requests read and write on that repository. Azure DevOps uses the sign-in of the repository you
  installed from, or the Git Credential Manager.
- Without write access it says so and offers **Export Changes** instead.
- If the repository changed the same items you edited, the **merge window** opens, as for an
  update. **Apply** shows the proposal with your choices, and **Propose** sends that result.
  - It offers no **Keep Both**: **Take Theirs** proposes the repository's version.
  - Proposing never changes your installed pack.
- From the CLI, MCP or Python:
  - `pack_propose` with `"confirm": true`. `"preview": true` only shows the plan.
  - When it stops with `needsMerge`, run it again with `"strategy"` (`keep_mine` or
    `take_theirs`), or with `"resolutions"` and the `"revision"` from that result, as for an update.
  - `github_sign_in` signs in to GitHub.

**Export as Pack.** To share your own items, click **Export as Pack…** on the Installed tab or in
the previews dialog, the Predefined Filters dialog, the Highlighters dialog or the Actions and
Responses windows. Check the items to share: your previews, filters, highlighter sets, actions,
automatic responses and Lua files, the items of installed packs as they are now (with your edits),
and any Lua or Python file you add. A preview brings the blocks it needs and a response the actions
it runs. Give the pack an ID (such as `org.example.my-pack`), a name, a version and a description,
and choose a **Zip…** or a new or empty **Folder…**. CILogg writes `plugin.json` with
`"kind": "config-pack"` and the content files in the formats it imports; responses are written
switched off, so on another computer they send nothing until turned on. Nothing from your
preferences or session is included. Install the zip on another computer with **Install ZIP…** on
the Installed tab, or publish the folder in a repository with `build_catalog.py` (`--os any --arch any`), as
sections 2 and 3 describe. From the CLI, MCP or Python, `plugin_manage --plugin-operation
pack_export` takes the same choices (see the [plugin SDK](docs/plugin-sdk.md#configuration-packs)).

### 2. Create your own repository

**Public.** Any HTTPS static host serves `plugins.json` and the ZIPs: a GitHub repository
(the `raw.githubusercontent.com` address of `plugins.json`, the ZIPs as files or release
assets), GitHub Pages, or a company web server. Publish the ZIPs first and the catalog that
names them last, so the catalog never names a missing file. The catalog format is
`schema_version: 1` with a `plugins` list; see the [plugin SDK](docs/plugin-sdk.md#packages-and-catalog-publication).

**Private (Azure DevOps).** Keep the catalog in an Azure DevOps Git repository, usually on a
`catalog` branch that a pipeline writes. `build_catalog.py` writes the Azure DevOps addresses
of such a catalog (`--organization`, `--project`, `--repository`, `--branch` instead of
`--base-url`); [plugin repositories](docs/plugin-repositories.md) section 7 describes the
repository and pipeline layout. Users need only Read access to that repository.

- **Add** it with **Sign-in: Azure DevOps** and paste the repository address
  (`https://dev.azure.com/<organization>/<project>/_git/<repository>`) or a link to
  `plugins.json` copied from the Azure DevOps web portal. Addresses on
  `<organization>.visualstudio.com` are converted to `dev.azure.com`. Branch and path default
  to `catalog` and `/plugins.json`; a file link sets both.
- **Git Credential Manager** (the default) signs you in the way Git does: if you already
  cloned from that organization, there is no prompt; otherwise the credential manager shows its
  own sign-in window. CILogg runs Git by its full path (or the `gitExecutable` path in the
  plugin `settings.ini`) and never clones anything.
- **Personal access token**: when Git is not installed, choose it in **Edit…** or when adding,
  then **Sign In…** asks for a token with the **Code (Read)** scope. CILogg keeps it in the
  operating system credential store (Windows Credential Manager, macOS Keychain, Secret Service
  or KWallet on Linux), never in its settings. Without a usable store the token is kept until
  CILogg exits, and the window says so. **Sign Out** deletes it; removing the repository deletes
  it too (if the store refuses, CILogg tries again later). Each CILogg copy, installed or
  portable, keeps its own tokens.
- Changing the credential source in **Edit…** shows "Sign-in needed" until you sign in with
  the new one.
- The credential is sent only to addresses of the repository's organization on
  `dev.azure.com`, never to other hosts, other organizations or after a redirect leaves them.
  It never appears in logs, settings, job results or problem reports.

**Private (GitHub).** Keep the catalog in a private GitHub repository, for example
`catalog/plugins.json` with the packages in `catalog/packages/`. Build it with
`build_catalog.py --base-url https://api.github.com/repos/<owner>/<repository>/contents/catalog`,
so the package addresses are GitHub contents API addresses that CILogg reads with your sign-in.

- **Add** it with **Sign-in: GitHub (private repository)**.
  - The address is `https://github.com/<owner>/<repository>`.
  - The branch may stay empty, which means the repository's default branch.
  - The path is the catalog file in the repository, for example `catalog/plugins.json`.
- **Git Credential Manager** (the default) uses the github.com sign-in Git uses. It is the same one
  as Propose Changes.
- **Personal access token**: a fine-grained token with **Contents (Read)** on that repository.
  CILogg keeps it like an Azure DevOps token, per repository, never in its settings.
- The credential is sent only to `api.github.com`. GitHub answers "not found" when the sign-in
  has no access to the repository, so CILogg shows "Sign-in needed" with "Not found, or this
  sign-in has no access to it". Check the path and branch, or sign in with an account that can
  read the repository.
- GitHub caches the files for up to a minute, so a new catalog may take that long to show.

**Troubleshooting.** "Sign-in needed" means Azure DevOps answered 401 or a sign-in page:
use **Sign In…** on the Repositories tab. Only the CILogg window can show a sign-in window;
the CLI, native MCP, Python and scenarios check silently and report "Sign-in needed" instead.
"Not found (HTTP 404)" usually means a wrong branch or path, or no Read access.

### 3. Use it in CILogg

**Plugins → Manage Plugins…** and **Plugins → Browse Plugins…** open the **Plugins and
Packs** window at its Installed and Available tabs.

- **Repositories** tab: one row per repository, in order: position, Enabled, Name, Address,
  Sign-in, State, Last check and Auto-update. **Add…** asks for a name, the sign-in and the address (the
  HTTPS address of `plugins.json`, an Azure DevOps repository, or a private GitHub repository);
  new repositories go to the end of the list, and an Azure DevOps or GitHub repository is signed in
  at once. **Edit…** renames a
  repository or changes its credential (Git Credential Manager or personal access token); its
  address cannot change (add a new repository for another address, then remove the old one).
  **Sign In…** and **Sign Out** apply to Azure DevOps and GitHub repositories.
  **Move Up** and **Move Down** change the order. Clearing **Enabled** keeps the repository
  but stops fetching it. **Remove** deletes it; plugins installed from it stay installed.
- **The order is a priority.** The Available tab lists repositories in this order, and when
  two repositories offer the same plugin, a new install takes the higher one unless you select
  the other row. Moving a repository never changes or updates an installed plugin.
- **Available** tab: **Fetch** loads every enabled repository at once. Each repository is a
  group with its state: the number of packages, "No plugins in this repository", or the error
  ("Not found (HTTP 404).", a network error). A failing repository does not hide the others,
  and its packages from the last fetch that worked stay listed.
  The columns are Name, Kind, Version, Source, Installed and Description; the **Kind** filter
  and the search box narrow the list. **Install / Update** installs the selected row.
- **Updates come from the install source.** CILogg remembers the repository each plugin was
  installed from and updates it only from there: **Update** on the Installed tab checks that
  repository and installs its newest version. Installing the same plugin from another
  repository is a **Switch source**, which CILogg asks you to confirm and which makes that
  repository the source from then on. A plugin installed from a local folder or ZIP has no
  source and is never updated from a repository.
- **Installed** tab: Name, Kind, Version, Source ("Shipped with CILogg", "Local file", a
  repository name, or "source unavailable" when its repository was removed or disabled) and
  State ("Enabled", "Running", "Update to 1.3.0", "Also offered by …").
- **Update checks.** About a minute after CILogg starts, and then daily while it runs, CILogg
  checks every enabled repository that was not checked in the last 24 hours, silently: no
  sign-in window, no dialog when a repository cannot be reached (it is tried again the next
  day). New versions of plugins installed from that repository appear as **Plugins → Updates
  (n)…**, on the **Update (n)** button and in the State column, and each new version shows
  one notice with **Open Plugins**, **Skip This Version** and **Close**. **Skip This Version**
  (also a button on the Installed tab) hides that version until a newer one appears; you can
  still install it with **Update**. **Check for Updates** on the Installed tab checks every
  enabled repository at once. The check is off in automation and headless runs; turn it off
  with **Tools → Options → Update → Check plugin repositories for plugin updates once a day**.
  CILogg keeps the last catalog of each repository in the plugin data folder
  (`catalog-cache`), so it knows the versions of a repository it did not check today.
- **Auto-update** (a check box per repository on the Repositories tab, off by default):
  a check that finds a new version within the installed major version (1.2.0 → 1.4.1, not
  1.x → 2.0) downloads, verifies and installs it for plugins already installed from that
  repository, keeping their configuration and their Enabled state. It never installs a new
  plugin. A running plugin is replaced when it stops (Disable, Restart, closing CILogg); until
  then it keeps running the old version, and if CILogg closes first the next start installs it
  again. A new major version is announced and waits for **Update**. Each automatic update shows
  a notice and is recorded in the activity journal; a failed one is reported once and tried
  again at the next check.

The same operations work from the command line, native MCP (`cilogg_execute`) and Python
(`klogg.app.command`). Options go in a JSON file:

```text
cilogg command --action plugin_manage --plugin-operation repositories
cilogg command --action plugin_manage --plugin-operation repository_add --json-file repo.json
cilogg command --action plugin_manage --plugin-operation repository_move --json-file move.json
cilogg command --action plugin_manage --plugin-operation catalog
cilogg command --action plugin_manage --plugin-operation install --plugin-id org.example.tool
```

with, for example, `repo.json` containing
`{"name": "Team tools", "url": "https://example.com/cilogg/plugins.json"}` and `move.json`
containing `{"repository": "team-tools", "direction": "up"}` (or `"position": 1`).
`repository_update` takes `repository` and `name`, `enabled`, `auto_update` or
`credential_source`; `repository_remove` takes `repository`; `catalog` takes an optional
`repository`; `install` and `update` take an optional `catalog_entry_id` and
`switch_source: true`. `check_updates` (optional `repository`) fetches the repositories now and
returns a job whose result lists the `updates` (`id`, `installed`, `available`, `repository`,
`entry_id`, `skipped`, `majorChange`); `skip_update` with `--plugin-id` and `{"version": "1.3.0"}`
is **Skip This Version**. `get_plugins` gives each plugin an `update` (the newest version from
its source repository, or `null`). An Azure DevOps
repository is added with `"sign_in": "azure-devops"` and optional `branch`, `path` and
`credential_source` (`git-credential-manager` or `personal-access-token`).
`repository_sign_in` (`repository`, `method`) tests the sign-in and reports `signedIn`;
`repository_sign_out` deletes a stored token. A personal access token is given only from the
window or with the CLI options `--token-file <path>` or `--token-stdin`, never as an
argument, from native MCP, Python or a scenario:

```text
cilogg command --action plugin_manage --plugin-operation repository_sign_in \
    --json-file signin.json --token-file my-token.txt
```

with `signin.json` containing `{"repository": "team", "method": "personal-access-token"}`.

### 4. Share your changes

Plugins are shared by publishing a new version in your repository: raise `version`, rebuild
with `build_catalog.py` and publish the files. Users get it with **Update**.

### 5. Troubleshooting

- **"No plugins in this repository"**: the catalog loaded but has no entry for this platform.
  Check the `os` and `arch` of the entries (`windows`, `linux`, `macos`, `x86_64`, `arm64`, or
  `any`).
- **"Not found (HTTP 404)."**: the address of `plugins.json` is wrong, or the file is not
  published yet.
- **"The address answered with a web page, not plugins.json."**: the address points at a web
  page (for example a GitHub page instead of the `raw.githubusercontent.com` file, or a sign-in
  page).
- **"Plugin package SHA-256 mismatch."**: the ZIP changed after the catalog was written.
  Rebuild the catalog; never replace a published ZIP.
- **"Package identity differs from catalog."**: the `id` or `version` in the ZIP's
  `plugin.json` is not the one in the catalog entry.
- **Entries left out**: an invalid entry (for example without `sha256`, or with a version that
  is not a Semantic Version) is left out on its own and counted in the repository's state.
  Entries of a kind this CILogg version does not support, or that need a newer CILogg
  (`min_host_version`), are not offered.

## Exploring log files

Regular expressions are a powerful way to extract the information you
want from the log file. *CILogg* uses *extended regular
expressions*.

One of the most useful regexp features when exploring logs is the
*alternation* feature, using parentheses and the | operator. It searches for
several alternatives and displays several line types in the
filtered window, in the same order they appear in the log file.

For example, to verify that every connection opened is also closed, one
can use an expression similar to:

`Entering (Open|Close)Connection`

Any 'open' call without a matching 'close' will immediately stand out
in the filtered window. The alternation also works with the whole search
line. If you would like to know what kind of connection has
been opened:

`Entering (Open|Close)Connection|Created a .* connection`

`.*` will match any sequence of characters on a single line, but *CILogg*
will only display lines with a space and the word `connection` somewhere
after `Created a`

Sometimes alternation using regular expression syntax is cumbersome.
For such cases *CILogg* can do logical search pattern combinations using
`and`, `or`, and `not` operators. This mode can be enabled using button
from search input panel. In this mode all patterns must be enclosed in `"`.
Following logic operations are supported:

|Operator        |Actions                                                                   |
|----------------|--------------------------------------------------------------------------|
|`and`           |Logical AND, True only if x and y both match input line. (eg: `"x" and "y"`)|
|`or`            |Logical OR, True if either x or y match input line. (eg: `"x" or "y"`)      |
|`&`             |Similar to AND but with left to right expression short circuiting optimization  |
|`\|`             |Similar to OR but with left to right expression short circuiting optimization   |
|`not`           |Logical NOT, Negate the logical sense of the input. Input must be enclosed in `()` (eg: `not("x")`)|

*CILogg* keeps track of used search patterns and provides autocomplete
for them. This history can be edited or cleared from the search text box context menu.
Autocomplete is case-sensitive if this option is selected for matching 
regular expressions. The size of autocomplete history is configured in general options.

In addition to the filtered window, the match overview on the right-hand
side of the screen offers a view of the position of matches in the log
file. Matches are shown as small red lines.

In addition to regexp matches, *CILogg* enables its users to mark any
interesting line in the log. To do this, click on the round bullet in
the left margin in front of the line that needs to be marked. Or, select
the line and press the `'m'` hotkey.
To mark several lines at once select them and use the `'m'` hotkey or context menu.

By default, filtered view always shows all marked lines. It is possible to switch filtered
view mode to show either only the lines matching search pattern or only marked lines.

Marks also appear as blue lines in the match overview.

The filtered view has a "Matched by" column at its right edge. It shows the text that matched
on each line:

* for a search built from predefined filters, the text each filter matched, also when only one
  filter is used. For a filter made of several alternatives, such as
  `(C_PROC:)|(EHCP)|(WiFi)`, it shows the text of each alternative that matched;
* for a typed expression with alternatives, such as `WARN|ERROR`, the text of each alternative
  that matched. A leading inline option such as `(?i)` applies to the alternatives after it,
  exactly as in the search;
* anchors, lookarounds and `.*` at the ends of an alternative are not part of the shown text,
  so `^(?!.*X).*ERROR` shows `ERROR`. A match of the whole line, or of nothing, shows the
  alternative as written instead;
* several matches are separated by `, `, and a text matched twice is shown once;
* an inverse search shows nothing, and marked lines show `mark`.

Resting the mouse on a cell shows what matched the line, each with the text it matched: the
predefined filter and its alternative (for example `Modem: WiFi`), or the alternative or the
pattern of a typed search.

Labels are computed in the background, so a cell can stay blank for a moment after the line
appears. The column is shown or hidden from the filtered view context menu.

The column sizes itself to the longest text it has shown since the search started, up to the
width the search's alternatives suggest; a longer text is cut, and resting the mouse on its
cell shows it in full. Drag the column's left edge to choose its width (also wider than it
sizes itself). The chosen width is saved in the settings and applies to every filtered view of
every tab, never covering more than the view leaves for the text;
double-click the edge, or use `Fit "Matched by" column to its text` in the context menu, to let
the column size itself again.

`Clear Results` (next to the search buttons, and `Clear results` in the filtered view context
menu of any search tab) empties the filtered view but keeps the search: lines the search has
not reached yet, and lines appended to the file later, still appear when they match, and a
maximum match count starts again from zero. Marked lines stay visible, because marks are your
own lines and not search results. Running the search again restores every match.

It is possible to quickly jump to a specific line using `Ctrl+L` shortcut.

*CILogg* uses Hyperscan library to perform regular expressions search. Hyperscan is very
fast, but it doesn't support some patterns, most notably any lookahead is not supported 
(check [hyperscan documentation](https://intel.github.io/hyperscan/dev-reference/compilation.html#pattern-support) for 
supported syntax). To overcome this *CILogg* will switch to Qt regular expression engine with full PCRE syntax support
if Hyperscan can't handle the search pattern. However, in this case search will be significantly slower.

### Opening files

*CILogg* provides several options for opening files:

* using dedicated open file item in `File` menu or toolbar
* dragging files from the file manager
* downloading files from a provided url
* providing one or many files via the command line
* using recent files or favorite menu items.

On Windows and Mac OS, the *CILogg* installer configures the operating system to open `.log` files by
clicking them in the file manager.

#### Archives

*CILogg* can open archives (`zip`, `7z`, and `tar`). The archive is extracted
to a temporary directory and standard open file dialog is presented to
select files. The type of archive is determined automatically by file
content or extension.

*CILogg* can open compressed files (`gzip`, `bzip2`, `xz`, `lzma`). Such files are
decompressed to a temporary folder and then opened. The compression type is
determined automatically by file content or extension.

#### Remote URLs

*CILogg* can open files from remote URLs. In that case, *CILogg* will
download the file to a temporary directory and open it from there.

#### Recent files

*CILogg* saves a history of recent opened files. Up to 5 recent files are
available from the `File` menu.

#### Favorites

Opened files can be added to the `Favorites` menu either from
`Favorites->Add to Favorites` or from the toolbar.

This menu is used to provide fast access to files that are opened less
often and don't end up in the recent files section.

#### Clipboard

Pasting text from the clipboard to *CILogg* also works. In this case, *CILogg*
will save pasted text to a temporary file and open that file for
exploring.

#### Switching between opened files

Switching from one opened file to another can be done from the
`View->Opened files` menu or by using the `Ctrl+Shift+O` shortcut 
which displays special dialogue to choose between opened files.

#### Split panes

One window can show several logs side by side, like several *CILogg* windows running in
parallel. Each **pane** has its own row of file, COM and URL tabs, and every tab keeps its
own log view, search line and filtered view.

| To | Use |
|---|---|
| Split the active pane | `View->Split Right` (`Ctrl+Alt+Right`) or `View->Split Down` (`Ctrl+Alt+Down`), or the tab context menu |
| Move a tab to another pane | Drag the tab out of its tab row onto another pane (onto a tab to place it before or after that tab), or use the tab context menu `Move to Pane` or `View->Move Tab to Pane`; `New Pane Right` / `New Pane Down` split and move in one step |
| Open files in a pane | Drop them on that pane; elsewhere in the window they open in the active pane |
| Close a pane | `View->Close Pane` or the tab context menu. A pane with tabs asks whether to **close all its tabs** or **move them to the neighbouring pane** |
| Resize | Drag the splitter between panes; `View->Equalize Panes` gives all panes the same size |
| Go back to one pane | `View->Merge All Panes` moves every tab into one pane, in the same order |

- The **active pane** has a thin accent frame; click its tab row or into one of its views to
  activate a pane. Files you open go into the active pane, and the menus, the toolbar, Quick
  Find and Commander requests without a tab selector act on the current tab of the active
  pane. `Ctrl+Tab` switches tabs within the active pane.
- Moving a tab keeps everything it owns: its tab id, log, search and filtered view, follow
  mode, COM capture, Actions and running script. Nothing restarts.
- A window holds up to 8 panes; each pane holds any number of tabs.
- The layout is saved with the session and with projects. Sessions and projects saved
  before split panes open in one pane, and older *CILogg* versions open a split session's
  tabs in one pane.
- Commander keeps its tab selectors: `--tab-id` is unchanged, and `--tab-index` counts tabs
  pane by pane in layout order, so the indices of a window with one pane are as before.

Panes can also be driven from the command line, the built-in MCP server and Python scripts,
with the same command names everywhere:

| Command | What it does |
|---|---|
| `split_pane` | Opens a new pane right of (`--direction right`, the default) or below (`--direction down`) the active pane, or the pane named by `--pane-id`, `--pane-index` or a tab selector |
| `focus_pane` | Makes a pane active (`--pane-id` or `--pane-index`); its current tab becomes the focused tab |
| `move_tab` | Moves `--tab-id` to another pane (`--pane-id` / `--pane-index`) or to a new pane (`--direction right` / `down`); the tab keeps its id and everything it owns |
| `close_pane` | Closes a pane. A pane with tabs closes only with `--tabs close` or `--tabs move` (to the neighbouring pane), so automation never sees the confirmation |
| `merge_panes` | Moves every tab of a window back into one pane |

`get_info` lists each window's `panes` (id, index, tab ids, current tab, and an
`orientationPath`: the orientation and position of every split from the outermost one down to
the pane, empty for a single pane) and its `activePaneId`, and every tab names its pane
(`paneId`, `paneIndex`, `paneTabIndex`); `dump_state` adds `activePaneId`, `activePaneIndex`
and `paneCount`. Pane indices count panes in layout order; without `--window-index` the
active window is used. To open a file in a particular pane, focus the pane first: files open
in the active pane. For example:

```powershell
$pane = (cilogg command --action split_pane --direction down | ConvertFrom-Json).paneId
cilogg command --action open_file --file D:\logs\device.log   # opens in the new, active pane
cilogg command --action move_tab --tab-id $tabId --pane-id $pane
cilogg command --action close_pane --pane-id $pane --tabs move
```

```python
from klogg import app

pane = app.split_pane("down")["paneId"]
app.move_tab(tab_id, pane_id=pane)
app.focus_pane(pane_index=0)
app.close_pane(pane_id=pane, tabs="move")
```

### Encodings

*CILogg* tries to guess the encoding of an opened file. If that guess happens to
be wrong, then the desired encoding can be selected from the `Encoding` menu.

### Predefined filters

If some search patterns are used very often they can be saved as predefined filters.
Predefined filters are configured from the `Tools` menu.

Predefined filters are added to a dropdown near the search input and allow to 
add several patterns to regular expression. Predefined filter has a name
which is displayed in the dropdown, a pattern to add to search regular expression
and a setting to treat pattern as a regular expression
or simple text search.

It is possible to save the current search pattern as a predefined filter from
search input context menu.

### Using highlighters

![Highlighter editor with reusable sets, match patterns, and foreground/background colors](docs/images/highlighters-showcase.jpg)

*Highlighters* can colorize some lines of the log being displayed
to draw attention to lines indicating an error, or to associate
a color with a certain type of event. 

Highlighters are grouped into sets. One set of highlighters can be active
at any given time. The current active set can be selected using either the
context menu or the `Tools->Highlighters` menu.

Any number of highlighters can be defined in a single set.
Highlighter configuration includes a regular expression to match
as well as color options. Another option is to use plain text patterns
in cases when complex regular expression are unnecessary.
Highlighters don't have support for logical search pattern combinations.

Each highlighter can be configured to apply foreground and 
background colors either to the whole line that matched its regular
expression or only to matching parts of the line. In the latter case,
if the regular expression contains capture groups then only the captured
parts of the matching line are highlighted.

It is possible to set a color variance. In that case different strings
that match the same regular expression will have slightly different color.

Any number of highlighters set can be applied to opened file using either 
the context menu or the main menu.

The order of highlighters in the set and the order of sets in configuration is important.
For each line all highlighters are tried from bottom to top. Each new matching 
highlighter overrides colors for the current line. 

Highlighter configuration can be exported to a file and 
imported on another machine. Each set is identified
by unique id. Only new sets are imported from the file. Please export the file
with a `.conf` extension to ensure *CILogg* will be able to import it.

Enabled [configuration packs](#plugins-packing-repositories-and-updates) can bring highlighter sets too. They follow your own sets in
the menus and in the dialog, with the pack's name, and apply after yours. A set of yours with the
same id replaces the pack's (that is what **Copy to My Highlighters** makes); **Edit…** changes the
pack's set in place, and your edits survive its updates. Export and project snapshots contain your
own sets only; a project snapshot also keeps which sets were on, pack sets included.

### Color labels

In addition to predefined highlighters sets it is possible to create quick highlight rules
from selected text. These are called color labels. By default, *CILogg* has 9
color labels enabled. Adding color label to selected text is done either
via context menu or with shortcuts `Ctrl+Shift+1-9`. Any number of 
strings can be marked with a single color label. Also the is `Ctrl+D` shortcut
that applies the next color label to selected text.

To remove color label from selected text either select the text and use 
context menu to set color label to `None` or use `Ctrl+Shift+0` shortcut that
will remove all color labels.

The colors that are used for text highlight can be configured from the color labels
tab of highlighters configuration dialog.

### Browsing changing log files

*CILogg* can display and search through logs while they are written to
a disk. This might be the case when debugging a running program or
server. The log is automatically updated when it grows, but the
'Auto-refresh' option must be enabled if you want the search results to
be automatically refreshed.

The `'f'` key may be used to follow the end of the file as it grows (a
la `tail -f`).

*CILogg* detects if new lines have been appended to the file or if the file has
been overwritten. In the former case, search results will be updated as new
matching lines appear in the file. If the file is overwritten, then
search results will be cleared. 

*CILogg* has two options to distinguish appends from overwrites.
The general and more stable option is to recalculate the hash of the 
indexed part of the file and check if it matches current file on disk. 
This is reliable but can be slow for large files and for slow file systems
(e.g. network shares). The other option is to check hashes for only the 
first and last parts of the file. This usually works quickly 
but can skip over changes in the middle of the file. You can choose your 
preferred option in `Settings->File` tab.

The following file mode requires monitoring of the file system for any changes.
If native monitoring or polling are both disabled in settings, then the 
following file mode is also disabled.

### Scratchpad

Sometimes in log files there are text in base64 encoding, unformatted
xml/json, etc. For such cases *CILogg* provides Scratchpad tool. Text can
be copied to this window and transformed to human-readable form.
Use context menu to either add data to the current scratchpad tab or 
replace its content with selected text. There are shortcuts `Ctrl+Z` and `Ctrl+Shit+Z` for these actions.

New tabs can be opened in Scratchpad using the `Ctrl+N` hotkey.

## Settings

### General

#### Search options

Determines which type of regular expression *CILogg* will use when
filtering lines for the bottom window, and when using QuickFind.

*   Extended Regexp. The default, uses regular expressions similar to
    those used by Perl
*   Fixed Strings. Searches for the text exactly as it is written, no
    character is special

If incremental quickfind is selected, *CILogg* will automatically restart
quickfind search when the search pattern changes.

Turning on highlight of matched text will cause the text that matched the
search pattern to be highlighted in both main view and filtered view.
Enabling color variation will cause the highlight color of different strings
that match the same pattern be slightly different.

Search size history controls the number of patterns that are saved for autocompletion
in the search input box.

Turning on option to run search on add or replace pattern will cause *CILogg* to
immediately perform search when pattern is update from context menu.

#### Session options

*   Load last session -- if enabled, *CILogg* will reopen files that were
    opened when *CILogg* was closed. View configuration, marked lines and
    `follow` mode settings are restored for each file.
*   Follow file on load -- if enabled, *CILogg* will enter `follow` mode
    for for all new opened files.
*   Minimize to tray -- if enabled, *CILogg* will minimize to tray instead
    of closing main window. Use tray icon context menu of `File->Exit`
    to exit application. This option is not available on Mac OS.
*   Enable multiple windows -- if enabled *CILogg* will allow opening
    more than one main window using `File->New window`. In this mode last
    closed windows will be saved to open session on next *CILogg* start.
    When exiting *CILogg* using `File->Exit` all windows are saved and
    will be reopened.

#### Version checking options

If version checking is enabled then *CILogg* will try to grab a version
information file from the GitHub repository and see if a new version has been released
once per week.

Stable builds will check if a new stable version is available and pop a dialogue about it.
Testing builds will check for new testing versions.

### View

#### Font

The font used to display the log file. A clear, monospace font (like the
free, open source, [DejaVu Mono](http://www.dejavu-fonts.org) for
example, is recommended.

Font antialiasing can be forced if auto-detected options result in low-quality
text rendering.

Font size can be changed from either main or filtered view using `Ctrl+Mouse wheel`
to zoom in/out.

#### Style

Qt usually comes with several options for drawing application widgets.
By default, *CILogg* uses a style that matches current operating systems.
Other styles can be chosen from the dropdown menu.

*CILogg* will try to respect current display manager theme and to
use white icons for dark themes. 

Another option is to select Dark or Windows Dark style. In this case *CILogg*
will use a custom dark mode stylesheet. 

#### High DPI

Options in this group can be used in case *CILogg* window looks 
bad on High DPI monitors. Usually, Qt detects the correct settings.
However, these options may be useful, especially for non-integer
scale factors manual overrides.

#### Miscellaneous

Some log files contain ANSI color codes to be displayed by terminals with
color support. These color codes create visual noise, so *CILogg* provides
an option to hide them from both main and filtered view. However, enabling
this option will cause regular expression search to be slower.

### File

#### File change monitoring

If file change monitoring is enabled, *CILogg* will use facilities
provided by the operating system to reload the file when data is changed on the
disk.

Sometimes this kind of monitoring is unreliable on
network shares or directories mounted via sftp. In that case, polling can
be enabled to make *CILogg* check for changes.

*CILogg* tries to detect if the file was changed in the already indexed
area. This mechanism involves hash recalculation and can be slow for
large files and network filesystems. If fast modification detection
is enabled *CILogg* will check hash for the first and last parts of
changed files. This is faster but can skip over changes in the middle of
the file. This feature should be used with caution.

It is possible to enable follow file mode by scrolling past the end of file.
This behavior can be disabled.

#### Encoding

*CILogg* tries to detect file encoding automatically. If encoding detection
is not required then it is possible to specify the encoding that will be
used for all new opened files.

#### Archives

If extract archives is selected then *CILogg* will detect if opened file
is of one of supported archives type or a single compressed file and
will ask user permission to extract archives content to a temporary folder.

If you do not want *CILogg* to ask for permission, check 
"extract archives without confirmation" option.

#### File download

By default, *CILogg* will not download files using HTTPS if certificates
can't be checked. In some development environments self-signed 
certificates are used. In this case, *CILogg* can be instructed to ignore
SSL errors.

### Advanced options

These options refer to the customization of performance related settings.

If parallel search is enabled, *CILogg* will try to use several CPU cores
for regular expression matching. This does not work with quickfind.

*CILogg* has several strategies for regular expression search based on file 
encoding. By default, it is optimized for files with UTF8 or single-byte
encodings. If most of the files are in multi-byte encodings then enabling
search optimization for non-latin encodings could improve performance.

If search results cache is enabled, *CILogg* will store numbers of lines
that matched the search pattern in its memory. Repeating searches for the same
pattern will not go through all files but will use cached line numbers
instead.

In case there is an issue with *CILogg*, logging can be enabled with
a desired level of verbosity. Log files are saved to a temporary directory.
A log level of 4 or 5 is usually enough. Enabling logging can slow down 
regular expressions search.

### AI

AI assistance is optional and **off by default**. With the provider set to
*Off*, *CILogg* never contacts a model and behaves exactly as without the
feature. Features that use a provider show what they will send and how much,
and send nothing until you press Send.

Providers, local first: *CILogg* is meant to analyse logs with a model running
on your own PC, so the logs never leave it.

*   **Local endpoint.** Any engine on your PC that speaks the OpenAI
    (`/v1/chat/completions`) or Anthropic (`/v1/messages`) protocol, for example
    colibri (`coli serve`, default `http://127.0.0.1:8000`), llama.cpp
    `llama-server` (`http://127.0.0.1:8080`), Ollama (`http://127.0.0.1:11434`)
    or LM Studio (`http://127.0.0.1:1234`). Enter the base URL (with or without
    `/v1`), the protocol, the model id and, only if the server needs one, a key.
    Tick *tool calling* if the engine supports it and *typed decisions* if it
    serves colibri's `/v1/systemone`; without it, decisions are asked through a
    normal prompt.
*   **Cloud: Anthropic API**, an option when no local model is available. Enter
    the model id (default `claude-opus-5-5`) and your own API key.

**Private mode** (on by default) refuses every address that is not this PC
(`localhost`, `127.0.0.1`, `::1`), the cloud provider included, so nothing can
leave the machine. Turn it off to use the cloud provider or a model server on
another computer. The page shows *Local only* or the host that will receive
data.

Keys are kept in the operating system credential store (Windows Credential
Manager, macOS Keychain, Secret Service or KWallet), never in the settings
file. A key belongs to the address it was entered for: after you change the
address, enter the key again (the old key is never sent to the new address).
If no credential store is available, a key is kept only until *CILogg*
exits. The credential store is opened only for an address you stored a key
for, so a local endpoint without a key never asks for a keychain or wallet. *Forget stored key* removes it. *Test connection* asks the model
to count from 1 to 20 and shows how long the answer took (and, when the
server reports token usage, about how many tokens per second), the answer, or
the error.

The timeout and the longest answer (in tokens) apply to every request.

**Similar lines (embeddings).** Enter an embedding model (e.g. `nomic-embed-text`) to enable
[similar-lines search](#ask-ai); leave it empty to keep it off. The address defaults to the local
endpoint's (an OpenAI-compatible `/v1/embeddings`); set another one only if embeddings are served
elsewhere, and with private mode on it must be on this PC. Another server than the local
endpoint's takes its own optional key, kept in the credential store; on the same server the local
endpoint's key is used. The page says whether the lines stay on this PC. *Delete all vector
indexes* stops any index build and removes every stored index.

**Local setup help.** With the provider *Off* or *Local endpoint*, press *Find
local servers*. *CILogg* looks for colibri, llama.cpp `llama-server`, Ollama and
LM Studio on this PC: their default ports and the local endpoint address (as
typed, before you press *OK*), on this PC only, without a proxy, and only when
you press the button. An address where something answers without a model list
(another kind of server, or no answer in time) is named with the reason. Each
server found is listed with the models it serves (embedding models are not
offered for chat); choose a model and press *Use this server* to fill in the
local endpoint, then *Test connection* and *OK*. The engine is identified by
what it answers (Ollama's version, LM Studio's model list, llama-server's
properties, colibri's decision endpoint); a server known only by its port is
marked *(by its port)*. Detection only reads model lists and, for a server
none of the others claims, sends colibri's decision endpoint an empty
question set; it never sends log text.

The page also shows the RAM and GPU memory of this PC and recommends models
for it: the best chat model that fits wholly in GPU memory, up to two larger
ones that run partly on the CPU, and an embedding model, each with the command
that downloads it and a link to set up an engine. The recommendations come
from a small model catalog. To change them without a new *CILogg*, put
`ai_model_catalog.json` next to the settings file (`cilogg.conf`):

```json
{
  "version": 1,
  "models": [
    {
      "id": "qwen3-4b", "name": "Qwen3 4B (Q4_K_M)", "kind": "chat",
      "sizeGiB": 2.4, "gpuGiB": 3.5, "ramGiB": 8,
      "get": { "ollama": "ollama pull qwen3:4b" },
      "url": "https://huggingface.co/Qwen/Qwen3-4B-GGUF"
    }
  ]
}
```

List the models best first; `kind` is `chat` or `embedding`; `gpuGiB` is the
GPU memory to run the model wholly on the GPU (0: not meant for that) and
`ramGiB` the RAM to run it partly or wholly on the CPU. All three sizes are
required numbers, and `get` needs at least one command. A file that is not a
valid catalog is ignored with a note on the page, and the built-in catalog
applies.

`cilogg command --action ai_detect_local` does the same for scripts and MCP
clients: the first call starts a detection and returns `state` `running`;
repeat it until `state` is `done`, then read `servers` (engine, base URL,
models, suggested model, version), `unanswered` (addresses that answered
without a model list, with the reason), `machine` and `recommendations`. Pass
`--analysis-json '{"refresh":true}'` to search again.

## Crash reporting

*CILogg* uses Crashpad crash handler to collect minidump files in case of 
unexpected crashes. At startup, *CILogg* checks for new minidumps and asks  the user
if these files should be sent to developers.

Crash report provides information about:

* operating system: name, version, architecture, cpu features, system memory
* Qt version
* modules that were loaded into *CILogg* process: filename, size and hashes for symbols
* stacktraces for all running threads in *CILogg* process

These minidumps do not include the full content of *CILogg* process memory during the crash.

## Keyboard commands

*CILogg* keyboard commands try to approximately emulate the default
bindings used by the classic Unix utilities *vi* and *less*.

The main commands are:

|Keys            |Actions                                                           |
|----------------|------------------------------------------------------------------|
|arrows          |scroll one line up/down or one column left/right                  |
|\[number\] j/k  |move the selection 'number' (or one) line down/up                 |
|h/l             |scroll left/right                                                 |
|\^ or \$        |scroll to beginning or end of selected line                       |
|\[number\] g    |jump to the line number given or the first one if no number is    |
|                |entered                                                           |
|G               |jump to the first line of the file (selecting it)                 |
|Shift+G         |jump to the last line of the file (selecting it)                  |
|Alt+G           |show jump to line dialog                                          |
|' or "          |start a quickfind search in the current screen                    |
|                |(forward and backward)                                            |
|n or N          |repeat the previous quickfind search forward/backward             |
|\* or .         |search for the next occurrence of the currently selected text      |
|/ or ,          |search for the previous occurrence of the currently selected text  |
|f               |activate 'follow' mode, which keep the display as the tail of the |
|                |file (like "tail -f")                                             |
|m               |put a mark on current selected line                               |
|\[ or \]        |jump to previous or next marked line                              |
|+ or -          |decrease/increase filtered view size                              |
|v               |switch filtered view visibility mode                               |
|                |(Marks and Matches -&gt; Marks -&gt; Matches)                     |
|F5              |reload current file                                               |
|Ctrl+S          |Set focus to search string edit box                               |
|Ctrl+Shift+O    |Open dialog to switch to another file                             |

All shortucts can be configured from the shortcuts tab in options dialog.

## Mouse navigation

Holding `Alt` while scrolling will scroll horizontally.
Holding `Shift` while scrolling will scroll faster.

## Command line options

|Switch             |Actions                                                   |
|-------------------|----------------------------------------------------------|
|-h, --help         |print help message and exit                               |
|-v, --version      |print version information                                 |
|-m,--multi         |allow multiple instances of cilogg to run simultaneously (use together with -s)|                                    |
|-s,--load-session  |load the previous session (default when no file is passed)|
|-n,--new-session   |do not load the previous session (default when a file is passed) |
|-l,--log           |save the log to a file                                    |
|-f,--follow        |follow initial opened files                               |
|-d,--debug         |output more debug (include multiple times for more verbosity e.g. -dddd) |


