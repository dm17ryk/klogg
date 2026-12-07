# TShark/Lua message previews

Open **Tools > Preview Decoder Settings** or use its toolbar button. The decoder
is disabled by default. Select your own `tshark` and `text2pcap` executables and
Lua scripts, then explicitly enable external Lua and the decoder. Apply validates
the complete configuration atomically; a rejected change leaves the previous
settings active. Lua is executable code: select only scripts you trust. Neither
Wireshark tools nor private protocol packs are shipped with CILogg, and this
feature does not claim an OS sandbox. CILogg resolves its bundled Python runtime
when available, otherwise a suitable system Python; a trusted
`CILOGG_SCRIPT_PYTHON` can select an interpreter for controlled deployments.

**Configuration packs** (plugins with `"kind": "config-pack"`, see
[plugin repositories and configuration packs](../plugin-repositories.md) section 4.3) can add
Lua and routes. While a pack is enabled, its Lua files load before your own scripts, without the
external Lua approval (installing and enabling the pack is that decision), each pack in a Lua
environment of its own. A session holds at most 32 Lua files, your 8 included. Pack routes sit
below yours: a route of yours with the same key wins. Pack Lua and routes are added when a
session starts and are never written into these settings, their exports or projects. Enabling,
disabling or updating a pack starts new TShark sessions. Without TShark, pack previews use
their JSON definitions.

**Python decoders** of enabled packs (MD03b, [section 4.4](../plugin-repositories.md)) use the
same routes: a route whose decoder column reads `python:<pack-id>/<decoder-id>` sends its preview
or assembled protocol to that decoder's `decode(payload, context)` in a supervised Python worker
(backend `python_decoder`). A Python route applies while its pack is enabled, also when TShark is
disabled or not configured, and has a TShark route's place in Automatic mode. Automatic falls back
to JSON only when the decoder returns `None` (`decoder_not_dispatched`); explicit TShark ignores
Python routes. **Add Python decoder**, on both route tabs, lists the enabled packs' decoders as
"<pack name>: <decoder id>" (with the pack's ID when two packs share a name) and adds a route to
the one you pick; name its preview or protocol in the first column. Python's own parser decides
what it lists: the modules where `decode` may be a function after the top level. It reads each
module with `ast` and runs nothing. Helper modules a pack also lists are left out, and so are
modules Python cannot compile; the button's tooltip lists the latter with their line. The check
runs with the preview's Python interpreter when the packs change; without an interpreter the menu
stays empty and says why. A route's decoder cell says which pack the decoder belongs to, why its
module is not offered, or that its pack is not enabled (the route then does not apply). A preview's
tooltip and status show the decoder with its pack's name (E16b).

Configure preview routes by existing preview definition name, and protocol
routes by assembled protocol name. Each selects a named dissector and may
specify its expected protocol; protocol routes also select input encoding.
`defaultDissector` starts empty. Set it deliberately, including `data` if a
catchall is wanted; otherwise configure selective routes. Existing JSON
definitions can extract carrier text for Lua, and can also provide a fallback.
TShark and the selected Lua own protocol semantics.

**Route fields** are drop-downs of the values CILogg knows. You can still type
any value; typing filters the list by any part of a name.

| Field | Offers |
|---|---|
| **Preview definition** (Preview routes) | Your previews, then the previews of enabled configuration packs. |
| **Assembly protocol** (Assembly protocol routes) | The protocols message assembly gives messages (`EHCI`). |
| **Named dissector or `python:<pack>/<decoder>`** | The dissectors the selected Lua files and the enabled packs' Lua files register, then the enabled packs' Python decoders (the ones **Add Python decoder** lists), then TShark's protocols. |
| **PDML protocol (optional)** | The row's dissector first, then the other dissectors. Empty shows every decoded protocol. |
| **Encoding** | `utf8`, `hex` or `base64`. |
| **Timeout (ms)** | A number, 100 to 10000, or empty. See [Route budgets](#route-budgets). |
| **Max size (KiB)** | A number, 128 to 4096, or empty. See [Route budgets](#route-budgets). |
| **Default named dissector** | The Lua dissectors and TShark's protocols. A Python decoder can't be the default. |

### Route budgets

Some dissectors need more time per message than others, so one global timeout
doesn't fit them all (#291). Each preview route and assembly protocol route
can set its own **Timeout (ms)** (`timeoutMs`, 100 to 10000) and **Max size
(KiB)** (`resultLimitKiB`, 128 to 4096). Leave a cell empty to use the
request's value: 3000 ms and 1024 KiB, unless the request sets its own.

A preview through the route uses the route's values, whether it comes from the
previewer, the hover, the command line, MCP or Python. The budget is decided
in this order, first match wins:

1. A value the request sets. On the command line, MCP and Python, that is the
   `timeoutMs` or `resultLimitKiB` option of `preview_message`. In the
   previewer (**View > Previewer**), it is a value you change in its spin box.
2. The value the previewer remembers for the route. When you change the
   previewer's timeout or result limit and run, the previewer remembers the
   value for the route that preview resolved to. It uses that value the next
   time a preview resolves to the same route, also after a restart. It
   remembers up to 256 routes.
3. The route's own **Timeout (ms)** or **Max size (KiB)**.
4. The request's value.

After a run, the previewer's spin boxes show the budget that applied. The
timeout's tooltip says where it came from. A result's `budget` gives the same:

| Key | Meaning |
|---|---|
| `timeoutMs` | The timeout that applied. |
| `resultLimitKiB` | The result limit that applied. |
| `source`, `resultLimitSource` | Where each came from: `request`, `remembered`, `route` or `default`. |
| `route` | The route's key: `protocol:<assembly protocol>`, or `preview:<preview name>` (also when only the default dissector decoded it). Empty when no route was chosen: a JSON preview, a failure before the route, or a named dissector on the input itself. |

Before the route is known, the selector runs with the largest timeout that a
route or a remembered value applying to the request could give: its assembled
protocol's, and the named preview's or, with none named, any preview's. That
way a slow route's previews aren't cut off before the route is found. The
route's timeout then becomes the request's deadline. A request that resolves no
route (a JSON preview) goes back to its own, and an explicit JSON request keeps
its own from the start.

In the configuration (`set_preview_decoder`), a route's budget is a number:

```json
{"previewRoutes": {"Probe frame": {"dissector": "probe", "timeoutMs": 5000}},
 "protocolRoutes": {"EHCI": {"dissector": "ehci", "timeoutMs": 8000, "resultLimitKiB": 2048}}}
```

A value outside its range, or one with a fraction, is refused with
`invalid_route_budget`. Routes saved without these fields keep the request's
values. Configuration packs' `decoder_routes` don't take a budget.

The **named dissector** is the name the Lua file registers, not the file's
name. CILogg reads it from each `Proto("<name>", ...)` or
`Proto.new("<name>", ...)` declaration and lowercases it, as Wireshark does.
Declarations in comments and strings don't count. A name built at run time
(`Proto(NAME, ...)`) can't be read; type it. TShark's protocols come from
`tshark -G protocols`. It runs in the background, at most 5 seconds per step,
and only for the saved TShark executable while TShark is enabled: like a
preview, only applied settings run anything. Like a preview session, it first
runs `tshark -G folders` and lists nothing unless TShark takes its
configuration and its personal and global plugins (Lua ones included) only from
a temporary folder. It lists each executable once (a replaced executable has new
file times and is listed again), and again when the dialog is opened after a
failure. The line under the routes counts what each source offers, or says why
there is no TShark list.

When you choose a dissector that a selected Lua file declares, an empty PDML
protocol takes its name, because that is also the protocol the Lua dissector
adds to the tree. It keeps following the dissector until you choose another PDML
protocol. **Use the declared names** (below) does the same. Any other dissector,
TShark's own included, leaves it empty, which shows every decoded protocol. A
Python decoder takes no PDML protocol, so choosing one clears the field.

**The dialog checks the saved routes** when it opens and on Apply. Apply saves
the settings first, then CILogg warns about:

- a dissector that no selected Lua file declares and TShark doesn't list, and
- a `python:` route to a decoder that no enabled pack has.

TShark lists protocols, not every dissector name, so a valid dissector-only name
can also be warned about. The warning doesn't block it. While TShark is still
listing its protocols, any name except a Lua file name waits for that list and
is checked when it arrives. While TShark is disabled, no TShark route runs, so
only names that don't need its list are reported.

When the value looks like a Lua file name (`my_proto.lua`), or differs from a
known name only in case, the warning names the dissector to use. **Use the
declared names** puts those names into the routes and applies again. When OK
shows new warnings, the dialog stays open; press OK again to close it. When OK
is pressed while TShark is still listing its protocols, the dialog waits for
the list, then closes, or stays open if the list brings new warnings. When the
list stops coming (TShark is disabled meanwhile, or replaced by one already
listed), it decides at once.

Example: a synthetic Lua file `C:\lua\my_proto.lua` declares one dissector.

```lua
local my_proto = Proto("my_proto", "My protocol")
function my_proto.dissector(buffer, pinfo, tree)
    tree:add(my_proto, buffer(), "My protocol message")
end
```

Add the file under **Add Lua…**, approve external Lua and apply. The routes then
offer `my_proto`:

| Route | Named dissector | PDML protocol | Encoding |
|---|---|---|---|
| Preview route `My carrier` | `my_proto` | `my_proto` | |
| Assembly protocol route `EHCI` | `my_proto` | `my_proto` | `utf8` |

Had the dissector been typed as `my_proto.lua`, Apply would save it and warn:
``Preview route "My carrier": `my_proto.lua` looks like a file name; the Lua
file registers `my_proto`.`` Such a route sends the message to a dissector that
does not exist, so Automatic previews fall back to JSON with
`fallback: dissector_not_dispatched`.

**Assembly HTTP hosts** (`assemblyHttpHosts`) lists the `Host` header values
that mark an HTTP request as a message carrier for
[reassembly](../preview-message-tooltips.md). It holds up to 16 names of
printable ASCII without spaces or commas (a port may follow a colon), and the
comparison ignores case. The empty default accepts any host. Message assembly
uses the list even while the decoder is disabled.

**Assembly carriers** (`assemblyCarriers`) describe *stream carriers*: HTTP
requests logged as a stream of writes, each started by a writer marker. One log
row may hold several writes, a write may continue on the next row (text before
a row's first marker continues the previous write), and rows of other writers
are interleaved. The list has no editor in the dialog; set it with
`set_preview_decoder` or through a configuration pack (its
`decoder_routes.assemblyCarriers`). Apply in the dialog keeps the saved list.
It holds up to 8 objects; every value is a string, and other keys are refused:

| Key | Required | Meaning |
|---|---|---|
| `name` | yes | 1-64 printable characters, unique in the list. The message flow is `<name>:<writer>`. |
| `start` | yes | A regular expression (at most 512 characters) matched against a whole row payload (the text after the timestamp/direction envelope; a row without it is used as is). Its named group `writer` is the stream's writer and `request` the HTTP request line, such as `PUT file.dat HTTP/1.1`. |
| `writeMarker` | yes | A regular expression (at most 512 characters) for a write marker inside a row, with a named group `writer`. It must not match the empty string. |
| `protocol` | yes | The assembled protocol name protocol routes use (`[A-Za-z][A-Za-z0-9_.-]{0,127}`). |
| `bodyPrefix` | no | Text (at most 64 characters) the assembled body must start with. |
| `trailer` | no | A regular expression (at most 512 characters) that must match at the end of the assembled body. |

Only the writes of the stream's writer count, markers removed. Each row with
its text adds one header line until an empty one; the header then needs exactly
one well-formed `Content-Length` (every field of that name counts, in any case)
and passes the Host rule above. The body is the writer's text joined without
separators. The message is complete when its length equals `Content-Length`
and the prefix and trailer match. A stream continues only in its own direction
(RX or TX), and a new start of the same carrier in the same direction ends the
previous stream (`new_message`); a start in the other direction is a stream of
its own. The request line may use any HTTP method token. A request whose
header is refused is no carrier message: its rows (and the writer's rows after
them, until the next start) stay `unavailable` and decode as they are, with
the reason `missing_content_length`, `invalid_content_length` or
`host_not_accepted`. A message that does not fit says why: `message_overrun`,
`invalid_message_prefix`, `invalid_message_trailer`, `message_incomplete` (the
snapshot ends first), `header_incomplete` (the snapshot ends before the
header's empty line; the start and header rows carry it), `new_message`,
`zero_width_write_marker`, `row_limit` and
`pattern_limit` (a row the patterns could not read, see below) or
`message_limit` (a body
larger than 64 KiB: its rows are still found, its text is not kept). Invalid
settings are refused with `invalid_assembly_carrier` or
`assembly_carrier_limit`. The user's carriers come first; a pack's carrier
whose name the user does not use follows, up to 8 in all, and a pack carrier
that is not valid is left out with a warning in the log (it does not take its
name from another pack's valid carrier).

Carriers are trusted configuration: their regular expressions run on every
row of the assembly context (up to 1,024 rows) when a preview is prepared,
also for a hover. To keep a badly written pattern from freezing the window:

- The settings refuse patterns that backtrack without bound: a repeated group
  that repeats something unbounded inside (such as `(a+)+`, `(\w*)*` or
  `(?:x+)*`) and alternatives under a repeat without an upper bound (such as
  `(?:a|ab)*` or `(\w|\d)*`). Possessive and atomic forms, bounded repeats and
  alternatives that are not repeated are accepted. A write marker must take at
  least one character. Carrier patterns may not use extended mode (an inline
  `x` option in any form, such as `(?x)`, `(?xx)`, `(?ix)`, `(?x:...)` or
  `(?^x)`), where blanks and `#` comments are not text, nor PCRE2's `(*...)`
  verbs and groups (such as `(*UCP)`, `(*ACCEPT)` or `(*pla:...)`): the check
  could not tell what such a pattern matches. Other inline options (`i`, `m`,
  `s`, `n`, `J`, `U`, ...) are accepted.
- The scan of all carriers stops after 250 ms (`assembly_time_limit`, with a
  warning in the log). The time is checked before every row and between the
  write-marker matches of a row.
- One match is bounded by the regular expression engine (PCRE2 through Qt):
  CILogg cannot stop a match that is running, and Qt offers no setting for
  its limits. Backtracking ends at PCRE2's match limit or at Qt's JIT stack;
  Qt then reports the match as invalid, and CILogg counts the row as unread:
  the stream of its direction ends with `pattern_limit`. Measured on one
  machine, a match that runs into the limit took 20-90 ms, whatever the row
  length (256 bytes to 64 KiB), so the scan may pass its 250 ms by about one
  such match. This part is bounded by the engine, not by CILogg.
- Rows longer than 64 KiB are never matched against carrier patterns. Such a
  row ends the stream of its direction (`row_limit`), since its writer and
  text are unknown.
- Each carrier keeps up to 64 messages of the context, apart from the built-in
  fragment framing's own 64, so one framing's many messages never hide
  another's. A row of a message past its framing's limit reports
  `message_count_limit`.

Without a line, a text preview starts where it did before (a body row of the
built-in fragment framing), else at the first body row of an assembled carrier
message.

Example: writer `@3` sends a request while writer `@9` interleaves.

```json
{ "assemblyCarriers": [ {
    "name": "stream", "protocol": "SAMPLE",
    "start": "@(?<writer>[0-9]+) (?<request>.*)",
    "writeMarker": "@(?<writer>[0-9]+) ?",
    "bodyPrefix": "MSG", "trailer": "END[0-9]{4}" } ] }
```

```
@3 PUT file.dat HTTP/1.1
Host: example.host
Content-Length: 34

MSG001 first part
@9 unrelated diagnostic
@3 second@3 part@3 END1234@5
```

The assembled body is `MSG001 first partsecondpartEND1234`; the trailing `@5`
is an empty write of another writer. A protocol route for `SAMPLE` then
decodes it.

The preview pane offers **Automatic (TShark first)**, **TShark/Lua**, and
**JSON**. Auto first tries an assembly protocol route, then mapped matching
carriers even when an earlier JSON-only definition matches. It next tries the
configured default on a carrier or directly on input. Disabled Auto retains the
legacy JSON behavior. Explicit TShark with **Dissector from route / settings**
finds the dissector the same way, among TShark routes only: the assembly
protocol's route, then the route of a matching preview, then the default
dissector on the input. Unlike Automatic, a matching preview without a TShark
route does not lend its carrier: the default dissector then decodes the whole
input. When a TShark-mapped preview's carrier cannot be taken from the line,
that failure is the result; explicit mode no longer decodes the whole input
instead. When nothing names a dissector (the line was not assembled into a
message with a TShark protocol route, no TShark preview route matches it, and no
default dissector is set), explicit TShark fails with `no_dissector` (#228).
Python routes do not count: explicit TShark never uses them. Its `detail`,
which the pane's status and the hover show, says the same: "No dissector
applies: the line was not assembled into a message with a TShark protocol
route, no TShark preview route matches it (Python routes do not apply to
TShark), and no default dissector is set." `invalid_dissector` remains the
reason for a dissector name that is malformed or empty where a request or a
route names one. A named dissector decodes the input directly, as UTF-8, hex
or base64. JSON explicitly selects the legacy renderer. The request budget
is available in every mode, defaults to 3000 ms and is bounded to 100-10000 ms.
Its displayed value covers selection, startup and delivery, including Automatic
routes; a JSON fallback after a TShark/Lua failure may add up to 3 s (see
below). A cold engine may need a larger budget; increase it and run
again while keeping Automatic selected. A route can set its own budget, which
the hover uses too (see [Route budgets](#route-budgets)); otherwise the hover
has 3000 ms.

Auto falls back to JSON when no TShark route/default applies, and after any
TShark/Lua failure: a Lua error, a timeout, a dissector that is missing or
decodes nothing, a protocol it does not produce, input the route cannot carry,
or an engine failure, busy engines (`preview_busy`) included. The fallback
shows the JSON preview of the carrier the route was for, also after a Python
decoder returns `None`. A user's cancel or a settings change during the run is
not a failure. Neither is a failure of the selector process itself (the
worker that finds the carrier before any decoder runs: its timeout, crash or
protocol error), as opposed to a route's input it could not prepare: the JSON
preview needs that process as well, so its failure is the result. Results
expose the actual backend, `preferredBackend`, `decoderAttempts` and
`fallbackReason` (the TShark/Lua failure), and the preview pane's status names
it. The engine keeps the whole budget; the JSON fallback gets what is left of it, and at least 3 s, so after a TShark/Lua
timeout the JSON result arrives up to 3 s after the budget. Explicit TShark
does not fall back: its failure is the result; definitions it cannot use leave
it the default dissector on the input.

A TShark session that starts cold (Python, TShark and its Lua loading) can take
far longer than a decode on a warm one: 11 s were measured on a busy computer
(#268). The first request of a session may therefore take up to 30 s (its start
budget) inside the worker. When the request's own budget ends first, it fails
with `engine_starting` (Automatic shows the JSON preview) while the session
goes on starting; its late answer is dropped, and the next request finds it
warm. A request made while it starts waits for it. When the late answer is
itself a failure (a Lua error while TShark started), the request that waited
gets it, or else the owner's next request does, once, with its details, rather
than another cold start that would end the same way. A session that has not
answered within the start budget is ended (`start_timeout`) and the next
request starts a new one. `CILOGG_PREVIEW_START_TIMEOUT_MS` (0 to 60000; 0
turns it off) sets another start budget. A failed TShark/Lua result, and a JSON
fallback after one, carries `engineDetails`: the `stage` it failed in
(`session_start`, `bridge` for text2pcap, or `decode`), its stage `timings`
(`coldStart`, `startMs`, `bridgeMs`, `decodeMs`) and the end of TShark's
`diagnostics` (a Lua error's text). The pane's status shows them in one line,
for example "Lua error while TShark started (cold start, start 11.4 s):
probe.lua:3: Proto_new: there cannot be two protocols with the same
description", and its tooltip shows the diagnostics. TShark never loads Lua
from the user's own Wireshark folders: the worker points every personal and
global Wireshark folder into its session folder and checks it with
`tshark -G folders` first, so an older copy of a pack's dissector there does
not load next to the pack's.

The TShark / Lua dialog marks the file a Lua error names (#290): its row in
the Lua list gets a warning icon, and its tooltip the error lines
("line 3: ..."). TShark names only the worker's copy: exactly `<pack-id>/<file>`
for a pack's file, and `preview-<random>/selected-<n>.lua` in the session
folder for the user's n-th file. The dialog maps it back to the file, a pack
file first; a name Lua cut to its last 56 characters is compared with the end
of each `<pack-id>/<file>`. A line that fits two files (two files of one pack
with the same name, or a cut name that ends two files' names) marks neither.
The mark
belongs to the settings revision it happened in:
changing the settings or the packs, or an edit of a watched Lua file, clears
it. An error that names no listed file (a decode error) shows only in the
pane.

A completed processing
result does not establish protocol integrity. Engine offsets refer to decoded
buffers and have unresolved source mapping, not guaranteed positions in the
original log.

A TShark/Lua result holds up to 2048 rows and up to its result limit in bytes:
1 MiB, or what the pane's
**Result limit** (128 to 4096 KiB) or a request's `resultLimitKiB` sets for one
run. A result cut off at either limit is `limited` (`reason`
`rendered_field_limit` or `response_limit`) and names it in `limit`: `name`
(`rows` or `bytes`), `maximum`, `shownRows`, `totalRows` and, for bytes,
`neededBytes`. The pane's status and the hover say the same, for example
"390 of 769 rows: result limit 128 KiB, the whole result needs 263 KiB"; raise
the result limit and run again to see the rest.

The worker reads up to 8192 items and 4 MiB of TShark's PDML for one message
(#198). A larger tree keeps the part read and shows its first rows, in
preorder, up to 2048. The result is `limited` (`reason` `pdml_item_limit` or
`pdml_byte_limit`) and its `limit` has `name` `pdmlItems` or `pdmlBytes`,
`maximum` (8192 items or 4194304 bytes), `shownRows` and `readRows`, the rows in
the part read: the whole tree has at least that many, but its size is not
known. The status says, for example, "2048 of at least 7900 rows: the worker
reads 8192 items of TShark's output". The worker reads and drops the rest of
TShark's output for that message, so the engine stays warm for the next one. If
the result limit then cuts the rows again, the `bytes` limit counts the rows
read as `totalRows` and names the PDML limit in `tree`. A message whose part
read holds no row to show (no decoded row, or not the selected protocol) fails
with that reason; like any failure, it restarts the worker for the next
message. A packet is cut when its bytes up to and including `</packet>` pass
4 MiB, so a tree cut within its last few bytes may already show every row. A Lua error item past the
part read is not seen; a Lua error TShark reports on its diagnostics still fails
the preview. A tree deeper than 32
items fails (`depth_limit`), and so do TShark diagnostics past 64 KiB
(`diagnostic_limit`); the status names the limit, and Automatic mode then shows
its JSON preview, as after any TShark/Lua failure (#182).

A TShark/Lua tree shows each item as Wireshark does. **Value** is the
dissector's display text: the PDML `showname` after its `label: `, so a Lua
value string or appended text reads as in Wireshark. **Raw** keeps the raw
bytes, or the raw `show` value when the item has none. A protocol keeps its
whole `showname`. An item Lua adds with only a text label (PDML name
`_ws.lua.text`) is named by that text and has no Value or Raw. When Wireshark
cut a label off (`[…]` after the field name) or cut a value off (a prefix of
the `show` value ending in `…`), Value keeps the whole raw `show` value
instead. These rules read only the text, so a label a dissector sets itself
(for example with `set_text`) that ends the same way is treated alike. PDML
does not carry a field's registered name, so Value starts after the first
`: `; a field whose name itself contains `: ` keeps the rest of its name in
Value. The
Name, Value and Raw tooltips show the cell's whole text and then the item's
PDML attributes, so a name or value the column cuts off can still be read.

The same configuration and preview service are available through Commander CLI
and native MCP. Supply configuration directly, not inside a wrapper:

```text
cilogg command --action get_preview_decoder
cilogg command --action set_preview_decoder --json-file decoder-settings.json
cilogg command --action show_preview_decoder_settings
cilogg command --action preview_message --analysis-json "{\"text\":\"4142\",\"decoder\":\"tshark\",\"dissector\":\"data\",\"inputEncoding\":\"hex\",\"timeoutMs\":10000}"
```

For native MCP call `cilogg_execute` with `action: "set_preview_decoder"` and
`arguments: {"analysis_json": <configuration object>}`. For a preview use
`action: "preview_message"` and put the same preview object in `analysis_json`.
Executable and Lua paths belong only in trusted settings, never preview request
arguments or imported JSON preview definitions.

The [local validation record](tshark-preview-validation.md) documents the tested
Windows/tool versions, result counts, preserved failures and qualification limits.
Other versions, hosted CI, platforms and release packages need separate checks.

The following captures show the actual native pane and hover for a public
synthetic EHCI message. Its `CRC0000` is intentionally invalid, as reported by
the external Lua dissector. The Automatic pane capture explicitly selects the
supported 10000-ms budget; hover retains its default 3000-ms budget. These
captures passed the final 29-assertion external EHCI GUI check.

![EHCI preview pane](images/md03a-ehci-pane.png)

![EHCI hover tooltip](images/md03a-ehci-hover.png)

For separately qualified external EHCI scripts, the [MD01e capability profile](md01e-ehci-capabilities.md)
checks partial observed fields and exact NUL bytes through this same service.
Use a matching trusted pack; the original pinned script retains its documented
failures. Direct partial-message support does not change source-incomplete
assembly handling. Raw hex is authoritative for embedded NUL values.
