# Analysis data contracts

## F01a: exact scalar values

This is an internal prerequisite of F01, prepared independently while the W0
and decoder acceptance gates remain open. No dataset API, decoder integration,
viewer control or Commander command consumes it yet. F01, MD01 and W0 remain
incomplete. Existing analysis/search results keep their current wire format.

`FieldValue` has a private payload and derives its tag from the variant. The
checked `makeFieldValue` factory is the only construction path. A caller cannot
publish a mismatched tag/payload or bypass bounds by mutating a returned payload.
`DataResult<T>` functions return either a value with an empty error, or no value
with a nonempty error code. `DataError` can carry a field ID and an existing
`SourceLocation`; this scalar slice does not fabricate source positions.

| Type | Version 1 wire payload |
| --- | --- |
| `missing` | No payload member; an absent field |
| `null` | No payload member; an explicitly null field |
| `bool` | Boolean `value` |
| `int64`, `uint64` | Canonical base-10 string `value`, checked against the native range |
| `decimal` | `value: {coefficient: string, scale: integer}`; coefficient × 10^-scale |
| `float64` | `bits`: 16 lowercase hexadecimal digits representing finite IEEE 754 binary64 bits |
| `string` | String `value`, including the empty string and embedded NUL |
| `bytes` | Canonical padded base64 string `value` |
| `invalid` | `value: {reason: string}` and mandatory `rawLexeme` |

Each envelope includes `schemaVersion: 1` and `type`. Optional string
`rawLexeme` preserves the original input separately from the typed value.
For example, UInt64 maximum is serialized as:

```json
{"schemaVersion":1,"type":"uint64","value":"18446744073709551615","rawLexeme":"18446744073709551615"}
```

Large integers and decimal coefficients never pass through a JSON floating-point
number. Float bit strings preserve negative zero and subnormals across Qt JSON
implementations and machine endianness. Nonfinite floats are rejected.
Missing, Null, empty String, false, integer zero and Invalid remain distinct.
Null `QString` inputs to a string value are normalized to an empty string.

`parseTypedValue` uses the requested schema type, without type guessing or locale
conversion. Integers accept an optional plus sign and leading zeros in source
text, then encode canonically; unsigned integers reject a minus sign. Boolean
lexemes are exactly `true` and `false`. Null is exactly `null`. Decimal accepts
an optional sign, decimal point and base-10 exponent; trailing coefficient zeros
and scale remain exact. Float64 uses Qt's finite, complete numeric conversion
without surrounding whitespace. Malformed source lexemes become Invalid with
their original text. Malformed wire envelopes instead return an error, never a
successful Invalid value. Bytes have no implied source-text codec.

Bounds apply before publication: strings and raw lexemes at most 1,048,576 UTF-16
code units each; bytes at most 1,048,576 decoded bytes; decimal coefficients at
most 256 digits (excluding sign), scale −6144…6144; Invalid reasons 1…256 UTF-16
code units. Unpaired UTF-16 surrogates are rejected. Transport-level request and
aggregate dataset limits will be owned by their later consumers; this is a
single-value codec, not a JSON parser or a result-retention service.

Unknown wire members, coercible but wrong QVariant types, unknown versions,
noncanonical numbers/base64, and unknown tags fail explicitly. `timestamp`,
`duration`, `array`, and `object` names are reserved and currently return
`unsupported_value_type`; their clock, recursive-bound and schema contracts
are deferred. `FieldSchema` already carries field ID, name/path/unit, nullable,
repeated, semantic role and profile revision metadata. Only its requested scalar
type drives parsing in F01a; nullable/repeated policies belong to later dataset
validation. Passing Null explicitly is distinct from interpreting the text
`null` as a nullable numeric value.

Diagnostics contain type, bounded counters and static reason codes. They do not
log values or raw lexemes. `[data][F01]` exercises real JSON round trips,
boundary numbers, Unicode/NUL, malformed envelopes and resource bounds. Local
Qt 6.10.1 validation does not establish the planned Qt5/Qt6 cross-runtime gate.

The codec and its tests opt out of the project's fast floating-point assumptions
at source-file scope: `/fp:precise` on MSVC/clang-cl and `-fno-fast-math` on
GCC/Clang/Apple Clang. NaN/infinity admission checks and signed-zero inspection
require those semantics. Future consumers that inspect or compute floating-point
values must also choose the appropriate precise compilation policy. Existing
search and unrelated source files keep their current optimization settings.

Remaining F01 work includes event identity and discriminated origins, physical
byte/UTF-16 spans, dataset schemas/revisions/cursors, source invalidation and
GUI/CLI/native-MCP consumer parity. Rollback of F01a removes this unused codec
and its tests; no existing public result shape needs migration.

## F01b: physical analysis-line provenance

Analysis blocks retain one bounded descriptor per indexed physical record.
`RawByteRange` is half-open and measured in original file bytes. It covers the
complete record, including a BOM on the first record and its terminator where
present. `terminatorBytes` separately records the exact LF or CRLF suffix from
the read bytes (up to eight bytes for UTF-32 CRLF). These ranges come from the
index and actual read, never from UTF-8 re-encoding of a decoded string.

An `AnalysisLine` from an open file carries optional `AnalysisLineProvenance`:
the starting `SourceSnapshot`, original byte range, raw terminator, codec name
and frozen provisional flag. Its existing text is preserved, including CR in
CRLF input. BOM handling and stateful decoding remain continuous across input
blocks and skipped rows. Inline text has no physical-file provenance or invented
file-byte position. Deferred/managed origins remain later F01 work.

`AnalysisLine::sourceLocation` can create an origin anchor with an optional
UTF-16 span bounded by that line's decoded text. It rejects overflowing or
out-of-line spans and invalid byte metadata. The returned anchor can be
historical: navigation must still call the current snapshot's `accepts` method.
Completed locations may survive appends; provisional locations need their exact
revision. Closure prevents anchor creation. Values and recorded ranges remain
inspectable without retaining a file lease.

Descriptors obey the existing 256-record / 1 MiB raw batch limits; oversized
records, stale generations and failed reads publish no record descriptors.
Provisional ranges end at the original indexed watermark, including after an
append, and never include the index's synthetic EOF+1 marker. Diagnostics log
source/job identities, generations/revisions, ranges, counters and reasons,
without decoded bodies.

This metadata is internal. Existing raw/regex/value-count result formats and
their Commander/CLI/native-MCP operations are unchanged. Exact per-character
byte mappings, event identity/assembly, dataset schemas and the new TShark
preview integration remain later steps; a record range alone does not establish
a decoded field's raw-byte span.
## F01c event references (internal prerequisite)

`eventrecord.h` adds checked, immutable `EventRef` values with exactly one
physical, inline, deferred-file or managed-byte origin. These contracts have
no reader, backing-store or resolver ownership and introduce no public command.
F01, the generic dataset model and decoder consumer parity remain incomplete.

Physical references freeze one weak `SourceSnapshot`, zero-based first/last
physical rows and optional original half-open byte bounds. Both endpoints are
validated through the existing source-location API before use. Completed ranges
survive valid appends; an event touching a provisional final row requires its
original revision. Closing the source releases its lifetime independently of
retained results. Closure, replacement and generation changes refuse navigation.
The snapshot/byte range is metadata, not retained or verified file contents;
callers obtain actual ranges from indexed reads (F01b), never re-encode text.

Inline references identify immutable inline job input and its row range, with no
physical source UUID or byte/UTF-16 anchor. Deferred references bind observed
rows/bytes to matching manifest/entry/revision/content-epoch metadata and a
bounded verification descriptor. The descriptor requires a 32-byte SHA-256
prefix digest, encoding, frozen byte boundary and final-line metadata. Its
presence does not verify a file: F16 must check actual identity, strong prefix
and exact mappings before materialization. Managed references identify a resolver,
recording, segment, generation and segment-relative byte range; they have no
physical rows or UTF-16 spans. D01/F07 will own backing availability/length/hash
validation. Neither kind can pass `acceptsEvent` as an open-source location.

All factories return `DataResult<EventRef>`, including the inline factory, so
invalid input cannot create an apparently valid reference. `validateEventOrigin`
checks structural metadata; `validateEventSource` returns structured
`source_closed`, `stale_source`, `unbound_source`,
`deferred_resolution_required` or `unsupported_source_kind` outcomes.
Reference fields are read-only after checked construction. Use moved-from
references only for destruction or assignment, as with other owning value types.

`encodeEventRef`/`decodeEventRef` use schema version 1 with `eventKey`,
`policy` and a single `origin.kind`. Unknown/missing/extra fields, unsupported
versions/types, noncanonical integers, reversed ranges and inconsistent metadata
fail explicitly. Wide counters, generations, revisions, byte offsets and public
one-based line numbers are decimal strings; internal row indices remain zero-based.
No line/byte conversions are inferred. IDs are SHA-256-derived, domain-separated
by schema/origin and include the format revision, assembly revision and occurrence
ordinal. Completed physical IDs exclude append revision/watermark; provisional
IDs include their revision. Wire-decoded physical references are historical and
unbound, even if a matching UUID is currently open. A future checked resolver must
supply live binding; the codec never manufactures a lifetime token.

Identifiers are limited to 256 UTF-16 units, canonical origin metadata to 4096,
encoding to 128 and optional platform-file identity to 1024 bytes. Invalid Unicode
and control characters fail. Exact record bodies are not copied or logged.
Qt5 and hosted platform/backend qualification remain release gates, separate from
local Qt6 tests. No GUI/CLI/native-MCP parity is claimed for this unused contract;
future consumers must publish its versioned shape through the shared service.

## F01f: formal wire schema (internal prerequisite)

`schemas/cilogg-dataset-v1.schema.json` is the formal JSON Schema (2020-12) of the
version-1 envelopes above: `fieldValue`, `eventRef` (one definition per origin kind),
`datasetSchema`, `datasetRevision` and `datasetReference`, under `$defs`. Every
envelope a decoder accepts is valid under it. It rejects the malformed forms a schema
can express: unknown or missing members, wrong types, noncanonical numbers, values
outside the native integer ranges, non-finite float bits, noncanonical base64 and
bytes past 1 MiB, identifier lengths and control characters, the column limit, and the
time-column rules (a time role needs the timestamp type, and a timestamp needs a clock
domain). It also records which members are optional (for example `rawLexeme`, `bytes`,
`provisionalLineStart`).

Patterns start with `^` and end with `(?![\s\S])` instead of `$`: in PCRE and Python,
`$` also matches before a final newline, so `"7\n"` would pass a validator built on them.
Control characters are written as `\x00`-style escapes, which ECMA-262, PCRE and Python
read alike.

Some checks stay decoder-only, because they compare members with each other or need a
computation. The list below is not exhaustive; the decoders are the authority:

- identity hashes (`eventKey`, `schemaId`) and manifest bindings;
- `fieldId` uniqueness and the 32 KiB UTF-8 budget across all columns of a schema;
- first line at most the last line, and a byte range's begin at most its end;
- the source snapshot shape: `completeLineCount` at most `lineCount` and at most one
  less, with `provisionalLineStart` present exactly when they differ;
- `provisionalLineStart` below `indexedBytes` (or below `frozenBytes` for a deferred
  source), `frozenBytes` at most `capturedSize`, and line and byte ranges within their
  counts;
- unpaired UTF-16 surrogates.

A PCRE2-based validator can stop at a match resource limit (JIT stack or heap) when it runs the base64
pattern on a value close to 1 MiB, and Qt reports that as a plain no-match. ECMA-262
and Python engines have no such limit. The test validator therefore refuses to search a
value longer than 65536 characters (a test shows the pattern still matches a valid value of
exactly that length), so no rejection in the tests rests on a failed search.

JSON Schema `maxLength` counts code points while the codecs bound UTF-16 code units, so
the codecs' tighter bounds apply. A schema-valid envelope can therefore still fail to
decode. The other way round, a decodable envelope that the schema rejects, never happens.

The schema documents the contract; the codecs stay the authority, and nothing loads
the schema at run time. `tests/unit/datasetwireschema_test.cpp` (`[data][F01][wireschema]`)
keeps the two in step with a small validator of exactly the keywords the file uses. An
unknown keyword fails the test, and the patterns are used as shipped:

- every keyword anywhere in the schema (the root, every `$defs` entry and every nested
  subschema, whether or not a case validates against it) is one the validator implements;

- the output of every encoder, for every value tag, origin kind, column role and type,
  and with each optional member present and absent, is valid under its definition and
  decodes and re-encodes unchanged; bytes at exactly 1 MiB decode, and the base64 length
  rule at that size is checked with the schema's own values;
- each distinct text limit is checked at the boundary on at least one member that has it:
  exactly at it the envelope is valid and decodes (values also re-encode unchanged), one
  past it the schema and the codec both refuse it; members that share a `$defs` text
  definition share its schema bound;
- the schema's value tags and column roles are exactly the codec's names;
- malformed envelopes are rejected by both the schema and the decoder: extra or missing
  members, value and bits on the wrong type, noncanonical, out-of-range or
  newline-terminated integers, non-finite float bits, `-0`, leading zeros, decimal scale
  and digit bounds, noncanonical base64 and bytes past 1 MiB, Invalid reasons and text
  past their lengths, empty, overlong or control-character identifiers (NUL, U+001F,
  U+007F, a newline), uppercase or nil UUIDs, malformed event and schema identities, an
  `indexedBytes` past qint64, an extra byte-range member, a managed origin without bytes,
  an overlong platform file identity, the time-column rules, shape metadata version 2
  and 65 columns;
- one case shows the code-point gap: a field ID of 100 astral characters is schema-valid,
  and the codec refuses it for its 200 UTF-16 units;
- each line of `test_data/analysis/typed-values.jsonl` (the exact values of F01a: UInt64
  and Int64 bounds, an Int64 above 2^53, a decimal with trailing zeros, negative zero,
  and the distinct Missing, Null, empty String, false, zero and Invalid) is valid, and
  decodes and re-encodes to the same JSON object.

Consumers that publish these shapes (dataset pages, `describe_dataset`, typed analysis
results) reference these definitions; that consumer parity, revision-cursor issuance
and query selectors remain later F01 work.

## F01g: query specification envelope and dataset pages

`queryspec.h` defines the versioned query envelope and `datasetpage.h` the retained
dataset descriptor and result page. Both are checked immutable values built by
`make...` factories that return `DataResult<T>`; nothing here evaluates a query,
stores pages or owns a job. Codecs follow the F01 rules: exact member sets,
`schemaVersion` 1, 64-bit counters as canonical decimal strings, bounded UTF-16
text without control characters or unpaired surrogates, literals and row values
through `encodeFieldValue`/`decodeFieldValue`. A document whose `schemaVersion`
is not 1 fails with `unsupported_schema_version` before its members are checked.

Every error has a stable `code`, and `fieldId` carries the JSON path of the
offending member, for example `stages[2].parameters.count`,
`outputs[0].type`, `rows[0].values[1]` or `error.code`. A missing member is
reported at its own path; an unknown member at the path of the object holding
it, so an unknown member of the root object has an empty `fieldId`. The one
place a caller's key appears in a path is a stage parameter whose key already
passed the key pattern (at most 64 ASCII characters), as `parameters.<key>`.
Errors raised inside the reused F01 codecs (dataset revision, dataset
reference, dataset schema, field value) point at the nested object
(`revision`, `nextCursor`, `schema`, `rows[0].values[1]`,
`stages[0].literals[2]`): their own `fieldId`, which may hold caller data such
as a column's field ID, is replaced by that path. Factory
errors use the same paths relative to the value being made.

### Query spec

```json
{"schemaVersion": 1, "queryId": "q-1", "revision": "18446744073709551615",
 "stages": [
  {"schemaVersion": 1, "stageId": "p1", "kind": "project",
   "inputFieldIds": ["level", "message"],
   "outputs": [{"fieldId": "level", "type": "string"}],
   "literals": [{"schemaVersion": 1, "type": "string", "value": "ERROR"}],
   "parameters": {"caseSensitive": true}},
  {"schemaVersion": 1, "stageId": "l1", "kind": "limit", "inputFieldIds": [],
   "outputs": [], "literals": [], "parameters": {"count": "100"}}]}
```

Stage kinds (`kind`): `filter`, `project`, `extend`, `group`, `order`, `window`,
`pivot`, `top`, `limit`, `transform`. Field references are stable field IDs.
`outputs` are typed: `type` is a `FieldType` wire name other than `missing` and
`invalid` (those describe a value's state, not a column type; the F01 schema
codec still accepts them as column types). `parameters` is a flat map: keys
match `[A-Za-z][A-Za-z0-9_]*`, values are strings or booleans only (integers are
decimal strings); JSON numbers, objects, arrays and null are refused. The only
kind rule fixed here: `limit` and `top` require `parameters.count`, a canonical
decimal integer in 1..1000000000.

Stage meanings, every further kind rule (required inputs or outputs, operators)
and structured payloads such as predicates and aggregates belong to F08 and
F09. They arrive as stage `schemaVersion` 2 together with a new hash prefix
`query2:`; a version-1 decoder rejects version 2 by design.

`queryHash(spec)` is `query1:` plus the lowercase hex SHA-256 of a type-tagged,
length-framed walk over `encodeQuerySpec`; it does not depend on JSON text. It
covers every member, including `queryId` and `revision`: it identifies the exact
submitted query, which is what a descriptor records. A content-only hash for
scan sharing or caching is F11's to add.

Limits (`QuerySpecLimits`): IDs 256 units, field IDs 128, 1..64 stages, 64 input
fields and 64 outputs per stage, 64 literals per stage and 1024 per query, 4096
payload units per literal (string/raw-lexeme/decimal/reason units plus bytes),
32 parameters, keys 64 units, string values 1024 units. Decoding checks the
list limits before building values, and each literal's budget as soon as that
literal is decoded.

### Dataset descriptor and page

Descriptor (`error` only when present):

```json
{"schemaVersion": 1, "revision": {"schemaVersion": 1, "jobId": "job-1", ...},
 "schema": {"schemaVersion": 1, "schemaId": "schema1:...", ...},
 "queryHash": "query1:<64 hex>", "exactness": "exact",
 "state": "failed", "complete": false, "reason": "read failed",
 "error": {"code": "io_error", "message": "Read failed", "fieldId": ""}}
```

Page (`error`, `nextCursor` and `schema` only when present):

```json
{"schemaVersion": 1, "revision": {...},
 "state": "running", "complete": false, "reason": "scanning",
 "historical": false, "newerDataAvailable": true,
 "rows": [{"rowId": "r1", "values": [{"schemaVersion": 1, "type": "uint64",
   "value": "18446744073709551615"}, {"schemaVersion": 1, "type": "null"}]}],
 "nextCursor": {"schemaVersion": 1, "kind": "cursor", "revision": {...},
   "token": "next-1"},
 "schema": {...}}
```

Descriptors and pages share the completion members, so an unknown, expired,
cancelled or failed job is never mistaken for an empty partial page. `state` is
`running`, `complete`, `cancelled`, `failed` or `historical`. `complete` must
be true for `complete`, false for `running`/`cancelled`/`failed`, either for
`historical`. `reason` (up to 1024 units) is required when not complete.
`failed` requires `error`; `running` and `complete` refuse one. The error
carries code (1..128 units), message (1024) and fieldId (256) but no source
location. Descriptor `exactness` is `exact` or `approximate`; its schema
identity must equal the revision's `schemaId`.

A page belongs to exactly one revision: its schema (first page only) must match
the revision's `schemaId`, and a `nextCursor` must be a cursor bound to the same
revision, otherwise `cursor_revision_mismatch` (a malformed producer page).
Rows have opaque, unique row IDs (256 units) and the same number of values (at
most 64). With a schema, that count equals the column count and each value
fits its column: `missing` and `invalid` always fit, `null` fits only a nullable
column whatever its type, and any other value's tag must equal the column type.
Repeated columns are checked against their element type until array payloads
exist. A page holds at most 1000 rows and 8 Mi payload units; decoding counts
the payload as each value is decoded and stops at the first value past the
budget, so an oversized page is never fully decoded.

`checkPageCursor(cursor, current, lookup)` returns `stale_cursor` only when the
cursor is bound to another revision than the current pinned one, without asking
the owner. Otherwise it returns `validateDatasetReference`'s result unchanged,
so owner codes such as `expired_job`, `invalid_cursor` or
`invalid_lookup_result` keep their own code. A lineage reference is
`invalid_cursor_kind`; owner exceptions propagate.

### Error codes

Query: `invalid_query_spec`, `invalid_query_stage`,
`unsupported_schema_version`, `invalid_query_id`, `invalid_query_revision`,
`empty_query`, `query_stage_limit`, `duplicate_stage_id`, `invalid_stage_id`,
`unsupported_stage_kind`, `invalid_field_id`, `duplicate_field_id`,
`stage_field_limit`, `unsupported_value_type`, `invalid_output_type`,
`literal_limit`, `parameter_limit`, `invalid_parameter_key`,
`invalid_parameter_value`, `missing_parameter`, plus the `FieldValue` codes for
literals.

Descriptor and page: `invalid_dataset_descriptor`, `invalid_dataset_page`,
`invalid_dataset_row`, `unsupported_schema_version`,
`schema_revision_mismatch`, `invalid_query_hash`, `unsupported_dataset_state`,
`unsupported_exactness`, `inconsistent_completion`, `missing_reason`,
`invalid_reason`, `missing_error`, `unexpected_error`, `invalid_error`,
`invalid_row_id`, `duplicate_row_id`, `row_value_limit`,
`row_value_count_mismatch`, `row_value_type_mismatch`, `page_row_limit`,
`page_payload_limit`, `invalid_cursor_kind`, `cursor_revision_mismatch`, plus
the nested revision, reference, schema and value codes. `checkPageCursor`
adds `stale_cursor` and passes owner codes through.

### Left to later slices

F08 defines the expression/predicate grammar, the meaning and further rules of
each stage kind, and checks field IDs against an input schema; F09 adds
aggregation; both through stage schema version 2. F07 owns the dataset service
(job IDs, request revision, source manifest, `describe`/`page`, cursor issue and
lookup) and the transport parity of these shapes. F10 adds row lineage handles,
F11 a content-only query hash. Coverage and metrics on the descriptor are not
part of this slice.

## F01h1: capture datasets (direct path)

`capturedatasetadapter.h` is the early P06 path: pure functions that translate an
existing regex job of `AnalysisJobService` into the typed F01g shapes.
`describeCaptureDataset(status, spec)` returns a `DatasetDescriptor` and
`decodeCaptureDatasetPage(status, resultsPage, spec, firstPage, firstRow)` a
`DatasetPage`. They submit, store and schedule nothing and need no
`klogg_analysis` target; submission, cancel and release stay on the existing
operations.

The capture spec (`encodeCaptureDatasetSpec`/`decodeCaptureDatasetSpec`) is a
strict version-1 envelope; `unit` and `role` (default `measure`) are optional:

```json
{"schemaVersion": 1, "subpattern": 0,
 "captures": [{"capture": "value", "fieldId": "value", "name": "Value",
               "unit": "ms", "type": "uint64", "role": "measure"},
              {"capture": 2, "fieldId": "label", "name": "Label", "type": "string"}]}
```

`subpattern` is the zero-based index of the result row's `subpatterns[]` (0..63).
`capture` is a group name (1..128 units) or a 1-based group number (1..128).
`type` is `int64`, `uint64`, `decimal`, `float64` or `string`. At most 7
captures, so that one row always fits a page: a capture value carries at most
1,048,576 units of raw lexeme or string text (longer text becomes `invalid` with a
cut lexeme) plus at most 256 units of decimal coefficient or Invalid reason, and
7 × 1,048,832 = 7,341,824 stays within the 8,388,608-unit page budget (8 captures
could reach 8,390,656). Field IDs, names and units follow the schema limits, and a
field ID may not be `physicalLine` or `matched`.

Columns: `physicalLine` (uint64, `dimension`, not nullable) is the row's 1-based
`lineNumber`, never its position in the results; `matched` (bool) is the row's
match outcome; then one nullable column per capture. The schema is built by
`makeDatasetSchema`, so its `schemaId` changes with any column change. Each
retained raw row gives one dataset row, from the first match of the chosen
subpattern. A capture converts through `parseTypedValue`: an unmatched group or
subpattern is `missing`, a failed conversion `invalid` with its raw text and the
conversion reason (`invalid_int64`, `invalid_decimal`, ...). Text `parseTypedValue`
refuses outright is `invalid` too: `invalid_utf16` (unpaired surrogates shown as
U+FFFD in the lexeme) or `value_limit` (lexeme cut to 1,048,576 units, never
inside a surrogate pair). A value whose compact JSON could exceed
`MaxValueJsonBytes` (1,170,285 bytes, counting six bytes per control character,
two per quote, backslash or two-byte UTF-8 unit, three per other BMP unit and four
per surrogate pair) is also `invalid` `value_limit`, its lexeme cut to fit. ASCII
text up to the unit limit is never affected; long non-ASCII or escaped text can be.
A row never fails because of its captured text.

The job status does not expose the compiled pattern's subpatterns or capture
group names, so the selection is checked against rows only. `describe_dataset`
succeeds for any valid spec of a live regex job (otherwise it returns
`job_expired`, `unsupported_dataset_kind` or `invalid_job_status`). A page fails
with `unknown_subpattern` when one of its rows has no subpattern of the chosen
index, and with `unknown_capture_group` when a match of the chosen subpattern has
no group of that number or name. A name may label several groups (`(?J)`
duplicate names): the first matched one is taken, `missing` only when none
matched. Rows without a match of
the chosen subpattern never fail (their captures are `missing`), so the pages of
a running job can succeed before its first match and fail on a later page.

The revision stamp is `jobId`, `requestRevision`, `sourceManifestRevision` (the
job's source revision, 0 without one) and the spec's `schemaId`.
`datasetRevision` is always 1: retained rows are append-only and never move;
F11 live epochs will raise it. Row IDs are the decimal positions of the rows in
the job's retained results; the results page gives no position, so the caller
passes the position its cursor resumes from
(`AnalysisJobService::resultCursorPosition`). `queryHash` is the `query1:` hash
of the capture selection (one project stage for the fixed columns, one extend
stage per capture group); names, units and roles are covered by `schemaId`.
Exactness is `exact`.

Completion follows the job status: queued and running are `running`, completed
is `complete`, a completed job stopped at a bound (`result_limit`,
`scope_limit`, ...) is `cancelled` with that reason (its rows are final but
incomplete), a completed job of a closed or replaced source is `historical`,
cancelled is `cancelled`, failed is `failed` with an error whose code is the
service reason. A descriptor takes the job state, completeness and reason from the
status; a page takes them from its results page, which the service reads under the
same lock as the rows and next cursor (a job that finishes between the status and
the results read gives a complete last page, not a running page without a cursor).
Pages copy `historical` and `newerDataAvailable` from the status. Errors of the
results read: `job_expired` at `jobId`, `invalid_cursor` at `cursor`; a malformed
typed cursor (including one that is not an object, or whose service cursor the
job no longer retains) reports its error at `cursor` (or `cursor.<path>`).
`nextCursor` is a cursor reference bound to the stamp, absent when the service has
no next page. Its token is `<service cursor>|<selection>|<MAC>`. The selection is
the spec's `queryHash`: the stamp's `schemaId` covers the columns but not the
subpattern or the capture groups, which a spec can change while keeping every
column. The MAC is the lowercase hex HMAC-SHA256 of
`<service cursor>|<selection>|<job ID>` under a random key generated once per
process, so the selection cannot be swapped for another spec's public hash and a
token is valid only for its job in the process that issued it (as the service
cursor already is). `captureServiceCursor(token, jobId, spec)` returns the service
cursor; `invalid_cursor` for a malformed token or a MAC mismatch (a forged
selection, another job, another process), `stale_cursor` for a genuine token of
another selection. The MAC is compared in time independent of where it differs.
When a single retained row is larger than the service's results-page byte bound,
`results()` returns no rows and a cursor at the same position, so paging could
never advance: a typed page reports `result_row_too_large` at `cursor` when the
results page is empty, has a next cursor and a row exists at its position (the
status's `resultRecords` exceed it, or the job has ended). A running job without
new rows still gives an empty page with its cursor.
`readCaptureDatasetPage` fetches a results page; when the typed page exceeds the
page payload budget, or its compact UTF-8 JSON exceeds `MaxPageJsonBytes`
(8 MiB, the bound of untyped results pages and of the MCP output buffer, less a
64 KiB margin for the transport wrapper: 8,323,072 bytes), it fetches again from
the same service cursor with half the rows, until it fits, so every row stays
reachable with consecutive row IDs. One row always fits: 7 values of at most
1,170,285 bytes plus a 128 KiB reserve for the page envelope and the row's fixed
columns. In the envelope, `makeDatasetSchema` bounds the column text (field IDs,
names, units, type and role names, clock domains) to 32 KiB of UTF-8 bytes and
refuses control characters; Qt writes non-ASCII text as raw UTF-8 (already
counted in those bytes) and escapes only quote and backslash (one byte to two), so
the schema text is at most 64 KiB of JSON, plus about 150 bytes of member names
per column (at most 9 columns), the revision and the cursor. A single row past the
byte bound would be `page_byte_limit`, a producer error the bounds rule out; so is
a fetch that keeps returning more rows than asked once one row is asked (the
requested count never drops below 1).

The direct operations of `executeAnalysisOperation` opt in; without `dataset`
every output is unchanged:

- `describe_dataset {jobId, dataset}` returns the encoded descriptor;
- `get_analysis_results {jobId, dataset, cursor?, pageSize?}` returns the encoded
  page. `cursor` is then the encoded `nextCursor` object of the previous page.
  It is checked with `checkPageCursor` against the stamp rebuilt from the current
  status and spec, and its token against the spec's selection, so a cursor of
  another job, spec (columns, subpattern or capture groups) or revision is
  `stale_cursor`; a malformed token or a service cursor the job no longer
  retains is `invalid_cursor`.

Errors keep the file's `{"reason": code}` shape and add `fieldId` (the JSON path,
under `dataset.` for the spec) when known; typed requests also report
`invalid_page_size` at `pageSize` and `job_expired` at `jobId` (the untyped
operations keep their reason-only errors). Codes:
`invalid_capture_dataset_spec`, `unsupported_schema_version`,
`invalid_subpattern`, `empty_capture_list`, `capture_limit`, `invalid_capture`,
`invalid_field_id`, `reserved_field_id`, `duplicate_field_id`,
`invalid_column_name`, `invalid_column_unit`, `unsupported_capture_type`,
`unsupported_semantic_role`, `invalid_time_column`; for jobs and pages
`job_expired` (an unknown or expired job is an error, never an empty dataset),
`unsupported_dataset_kind` (value-count jobs), `invalid_job_status`,
`invalid_results_page`, `invalid_result_row`, `unknown_subpattern`,
`unknown_capture_group`, `page_byte_limit`, `result_row_too_large`,
`invalid_page_size`, `invalid_cursor`,
`stale_cursor`, plus the F01g page and reference codes.

Commander, the CLI, the native MCP and the Python client carry both operations
unchanged (F01h2): Commander forwards the request map whole to
`executeAnalysisOperation`, the CLI takes a typed request only whole as
`--analysis-json` / `--json-file` (the selection and the cursor are objects; the
JSON is never merged with `--job-id`, `--cursor` or `--page-size`), MCP spools its
`analysis_json` object into that file, and the Python client maps `dataset` and
an object `cursor` into the request. `tests/mcp/analysis_parity.py` (workbench
task G03) checks that for one job each request gives the same JSON through the
CLI and MCP (canonical form: sorted keys, no spacing; integers and floats
distinct), success or typed error. A cursor issued through one transport pages
through the other, and the concatenated pages equal the single page. The direct
results are covered by `tests/ui/analysiscommands_test.cpp`.
