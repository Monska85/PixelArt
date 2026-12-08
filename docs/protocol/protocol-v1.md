# Command protocol, version 1

Status: **implemented** by the firmware (`src/protocol.cpp`) and the simulator.

This document specifies how a client (the command line tool, the web app, a test) talks to a PixelArt board: reading what is stored, uploading and downloading animations, playlists, schedules and play files, deleting them, and changing the board's settings. Why the protocol works this way is recorded in [ADR 0002](../adr/0002-command-protocol.md).

The protocol does not depend on the link. The board speaks it over its USB serial port and over a WebSocket on WiFi, and the simulator speaks it over a local WebSocket.

## Transports

### USB serial

The board reads requests from its USB serial port and writes replies to it. The same port also carries the board's log lines (`pixelart: ...`) and, in builds with the live mirror, one `@PX ...` line per frame. Protocol lines start with their own marker, so a client tells them apart without any switch or mode.

The link can lose or change bytes. The ESP32-C3's native USB serial has been seen dropping bytes in a long line just after boot. Every protocol line therefore carries a checksum, and the client repeats a request when its reply is missing or damaged (see [Retries](#retries)).

The board's USB serial driver keeps only 256 bytes in each direction unless told otherwise, and drops bytes when its buffer is full. The board sets a receive buffer of 4,096 bytes and a larger send buffer before it opens the port. A client follows two rules on this link:

- **Handshake first.** After opening the port, the client sends `info` and waits for its reply before it sends any long line. The board may still be starting.
- **Large buffers.** The client reads with a buffer of at least 8,192 bytes. In a browser, that means opening Web Serial with `bufferSize` set to 8,192 or more.

While an upload is in progress, the board pauses the live mirror (no `@PX` lines), so the long mirror lines do not compete with the upload.

Only one program can open the serial port at a time. A client and the serial monitor (`make monitor`) cannot run together.

### WebSocket (simulator)

The simulator serves the protocol with `--ws [PORT]`, default port 8765, in real-time runs only. It starts `tools/ws_bridge.py`, which serves the WebSocket and passes the lines to the simulator, so `--ws` needs Python with the `websockets` package, version 15 or later. It listens on `127.0.0.1` only and serves one client at a time; a second connection is refused with HTTP status 503, as soon as it sends its opening request, until the first one closes.

- Every WebSocket text message carries exactly one protocol line, with the same framing as on the serial port and without the final newline.
- The 1,024-byte [line limit](#limits) counts the whole message, after the simulator reassembles it from fragments. A longer message closes the connection with status 1009. A binary message closes it with status 1003. A text message that contains a newline closes it with status 1008, and one that is not valid UTF-8 closes it with status 1007.
- The simulator accepts the WebSocket handshake on any request path.
- The simulator sends only protocol lines over the WebSocket. Clients still ignore any line without the protocol marker, as on the serial port.
- A connection that does not complete its opening handshake within 5 seconds is closed, and the closing handshake waits at most 1 second for the client. A client that leaves more than 256 KiB of replies or pongs unread is disconnected. Requests the simulator has not read yet are buffered up to a limit, after which the connection is not read, so a client that sends faster than the simulator reads has to wait.
- **Origin check.** Any web page can open a WebSocket to `localhost`, so the simulator accepts a connection only when its `Origin` header is missing (command line clients), is `http://localhost` or `http://127.0.0.1` with any port, or is `https://monska85.github.io`. `--ws-origin ORIGIN`, which can be repeated, adds another one. Any other origin is refused with HTTP status 403. This keeps a website you happen to visit from rewriting the simulator's files.
- Any other invalid handshake (a wrong method, a missing or unsupported header) gets the HTTP status the `websockets` package gives under the WebSocket standard. Clients must not rely on the body of a refusal, 403 and 503 included. A refused connection is closed right after the HTTP response.
- Malformed frames during the closing handshake are handled as RFC 6455 says. When the simulator stops, the client is closed with status 1001.
- A client that completed the handshake keeps the single slot until it disconnects, even while it sends nothing, so the web app can stay connected while idle.
- `--ws-transport wifi` makes the WebSocket stand for the board's WiFi transport, to test the network login and the commands reserved for USB without a board: see [WiFi and updates](../board/wifi-and-updates-v1.md#simulator-and-tests). The default is `usb`, with the behavior described here.

Uploads and deletions through the simulator change its data folder (`data/` or the folder given with `--data`). `make data` writes the converted repository files there again.

### WebSocket (board over WiFi)

A board connected to WiFi serves the protocol on a WebSocket, with the framing of the simulator's WebSocket above: one line per text message, the same limits and close codes, one client at a time. Its address, the accepted origins, what differs from the simulator and the network login are specified in [WiFi and updates](../board/wifi-and-updates-v1.md#protocol-over-wifi). The board reserves a few commands for USB and answers them with `usb_only` over WiFi. With network login on, a WiFi client [authenticates](#authentication) first.

The WebSocket carries no checksum in its own right, but the lines keep theirs, and a client uses the same sequence numbers and retries as on the serial port. The board remembers the last reply of each transport separately, and forgets the one of the WiFi transport when a WiFi connection opens or closes, so a reply made for one client is never sent to the next.

## Lines

Every protocol message, in both directions, is one line:

```text
@PR <crc> <json>
```

- `@PR` followed by one space, at the very start of the line.
- `<crc>` is the CRC-32 of the `<json>` bytes, exactly as sent, written as 8 lowercase hexadecimal digits, followed by one space. The CRC is the common one used by zlib, PNG and Ethernet (polynomial `0x04C11DB7` reflected, initial value and final XOR `0xFFFFFFFF`). In Python it is `zlib.crc32(data)`.
- `<json>` is one JSON object in valid UTF-8, with no newline inside. It follows the same strict JSON rules as a file ([format specification](../format/pixelart-v1.md#files)): no comments, no single quotes, no unquoted keys, no control characters inside strings, no escaped surrogate that is not part of a pair, numbers only in the JSON forms, no U+0000 in a text, even written as `\u0000`, and nothing after the object.
- The line ends with `\n`. A `\r` just before the `\n` is ignored, so terminals that send `\r\n` work.

For example, the `info` request with sequence number 1:

```text
@PR 3c250228 {"seq":1,"cmd":"info"}
```

Every reply the board sends is valid UTF-8, whatever the files or the request contained. Text the board quotes from a stored file, an upload or a request (a list `name`, a diagnostic `where` or `message`, a message that names a field) is copied with every byte that is not part of a well-formed UTF-8 sequence replaced by U+FFFD, the replacement character, one for each such byte. Well-formed means the sequences of RFC 3629: no overlong forms, no surrogates and nothing above U+10FFFF. A control character in such a text (U+0001 to U+001F) is always written as a JSON escape (`\b`, `\f`, `\n`, `\r`, `\t` or `\u00XX`), never raw, so every reply follows the strict JSON rules above and the text arrives unchanged. A client can therefore always decode a reply, and a damaged file can always be listed and deleted.

The board ignores, without replying, every line that does not start with `@PR `. Log lines and typed noise therefore never run anything. The board writes every line it sends in one piece, so a protocol line never mixes with a log or mirror line.

The board answers with a `bad_frame` error, without `seq`, when a line starts with `@PR ` but:

- is longer than the line limit (the board drops the bytes up to the next newline);
- has a CRC that is not 8 lowercase hexadecimal digits, or that does not match the JSON;
- holds JSON that breaks the strict JSON rules above, is not an object, or nests deeper than 4 levels.

```text
@PR 15233999 {"ok":false,"error":"bad_frame","message":"checksum does not match"}
```

A client that gets `bad_frame` repeats its last request at once, without waiting for its timeout. A client throws away every line it receives with a bad CRC, as if it had never arrived.

A line from the board with no `seq` and an `event` field is an event: a message the board sends on its own. Version 1 defines no events. Clients ignore events they do not know, so later versions can add them.

## Requests and replies

A request is a JSON object with:

| Field | Type    | Meaning                                                                                                 |
| ----- | ------- | ------------------------------------------------------------------------------------------------------- |
| `seq` | integer | Sequence number chosen by the client, from 0 to 4,294,967,295. A new request takes a new number.        |
| `cmd` | string  | The command, see [Commands](#commands).                                                                 |
| ...   |         | The command's own fields. A field the command does not define is an error (`bad_request`), not ignored. |

The board answers every well-formed request with exactly one reply, in order. A reply is a JSON object with:

| Field         | Type    | Meaning                                                                                  |
| ------------- | ------- | ---------------------------------------------------------------------------------------- |
| `seq`         | integer | The request's `seq`. Missing only in a `bad_frame` reply.                                |
| `ok`          | boolean | `true` when the command succeeded.                                                       |
| `error`       | string  | Only when `ok` is `false`: the [error code](#errors).                                    |
| `message`     | string  | Only when `ok` is `false`: a short explanation for people. Clients do not parse it.      |
| `diagnostics` | array   | Only for `invalid_file`: the engine's [diagnostics](#diagnostics) for the rejected file. |
| `expected`    | integer | Only for `bad_offset`: the offset the board expects next.                                |
| ...           |         | On success, the command's own fields.                                                    |

Clients ignore reply fields they do not know, so later firmware can add fields without breaking them.

A request without a `seq` that is a valid integer, or without a `cmd` string, is answered with `bad_request` and no `seq`.

### Retries

A request or its reply can be lost on the link. The client waits for the reply with a timeout (the command line tool waits 2 seconds, and 10 seconds for `put_end` and `delete_all`) and then sends the same request again, with the same `seq`, up to 5 times in all.

The board remembers its last reply on each transport, USB and WiFi, with the `seq` and the CRC of the request it answered; a request on one transport never replaces the reply remembered for the other. When a request arrives with the same `seq` and the same CRC as the last request on its transport, the board sends that reply again without running the command a second time. A file is therefore never committed twice. A request with the same `seq` but a different CRC is a new request and runs normally. The board forgets both replies when it restarts, and the WiFi one also when a WiFi connection opens or closes (see [WebSocket](#websocket-board-over-wifi)); `info.boot_id` lets a client notice a restart.

A `bad_frame` reply does not change the remembered reply.

A client keeps one request in flight. It sends the next request only after the reply to the first one, or after it gave up on it. It accepts only the reply whose `seq` equals the request in flight and discards any other reply. A late duplicate caused by a retry is such a reply.

### Diagnostics

Each diagnostic is an object with the fields of the engine's validation messages, described in [`pixelart-v1.md`](../format/pixelart-v1.md#validation):

| Field      | Meaning                                                                    |
| ---------- | -------------------------------------------------------------------------- |
| `severity` | `error` or `warning`.                                                      |
| `code`     | The error or warning code, for example `unknown_color`.                    |
| `where`    | The place of the problem, for example `sprites.tree.points[12]`, or empty. |
| `message`  | A short explanation for people.                                            |

A file has at most 32 diagnostics, as the format specifications require. The board cuts `where` and `message` after 160 characters, or sooner when the text would take more than 192 bytes once written in JSON, never inside a character, so a reply with 32 diagnostics stays under 16 KiB.

## Commands

Every command that names a file uses two fields:

- `kind`: `animation`, `playlist`, `schedule`, `schedule_v2` or `play`. Any other value is `invalid_kind`. A board whose firmware is older than schedules answers `invalid_kind` to `schedule`, and its `info` has no `formats.schedule`. A board whose firmware is older than the play file answers `invalid_kind` to `play`, and its `info` has no `formats.play`. A board without format 2 support answers `invalid_kind` to `schedule_v2` and has no `formats.schedule_v2`.
- `id`: the file ID, with the rule of the [format](../format/pixelart-v1.md#files): lowercase letters, digits, `_` and `-`, starting with a letter or digit, at most 32 characters. Any other value is `invalid_id`.

The board builds the path itself, `/animations/<id>.json`, `/playlists/<id>.json`, `/schedules/<id>.json`, `/schedules-v2/<id>.json` or `/play/<id>.json`. A client never sends a path.

### `info`

What the board is and what it supports. No fields.

```text
@PR 3c250228 {"seq":1,"cmd":"info"}
@PR bd456dde {"seq":1,"ok":true,"protocol":1,"firmware":"1.2.0","board":"esp32c3","boot_id":2864434397,"formats":{"animation":["pixelart/1"],"playlist":["pixelart-playlist/1"],"schedule":["pixelart-schedule/1"],"play":["pixelart-play/1"]},"canvas":{"width":16,"height":16},"storage":{"total":983040,"used":180224},"memory":{"free":182340,"largest":110580},"limits":{"line":1024,"chunk":512,"page":8,"animation":65536,"playlist":16384,"schedule":16384,"play":1024}}
```

| Field      | Meaning                                                                                                                                                                                                       |
| ---------- | ------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| `protocol` | The protocol version, `1`. A client reads it before anything else, see [Versions](#versions).                                                                                                                 |
| `firmware` | The firmware version, see [Firmware version](#firmware-version).                                                                                                                                              |
| `board`    | The build: `esp32c3`, `esp32`, `esp32s3`, or `simulator`.                                                                                                                                                     |
| `boot_id`  | A random number from 0 to 4,294,967,295, chosen at every start. A change means the board restarted: any upload in progress is gone.                                                                           |
| `formats`  | The file format versions the board plays: `animation`, `playlist`, `schedule`, `schedule_v2` and `play` when supported.                                                                                       |
| `canvas`   | The matrix size.                                                                                                                                                                                              |
| `storage`  | `total` and `used` bytes of the file system that holds animations, playlists, schedules and play files.                                                                                                       |
| `memory`   | `free` bytes of memory and the `largest` block that can be allocated, for diagnosis. The simulator reports `0` for both, and `0` for both means the memory was not measured.                                  |
| `limits`   | `line`: longest line the board reads; `chunk`: most bytes in one chunk; `page`: most entries in one `list` reply; `animation`, `playlist`, `schedule`, `schedule_v2` and `play`: largest file when supported. |

Clients take the limits from `info` instead of assuming the values of this document.

`formats.schedule` and `limits.schedule` were added with [schedules](../format/schedule-v1.md), together with the `schedule` kind, the `play`, `playlists`, `time_sync_hours` and `ntp_server` settings and `status.play`. A board without `formats.schedule` knows none of them, and a client offers them only to a board that reports `formats.schedule`.

`formats.play` and `limits.play` were added with the [play file](../format/play-v1.md), together with the `play` kind and `status.play.server_choice`. A client offers the play file only to a board that reports `formats.play`.

`formats.schedule_v2` and `limits.schedule_v2` advertise [schedule format 2](../format/schedule-v2.md). A client offers the `schedule_v2` kind only to a board that reports it.

### `list`

The stored files of one kind, sorted by ID in byte order, one page at a time.

| Field   | Required | Meaning                                                             |
| ------- | -------- | ------------------------------------------------------------------- |
| `kind`  | yes      | `animation`, `playlist`, `schedule`, `schedule_v2` or `play`.       |
| `after` | no       | An ID. The page starts with the first file whose ID sorts after it. |

The reply holds `kind`, `entries` (at most 8) and `more`, which is `true` when files remain after the last entry. The client asks for the next page with `after` set to the last ID it received. `after` does not have to name an existing file, but it must follow the ID rule, and a value that is not text, `null` included, is `bad_request`. While an update holds the memory for more than 2 seconds, the board answers `out_of_memory`, over USB as over WiFi, and the client asks again later.

Each entry has:

| Field     | Meaning                                                                                          |
| --------- | ------------------------------------------------------------------------------------------------ |
| `id`      | The file ID.                                                                                     |
| `size`    | Size in bytes, `0` when the board cannot read it (see below).                                    |
| `sha256`  | SHA-256 of the file, 64 lowercase hexadecimal digits.                                            |
| `name`    | Files that have one: the `name` field of the file, at most 128 characters. A play file has none. |
| `version` | Animations only: the `version` field of the file, `1` when the file has none.                    |

Only files whose name is a valid ID followed by `.json` are listed. The `name` is cut after 128 characters, never inside a character, and any bytes that are not valid UTF-8 are replaced as described under [Lines](#lines) before it is cut. `name` and `version` are left out when the board cannot read them from the file, for example because the file is not valid JSON; such a file is still listed, so a client can see it and delete it. A file whose content cannot be read at all has no `sha256` either. A file whose size the board cannot read is still listed, with `size` `0` and no `sha256`, `name` or `version`. An empty file has `size` `0` too, but always with a `sha256`, so a client takes `size` `0` without `sha256` as an unknown size: it counts no space for the stored copy. `delete` and `delete_all` remove such a file when the board can still reach it; otherwise `delete` answers `not_found`, `delete_all` may count the file as removed while it stays, and the file stays until the file system is repaired or formatted. Older firmware left `size` out of such an entry.

```text
@PR 88f98d70 {"seq":5,"cmd":"list","kind":"animation"}
@PR 19cac38c {"seq":5,"ok":true,"kind":"animation","entries":[{"id":"dot","size":147,"sha256":"3c878c7d9776ae2066e60d164ef9d7f3d245fd1a844ba99d76ce31162d8fb225","name":"Dot","version":1}],"more":false}
```

### `get`

Reads part of a stored file. Reads are independent of each other, so a client repeats a lost read by sending it again.

| Field    | Required | Meaning                                                       |
| -------- | -------- | ------------------------------------------------------------- |
| `kind`   | yes      | `animation`, `playlist`, `schedule`, `schedule_v2` or `play`. |
| `id`     | yes      | The file ID.                                                  |
| `offset` | yes      | First byte to read, from 0 to the file size.                  |
| `length` | yes      | Bytes to read, from 1 to the chunk limit (512).               |

The reply holds `size` (the whole file), `offset`, and `data`: the bytes read, in standard base64 with padding. Fewer bytes than `length` come back at the end of the file, and none (`"data":""`) when `offset` equals the size. An `offset` past the end of the file is `bad_request`.

A file can change between two reads. A client that needs a consistent copy compares the SHA-256 of what it read with the one `list` reports.

### `put_begin`, `put_chunk`, `put_end`, `put_abort`

Upload one animation, playlist, schedule or play file, replacing the stored file with the same ID, if any. See [Uploads](#uploads) for the whole sequence. While an upload is in progress, the four commands over the other transport than the one that began it are answered `busy`.

`put_begin` starts an upload:

| Field    | Required | Meaning                                                           |
| -------- | -------- | ----------------------------------------------------------------- |
| `kind`   | yes      | `animation`, `playlist`, `schedule`, `schedule_v2` or `play`.     |
| `id`     | yes      | The file ID.                                                      |
| `size`   | yes      | Size of the whole file in bytes, from 1 to the limit of its kind. |
| `sha256` | yes      | SHA-256 of the whole file, 64 lowercase hexadecimal digits.       |

The reply on success holds nothing else.

`put_chunk` sends the next part of the file:

| Field    | Required | Meaning                                                                                   |
| -------- | -------- | ----------------------------------------------------------------------------------------- |
| `offset` | yes      | Position of these bytes in the file, see [Uploads](#uploads).                             |
| `data`   | yes      | The bytes, in standard base64 with padding: from 1 to the chunk limit (512) once decoded. |

The reply on success holds `received`, the number of bytes received so far.

`put_end` finishes the upload. It has no fields. The reply on success holds `warnings`, the engine's warnings for the new file (possibly empty).

`put_abort` cancels the upload in progress and removes the temporary file. It has no fields, and it succeeds even when no upload is in progress. It is `busy` when the upload in progress belongs to the other transport.

### `delete`

Removes a stored file. Fields `kind` and `id`. A missing file is `not_found`.

Deleting a playlist the board plays, or a schedule it uses, is allowed: the board chooses what to play again and skips the missing playlist, or falls back when the schedule is missing, as [How the board chooses what to play](../format/playlist-v1.md#how-the-board-chooses-what-to-play) describes.

### `delete_all`

Removes every play file, format 1 and format 2 schedule, playlist and animation, and, when asked, puts the settings back to their defaults. It has one optional field, `settings`: `true` or `false`, `false` when it is left out. Any other value, `null` included, is `bad_request`, and nothing changes.

With `settings: true`, the board first queues the erase of the WiFi network (see below). Then it cancels an upload in progress, over either transport, and removes its temporary file. It also stops an installation of animations, playlists, schedules and play files that is running or was asked for with `update_install`, so that the files it removes are not stored again: the file being downloaded is discarded, the files not yet stored are skipped, and the files the last check found are forgotten, so `update.files` and `update.failed_files` are 0 and `update.state` is `idle` at once. A stopped installation counts no failure and sets no `last_result`: it stays what it was. A new `update_check` finds the files again. An installation of firmware is not touched. Then it removes every file in `/play`, then every file in `/schedules`, then every file in `/playlists`, then every file in `/animations`, including files whose names are not valid IDs, so a damaged file can always be cleared.

Without `settings` (or with `false`) the settings and the power protection record do not change: `play`, `playlists`, `schedule` and `playlist` keep their values. The play file is a file like the others, so it is removed too and the board has no server choice until a play file is stored again. The board falls back as its rules say when a schedule is missing, skips the missing playlists until they are stored again, and shows its built-in "no animations" image while there is nothing to play.

With `settings: true`, once every file is removed, the board clears its [power protection record](../board/power-protection-v1.md#clearing) as `power_reset` does, and every setting goes back to its default in the [settings tables](#settings_get-settings_set): brightness `100`, play `auto`, playlists `["default"]`, schedule `default`, playlist `default`, and the defaults of the update, time, power and login settings. When the power record cannot be cleared, the reply is `storage_error`, the files stay removed and the settings do not change; sending the command again finishes the reset. The board asks the network task to erase the stored WiFi network, as `wifi_forget` does, before it cancels an upload or removes anything: when it cannot hand that request over, the answer is `busy`, nothing has changed, and the client repeats the command. Once every file is removed, a new token is made as by `token_regenerate` (and a new certificate as by `cert_regenerate`, where it exists). With `settings: true`, `delete_all` works over USB only; over WiFi it is `usb_only` and removes nothing. Without it, `delete_all` works over WiFi too. The playlist settings take their defaults even though no playlist `default` is stored, which `settings_set` refuses. Saving follows the all or nothing rule of `settings_set`.

The reply on success holds `play`, `schedules_v2`, `schedules`, `playlists` and `animations`, the number of files removed from each folder, and with `settings: true` also `settings`, with every setting after the reset, as `settings_get` gives them. When a file cannot be removed, the board stops and replies `storage_error`; the files removed before it stay removed, the settings do not change, and sending `delete_all` again removes the rest. With `settings: true`, the erase of the stored WiFi network has been requested by then, since that request goes first, and may still be pending, as for `wifi_forget`. When every file is removed but the settings cannot be saved, the reply is `storage_error` too: the files stay removed and the settings are as they were, except when the settings memory fails twice, as for `settings_set`, and the message says the settings may be partly changed. Sending `delete_all` with `settings: true` again, as a new request, finishes the reset; the client can also read the settings with `settings_get`.

A board whose firmware is older than this field answers `bad_request` to `settings`, since a field the command does not define is an error, and removes nothing. A board whose firmware is older than schedules has no `/schedules` and leaves `schedules` out of the reply, a board older than format 2 has no `/schedules-v2` and leaves `schedules_v2` out, and a board older than the play file has no `/play` and leaves `play` out.

```text
> {"seq":12,"cmd":"delete_all"}
< {"seq":12,"ok":true,"play":1,"schedules":1,"playlists":1,"animations":30}
> {"seq":13,"cmd":"delete_all","settings":true}
< {"seq":13,"ok":true,"play":0,"schedules":0,"playlists":0,"animations":0,"settings":{"brightness":100,"play":"auto","playlists":["default"],"schedule":"default","playlist":"default",...}}
```

Removing many files takes time on the board, so the frame being waited for can be shown late, as for other slow commands (see [Playback while commands run](#playback-while-commands-run)).

### `settings_get`, `settings_set`

The board's settings. They live in the board's settings memory (NVS), not with the animations, so uploading or deleting files never changes them; only `delete_all` with `settings: true` puts them back to their defaults. The simulator keeps them in memory for the length of a run.

| Setting      | Type    | Default       | Meaning                                                                                                                                                                                                                                |
| ------------ | ------- | ------------- | -------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| `brightness` | integer | `100`         | LED brightness, from 0 (off) to 255. It is the limit: the playing animation can lower it with its own `brightness` ([format](../format/pixelart-v1.md#brightness)), never raise it.                                                    |
| `play`       | string  | see below     | What the board plays: `auto` (Automatic, what the [play file](../format/play-v1.md) `/play/default.json` says: the server choice), `playlists` (My choice, the `playlists` setting) or `schedule` (My choice, the `schedule` setting). |
| `playlists`  | array   | `["default"]` | The user's playlists, 1 to 8 playlist IDs, no ID twice, each one stored when it is set. The board plays them when `play` is `playlists`, and keeps them while another mode is active.                                                  |
| `schedule`   | string  | `default`     | The user's [schedule](../format/schedule-v1.md): an ID, stored when it is set. The board plays it when `play` is `schedule`, and keeps it while another mode is active.                                                                |
| `playlist`   | string  | `default`     | The active playlist as a client older than `play` sees it: `default` while `play` is `auto` or `schedule`, otherwise the first of `playlists`. See [Older clients](#older-clients).                                                    |

How the board turns these settings into what it plays is specified in [How the board chooses what to play](../format/playlist-v1.md#how-the-board-chooses-what-to-play).

The board also has these settings, specified in [WiFi and updates](../board/wifi-and-updates-v1.md):

| Setting             | Type    | Default                            | Values                                                                                      |
| ------------------- | ------- | ---------------------------------- | ------------------------------------------------------------------------------------------- |
| `wifi_power`        | string  | `auto`                             | `auto`, `8.5`, `11`, `13`, `15`, `17`, `18.5`, `19.5`.                                      |
| `update_mode`       | string  | `automatic`                        | `off`, `notify`, `automatic`.                                                               |
| `update_firmware`   | boolean | `true`                             | `true` or `false`.                                                                          |
| `update_animations` | boolean | `true`                             | `true` or `false`.                                                                          |
| `check_hours`       | integer | `6`                                | 1 to 168.                                                                                   |
| `install_start`     | integer | `0`                                | 0 to 1,439, minutes after midnight.                                                         |
| `install_end`       | integer | `0`                                | 0 to 1,439. Equal to `install_start`: the whole day.                                        |
| `timezone`          | string  | `UTC0`                             | A POSIX TZ string, 1 to 64 printable ASCII characters.                                      |
| `time_sync_hours`   | integer | `6`                                | 1 to 168: hours between two requests for the time.                                          |
| `ntp_server`        | string  | `pool.ntp.org`                     | A host name or IPv4 address, 1 to 64 characters: letters, digits, `.` and `-`.              |
| `animation_source`  | string  | `<site>manifest.json` of the build | An `https://` or `http://` URL with a host, no user information, at most 512 characters.    |
| `network_login`     | boolean | `false`                            | `true` or `false`: whether WiFi clients must [authenticate](#authentication).               |
| `token`             | string  | made at first start                | Read only: 16 characters from `a-z` and `0-9`. See [`token_regenerate`](#token_regenerate). |

`<site>` is the site address the firmware was built with, `https://monska85.github.io/PixelArt/` for the project's own build ([site address](../board/wifi-and-updates-v1.md#site-address)), so a fork's boards update from the fork's release without a setting.

`settings_get` over USB includes `token`; over WiFi it leaves it out. `settings_set` with `token` is `bad_request`. A value that breaks the rules of its row is `bad_request`.

A client sends in `settings_set` only the settings it changes, as the web app does. A `settings_set` that sets every setting to its longest value no longer fits in one request line: 8 playlist IDs of 32 characters, a schedule ID of 32 characters, a 64 character `ntp_server`, a 64 character time zone and a 512 character `animation_source` together take more than the 1,024 bytes of the [line limit](#limits). The settings that existed before `play` still fit together: set to their longest values (a 32 character playlist ID, a 64 character time zone and a 512 character `animation_source`), they make a line of 903 bytes.

`settings_get` has no fields. Its reply holds `settings`, an object with every setting.

`settings_set` has one optional field per setting, and at least one of them. The board checks every field before changing anything: a value out of range or of the wrong type, `null` included, is `bad_request`, a `playlist` that does not follow the ID rule, a `schedule` that does not, or an ID of `playlists` that does not, is `invalid_id`, and a `playlist`, a `schedule`, or an ID of `playlists`, that is not stored is `not_found`. A `schedule` that is not text, `null` included, is `bad_request`. A `playlists` that is not an array, is empty, has more than 8 IDs, names an ID twice or holds a value that is not text is `bad_request`. Once every field is valid, the board checks that a `playlist` sent with `play` or `playlists` agrees with them (see [Older clients](#older-clients)); when it does not, the reply is `bad_request`. If a setting cannot be saved, the reply is `storage_error` and no setting has changed. The one exception is a settings memory that fails twice: when a setting cannot be saved and one saved before it cannot be put back either, the reply is `storage_error` with a message that the settings may be partly changed, and the client reads them again with `settings_get`. On success the reply holds `settings`, with every setting after the change.

```text
> {"seq":9,"cmd":"settings_set","brightness":40}
< {"seq":9,"ok":true,"settings":{"brightness":40,"play":"auto","playlists":["default"],"playlist":"default",...}}
> {"seq":10,"cmd":"settings_set","play":"playlists","playlists":["halloween","christmas"]}
< {"seq":10,"ok":true,"settings":{"brightness":40,"play":"playlists","playlists":["halloween","christmas"],"playlist":"halloween",...}}
```

(These examples and the later ones show the JSON only, and `...` stands for the other settings. On the link, each one is a full `@PR <crc> <json>` line.)

`play` sent without `playlists` keeps the stored `playlists`, and sent without `schedule` keeps the stored `schedule`: `play: "playlists"` plays the list, `play: "schedule"` plays the schedule, even when that schedule is not stored on the board (a schedule deleted after it was set, or never uploaded: the board then falls back as [How the board chooses what to play](../format/playlist-v1.md#how-the-board-chooses-what-to-play) says), and `play: "auto"` keeps both for later. `playlists` or `schedule` sent without `play` replaces that setting and leaves `play` as it was, so a board in Automatic keeps following the release. The stored `schedule` is written only once it is set: a board that never set it reads `default`.

A playlist can be deleted after it was set in `playlists`. The board then skips it, as for any missing playlist, and the setting keeps it, so `settings_get` still reports it and uploading the playlist again makes the board play it again. The same holds for a `playlist` set by an older client, and for a `schedule` that is deleted after it was set: the board falls back, and the setting keeps it.

`time_sync_hours` and `ntp_server` change only when and where the board asks for the time ([Time](../board/wifi-and-updates-v1.md#time)). A change of `ntp_server` makes the board ask the new server, and a change of `time_sync_hours` counts the next request from the last answer, both only while the board needs the time.

#### Older clients

A client written before `play` knows only `playlist`, and every older firmware plays the playlist that `playlist` names. The board keeps both working:

- **No stored `play`.** The board stores `play` and `playlists` only once one of them is set, and then stores both. A board without them (one upgraded from an older firmware, a new board, a board after a settings reset) reads `play` as `auto` when the stored `playlist` is `default` and as `playlists` otherwise, and `playlists` as `[playlist]`. Nothing is written when the board is upgraded: a board on `default` becomes Automatic, and a board on another playlist keeps playing it as My choice, Playlists.
- **What `playlist` reports.** `playlist` is always `default` while `play` is `auto` or `schedule`, and the first of `playlists` otherwise. The board keeps its stored `playlist` equal to that value, so a firmware rolled back to an older version plays `default` for a board in Automatic or on My choice, Schedule, and the first of the user's playlists for a board on My choice, Playlists.
- **`playlist` alone.** A `settings_set` with `playlist` and without `play`, `playlists` or `schedule` sets `playlists` to `[playlist]`, and `play` to `auto` when the value is `default`, `playlists` otherwise. An older client's choice of the active playlist therefore keeps working, its `default` means Automatic, and it switches a board on My choice, Schedule to My choice, Playlists. The `schedule` setting is kept. The playlist must be stored, as before (`not_found`).
- **`playlist` with `play`, `playlists` or `schedule`.** The value must agree with the settings after the change: `default` when `play` ends up `auto` or `schedule`, otherwise the first of `playlists`. Any other value is `bad_request`, and nothing changes.

`delete_all` with `settings: true` puts `play` back to `auto`, `playlists` to `["default"]` and `schedule` to `default`, as for a board that never stored them.

### `status`

The board's WiFi, time, play, update and power state, specified in [WiFi and updates](../board/wifi-and-updates-v1.md), for `play` in [How the board chooses what to play](../format/playlist-v1.md#how-the-board-chooses-what-to-play), and for `power` in [Power protection](../board/power-protection-v1.md). No fields.

```text
> {"seq":20,"cmd":"status"}
< {"seq":20,"ok":true,"wifi":{"state":"connected","ip":"192.168.1.42","rssi":-58,"power":"19.5","power_reduced":false,"hostname":"pixelart-118c","ssid":"Example Home WiFi"},"time":{"known":true},"play":{"mode":"auto","source":"server","schedule":"seasons","reason":"schedule","entry":1,"playlists":["christmas"],"playing":"christmas","server_choice":{"schedule":"seasons"}},"update":{"state":"idle","progress":0,"last_check":1200,"last_result":"ok","last_detail":null,"failed_files":0,"firmware":"1.3.0","files":3,"last_install":{"result":"updated","from":"1.2.0","to":"1.3.0"}},"power":{"brownouts":0,"limit_active":false,"limit_ma":null,"at_floor":false,"scale":100,"last_brownout":null,"resets":["power_on","software"]}}
```

| Field                 | Meaning                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                 |
| --------------------- | ------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| `wifi.state`          | `not_configured`, `connecting`, `connected`, `network_not_found`, `wrong_password`, `no_address` or `disconnected`.                                                                                                                                                                                                                                                                                                                                                                                                                                     |
| `wifi.ip`             | The board's IPv4 address, or `null` without one.                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                        |
| `wifi.rssi`           | Signal strength in dBm, or `null` when not joined.                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                      |
| `wifi.power`          | The transmit power in use, one of the fixed values of `wifi_power`.                                                                                                                                                                                                                                                                                                                                                                                                                                                                                     |
| `wifi.power_reduced`  | `true` when the board fell back to 8.5 dBm.                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                             |
| `wifi.hostname`       | `pixelart-XXXX`, also its mDNS name without `.local`.                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                   |
| `wifi.ssid`           | The name of the stored network, text, or `null` when none is stored (`not_configured`). It is the name as stored, up to 32 bytes; bytes that are not valid UTF-8 are sent as U+FFFD, one for each byte that is not part of a well-formed sequence. See the note below.                                                                                                                                                                                                                                                                                  |
| `time.known`          | Whether the board knows the time. It asks for it only when it needs it: when the list it plays comes from a schedule, whatever the source, or when the updates are not `off` and the install window is narrower than the whole day ([Time](../board/wifi-and-updates-v1.md#time)).                                                                                                                                                                                                                                                                      |
| `play.mode`           | The `play` setting the list was chosen for: `auto`, `playlists` or `schedule`. While an update connection holds the memory, every `play` field reflects the last choice made (see below).                                                                                                                                                                                                                                                                                                                                                               |
| `play.source`         | Where the list comes from: `server` (Automatic follows the server choice), `playlists` (My choice, Playlists), `schedule` (My choice, Schedule) or `fallback` (the board's own rule, when Automatic has no usable server choice or My choice, Schedule names a schedule the board does not have).                                                                                                                                                                                                                                                       |
| `play.schedule`       | The ID of the schedule the list comes from, or `null` when no schedule is used (My choice, Playlists, a server list, or the board's own rule without a schedule `default`).                                                                                                                                                                                                                                                                                                                                                                             |
| `play.reason`         | Why the board plays `play.playlists`: `playlists` for a list of playlists, the user's or the server's; `schedule` when an entry of the schedule won; `fallback` when the date is known and no entry matched, or when every playlist of the winning entry was skipped; `no_time` with a schedule while the date is not known; `no_schedule` when the board's own rule finds no valid schedule `default`.                                                                                                                                                 |
| `play.entry`          | The 0-based index of the winning entry in the schedule's `entries`, or `null` when no entry won. With `fallback` it is the winning entry whose playlists were all skipped, or `null` when no entry matched.                                                                                                                                                                                                                                                                                                                                             |
| `play.playlists`      | The list the board plays, as [How the board chooses what to play](../format/playlist-v1.md#how-the-board-chooses-what-to-play) computes it: the `playlists` setting, the server's list, the winning entry's playlists, the schedule's `fallback`, or `["default"]` when the list falls back that far.                                                                                                                                                                                                                                                   |
| `play.playing`        | The ID of the playlist the board plays, or the one it will start when the current animation ends; `null` when it plays every animation or shows its "no animations" image.                                                                                                                                                                                                                                                                                                                                                                              |
| `play.server_choice`  | The `default` of the valid `/play/default.json`, `{"schedule": "<id>"}` or `{"playlists": ["<id>", ...]}`, or `null` when the file is missing or invalid. Reported in every mode.                                                                                                                                                                                                                                                                                                                                                                       |
| `update.state`        | `idle`, `checking`, `downloading`, `installing` or `waiting_for_time`.                                                                                                                                                                                                                                                                                                                                                                                                                                                                                  |
| `update.progress`     | From 0 to 100 while downloading or installing, `0` otherwise.                                                                                                                                                                                                                                                                                                                                                                                                                                                                                           |
| `update.last_check`   | Seconds since the last check ended, or `null` when none ended since the board started.                                                                                                                                                                                                                                                                                                                                                                                                                                                                  |
| `update.last_result`  | `ok`, or the [update error](#update-errors) of the last check or installation; `null` before the first one.                                                                                                                                                                                                                                                                                                                                                                                                                                             |
| `update.last_detail`  | `no_release` when the last check failed because a manifest request was answered 404 (`last_result` is then `http_error`), `null` otherwise, and before the first check. See [update errors](#update-errors).                                                                                                                                                                                                                                                                                                                                            |
| `update.failed_files` | How many files (animations, playlists, schedules and play files) failed in the last animation update.                                                                                                                                                                                                                                                                                                                                                                                                                                                   |
| `update.firmware`     | The firmware version the last check found for this board, newer than the running one, or `null`. A version on the skip list is reported too: `last_install` then says `rolled_back` with the same `to`, and only `update_install` with `force` installs it.                                                                                                                                                                                                                                                                                             |
| `update.files`        | How many animations, playlists, schedules and play files would be added or replaced, as the last check found them. A check starts from 0, so it is 0 after a check that could not read the manifest at `animation_source`.                                                                                                                                                                                                                                                                                                                              |
| `update.last_install` | `null`, or the last firmware installation: `result` (`updated` or `rolled_back`), `from` and `to` (versions). A firmware on its trial boot has not confirmed itself yet: it reports the installation before it, and `updated` once it has confirmed itself, normally at its first frame. When storing that it booted or marking itself valid fails, the confirmation waits and is tried again (see the [updates specification](../board/wifi-and-updates-v1.md#rollback)); a restart before it rolls the installation back.                             |
| `power.brownouts`     | How many of the reasons in `power.resets` are `brownout`, from 0 to 10.                                                                                                                                                                                                                                                                                                                                                                                                                                                                                 |
| `power.limit_active`  | `true` while the current limit is on.                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                   |
| `power.limit_ma`      | The current limit in milliamperes, a whole number of at least 300, or `null` while the limit is off.                                                                                                                                                                                                                                                                                                                                                                                                                                                    |
| `power.at_floor`      | `true` when the limit is on and has reached its floor, 300 mA; `false` otherwise.                                                                                                                                                                                                                                                                                                                                                                                                                                                                       |
| `power.scale`         | The power scale of the animation playing now, a whole percentage from 1 to 100. It is 100 while the limit is off, when the animation fits the limit, and while no animation plays.                                                                                                                                                                                                                                                                                                                                                                      |
| `power.last_brownout` | `null` when the board has recorded no brownout since its record was last cleared, otherwise an object: `animation`, the ID of the animation that was playing, or `null` when unknown; `frame`, the number of its frame that was on the matrix, from 0 (the frame numbering of [Current estimate](../board/power-protection-v1.md#current-estimate)), or `null` when unknown; `date`, the local date of the start that recorded it, `YYYY-MM-DD`, or `null` when the board did not know the time. `animation` and `frame` are both known or both `null`. |
| `power.resets`        | The reasons of the board's last starts, oldest first, at most 10: `brownout`, `power_on`, `software`, `panic`, `watchdog`, `deep_sleep` or `other`. The last one is the reason of the running start. It is empty right after the record was cleared.                                                                                                                                                                                                                                                                                                    |

`status.power` is reported by a board with [power protection](../board/power-protection-v1.md), and by the simulator. A client offers the power protection only to a board that reports it, and does nothing else differently for a board that does not. A client reads `status.power` with these rules, so later firmware can extend it:

- It ignores fields of `status.power` and of `last_brownout` it does not know.
- It shows a reason in `resets` that it does not know as `other`, and never refuses the object for it.
- It checks every field it uses against the types and ranges of the table: a field that is missing or out of its range (`limit_ma` `null` while `limit_active` is `true`, or not `null` while it is `false`, `at_floor` `true` while the limit is off or above 300 mA, or `false` while it is on at 300 mA, `scale` outside 1 to 100, `brownouts` above 10, `resets` longer than 10, a `date` that is not a real date) makes it treat `status.power` as absent.

The board reports the name of the stored network in `wifi.ssid` and never the password, over any transport. Over WiFi, `status` is a command like the others: with `network_login` on, a client that has not logged in gets `unauthorized`, so only a logged in client is sent the name, and with it off every client is. The simulator reports `connected`, the address `127.0.0.1`, `rssi` `-50`, the hostname `pixelart-sim` and the name `PixelArt Simulator`, and keeps reporting them after `wifi_forget`: it has no stored network to erase, and a `null` name next to `connected` would break the rule above. Its `wifi.power` follows the `wifi_power` setting (`19.5` for `auto`), and `time.known` is `false` unless the simulator was given a time with `--update-time` or a date with `--date` ([Simulator and tests](../board/wifi-and-updates-v1.md#simulator-and-tests)).

`status.play` reports the newest list at once, also while the animation that was playing finishes: a new list takes effect only when that animation ends. `status` never waits for the memory: while an update connection holds it, the board cannot read its files to choose, and `status.play` reports the last choice made, and the newest one once the connection ends. The board makes its first choice at boot, before it connects to the network. When it cannot read its files then, `status.play` reports `source` `playlists`, the reason `playlists` and the `playlists` setting for My choice, Playlists; for Automatic and for My choice, Schedule it reports `source` `fallback`, the reason `no_schedule`, `["default"]` and `schedule` `null`. `entry` and `playing` are `null` in every case. A client older than `play` ignores the field, as it ignores every reply field it does not know.

#### Update errors

| Code                | Meaning                                                                                |
| ------------------- | -------------------------------------------------------------------------------------- |
| `network_error`     | The server could not be reached, or the connection dropped.                            |
| `tls_error`         | The server's certificate could not be checked.                                         |
| `http_error`        | The server answered with a status other than 200.                                      |
| `bad_manifest`      | The manifest is too large, not strict JSON, of another format, or incomplete.          |
| `checksum_mismatch` | A downloaded file differs from the manifest's size or SHA-256.                         |
| `invalid_file`      | A downloaded animation, playlist, schedule or play file fails the engine's validation. |
| `no_space`          | Not enough free space for a file.                                                      |
| `out_of_memory`     | Not enough free memory for the connection, the manifest or the validation.             |
| `storage_error`     | The file system failed.                                                                |
| `flash_error`       | The firmware slot could not be written, or the image is larger than the slot.          |

An `http_error` has a detail when the request that failed was for a manifest (the animation source or the firmware manifest) and the server answered 404, after any redirects: `status` then reports `update.last_detail` as `no_release`, meaning that no release is published at that address yet. A file (an animation, a playlist or a firmware) that is answered 404, and every other status of a manifest, is an `http_error` with `last_detail` `null`. The detail belongs to the last result: the next check or installation replaces it, and a success clears it. The simulator answers 404 for a manifest that its `--update-source` folder does not have, and for a file the folder does not have it answers a plain `http_error`.

### `update_check`

Starts a check at once, in the background. No fields. The reply comes before the check ends; `status` follows it.

It is `updates_off` when `update_mode` is `off` or both `update_firmware` and `update_animations` are `false`, `no_network` when the board is not connected, and `busy` when a check or an installation is running. The board tests them in this order. While the board has not settled its last boot (it cannot read the record of its installations, has not stored a rollback, or has not cleared the mark of the slot it rolled back from), a check finds no firmware: `update.firmware` stays `null` and `update_install` for `firmware` answers `nothing_to_install`. The board retries every two seconds, and a check made after it has settled finds the firmware as usual.

### `update_install`

Installs what the last check found, at once, ignoring the install window. The reply comes before the installation ends.

| Field    | Required | Meaning                                                                                    |
| -------- | -------- | ------------------------------------------------------------------------------------------ |
| `target` | yes      | `firmware` or `animations`.                                                                |
| `force`  | no       | `true` installs a firmware version on the skip list. `false` when left out. Firmware only. |

It is `updates_off` when `update_mode` is `off` or the switch of `target` is `false`. It is `no_network` or `busy` under the same conditions as for `update_check`. For `firmware`, it is also `busy` while the running firmware is still on its trial boot, which normally ends at its first frame and may last longer when its confirmation is delayed. The answer is `nothing_to_install` when the last check found nothing for `target`; a check that is still running answers `busy`. The board tests these conditions in this order. The `message` of the `busy` for a running trial says that the firmware is still confirming itself and that the request can be repeated after it has, so a client can tell it from a running check or installation; the text is not fixed. A field other than `target` and `force` is `bad_request`, as is a `target` that is not `firmware` or `animations` and a `force` that is not `true` or `false`; `force` is ignored for `animations`. The animations, playlists and schedules the last check found are stored as for an upload (`put_end`), one file at a time; `status` shows the progress, and the files that failed stay in `update.files`. What the last check found for animations, playlists and schedules is forgotten when `animation_source` changes (`update.files` becomes 0 until the next check, and `update_install` for `animations` answers `nothing_to_install`), while a firmware it found is kept, since it does not come from `animation_source`. The files are also forgotten when `delete_all` stops the installation (see [`delete_all`](#delete_all)). An upload (`put_*`) during an installation is allowed: the installation may replace the uploaded file, as the server wins at the next check. A firmware installation ends with a restart, which the client notices by a changed `info.boot_id`; while it runs, `update.state` is `installing` and `update.progress` counts the written part. An installation that fails leaves `update.last_result` set to the error, `update.state` back to `idle`, and the firmware still in `update.firmware`. `force` installs a version of the skip list, never a lower or equal version than the running one: for those the answer is `nothing_to_install`. For `firmware` the answer is also `nothing_to_install` when the last check found a skipped version and `force` is not `true`.

### `wifi_forget`

Erases the stored WiFi network and disconnects. No fields. USB only. The reply means that the network task has been asked to erase it, which it does when it has finished its current work (a scan, for one), and `status` reports no network at once. When the board cannot hand the request to the network task, the answer is `busy`, `status` still reports the network, and the client repeats the command.

### `token_regenerate`

Makes a new token, replacing the old one, and closes the WiFi client's connection. No fields. USB only. The reply holds `token`.

### `cert_regenerate`

Makes a new key and self-signed certificate for the WebSocket over TLS, and closes the WiFi client's connection. No fields. USB only. It exists only if a later firmware serves the WebSocket over TLS (see [WiFi and updates](../board/wifi-and-updates-v1.md#protocol-over-wifi)); the firmware of this version answers `unknown_command`.

### `power_reset`

Clears what the board learned about its power supply: the history of its starts, the estimates, the last brownout and the current limit, as [Power protection](../board/power-protection-v1.md#clearing) describes. No fields. It works over USB and over WiFi, where with `network_login` on the client logs in first, as for every command. A client sends it only after the power hardware changed, and asks the user to confirm first.

The reply on success holds `power`, the `status.power` object after the clearing: no brownouts, the limit off, scale 100, no last brownout and an empty `resets`. The animation playing goes back to its full brightness from its next frame. When the record cannot be written, the reply is `storage_error` and nothing changes.

```text
> {"seq":30,"cmd":"power_reset"}
< {"seq":30,"ok":true,"power":{"brownouts":0,"limit_active":false,"limit_ma":null,"at_floor":false,"scale":100,"last_brownout":null,"resets":[]}}
```

A board without power protection answers `unknown_command` and changes nothing; it has no `status.power`, so a client never offers the command to it.

### `auth_challenge`, `auth`

[Authentication](#authentication) for a WiFi client. `auth_challenge` has no fields; its reply holds `nonce`, 32 lowercase hexadecimal digits. `auth` has one field, `hmac`, 64 lowercase hexadecimal digits. Both also work over USB, where they are never needed.

## Uploads

An upload goes through these steps, in order:

1. The client sends `put_begin` with the kind, ID, size and SHA-256 of the file. The board holds one upload, which belongs to the transport whose `put_begin` started it. While it is in progress, `put_begin`, `put_chunk`, `put_end` and `put_abort` over the other transport are answered `busy`, before their fields are checked, until the upload ends: by `put_end`, by `put_abort` from its own transport, by a failed chunk write, or by the idle timeout below. Over its own transport, a new `put_begin` cancels the upload in progress, whether or not the new `put_begin` is accepted. It then checks the fields and the free space. It checks that its largest free memory block can hold the file and its parse, and replies `out_of_memory` without creating anything otherwise. Then it opens an empty temporary file, and keeps it open until the upload ends.
2. The client sends the file in chunks with `put_chunk`, in order, waiting for each reply before sending the next chunk. The board appends each chunk to the temporary file. A chunk that cannot be written cancels the upload and is answered with `storage_error`.
3. The client sends `put_end`. The board closes the temporary file and checks that it received exactly `size` bytes with the declared SHA-256. It checks the memory again, because it may have shrunk during the upload, and replies `out_of_memory` without trying otherwise. Then it validates the file with the engine, as it would before playing it; when an update connection holds the memory for more than 2 seconds, the reply is `out_of_memory` as well, and the client may upload again later. The engine also replies `out_of_memory` when the parsed file or the animation it holds does not fit in the free memory, which the size alone cannot tell: a small file can hold many values ([Memory cost](../format/pixelart-v1.md#memory-cost)). A file whose memory cost is over the release budget gets the warning `memory_budget` when it is stored.
4. If the file is valid, the board moves it over the stored file with the same ID in one atomic step, and replies with the warnings. If not, it removes the temporary file, keeps the stored file as it was, and replies with the error.

The upload ends at `put_end`, whatever its result, or at `put_abort`. A `put_chunk` or `put_end` without an upload in progress is `no_upload`. A malformed request is `bad_request` even without an upload: the board checks the fields of `put_chunk` (`offset` and `data`, including the base64) before it looks for an upload.

A client recovers from a failed upload like this:

- **`no_upload`, or a changed `info.boot_id`:** the upload is gone. The client starts again with `put_begin` from offset 0.
- **`bad_offset`:** the client resumes from `expected`.
- **No reply after its retries:** the client reports the failure, and sends `put_abort` once the link answers again.

The command line tool's retry budget (5 tries of 2 seconds) can reach the 10 second idle timeout, so `no_upload` after retries is expected. The tool restarts the upload from `put_begin` once, and then reports the failure.

The `offset` of a `put_chunk` is compared with the number of bytes received so far:

- **Equal:** the board appends the chunk.
- **Lower:** the chunk was already received, for example because its reply got lost. The board does not write it again and replies with the current `received`.
- **Higher:** bytes are missing. The board replies `bad_offset`, with the number of bytes received in `expected`, and the upload stays open. The client resumes from `expected`.

An already received chunk is therefore never written twice, even when the client changed `seq` before retrying.

The temporary file lives outside the animation, playlist, schedule and play folders, so the board never lists or plays it, and a stored file is never half written:

- **The client stops sending.** After 10 seconds without a `put_begin` or an accepted `put_chunk`, the board cancels the upload and removes the temporary file. A later `put_chunk` or `put_end` is `no_upload`. A dropped connection does not end an upload by itself: the upload stays open until it ends as described above (`put_end`, `put_abort`, a new `put_begin`, a failed chunk write, or this timeout), so the next client over the same transport can continue it, while the other transport gets `busy` until the timeout.
- **The board restarts during an upload.** It removes any leftover temporary file at boot.
- **The file is wrong.** `size_mismatch`, `checksum_mismatch` and `invalid_file` all leave the stored file untouched.

For a playlist, the board also checks its items against the stored animations: a missing animation is reported as an `unknown_animation` warning, and the playlist is still stored, because the animation can be uploaded afterwards.

A schedule is validated as the [schedule format](../format/schedule-v1.md#validation) says: an error rejects it with `invalid_file` and its diagnostics. The board also checks its `fallback` and the `playlists` of its entries against the stored playlists: each ID that is not stored is reported as an `unknown_playlist` warning, once for each place it appears, and the schedule is still stored, because the playlist can be uploaded afterwards. The board never checks ties, which only the tools refuse.

A play file is validated as the [play file format](../format/play-v1.md#validation) says: an error rejects it with `invalid_file` and its diagnostics. The board also checks the schedule or the playlists it names against the stored files: each ID that is not stored is reported as an `unknown_schedule` or `unknown_playlist` warning, and the file is still stored, because the schedule or the playlist can be uploaded afterwards. The board accepts any valid ID for a play file, and uses only `default`.

The board needs free space for the whole new file while the old one still exists. It refuses an upload with `no_space` when the free space is smaller than the blocks the file takes on the file system. The file system (LittleFS) uses blocks of 4,096 bytes, and block n of a file, for n of 1 or more, starts with ctz(n) + 1 block pointers of 4 bytes each, so k blocks hold `k * 4096 - 4 * (2 * (k - 1) - popcount(k - 1))` bytes. A file takes the fewest blocks that hold its size: 4,096 bytes take 1 block, 8,188 bytes take 2 and 8,189 bytes take 3. An empty file takes none.

A complete upload of a small animation:

```text
@PR 4b9e3a3e {"seq":2,"cmd":"put_begin","kind":"animation","id":"dot","size":147,"sha256":"3c878c7d9776ae2066e60d164ef9d7f3d245fd1a844ba99d76ce31162d8fb225"}
@PR efda5dd8 {"seq":2,"ok":true}
@PR 9d23a854 {"seq":3,"cmd":"put_chunk","offset":0,"data":"eyJmb3JtYXQiOiJwaXhlbGFydC8xIiwibmFtZSI6IkRvdCIsImNhbnZhcyI6eyJ3aWR0aCI6MTYsImhlaWdodCI6MTZ9LCJzcHJpdGVzIjp7ImRvdCI6eyJwb2ludHMiOltbNyw3LCIjZmYwMDAwIl1dfX0sInRpbWVsaW5lIjpbeyJzaG93IjpbImRvdCJdfV19"}
@PR 926df781 {"seq":3,"ok":true,"received":147}
@PR eff91e3c {"seq":4,"cmd":"put_end"}
@PR a0054623 {"seq":4,"ok":true,"warnings":[]}
```

The file is the 147 bytes:

```text
{"format":"pixelart/1","name":"Dot","canvas":{"width":16,"height":16},"sprites":{"dot":{"points":[[7,7,"#ff0000"]]}},"timeline":[{"show":["dot"]}]}
```

A rejected file replies like this (shortened):

```text
< {"seq":4,"ok":false,"error":"invalid_file","message":"the file is not a valid animation","diagnostics":[{"severity":"error","code":"unknown_color","where":"sprites.dot.points[0]","message":"unknown color \"gren\""}]}
```

## Playback while commands run

The board keeps playing its animations while it handles commands. It reads requests while it waits for the next frame, so a frame is shown at its normal time unless a command takes longer than the frame's wait. A slow command delays at most the frame being waited for; the following frames keep their original schedule. The slowest steps are validating a large file at `put_end` and sending a `list` page. On the ESP32-C3, measured, a `list` page of 8 files delays a frame by about a quarter of a second, and the `put_end` of a 64 KiB animation by about three quarters of a second.

Changes reach the matrix at these times:

- **`brightness`** applies from the next frame. The brightness the LEDs receive is the board setting lowered by the playing animation's own `brightness` ([format](../format/pixelart-v1.md#brightness)), so a change of the setting reaches the LEDs in that proportion. While the board's [power protection](../board/power-protection-v1.md#dimming) limit is on, an animation can also play at a lower power scale, chosen when it starts; the setting itself never changes.
- **What the board plays** changes when the current animation ends, after a change of `play`, `playlists`, `playlist` or `timezone`, an upload or deletion of a playlist, of a schedule or of the play file `default`, the time becoming known, or local midnight: the board then computes its list of playlists again, as [How the board chooses what to play](../format/playlist-v1.md#when-the-board-chooses-again) describes. A list that is the same keeps its position, a different list starts from its first playlist, and an upload or deletion of a playlist always starts the list again from its first playlist, as it restarted the active playlist before.
- **Animations** are read from storage each time they start, so an uploaded or deleted animation applies the next time the playlist reaches it. The animation playing at the moment finishes unchanged. The same holds for animations, playlists, schedules and play files installed by an [update](../board/wifi-and-updates-v1.md#animation-updates).
- **A firmware installation** stops the animation and shows the update icon until the board restarts, see [Firmware updates](../board/wifi-and-updates-v1.md#firmware-updates). Requests are still answered meanwhile.

## Errors

| Code                 | Meaning                                                                                                                                                                                                                                                                                                                    |
| -------------------- | -------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| `bad_frame`          | The line is too long, its CRC is malformed or wrong, or its JSON is broken. The reply has no `seq`.                                                                                                                                                                                                                        |
| `bad_request`        | A field is missing, unknown, of the wrong type or out of range, or the base64 data is invalid.                                                                                                                                                                                                                             |
| `unknown_command`    | `cmd` names a command this firmware does not know.                                                                                                                                                                                                                                                                         |
| `invalid_kind`       | `kind` is not one of the file kinds the board advertises: `animation`, `playlist`, `schedule`, `schedule_v2` or `play`.                                                                                                                                                                                                    |
| `invalid_id`         | `id`, `after`, the `playlist` setting or an ID of `playlists` does not follow the ID rule.                                                                                                                                                                                                                                 |
| `not_found`          | The named file is not stored.                                                                                                                                                                                                                                                                                              |
| `too_large`          | The declared `size` is over the limit of its kind, or a chunk goes past the declared `size`.                                                                                                                                                                                                                               |
| `no_space`           | Not enough free space for the upload.                                                                                                                                                                                                                                                                                      |
| `no_upload`          | `put_chunk` or `put_end` without an upload in progress.                                                                                                                                                                                                                                                                    |
| `bad_offset`         | `put_chunk` does not continue where the upload stands. `expected` holds the right offset.                                                                                                                                                                                                                                  |
| `size_mismatch`      | At `put_end`, the bytes received differ from the declared `size`.                                                                                                                                                                                                                                                          |
| `checksum_mismatch`  | At `put_end`, the SHA-256 of the bytes received differs from the declared one.                                                                                                                                                                                                                                             |
| `invalid_file`       | The engine rejects the file. `diagnostics` says why.                                                                                                                                                                                                                                                                       |
| `out_of_memory`      | The board has not enough free memory to validate the file, at `put_begin` or `put_end`, for the file, its parse or the animation it holds, or an update holds the memory (`list`, `put_end`). Nothing is changed.                                                                                                          |
| `storage_error`      | The file system failed to read, write, rename or remove a file. An upload in progress is canceled.                                                                                                                                                                                                                         |
| `unauthorized`       | Over WiFi with network login on: the client has not authenticated, or `auth` failed.                                                                                                                                                                                                                                       |
| `usb_only`           | The command works over USB only.                                                                                                                                                                                                                                                                                           |
| `busy`               | A check or an installation is already running, the running firmware is still on trial and has not confirmed itself (`update_install` for `firmware`), or (`put_*`) an upload over the other transport is in progress, or (`wifi_forget`, `delete_all` with `settings: true`) the network task cannot take the request now. |
| `updates_off`        | Updates are off for what the command asks.                                                                                                                                                                                                                                                                                 |
| `no_network`         | The board is not connected to WiFi.                                                                                                                                                                                                                                                                                        |
| `nothing_to_install` | The last check found nothing to install for the `target`.                                                                                                                                                                                                                                                                  |

Every error leaves the stored files and the settings as they were (so a `busy` always means nothing changed, and the request can be repeated), except that a `storage_error` during `delete` may have removed the file, and a `storage_error` during `delete_all` does not bring back the files it removed before the failure (nor, with `settings: true`, the files when the settings then cannot be saved). One more exception: when the settings memory fails twice during `settings_set`, or during `delete_all` with `settings: true`, the settings may be partly changed, and the `storage_error` message says so (see [`settings_set`](#settings_get-settings_set)).

## Limits

| Limit                                    | Value                 |
| ---------------------------------------- | --------------------- |
| Line read by the board, newline excluded | 1,024 bytes           |
| JSON nesting in a request                | 4 levels              |
| Chunk, decoded                           | 512 bytes             |
| Entries in one `list` reply              | 8                     |
| Uploads in progress                      | 1                     |
| Upload idle timeout                      | 10 seconds            |
| Animation file                           | 64 KiB (65,536 bytes) |
| Playlist file                            | 16 KiB (16,384 bytes) |
| Schedule file                            | 16 KiB (16,384 bytes) |
| Play file                                | 1 KiB (1,024 bytes)   |
| Playlists in the `playlists` setting     | 8                     |

A 512-byte chunk is 684 characters in base64, which leaves room for the rest of the `put_chunk` line within 1,024 bytes. A `settings_set` with every setting at its longest value does not fit in one line; a client sends only the settings it changes (see [`settings_set`](#settings_get-settings_set)). Lines sent by the board can be longer than 1,024 bytes; with at most 8 list entries and 32 diagnostics, they stay under 16 KiB, and clients accept lines up to that length.

## Versions

### Protocol version

`info` reports the protocol version. Version 1 can grow only by addition: new commands, new optional request fields, new reply fields, new error codes. A client that uses something newer than the board supports gets `unknown_command` or `bad_request`, and the board's state does not change. Removing or changing the meaning of anything makes a new version, protocol 2, and a client reads `info.protocol` before it sends anything else.

### Firmware version

`info.firmware` is set when the firmware is built, from the git tag:

- A build of a commit tagged `vX.Y.Z`, with no local changes, reports `X.Y.Z`.
- Any other build reports `<last tag>-dev.<commits since the tag>+g<commit>`, with `.dirty` at the end when there are local changes, for example `1.2.0-dev.3+gabc1234.dirty`. Without any tag, the last tag counts as `0.0.0`. Only tags of the form `vX.Y.Z` count: a tag with a suffix, such as `v1.2.3-rc1`, is ignored. When several such tags point at the same commit, the highest version counts, compared number by number (1.10.0 is higher than 1.2.0).
- A build made without git reports `0.0.0-unknown`.

## Security

The board treats every request as untrusted:

- It builds file paths only from `kind` and a valid `id`, so a request cannot reach any other file. The `ntp_server` setting accepts only letters, digits, `.` and `-`, so it never carries a path, a port or a scheme.
- Every size, count and nesting depth has a limit, checked before any memory is used for it: line length, JSON depth, chunk size, file size, upload count.
- Every uploaded file goes through the same engine validation as a file read from storage, and is stored only if it passes.
- Over USB and the simulator's WebSocket there is no authentication: whoever can open the USB port, or connect to the simulator on the same computer, can change the board.
- Over WiFi, the board accepts connections only from the origins listed in [WiFi and updates](../board/wifi-and-updates-v1.md#protocol-over-wifi). With network login off (the default), anyone on the network can send every command except those reserved for USB. With it on, a WiFi client authenticates first.

### Authentication

With `network_login` on, a WiFi client authenticates once per connection:

1. The client sends `auth_challenge`. The board answers with `nonce`: 16 random bytes from the hardware random number generator, as 32 lowercase hexadecimal digits. A new `auth_challenge` replaces the previous nonce.
2. The client sends `auth` with `hmac`: HMAC-SHA256 with the token's 16 ASCII bytes as the key and the nonce's 32 ASCII characters as the message, as 64 lowercase hexadecimal digits.
3. When it matches, the reply is `ok` and the connection is authenticated until it closes. When it does not, or no nonce is waiting, the reply is `unauthorized`. A nonce serves one `auth` only, right or wrong. After 3 failed `auth` on one connection, the board closes it.

A request with a missing, mistyped or malformed `hmac` (not 64 lowercase hexadecimal digits) is `bad_request`: it does not use the nonce and is not a failed login. A login that is tried when `network_login` is off works the same, and changes nothing for the commands.

The login belongs to the connection. A new connection starts without it, and so does a connection that is open when `network_login` is turned on. `token_regenerate`, and `delete_all` with `settings: true`, close the WiFi client, because they make a new token. Over USB, `auth_challenge` and `auth` answer the same way, with a login of their own that never closes anything and never logs in the WiFi client.

The token never crosses the network. Before authenticating, a WiFi client can send `info`, `auth_challenge` and `auth`; every other command is `unauthorized`, even a command reserved for USB or one the firmware does not know. The traffic itself is not encrypted with `ws://`; someone who can watch the network sees the requests and replies, and someone who can change them on the way can take over an authenticated connection.

For example, with the token `k3j9x0q7w2m5z8a1` and the nonce below (the HMAC comes from Python's `hmac.new(token, nonce, hashlib.sha256).hexdigest()`, an implementation independent of the board's):

```text
> {"seq":2,"cmd":"auth_challenge"}
< {"seq":2,"ok":true,"nonce":"000102030405060708090a0b0c0d0e0f"}
> {"seq":3,"cmd":"auth","hmac":"8a2422fe7ca97df26f5b82ca480c6f0362cb0e3eb9ebc9e8c0dd7467c28ffe23"}
< {"seq":3,"ok":true}
```

## Conformance

The cases in `conformance/protocol/` describe exchanges of requests and expected replies, run in CI against the simulator. Every implementation of this protocol passes them. Each change to the protocol comes with new cases. The cases written before schedules keep the requests and the replies an older client sees; they only expect the reply fields added since, such as the new settings, `formats.schedule`, `limits.schedule`, `status.play` and the `schedules` count of `delete_all`. The same holds for `status.power`: only the `power_*` cases and the cases that clear the power record expect it. A case can give the board a local date, as [`conformance/README.md`](../../conformance/README.md#protocol-cases) describes.

## Format 2 schedules

Firmware that supports [schedule format 2](../format/schedule-v2.md) advertises `formats.schedule_v2: ["pixelart-schedule/2"]` and its 16384-byte file limit in `info`. The `schedule_v2` file kind accepts the ordinary `list`, `get`, `put_begin`, `put_chunk`, `put_end` and `delete` operations with IDs and checksums as for `schedule`. It stores files under `/schedules-v2/`. The `delete_all` request and result include `schedules_v2`; `settings_set` accepts a schedule ID present only in that folder. `status.play.schedule_format` is 2 when the chosen schedule is format 2, 1 for format 1, and 0 when no schedule is selected. A format 2 upload validates its windows and can warn about unknown playlists in either its base lists or windows. Older firmware rejects the new request kind as `invalid_kind` and does not advertise it. Protocol response readers ignore unknown optional fields and kinds while validating fields they use.
