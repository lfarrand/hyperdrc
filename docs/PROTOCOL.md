# HyperDRC Serve Protocol (Version 1)

This specification defines the `--serve` interface of `hyperdrc`. External clients (the KiCad
plugin, CI tools and routing tools) use this protocol to keep one `hyperdrc` process in memory
across board edits.

## 1. Transport and framing

- **Encoding:** UTF-8 JSON Lines (one JSON object on each line).
- **Line endings:** Each request ends with `\n` (`\r\n` is also accepted). Each reply ends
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
   The session is now negotiated, and the client can send `check` and `quit` requests.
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
| `exit_code` | integer | `0` clean, `2` violations found, `3` no violations but check incomplete. |
| `report` | object | Full HyperDRC JSON report ([report.schema.json](schema/report.schema.json)). |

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
| `op` | string | when known | `"hello"`, `"check"` or `"quit"`, when the request named one of these operations. |
| `exit_code` | integer | always | Always `1`. |
| `code` | string | always | Machine-readable error code (table below). |
| `error` | string | always | Nonempty human-readable description. |
| `supported_versions` | array of integers | `unsupported_version` only | List of protocol versions this server accepts (`[1]`). |

## 5. Error codes and session lifecycle

| `code` | When sent | Session behavior |
|---|---|---|
| `handshake_required` | First request has an `op` other than `"hello"`. | Server flushes reply and exits with status `1`. |
| `unsupported_version` | `hello` requests an integer version other than `1`. | Server flushes reply and exits with status `1`. |
| `invalid_request` | Invalid JSON, non-object JSON, missing or empty `op`, missing/extra fields, wrong field types, NUL in `input`, line over 65,536 bytes, or duplicate `hello`. | Before handshake: server exits with status `1`. After handshake: server clears cached board state and waits for the next request. |
| `unknown_op` | Unrecognized `op` string after handshake. | Server clears cached board state and waits for the next request. |
| `check_failed` | Board, project or rule file cannot be read or parsed, or another runtime error occurs during `check`. | Server clears cached board state and waits for the next request. |

### Closing the server

- **Clean shutdown:** Send `{"op":"quit"}` or close `stdin` (EOF). The server exits with
  status `0`.
- **Stream failure:** If writing to `stdout` fails or `stdin` enters a bad I/O state, the
  server exits with status `1`.
- **Watch mode note:** `--watch BOARD` has no `stdin` client and does not use the `hello`
  handshake. It streams one `{"exit_code":N,"report":{...}}` or `{"exit_code":1,"error":"..."}`
  line on `stdout` each time the board, project or custom rules change.

## 6. JSON Schemas

All schemas use JSON Schema Draft 2020-12:

- [docs/schema/report.schema.json](schema/report.schema.json) — HyperDRC JSON report
  (`--report` and `--serve` `check` replies).
- [docs/schema/serve-request.schema.json](schema/serve-request.schema.json) — `--serve`
  client requests (`hello`, `check`, `quit`).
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
