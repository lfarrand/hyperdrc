# HyperDRC Serve Protocol (Version 1)

This specification defines the `--serve` interface of `hyperdrc`. External clients (the KiCad
plugin, CI tools and routing tools) use this protocol to keep one `hyperdrc` process in memory
across board edits.

## 1. Transport and framing

- **Encoding:** Request headers and replies use UTF-8 JSON Lines. Only `check_text`
  also sends a body, after the server accepts the header.
- **Line endings:** Each request header ends with `\n` (`\r\n` is also accepted). Each reply ends
  with `\n` and contains no embedded newline characters.
- **Channels:** Requests travel on `stdin`. Replies travel on `stdout`. Optional diagnostics
  (`-v` notes and stage times) travel on `stderr`.
- **Flushing:** The server flushes `stdout` after each reply.
- **Line limit:** Each request line must not exceed 65,536 bytes (excluding `\n`). The server
  drains any longer line and replies with `invalid_request`.
- **Determinism:** For a given board, rules and options, the `report` object in a `check`
  reply is byte-identical to `hyperdrc --input FILE --report -` (excluding `seconds`,
  `threads` and `timing`).

## 2. Protocol version and handshake

The current protocol version is integer `1`.

1. The client must send `hello` as the first message on `stdin`:
   ```json
   {"op":"hello","version":1}
   ```
2. If the server supports the requested version, it replies:
   ```json
   {"ok":true,"op":"hello","version":1,"hyperdrc_version":"0.1.0"}
   ```
   The session is now negotiated, and the client can send `check`, `check_text` and `quit` requests.
3. If the first message is not `hello`, is malformed, or requests a version that the server
   does not support, the server writes one error reply, flushes `stdout`, stops reading
   `stdin` and exits with status `1`. The server refuses all further commands on that process.
4. If the client closes `stdin` before sending any bytes (immediate EOF), the server exits
   with status `0`.

## 3. Client requests

Every request is a JSON object with a required nonempty string field `"op"` and no extra
fields. Schema: [serve-request.schema.json](schema/serve-request.schema.json).

### `hello`

Negotiates the protocol version. Valid only as the first request.

```json
{"op":"hello","version":1}
```

| Field | Type | Rule |
|---|---|---|
| `op` | string | Must be `"hello"`. |
| `version` | integer | Protocol version number. Version 1 requires `1`. |

### `check`

Checks one board file and reuses cached board, connectivity, grid and findings state when the
edit is local. Valid only after `hello`.

```json
{"op":"check","input":"/path/to/board.kicad_pcb"}
```

| Field | Type | Rule |
|---|---|---|
| `op` | string | Must be `"check"`. |
| `input` | string | Nonempty path to a `.kicad_pcb` file. Must not contain a NUL byte (`\u0000`). |

Command-line options passed to `hyperdrc --serve` (for example `--threads`, `--project`,
`--no-project`, `--no-custom-rules`, `--all-track-errors`, `--keep-nets`, `--creepage-kicad`,
`--no-creepage`, `--timing` and `-v`) apply to every `check` request in that process.

### `check_text` (optional extension)

Send board text to the running checker after `hello`. First send only the header.

```json
{"op":"check_text","bytes":11,"project":"/path/to/active.kicad_pro","rules":null}
```

All four fields are required. `bytes` is the number of UTF-8 bytes in the board,
from 1 to 268,435,456 (256 MiB). The header has the same 65,536-byte limit as
other request lines. Each of `project` and `rules` is a nonempty path without NUL,
or `null` to disable that input. The server never looks for files by name. It
rejects the header if you started it with `--project`, `--no-project`, `--rules`
or `--no-custom-rules`. Other check options still apply.

Wait for this reply and verify the operation, `ready` and the byte count.

```json
{"ok":true,"op":"check_text","ready":true,"bytes":11}
```

Send exactly the declared bytes, then one extra LF byte (0x0A). For this
example the body is `(kicad_pcb)`. Use a binary stream. Keep all line endings
in the board, including any final newline. Wait for the check result before
sending another header.

An older version 1 server replies with `unknown_op` to the header. Send no
body. The client can then use `check` on a file containing the same bytes.
The IPC plugin also uses a file if either size limit would be exceeded.
After the server accepts a body, discard the session if the transfer fails.
Never send a new header or `quit` into an unfinished body. The plugin retries
a broken connection once in a new process, starting with `hello`.

### `quit`

Closes the server cleanly. Valid only after `hello`.

```json
{"op":"quit"}
```

| Field | Type | Rule |
|---|---|---|
| `op` | string | Must be `"quit"`. |

## 4. Server replies

Every reply is a JSON object with a boolean `"ok"` field and no extra fields. Schema:
[serve-reply.schema.json](schema/serve-reply.schema.json).

### `hello` reply

```json
{"ok":true,"op":"hello","version":1,"hyperdrc_version":"0.1.0"}
```

| Field | Type | Meaning |
|---|---|---|
| `ok` | boolean | `true`. |
| `op` | string | `"hello"`. |
| `version` | integer | Negotiated protocol version (`1`). |
| `hyperdrc_version` | string | Version string of the `hyperdrc` binary. |

### `check` reply

```json
{"ok":true,"op":"check","exit_code":0,"report":{...}}
```

| Field | Type | Meaning |
|---|---|---|
| `ok` | boolean | `true`. |
| `op` | string | `"check"`. |
| `exit_code` | integer | `0` clean, `2` violations found (`5` with `--exit-code-violations`), `3` incomplete with no violations or an ambiguous path. |
| `report` | object | Full HyperDRC JSON report ([report.schema.json](schema/report.schema.json)). |

For both check operations, exit code 3 means the check is incomplete even
if an older report omits `complete`. An ambiguous `fromTo()` call gives
`ambiguous_paths: true`, `complete: false` and exit code 3 even with active
findings. The report keeps the findings from graph order. Excluded findings (`excluded: true`
or `severity: "exclusion"`) do not count as active violations and do not
cause exit code 2 (or 5) unless `--severity-exclusions` or `--severity-all`
includes `"exclusion"` in `included_severities`. With `--baseline`, only
new findings drive exit code 2 (or 5). With `--max-per-type 0`, counted
findings removed from `violations` still count toward `counts` and exit
code 2 (or 5). The plugin rejects a reply that contradicts its `counts`,
`removed`, `baseline`, `complete` or `exit_code` fields.

### `check_text` replies

The first success reply is the `ready` reply above. After the body, the result
has the same fields as a `check` reply, with `op` set to `check_text`. The report
matches a fresh `--input -` check of those bytes and settings except for
`seconds`, `threads` and `timing`. Its `source` is `-`. Board line numbers
refer to the text sent. Switching between a path and a body starts a new
board cache, even for a file named `-`.

### `quit` reply

```json
{"ok":true,"op":"quit"}
```

After writing and flushing this reply, the server exits with status `0`.

### Error reply

```json
{"ok":false,"op":"hello","exit_code":1,"code":"unsupported_version","error":"unsupported protocol version 2; supported versions: 1","supported_versions":[1]}
```

| Field | Type | Presence | Meaning |
|---|---|---|---|
| `ok` | boolean | always | `false`. |
| `op` | string | when known | `"hello"`, `"check"`, `"check_text"` or `"quit"`, when the request named one of these operations. |
| `exit_code` | integer | always | Always `1`. |
| `code` | string | always | Machine-readable error code (table below). |
| `error` | string | always | Nonempty human-readable description. |
| `supported_versions` | array of integers | `unsupported_version` only | List of protocol versions this server accepts (`[1]`). |

## 5. Error codes and session lifecycle

| `code` | When sent | Session behavior |
|---|---|---|
| `handshake_required` | First request has an `op` other than `"hello"`. | Server flushes reply and exits with status `1`. |
| `unsupported_version` | `hello` requests an integer version other than `1`. | Server flushes reply and exits with status `1`. |
| `invalid_request` | Invalid JSON, non-object JSON, missing or empty `op`, missing/extra fields, wrong field types, invalid path or byte count, conflicting sidecar options, line over 65,536 bytes, or duplicate `hello`. | Before handshake: server exits with status `1`. After handshake: server clears cached board state and waits for the next request. |
| `invalid_request` | Short body or missing LF after a `ready` reply. | Server flushes the error and exits with status `1`. |
| `unknown_op` | Unrecognized `op` string after handshake. | Server clears cached board state and waits for the next request. |
| `check_failed` | Unreadable input, board or project parse failure, or another runtime error occurs during `check` or after a complete `check_text` body. | Server clears cached board state and waits for the next request. |

### Closing the server

- **Clean shutdown:** Between requests, send `{"op":"quit"}` or close `stdin` (EOF). The server exits with
  status `0`.
- **Stream failure:** If writing to `stdout` fails or `stdin` enters a bad I/O state, the
  server exits with status `1`.
- **Watch mode note:** `--watch BOARD` has no `stdin` client and does not use the `hello`
  handshake. It streams one `{"exit_code":N,"report":{...}}` or `{"exit_code":1,"error":"..."}`
  line on `stdout` each time the board, project or custom rules change.

## 6. JSON Schemas

The report can include `length_out_of_range`, `skew_out_of_range`,
`too_many_vias`, `diff_pair_gap_out_of_range`,
`diff_pair_uncoupled_length_too_long` and `missing_tuning_profile`.
The last type refers to a project class. Its `items` array is empty.
Via counts use whole numbers. The other routing measurements use millimetres.
`stats.net_lengths_unchecked` counts lengths the checker could not measure.
A custom rule with a `fromTo()` condition has `from_to` set to true.

The report uses `graphic` for a copper graphic and `text` for a text item.
The text checks are `text_height`, `text_thickness`, `mirrored_text_on_front_layer`
and `nonmirrored_text_on_back_layer`. The fields `stats.texts` and `stats.graphics`
count the items read. The fields `stats.items_not_checked` and
`stats.text_thickness_unchecked` count skipped items and incomplete checks
of outline fonts. If either count is positive, `complete` is false.

The report can include optional top-level `checks`, `exclusions`,
`baseline`, `max_per_type`, `removed`, `included_severities`,
`severity_counts` and `split_clusters` objects, optional `timing` stages
`read_netlist`, `courtyards` and `schematic_parity`, optional `stats`
counters `pair_gaps_unchecked`, `pair_lengths_unchecked`,
`parity_unchecked`, `pads_not_checked`, `net_ties_not_checked` and
`courtyards_not_checked`, optional `severity` and `"partly applied"`
status on `custom_rules.rules[]`, optional `kicad_unnamed` on
`violations[].items[]`, and optional `known`, `excluded`, `comment`,
`exclusion_unconfirmed`, `exclusion_rule_index`, `rule_index`,
`message`, `ignored_spokes`, `net_class` and `tuning_profile` fields on
entries in `violations`. `missing_tuning_profile`, `missing_footprint` and `copper_sliver` findings have
an empty `items` array; `invalid_outline` findings can also have an empty `items`
array or a `board` item, and `zones_intersect` findings can have 0 to 2 items.
The report also includes `connection_width`, `copper_sliver` and `zones_intersect`
findings, `rules.min_connection`, and the `stats` counters
`connection_width_unchecked`, `zone_pairs_unchecked` and `sliver_layers_unchecked`.

All schemas use JSON Schema Draft 2020-12:

- [docs/schema/report.schema.json](schema/report.schema.json) — HyperDRC JSON report
  (`--report` and `--serve` results for `check` and `check_text`).
- [docs/schema/serve-request.schema.json](schema/serve-request.schema.json) — `--serve`
  client headers (`hello`, `check`, `check_text`, `quit`).
- [docs/schema/serve-reply.schema.json](schema/serve-reply.schema.json) — `--serve` server
  replies and structured errors.

Validate reports against the schema with `tools/check_schema.py`:

```bash
python3 tools/check_schema.py --hyperdrc build/hyperdrc tests/kicad/*.kicad_pcb
```

## 7. Compatibility policy

- **Within version 1:** HyperDRC does not remove or rename required fields, does not change
  the type of an existing field, and does not change the meaning of an existing `op` or error
  `code`. New optional fields or new finding types in `report` may be added only in ways that
  keep existing clients working; the schemas and `docs/PROTOCOL.md` update in the same pull
  request.
- **Breaking changes:** Any incompatible change increments the protocol version number. The
  server refuses unknown versions during `hello` so a mismatched client fails at start-up
  instead of misreading replies.
