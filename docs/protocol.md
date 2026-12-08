# Console and capture protocol

[Overview](../README.md) · [User guide](user-guide.md) · [Architecture](architecture.md) · [Development](development.md) · [Tests](testing.md)

This reference describes the current firmware and Windows client together. There is no explicit protocol version negotiation. Keep firmware and client revisions compatible; query `help` and capabilities instead of inferring them from a filename. Examples use synthetic addresses and values.

## Framing and command grammar

- Transport: direct USB CDC (DTR asserted) or UART 115200, 8N1, no flow control.
- Commands: lowercase names, printable ASCII, at most **63 characters excluding delimiter**, single spaces between tokens, no leading/trailing spaces. At most six tokens; no quoted-string syntax in firmware commands.
- Input terminators: CR, LF or CRLF. Empty lines execute no command and refresh the prompt. CRLF is one delimiter even across reads. Backspace and DEL remove one buffered character. Invalid/overlong input rejects the entire line through its terminator.
- Output: CRLF text, no firmware echo. Replies route to the issuing transport. A startup/session banner begins `ready: ` and lists registry commands. The presentation prompt is `> ` with no trailing newline.
- Client: one command/reply operation at a time; account for the asynchronous `SCAN done` event. Discard unrelated banners without mistaking them for acknowledgements.
- Numeric arguments are unsigned decimal within their documented range. MACs use six colon-separated hexadecimal bytes; target/client inputs must be nonzero unicast addresses. Output MACs may be uppercase; compare case-insensitively.

Generic failures start `error:`. Unsupported optional requests start `UNSUPPORTED deauth:`. Treat failures as failures, not successful operations with empty results. A missing response is ambiguous: retry only explicitly idempotent operations, or clean up the possible job.

Each transport tracks its own prompt. Before replying or emitting asynchronous output, it terminates any visible prompt with CRLF, so protocol records never acquire a `> ` prefix. Clients should ignore a standalone `> ` line and retain their usual handling of partial reads; the Windows client does this explicitly. The prompt appears once when ready, not on every idle poll. Scan, terminal client watch and terminal capture withhold it until completion. Raw `clients start` and acknowledged capture retain their command/reply interaction. USB reopen clears both partial input and presentation state. A terminal log can contain prompt-only lines before/between captures; they are not PCAP data.

Every dispatched command, help variant and command error adds separate `Next: ` guidance lines. Startup and asynchronous scan/watch/terminal-capture completion also provide current guidance. The protocol records keep their existing fields and order; listing guidance follows its terminator (`OK clients` or `OK aps`). Hosts must skip `Next: ` presentation lines while waiting for the next recognized reply. They are not protocol records and do not count as ACKs or data. The Windows client filters this prefix after assembling each complete line. Automatic watch completion prints its table and guidance once, while `clients start` still requires status polling. Automatic output is suppressed on owner disconnect. Guidance reads state without starting a job, peeking a capture chunk, acknowledging data or advancing a sequence. AP/client choices refer to existing rows. Capture choices include actual session/sequence values, respect ownership, and offer close only after draining. Request choices additionally require header acknowledgement, an unexpired active session, a supported backend, no required-PMF evidence and no previous request. Clearing or reselecting a target invalidates numbered client choices.

## Command catalog

The runtime source of truth is [the registry](../main/commands.c), which generates `help`, topic help, the banner and unknown-command suggestions.

The separate Flipper companion intercepts local `sd` commands and forwards board commands through this protocol. `sd capture` is not a Wi-Fi board command: the app schedules `capture start/read/ack/status/close` and writes the resulting bytes to Flipper SD. See [companion workflow and ownership](flipper-companion.md).

Bare command groups (`wifi`, `target`, `clients`, `capture`, `deauth`) print their registered usage. `<group> help` and `<command> --help` print the same help without executing an operation.

In the commands below, `<client>` accepts a nonzero unicast MAC different from the AP, or a decimal client-table ID from 1 through 32. Numeric selection requires that row in the current target's latest discovery table, with matching BSSID and channel. It is not an AP scan ID. Resolution happens under the radio lock; the request stores the resulting MAC, and all status replies retain MAC-based identity. A new discovery replaces the mapping; target mutation, table clear or reboot invalidates it. Equivalent numeric/MAC retries retain the existing idempotency rules. A combined command validates and resolves its client before starting capture.

| Command | Meaning / principal response |
| --- | --- |
| `help [command]` | Full or topic-specific generated usage |
| `show` | `hi, world` |
| `reset` | Shut down jobs, reply `restarting`, flush and reboot |
| `status` | `STATUS radio=... aps=... target=... deauth=... storage=stream-only` |
| `version` | Read-only `VERSION schema=1 app=fz-wifi version=... git=... state=... profile=... idf=... built=... elf=...` |
| `wifi scan [passive\|active]` | Default passive; `OK scan started`, then `SCAN progress ...` updates and `SCAN done ...` |
| `scan [passive\|active]` | Terminal scan; same completion plus readable AP rows automatically |
| `wifi aps` | `APS ...`, zero or more `AP ...` rows, `OK aps` |
| `wifi ap <id>` | One 1-based result row, then `OK ap` |
| `target set <bssid> [channel]` | `OK target selected`; omitted channel requires scan match |
| `target select <scan-id>` | Select indexed scan result; `OK target selected`, readable AP row and next-command suggestions |
| `target show` | `TARGET none` or `TARGET bssid=... channel=...` |
| `target clear` | `OK target cleared` |
| `clients start [seconds]` | Passive observation of selected AP; `OK clients started seconds=...` |
| `clients watch [seconds]` | Same observation, automatically prints client list on timeout/stop |
| `clients status` | `CLIENTS ...` snapshot |
| `clients list` | `CLIENTS ...`, zero or more `CLIENT ...` rows, `OK clients` |
| `clients stop` | Stop observation, retain table; `OK clients stopped` |
| `clients clear` | Remove table while radio idle; `OK clients cleared` |
| `capture start [seconds] [unix_seconds]` | Start capture; `OK capture id=... seconds=... epoch=... limit=1048576 format=pcap-radiotap` |
| `capture stream [seconds] [unix_seconds]` | Terminal capture; automatically emits `PCAP BEGIN/DATA/END` and releases ownership |
| `capture stream <seconds> deauth <client> [unix_seconds]` | Start terminal capture and one bounded request without typing during streaming |
| `capture status` | `CAPTURE ...` snapshot |
| `capture stop` | `OK capture stopped; pending data retained` |
| `capture read <id> <sequence>` | `DATA`, `WAIT` or `END` |
| `capture ack <id> <sequence>` | `ACK <id> <sequence>` |
| `capture close <id>` | Require stopped/drained owner; `OK capture closed` |
| `capture discard` | Owner releases queued data; `OK capture discarded` |
| `stop` | Cancel scan/discovery/request/capture, retain results and capture bytes; `OK stop requested` |
| `audit` | Selected AP row and configuration flags, or unknown configuration |
| `deauth status` | `DEAUTH ...`, including capability |
| `deauth once <capture-id> <client> <request-id>` | Schedule/replay one optional request; `DEAUTH ...` |
| `deauth once <client>` | Own terminal stream only; same request using its session and request ID 1 |
| `deauth stop` | Cancel pending sends only; `DEAUTH ...` |

Duration: default 60, range 1–600 seconds. Timestamp anchor: default 0, range 0–4102444800 Unix seconds; supplying it requires supplying duration first. Channels: 1–14, subject to SDK restrictions. Capture IDs and request IDs: nonzero uint32. Transfer sequence: uint32 starting at 0. `capture start` is **not idempotent** and cannot be safely retried as though it were a read.

## Status, scan and audit

```text
STATUS radio=idle aps=0 target=0 deauth=unsupported storage=stream-only
OK scan started
SCAN progress completed=0 total=11 channel=1 mode=passive
SCAN progress completed=5 total=11 channel=6 mode=passive
SCAN progress completed=11 total=11 channel=11 mode=passive
SCAN done count=1 total=1 cancelled=0 error=0
APS count=1 total=1 scanning=0
AP 1 bssid=02:00:00:00:00:01 channel=6 rssi=-42 auth=WPA2 auth_id=3 wps=0 ssid_hex=6c6162
OK aps
TARGET bssid=02:00:00:00:00:01 channel=6
```

`radio` is idle, scanning, discovering, capturing or draining. `target` is a boolean; `deauth` is available or unsupported. Scan completion reports `count` (0–32 stored rows), `total` (unique BSSIDs across scanned channels), cancellation and signed SDK error. Cancelled/failed scans publish zero results. The Windows client rejects them and requires complete, ordered, unique AP rows matching the completed scan count.

`SCAN progress completed=N total=T channel=C mode=passive|active` is an asynchronous owner-only record. `completed` counts fully scanned channels (0 through `total`); `total` is the driver's configured channel count, and `channel` is the current or last completed channel. A displayed percentage is `100 * completed / total`. Polling coalesces updates, so consumers must accept skipped counts and repeated counts with a new channel. These records are neither acknowledgements nor completion events. Existing clients can ignore them and wait for `SCAN done`; no prompt is emitted during scanning. Stop/error leaves progress at the last completed channel and publishes no partial AP list. Disconnect suppresses subsequent owner output.

The worker scans one channel at a time within the driver's configured country range. Passive dwell is 300 ms per channel; active dwell is 100–200 ms. Results are deduplicated by BSSID, retaining the strongest 32, ordered by descending RSSI with BSSID as a tie-breaker. A known nonempty SSID is preserved if a stronger duplicate hides its name. A bounded 1,024-BSSID identity set keeps totals exact; exceeding it fails with the SDK no-memory error instead of publishing a truncated total. This changes scan scheduling, so radio behavior must be validated on hardware separately from host tests.

AP fields: temporary 1-based ID, BSSID, primary channel, signed RSSI, readable authentication label, raw SDK `auth_id`, WPS boolean and SSID bytes as hex. The SSID is at most 32 bytes and may be empty. Hex prevents terminal control injection; the client decodes UTF-8 with replacement and displays a quoted representation. AP results do not enumerate clients or unused channels.

`audit` uses scan configuration, not active vulnerability testing:

```text
AUDIT configuration=no_legacy_flag pmf=unknown password_strength=untested exchange_validation=external
```

Configuration is `open`, `legacy_security` or `no_legacy_flag`; no scan match produces an explanatory `configuration=unknown` response. Audit's PMF is unknown because scan records do not supply the capture parser's RSN evidence.

## Passive client discovery

`clients start` requires a selected target and idle radio. Duration defaults to 30 seconds, range 1–600. It is not idempotent: do not automatically retry a lost start reply. Poll `clients status`; there is no asynchronous completion message. On timeout or stop the table remains available and radio ownership is released. USB owner disconnect stops observation; UART disconnect is not detectable, so its deadline remains the backstop. Either console can stop observation or read the table.

```text
OK clients started seconds=30
CLIENTS active=0 count=2 limit=32 overflow=0 reason=timeout bssid=02:00:00:00:00:01 channel=6
CLIENT 1 mac=02:00:00:00:00:02 rssi=-55 tx=12 rx=8 age_ms=300 evidence=data
CLIENT 2 mac=02:00:00:00:00:03 rssi=unknown tx=0 rx=4 age_ms=1200 evidence=data
OK clients
```

`clients status` emits the `CLIENTS` header followed by human-readable guidance. A list copies the header and all rows under the radio lock, then formats that consistent snapshot outside the lock. IDs are ordered 1-based row numbers; MAC is the identity. Channel and BSSID are common to all rows. `active` is 0/1, `count` is 0–32, and `limit` is always 32. `reason` is `none`, `running`, `timeout`, `stopped`, `disconnect`, `reset` or `start_error`. An empty never-started/cleared table uses zero BSSID/channel and `reason=none`.

`tx`/`rx` are client-to-AP/AP-to-client observation counts (uint32, saturating, retries included). RSSI is signed int8 from the latest uplink, or literal `unknown` when `tx=0`. `age_ms` is a nonnegative uint64 millisecond age of the latest frame in either direction. `evidence=data` is an observation label, not authentication or association validation. The parser accepts ordinary data/null and QoS data/null infrastructure headers, including protected payloads; it does not retain or decrypt payloads. WDS, IBSS, other BSSIDs/channels, group/zero client addresses, truncated headers and management frames are excluded.

The first 32 distinct addresses retain stable IDs within the table. `overflow` is a saturating uint32 count of eligible frames for additional addresses, **not a count of unique omitted clients**. Existing rows continue updating. A new start or successful target set/clear resets the table. Scanning and capture do not update it. Idle `clients clear` removes it. `clients stop` leaves capture unaffected; global `stop` cancels either radio job.

The Windows `clients` workflow waits for a stopped status, then checks listing target, state, count, unique addresses, sequential IDs, bounds and terminator before displaying results. It accepts an early stop and reports its reason. Lost/ambiguous start, timeout, malformed result or interruption prompts `clients stop`; an explicit start rejection does not cancel another job. The port closes even if cleanup is interrupted. No automatic capture or deauthentication follows discovery.

## Reliable capture transfer

This section describes `capture start`, used by the Windows client. The separate [terminal stream](#terminal-capture-stream) has different delivery guarantees.

```mermaid
sequenceDiagram
    participant H as Windows host
    participant B as Board owner session
    H->>B: capture start 60 EPOCH
    B-->>H: OK capture id=7 ...
    H->>B: capture read 7 0
    B--xH: DATA 7 0 24 CRC HEX (lost/corrupt)
    H->>B: capture read 7 0 (same sequence)
    B-->>H: Identical DATA
    Note over H: Verify CRC, write and flush header
    H->>B: capture ack 7 0
    B--xH: ACK 7 0 (lost)
    H->>B: capture ack 7 0 (same sequence)
    B-->>H: ACK 7 0 (no second advance)
    loop Current sequence n
        H->>B: capture read 7 n
        alt Bytes ready
            B-->>H: DATA 7 n LENGTH CRC HEX
            Note over H: Verify, write and flush once
            H->>B: capture ack 7 n
            B-->>H: ACK 7 n
        else Active but no queued bytes
            B-->>H: WAIT 7 n
        else Stopped and fully acknowledged
            B-->>H: END 7 n
        end
    end
    H->>B: capture status
    B-->>H: CAPTURE id=7 active=0 queued=0 ...
    Note over H: Check session, counts and PCAP framing
    H->>B: capture close 7
    B-->>H: OK capture closed
    Note over H: Write JSON, rename partial to final PCAP
```

[Open transfer sequence as SVG](diagrams/transfer.svg).

Sequence 0 is the 24-byte global PCAP header. Later chunks are at most 256 bytes and may split a record. Concatenating DATA payloads exactly once in sequence reconstructs the file. The wire format is:

```text
DATA <capture-id> <sequence> <length-decimal> <crc32-eight-hex-digits> <hex-bytes>
ACK <capture-id> <sequence>
WAIT <capture-id> <sequence>
END <capture-id> <sequence>
```

CRC is the standard reflected CRC32 used by Python `zlib.crc32`, over decoded payload bytes only. Validate ID, sequence, payload length and CRC before writing. Flush the write before ACK. This is host-stream flushing, not a guarantee against power loss or disk-cache failure.

A read does not remove bytes. Repeating it before ACK returns the same payload/CRC. ACK advances exactly once. Repeating the **immediately previous** ACK is accepted to recover a lost response; other stale/future sequences are rejected. After a lost ACK response, retry ACK, not the old read. Never write the same chunk again merely because its ACK reply was lost.

`WAIT` keeps the sequence unchanged and is retried. `END` requires inactive capture and all bytes acknowledged, including the global header. Queue depth zero alone is insufficient. The same transport owner must read/ACK/close. A matching already-released session can return `OK capture closed` again; this does not make old data readable.

The Windows client limits read/ACK attempts to five per chunk, with bounded response waits, and permits duration + 60 seconds for capture/draining overall. It finalizes only after strict stopped/drained session validation, matching file/board byte and record counts, and independent PCAP framing checks. On uncertain start or later failure it attempts owner discard; it always closes its connection. There is no cross-session resume.

## Terminal capture stream

`capture stream [seconds] [unix_seconds]` uses the same target, bounds, queue, filters and session counter as `capture start`. After the usual `OK capture ...` reply it emits:

```text
PCAP BEGIN id=7 bssid=02:00:00:00:00:01 channel=6 epoch=1700000000
PCAP DATA 7 0 24 <8-hex-digit-CRC32> <48-hex-digit-global-header>
PCAP DATA 7 1 <length> <CRC32> <hex-data>
PCAP END id=7 sequence=2 records=1 bytes=85 dropped=0 reason=timeout
CAPTURE id=7 active=0 queued=0 ...
```

Values above are illustrative; DATA has the same identity/sequence/length/CRC/hex layout as acknowledged capture, prefixed by `PCAP `. The board emits at most one 256-byte chunk per service poll. After each output attempt it advances the queue itself; manual `read`, `ack` and `close` are rejected during this mode. There is no host receipt confirmation. UART/USB output remains bounded and input/stop continues between chunks.

When stopped and drained, the board quiesces reception, emits `PCAP END` and a final capture status, then releases ownership. If the stream has a request, its final `DEAUTH` status follows the capture summary. END sequence is the next sequence, records is the retained record count, and bytes includes the 24-byte global header. `capture stop` and global `stop` finish a valid stream after draining. Discard, disconnect or reset abort the stream without a success marker. A completed stream's records are no longer retained on the board.

The offline `wifi.ps1 export-log` client requires a selected BEGIN occurrence, consecutive DATA sequences starting at zero, matching session IDs, valid CRCs, and a matching END. It validates PCAP/radiotap framing and record/byte counts before publishing the file and sidecar. Missing lines, repeated/reordered chunks, interleaving, incomplete streams, out-of-range metadata and existing output files are rejected. The log contains no handshake validation and can still represent capture queue drops. The reliable read/ACK protocol remains available through `capture start`.

The short `deauth once <client>` form is restricted to the issuing console's current terminal stream. It delegates to the original five-token command with that session and request ID 1, preserving idempotency and all existing preconditions/limits. It must follow delivery of the header chunk; repeating a different client under the same request ID conflicts.

The combined form `capture stream <seconds> deauth <client> [unix_seconds]` avoids entering a second command while data scrolls. It validates arguments, backend support and client identity before starting capture. The normal capture reply and BEGIN are followed immediately by the global header DATA line and the short request handler's response. The header is internally advanced before request scheduling; this still does not confirm host receipt. TX begins only from the next service poll after capture/PMF checks, with no additional delay. The request uses ID 1 and the same six-call limit, spacing and deadline. A post-start request rejection leaves passive capture active. Repeating the combined command while busy fails; use `deauth once <client>` for an idempotent query of the existing request. A fresh combined command after completion starts a new capture and request.

## Capture status fields

```text
CAPTURE id=7 active=0 queued=0 sequence=1 reason=timeout seen=0 retained=0 bytes=0 dropped=0 invalid=0 filtered=0 eapol=0 m1=0 m2=0 m3=0 m4=0 validation=unvalidated pmf_ap=unknown
```

The example is a valid empty, drained capture: its header was acknowledged. Firmware emits unsigned decimal counters.

| Field | Definition |
| --- | --- |
| `id` | Most recent capture session ID; zero before first success |
| `active` | Reception still admitted by capture engine |
| `queued` | Record slots in use, including partially consumed records; excludes global header |
| `sequence` | Next current read/ACK sequence |
| `reason` | `running`, `timeout`, `byte_limit`, `stopped`, `discarded`, `disconnect`, `reset`, `start_error`, or initial `none` |
| `seen` | Frames submitted while active after deadline check |
| `retained` | Number of records admitted to RAM queue, including already transferred ones |
| `bytes` | Total admitted PCAP record bytes; excludes global header |
| `dropped` | Eligible incoming records rejected because all slots were occupied |
| `invalid` | Malformed/oversized input |
| `filtered` | Irrelevant/excluded traffic and sampled-out context |
| `eapol` | Eligible EAPOL observations before queue admission |
| `m1`–`m4` | EAPOL-Key message classification counts; duplicates are not removed |
| `validation` | Always `unvalidated` |
| `pmf_ap` | Strongest valid AP advertisement in this capture: unknown/disabled/capable/required |

Do not require `seen = retained + dropped + invalid + filtered`: a byte-limit-triggering eligible packet is seen but neither retained nor counted as a queue drop. EAPOL can include that packet too. Read final status before cleanup: an explicit stop/discard/reset can replace the reason recorded by an earlier timeout or byte limit.

## Optional request protocol

After `target set`, start capture, store and ACK header sequence 0, then issue the request while continuing to drain. The request ID must stay identical across retries. The Windows client uses ID 1 and at most three attempts with one-second reply windows.

```text
deauth once 7 02:00:00:00:00:02 1
DEAUTH supported=1 capture=7 request=1 state=running reason=scheduled client=02:00:00:00:00:02 attempted=0 accepted=0 error=0 limit=6 eapol_observed=0 pmf_ap=unknown delivery=unverified
```

`deauth status`/`stop` return the same field layout. `supported` is 0/1. `capture`, `request`, and `eapol_observed` are uint32; `error` is signed int32. `limit` is exactly 6. MAC comparison is case-insensitive. `delivery` remains `unverified` in every state.

| State | Identity and counter invariants |
| --- | --- |
| `idle` | IDs zero, client all-zero, attempted/accepted/error/EAPOL delta zero; either capability value |
| `running` | Capability 1, nonzero IDs, nonzero unicast client; attempted = accepted < 6, error 0 |
| `complete` | Same valid identity; attempted = accepted = 6, error 0 |
| `cancelled` | Same valid identity; attempted = accepted < 6, error 0 |
| `error` | Same valid identity; attempted 1–6, accepted = attempted − 1, nonzero error |

The Windows parser rejects internally inconsistent states, even if the text is syntactically valid. Final capture metadata also rejects a stale identity, another client or a still-running job.

Reasons include `none`, `scheduled`, `limit`, `driver`, `deadline`, `stopped`, `capture_ended`, `pmf_required`, `discarded`, `disconnect`, `closed` and `reset`; parsers accept a lowercase underscore-separated token for future reasons. `complete` refers only to all six successful SDK returns. `eapol_observed` is the target-BSSID delta since request scheduling, including unrelated clients/retransmissions and potentially dropped packets. Neither field verifies a reconnect.

For full preconditions, ownership, replay behavior and cancellation timing, see the [request lifecycle](architecture.md#optional-request-lifecycle).

## Capture file format

Output is **classic little-endian PCAP 2.4**, not PCAPNG. Values below follow [capture.c](../main/capture.c).

| Structure | Fields / bytes |
| --- | --- |
| Global header, 24 bytes | Magic `d4 c3 b2 a1`; version 2.4; timezone/accuracy zero; snaplen 2319; linktype 127 (radiotap) |
| Record header, 16 bytes | uint32 timestamp seconds, microseconds, included length, original length; little-endian |
| Radiotap, 15 bytes | Version 0, length 15, presence mask `0x2a`: flags, channel and antenna signal |
| Raw 802.11 | Up to 2304 bytes, trailing FCS removed by real adapter |

Included and original lengths match and include radiotap. Radiotap flags are zero (no FCS), frequency is derived from the selected channel, channel flags identify the 2 GHz band without asserting modulation, and RSSI is a signed byte. There is no interface block, interface name or PCAPNG section metadata.

Packet time is `epoch + elapsed monotonic microseconds since capture start`. The client supplies its PC Unix time; no board RTC synchronization or NTP is performed. Manual epoch 0 gives elapsed timestamps from zero, **not UTC wall time**. Clock accuracy and initial host/board command latency are not calibrated.

The `.pcap.json` sidecar contains:

| JSON key | Type / meaning |
| --- | --- |
| `bssid`, `channel` | Selected MAC string and integer channel |
| `epoch` | Integer host timestamp anchor |
| `records`, `bytes` | Verified record count and total file size including global header |
| `sha256` | Hex digest of final PCAP bytes |
| `board_status` | CAPTURE fields stored as **strings**, including numeric fields |
| `exchange_validation` | Explicit text stating authentication validation was not performed |
| `deauth` | Optional parsed job object: numeric counters as integers; or `not_requested` state/reason/client |

The host independently checks header, record lengths, timestamp microsecond bounds and radiotap layout. CRC32 detects transfer corruption and SHA-256 identifies saved bytes; neither establishes the authenticity of observed wireless traffic. Full frame/exchange analysis is left to external tools.

## Firmware build identity

`version` is read-only and replies on the issuing transport. `schema=1` applies
to this record only. It does not change capture framing or negotiate features.

```text
VERSION schema=1 app=fz-wifi version=03d6b898c8d1 git=03d6b898c8d1 state=dirty profile=wifi idf=5.4.0 built=20261027T203432Z elf=6eb556ea05f69987
```

`version` is Git describe (a tag when available, otherwise the commit); `git`
is the short commit. `state` is `clean`, `dirty`, or `unknown`, including untracked
source files. A dirty image includes local changes beyond that commit. `built`
is UTC, and `elf` is the first 16 hexadecimal characters of the ELF SHA-256.
Unknown Git data is explicit for builds made without a checkout. PlatformIO and
native ESP-IDF builds generate identity data; the profile reflects the running
backend. The new companion displays the board's response, not host checkout data.
Older firmware may return an unknown-command error, which the app treats as an
unavailable version. Existing radio and capture commands remain available.
