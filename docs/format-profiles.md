# Format profiles and format detection (F02)

A format profile says how the lines of a source are parsed: its parser kind and options, its
ordered fields, which fields carry the timestamp, severity and body, and sample lines it must or
must not accept. One selected profile is meant to drive tables, charts, time lookup, exports and
automation alike. The `klogg_logformat` library (`src/logformat`) holds the profile codec, the
registry and detection (slice F02a), the profile commands with their store (F02b1), and detection
on an open tab with the tab's chosen profile (F02b2). The GUI dock and the builtin, plugin and
imported sources are later slices.
The formal schema is `schemas/cilogg-formats-v1.schema.json`; the codec stays the authority.

## Commands

`list_formats`, `get_format`, `validate_format` and `put_format` take their request as analysis JSON
(`--analysis-json` / `--json-file` on the CLI, `analysis_json` in the native MCP and the Python
client) and return the same payload through every transport.

```console
cilogg command --action list_formats
cilogg command --action get_format --analysis-json "{\"id\":\"6f1c2b4e-8a3d-4c5e-9f70-1a2b3c4d5e6f\"}"
cilogg command --action validate_format --json-file check.json
cilogg command --action put_format --json-file profile.json
```

| Command | Request | Payload |
|---|---|---|
| `list_formats` | `{}` (or no JSON) | `{"formats": [{id, revision, name, description, parser, source}]}`, by name |
| `get_format` | `{id, revision?}` | `{"format": profile}`, the latest revision unless one is named |
| `validate_format` | `{format}` | `{"valid", "format"?, "error"?, "samples"}`; never stores anything |
| `put_format` | `{format, expectedRevision?}` | `{"id", "revision", "published", "persisted", "persistError"?}` |

- Revisions are decimal strings. Without `expectedRevision` `put_format` creates a profile; with it
  the profile must be at exactly that revision, otherwise `revision_conflict` at `expectedRevision`.
  Unchanged content is not republished (`"published": false`).
- `validate_format` answers an invalid profile with `"valid": false` and the error (its path under
  `format`), not with a failed request. It judges every sample line the way detection does:
  `matched` or `failed` with a reason and whether the assertion `held`, or `not_evaluated` for
  kinds detection does not judge in-process (regex, and parsers that do not exist yet). A sample
  assertion that does not hold makes the profile invalid, and `put_format` refuses it with
  `sample_assertion_failed`.
- Failures use `{"reason", "fieldId"?, "message"?}`: `invalid_request` (unknown argument or a
  malformed revision), `unknown_format`, `unknown_revision`, `revision_conflict`, and the codec's
  codes with their path under `format`.

## Detection and the chosen profile of a tab

`detect_format`, `set_source_format` and `get_source_format` work on one open tab, named like the
other tab tools: `--source focused|tab:<id>|file:<path>` (`source` in MCP and Python) or
`--tab-id`. Without either they use the current tab. Their request is analysis JSON as above;
`detect_format` and `get_source_format` also run without it.

```console
cilogg command --action detect_format --source file:C:/logs/app.jsonl
cilogg command --action detect_format --tab-id 3 --analysis-json "{\"maxLines\":200}"
cilogg command --action set_source_format --analysis-json "{\"id\":\"6f1c2b4e-8a3d-4c5e-9f70-1a2b3c4d5e6f\"}"
cilogg command --action set_source_format --analysis-json "{\"clear\":true}"
```

| Command | Request | Payload |
|---|---|---|
| `detect_format` | `{maxLines?, maxDecodedBytes?, minMatchBasisPoints?, minWinnerMarginBasisPoints?, firstLine?}` | the detection report, plus `source` and `current` |
| `set_source_format` | `{id, revision?}` or `{clear: true}` | `{"format", "source"}` |
| `get_source_format` | `{}` (or no JSON) | `{"format", "source"}` |

- `detect_format` reports and never changes the tab's profile, whatever the outcome. It reads on
  the GUI thread, so its sample is smaller than detection allows elsewhere: integers, `maxLines` 1
  to 20000, `maxDecodedBytes` 1 to 16 MiB, basis points 1 to 10000 and 0 to 10000. `firstLine`
  (1-based, default 1) moves the sample down the file; past the last line it is
  `invalid_request`. The report is the one described under Detection, with 1-based line numbers:
  `outcome`, `confidence`, `reason`, `selected` (`{id, revision, name}` of a detected winner),
  `candidates` (`id`, `revision`, `name`, `evaluated`, `filenameHintMatched`, and for evaluated
  ones `matched`, `failed`, `matchBasisPoints`, `matchFraction`, `eligible`, `matchedLines`,
  `failedLines` as `{line, reason}`, otherwise `notEvaluatedReason`) and `coverage`. `source` gives
  the window, tab, file name, source id and generation, line count and the first line read;
  `current` is the tab's chosen profile as `get_source_format` reports it. Revisions, the
  generation, the line count and the first line are decimal strings, as revisions are everywhere;
  counts in the report are JSON numbers.
- Lines are read only from the snapshot the request saw, the way the analysis jobs read: line ends
  are frozen to the snapshot and sized and read under one index lock, so a last line still growing
  is read only up to the snapshot's watermark. A tab closed, reloaded or truncated while it is
  sampled, or a failed read, ends the sample without a budget stop.
- Detection judges the source text as stored, like the analysis tools and record extraction: the
  tab's display filter (hidden ANSI color sequences) is not applied.
- Lines are sized from the line index before anything is loaded: at most `maxLines` plus one, and
  no more raw bytes than four per decoded byte left plus the line terminators, which covers any
  text encoding, with at most 1 MiB per read. A line too long for the decoded budget ends the
  sample at `max_decoded_bytes`; a line over 1 MiB that the budget would allow ends it at
  `max_read_bytes` (`first_line_exceeds_max_read_bytes` when nothing was read). A full sample
  whose next line cannot be read still stops at `max_lines`.
- `set_source_format` pins one revision of a registered profile (the latest unless `revision`
  names one). The choice is kept with the tab's view context and restored with the session. A
  stored choice that does not decode is dropped, never guessed.
- `format` is `null` without a choice, else `{id, revision, available, name?, latestRevision?}`.
  `available` is false when that revision is no longer in the registry; the choice stays until the
  user changes it.
- Failures: `source_not_found` (no such tab, or a `file:` source that is not open),
  `source_not_ready` (still loading), `invalid_source`, `invalid_request` with the argument as
  `fieldId`, `unknown_format` and `unknown_revision`.

## Store

The user's profiles are stored in `format_profiles.json` next to the settings file as compact
`{"schemaVersion": 1, "profiles": [profile...]}`: the latest revision of every user or imported
profile, revision included, so a profile and its revision number survive a restart. `put_format`
accepts only user and imported profiles; builtin and plugin profiles come with the application or a
plugin. The store is read the first time a format command runs.

- Every successful `put_format` writes the file atomically, unchanged content included, so
  `"persisted"` always says what is on disk; a failed save leaves the publication and reports
  `"persisted": false` with the reason.
- Nothing is lost silently. An entry that does not decode is skipped with a logged warning; a file
  that is not fully understood (unreadable, a newer store version, skipped entries, members this
  version does not know) is copied to `format_profiles.json.<UTC time>.bak` before the first save
  replaces it.
- Saving creates the store's directory if needed and holds `format_profiles.json.lock`. If another
  CILogg changed the file since this one read or wrote it, profiles it added are merged in first.
  A profile both changed, or one it added that this registry cannot take in (for example because
  it already holds 256 profiles), is `store_conflict`, and nothing is written.
- The file is at most 64 MiB, well within what the JSON parser reads; a save that would exceed it
  fails with `store_too_large`. The registry keeps older revisions within a shared 64 MiB budget,
  dropping the oldest first.

## Profile shape (schema version 1)

`decodeFormatProfile` reads one JSON object of at most 1 MiB; `encodeFormatProfile` writes every
member in a fixed shape, so a decode/encode round trip is stable.

```json
{
  "schemaVersion": 1,
  "id": "6f1c2b4e-8a3d-4c5e-9f70-1a2b3c4d5e6f",
  "revision": "3",
  "name": "JSON lines",
  "description": "",
  "parser": { "kind": "json", "options": { "requiredKeys": ["ts"] } },
  "fields": [
    { "fieldId": "ts", "name": "Time", "path": "ts", "unit": "", "type": "string" },
    { "fieldId": "msg", "name": "Message", "path": "msg", "unit": "", "type": "string" }
  ],
  "roles": { "timestamp": "ts", "severity": "", "body": "msg" },
  "multiline": { "mode": "single_line" },
  "samples": [ { "text": "{\"ts\":\"1\",\"msg\":\"x\"}", "matches": true } ],
  "filenameHints": ["*.jsonl"],
  "provenance": { "source": "user", "origin": "" }
}
```

- `id` is a lowercase UUID without braces. `revision` is a decimal string, present once a registry
  has published the profile.
- Parser kinds: `plain_text`, `json`, `regex`, `logfmt`, `delimited`, `syslog`, `xml`. A `json`
  profile accepts only the option `requiredKeys`; a `regex` profile needs `pattern`, which is
  stored but never compiled in the GUI process. The other kinds accept no options until their F03
  parsers define them.
- Field types are the F01 value tags except `missing`, `null` and `invalid`. Field IDs are stable
  identifiers (letters, digits, `_`, `.`, `-`), separate from the visible name. Roles name declared
  field IDs or are empty.
- Names, units, paths, hints and the origin may not contain control characters, line or paragraph
  separators, or bidi embeddings, overrides and isolates. No stored text may hold an unpaired
  surrogate, so every accepted profile encodes to the same bytes again.
- Bounds: 256 fields, 64 samples of 64 Ki units, 16 filename hints, 64 KiB of parser options, and
  1 MiB for the whole encoded profile, whether it was decoded or built in code. The 1 MiB is
  measured with room for the longest revision, so a profile still fits once it is published.
- Decoding is strict: an unknown member, including one with an empty name, fails with its JSON
  path, for example `unknown_member` at `fields[0].colour`, and a missing required member is
  `missing_member`. A
  newer `schemaVersion` fails with `unsupported_schema_version` and the supported range; it is
  never read partially. `revision` is positive when present. A member repeated in the same object
  is not detected: Qt's JSON parser keeps the last one.

## Registry

`LogFormatRegistry::put(definition, expectedRevision)` validates a definition and publishes it as
a new immutable revision.

- Without `expectedRevision` the profile must be new (revision 1). With it, the profile must be at
  exactly that latest revision; anything else is `revision_conflict`. A definition equal to the
  latest revision is not republished.
- `find(id, revision)` returns a shared, immutable definition. A caller that holds a revision, for
  example a running job's frozen definition, keeps it unchanged however the profile is edited
  later. Keys derived from `(id, revision)` change with every edit.
- The registry keeps the newest 64 revisions of each profile and at most 256 profiles. `list()`
  returns the latest revision of each, ordered by name, then id.

## Detection

`recognize(sample, policy, registry, fileName)` judges a sample of decoded lines against every
registered profile and explains the result.

| Policy member | Default |
|---|---|
| `enabled` | true; when false nothing is read |
| `maxLines` | 1000 lines read (blank lines included) |
| `maxDecodedBytes` | 4 MiB of UTF-8 text; reading stops before the line that would exceed it |
| `minMatchBasisPoints` | 8000 (a fraction of 0.80) |
| `minWinnerMarginBasisPoints` | 1000 (0.10) |

- Blank lines are counted but not judged; a leading byte order mark is ignored. A candidate's
  score is its matched nonblank lines over all nonblank lines read; thresholds are compared in
  exact integer arithmetic. A line longer (in UTF-16 units) than the remaining byte budget stops
  the read without being scanned, so the work stays within the budget. When even the first line
  exceeds `maxDecodedBytes`, the outcome is
  `empty_sample` with the reason `first_line_exceeds_max_decoded_bytes`.
- `fileName` may be a path; only its last component is compared with the hints.
- The best candidate wins only if it reaches the minimum match and leads the runner-up (eligible
  or not) by at least the margin. Otherwise the outcome is `no_match` or `ambiguous`, and the source
  stays plain text until the user selects a profile. A filename hint is reported per candidate but
  never selects one.
- The report lists every candidate with matched and failed counts, its match fraction, the first
  16 matched and failed line numbers with a reason per failed line (`not_json_object`,
  `invalid_json`, `missing_key:<key>`), and the sample coverage (lines offered, read and blank,
  bytes read, and whether `max_lines` or `max_decoded_bytes` stopped it; `detect_format` may also
  report `max_read_bytes`). A detected winner has
  confidence `high` (at least 0.95 and twice the margin) or `medium`.
- This slice judges `json` profiles in-process, with one bounded parse per line. Regex profiles
  are listed as `requires_supervised_worker` (F02c), `plain_text` profiles are never detected, and
  the other kinds are `parser_unavailable` until their F03 parsers exist.
