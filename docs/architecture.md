# Firmware architecture

[Overview](../README.md) · [User guide](user-guide.md) · [Protocol](protocol.md) · [Development](development.md) · [Tests](testing.md)

The application separates byte transports, command dispatch, radio orchestration, packet parsing and storage. Production protocol/packet logic runs unchanged in host tests; the hardware adapter is replaced by deterministic fakes there.

## Modules and execution contexts

```mermaid
flowchart TB
    subgraph APP["Application task: serialized commands and jobs"]
        MAIN["main.c<br/>UART → USB → service poll"]
        UART["uart_console.c<br/>Parser and output"]
        USB["usb_console.c<br/>Parser and session epoch"]
        PARSER["console.c<br/>Bounded line parser"]
        CMD["commands.c<br/>Registry and dispatch"]
        SERVICE["wifi_service.c<br/>Selection, ownership, jobs"]
        JOB["deauth.c<br/>Optional bounded scheduler"]
        MAIN --> UART & USB & SERVICE
        UART & USB --> PARSER --> CMD --> SERVICE
        SERVICE --> JOB
    end
    subgraph SHARED["RX state: short radio critical section"]
        CAP["capture.c<br/>Queue, counters, PCAP, read/ACK"]
        CLIENTS["wifi_clients.c<br/>32 client observations and expiry"]
        FRAME["wifi_frames.c<br/>Checked frame and PMF parsing"]
        CAP --> FRAME
    end
    RADIO["wifi_radio.c<br/>ESP-IDF adapter"]
    RX["Wi-Fi task<br/>Promiscuous RX callback"]
    SCAN["Scan worker task"]
    CDC["TinyUSB task<br/>DTR / unmount events"]
    SERVICE <--> CAP
    SERVICE <--> CLIENTS
    SERVICE <--> RADIO
    JOB --> RADIO
    RX --> CAP
    RX --> CLIENTS
    RADIO --> SCAN
    SCAN -->|"atomic completion"| RADIO
    CDC -->|"atomic session invalidation"| USB
```

[Open module diagram as SVG](diagrams/modules.svg).

`app_main` initializes both consoles and repeatedly polls UART, USB, then the Wi-Fi service. USB session cleanup therefore precedes scheduled radio work. Each console reads at most 32 bytes per poll; UART's wait is bounded. Commands execute synchronously on this application task, so target changes, ownership checks and request scheduling are serialized. USB/UART each have an independent line parser and reply destination.

Wi-Fi initializes on demand. The real adapter uses RAM Wi-Fi configuration in station mode without joining an AP. An asynchronous worker performs scans; the application consumes completed results. A promiscuous RX callback runs in the Wi-Fi task, takes the short radio lock and feeds either the capture engine or passive client observer, according to the active job. It does no console I/O or filesystem work. Queue/table operations and snapshots use that same lock. SDK TX calls occur outside it.

TinyUSB callbacks only update atomic session state and clear transport buffers where needed. The application notices an epoch change, releases jobs owned by the previous USB session, clears partial input, and adopts the new session. USB polling checks for changes both before and after input/reply processing, catching disconnects that arrive while those operations yield. A close/reopen between application polls is still detected. These checks cancel old USB-owned jobs before the following radio poll; they do not cancel UART-owned work or recall a driver call already in progress. Ownership is cooperative routing/state isolation, not authentication or a security boundary: either console can stop work or reset the board.

The USB controller uses Slave/IRQ mode to avoid the revision-0 ESP32-S2 USB DMA arbitration path. A configuration guard enforces this for both firmware profiles; see the [configuration rationale](development.md#toolchain-and-build-profiles). The change may increase CPU/interrupt work and still needs hardware throughput testing. It does not add terminal-stream acknowledgements or retransmission.

## Capture pipeline and memory bounds

```mermaid
flowchart TD
    RX["SDK packet: channel, RSSI, timestamp"] --> ADAPTER["Check RX state and strip trailing FCS"]
    ADAPTER --> FILTER["Validate length and selected channel/BSSID"]
    FILTER --> PARSE["Inspect management or cleartext EAPOL"]
    PARSE -->|"context"| PMF["Retain strongest valid AP PMF evidence"]
    PMF --> SAMPLE["Sample beacon/probe response separately: 5 s"]
    PARSE -->|"auth or EAPOL"| COUNTERS["Count eligible EAPOL / M1–M4 observations"]
    SAMPLE --> ADMIT["Check 1 MiB record-byte limit and queue space"]
    COUNTERS --> ADMIT
    ADMIT -->|"space"| QUEUE["16 records: PCAP header + radiotap + frame"]
    ADMIT -->|"queue full"| DROP["Drop new record; increment dropped"]
    ADMIT -->|"byte cap"| STOP["Stop capture; retain queued records"]
    QUEUE --> PENDING["Stable pending chunk: up to 256 bytes"]
    PENDING --> HOST["Host checks CRC, writes and flushes"]
    HOST -->|"ACK releases bytes"| QUEUE
    FILTER -->|"invalid / irrelevant"| DISCARD["Count and discard"]
    PARSE -->|"invalid / irrelevant"| DISCARD
    SAMPLE -->|"too soon"| DISCARD
```

[Open capture pipeline as SVG](diagrams/capture-pipeline.svg).

The diagram shows the acknowledged `capture start` transfer used by the Windows client. The separate [Flipper companion](flipper-companion.md) uses that same protocol over UART and acts as the receiver, synchronizing each validated chunk to SD before ACK. Its terminal connection is independent of the packet receiver, so closing/reopening the terminal does not stop recording. `capture stream` uses the same parser, queue and pending chunks, but the application emits one `PCAP DATA` line per poll and advances the queue internally after attempting console output. PuTTY cannot acknowledge delivery or request retries. The offline log exporter checks every sequence, CRC, final byte/record count and PCAP structure before completing a file; it rejects incomplete logs rather than recovering missing data.

| Bound | Value | Implication |
| --- | ---: | --- |
| AP result list | 32 | Total discovered can exceed reported rows |
| Observed client table | 32 | Fixed rows; full table counts omitted frames and still updates existing clients |
| Client observation duration | 1–600 seconds | Default 30; no packet storage or host draining required |
| Raw retained frame | 2,304 bytes | Oversized input is rejected, never silently truncated |
| Encoded record | Up to 2,335 bytes | 16-byte PCAP record header + 15-byte radiotap + raw frame |
| Record slots | 16 | Encoded payload capacity is 37,360 bytes, plus struct/alignment overhead |
| Pending transfer chunk | 256 bytes | Repeated read returns the same bytes until ACK |
| Session record-byte cap | 1,048,576 bytes | Does not allocate a 1 MiB buffer; file adds a 24-byte global header |
| Capture duration | 1–600 seconds | Default 60; deadline based on monotonic board time |
| Console input | 63 printable ASCII characters | Whole malformed/oversized line is rejected |

The capture engine retains selected-AP beacon/probe context, association/reassociation/authentication/deauthentication/disassociation management frames, and cleartext EAPOL data. It excludes ordinary data, other BSSIDs, protected/fragmented payloads, four-address WDS and A-MSDU. Beacon and probe-response context each have their own five-second sampling interval. PMF evidence is parsed before this sampling decision.

EAPOL counters are updated **before** queue admission. They can therefore exceed EAPOL records actually stored, and may include retransmissions or different clients of the same AP. M1–M4 classification does not correlate nonce/replay/client identity or verify MICs. There is no cryptographic handshake validation.

The queue never overwrites unread data. On overflow it drops the incoming record. The byte cap counts retained record bytes across the entire session, including bytes already ACKed. Reaching it ends reception while preserving pending data. PCAP bytes live in RAM until ACK and on the host after transfer; there is no board filesystem capture.

## Capture ownership and lifecycle

```mermaid
stateDiagram-v2
    [*] --> Idle
    Idle --> Scanning: wifi scan
    Scanning --> Idle: done or cancelled
    Idle --> Discovering: clients start with target
    Discovering --> Discovering: clients status / list
    Discovering --> Idle: timeout / stop / USB disconnect
    Idle --> Capturing: start with target
    Capturing --> Capturing: read / ACK / status
    Capturing --> Draining: stop, timeout or byte limit
    Draining --> Draining: read / ACK until END
    Draining --> Idle: close after END
    Capturing --> Idle: discard / USB disconnect
    Draining --> Idle: discard / USB disconnect
    note right of Draining
        Owner still holds radio.
        No scan, target change or new capture.
        Queue count zero alone is insufficient:
        global header must also be acknowledged.
    end note
```

[Open capture lifecycle as SVG](diagrams/capture-lifecycle.svg).

For terminal streams, application polling handles the read/ACK transitions internally. Stop, timeout or the byte cap still preserve and drain queued data. Once drained, the service stops reception, emits `PCAP END` and final capture status, then releases ownership automatically. Manual read/ACK/close commands are rejected during this mode. Discard, USB disconnect or reset interrupts the stream without a successful end marker. For acknowledged captures, the explicit close lifecycle shown above remains unchanged.

`capture stream <seconds> deauth <client> [unix_seconds]` composes existing capture and request handlers. All arguments, backend capability and target/client identity are checked before capture begins. After emitting and internally advancing the global header, the service schedules request ID 1 with the usual header/PMF/deadline checks. TX still occurs only from service polling; no separate scheduler or persistent armed request exists. A terminal stream with a request also emits final `DEAUTH` status after the capture summary, so no further input is needed during the data stream.

The shared client resolver accepts either an explicit MAC or a 1-based discovery-table number. It copies a numeric selection under the radio lock only if the table matches the selected BSSID/channel. The combined command passes that copied MAC into the existing request handler. Requests therefore remain keyed by MAC, capture ID and request ID; a number is an input convenience rather than persistent identity. The Windows client similarly resolves `--deauth-client <number>` before its normal target-setting step clears the table, then uses only that MAC for scheduling, retries and result validation.

Selection is independent of capture: `target set` saves BSSID/channel and capture reuses it. `busy()` prevents scan, target mutation, discovery and new capture whenever scanning, discovering or any capture owner exists. `target show` and status queries remain available. Scan cancellation is asynchronous; do not assume `stop` has already completed it.

The terminal `scan` alias prints escaped, readable AP rows on successful completion; `target select <id>` selects a row from that scan. `clients watch` uses the same passive discovery engine as `clients start` and prints its completed table automatically. These conveniences preserve the existing machine-readable commands and job exclusion rules.

Each UART/USB transport owns a `console_prompt_t` presentation state in addition to its input parser. A shared output wrapper terminates a visible prompt before emitting any response, keeping PCAP and protocol lines intact. At the end of input polling, the transport shows `> ` only if no partial/rejected command remains and the service has no pending scan, terminal watch or terminal stream for that owner. Service completion therefore restores the prompt on the next transport poll without adding prompts inside packet data. `commands_execute` routes every command/help/error through one state-based suggestion function after dispatch. Startup and asynchronous scan/watch/terminal-stream completion also call it. Each `Next: ` line contains a concrete command whose current prerequisites hold. The helper snapshots client and capture state under the radio lock, then formats output outside the lock; it never advances capture data or starts jobs. Target selection therefore proposes discovery and passive capture, while request choices require observed clients and the relevant backend/session/header/PMF/deadline checks. Read/ACK/close choices use the actual session and sequence and are visible only to the owner. The host filters these separate presentation lines while preserving strict protocol validation.

Client discovery uses the same radio adapter with a separate callback and fixed table in `wifi_clients.c`. It accepts data/null and QoS data/null headers with exactly one DS direction bit, uses the matching AP address and the opposite client address, and excludes management frames. Protected payloads remain opaque. Uplink supplies client RSSI; downlink supplies only an address observation and count. The table does not prove current association, discover sleeping clients reliably or identify a device owner. No deauthentication is scheduled by discovery.

Both callback and service polling enforce the discovery deadline. A completed table releases the radio without a drain phase. Stop/disconnect retains rows, while a new observation or successful target mutation clears them. Snapshot copies happen under the radio lock; console formatting and output happen after unlocking. Discovery and capture are mutually exclusive, so discovery cannot compete with PCAP draining or fill its queue.

A successful start allocates a monotonically increasing, nonzero 32-bit session ID. It is independent of the transfer sequence and optional request ID. Session-ID exhaustion requires a board reset, avoiding wraparound reuse. Failed radio start does not allocate a session.

Only the owner reads, ACKs, discards or closes a live session. Either transport can stop capture or the optional request. Normal stop/timeout retains records; close requires inactive capture, acknowledged header and no queued/pending bytes. Discard releases ownership without transferring remaining data. It is not a secure memory wipe; the next capture reinitializes state.

USB session invalidation releases ownership when the application services it. UART has no host-disconnect signal, so deadline expiry stops reception but leaves acknowledged captures owned for later drain/discard; terminal streams continue emitting and release automatically. Reset loses all RAM state. The top-level `STATUS radio` reflects service state; callback expiry can precede its next service poll.

## Optional request lifecycle

```mermaid
stateDiagram-v2
    [*] --> Idle
    Idle --> Running: header ACK and valid request
    Running --> Running: successful call then wait 100 ms
    Running --> Complete: sixth accepted call
    Running --> Error: first SDK error
    Running --> Cancelled: stop / expiry / PMF required
    Complete --> Complete: same request
    Error --> Error: same request
    Cancelled --> Cancelled: same request
    Complete --> Idle: new capture
    Error --> Idle: new capture
    Cancelled --> Idle: new capture
```

[Open request lifecycle as SVG](diagrams/request-lifecycle.svg).

`wifi_legacy` reports `supported=0`. The default `wifi` profile adds the driver adapter and reports `supported=1`. A new request requires the owner of an active capture, its acknowledged file header, a nonzero unicast client MAC different from the selected AP, and no known required-PMF advertisement. Client association with that AP is supplied by the operator, not independently discovered or verified.

The request identity is capture ID + request ID + client, with the capture's BSSID/channel retained internally. Exactly one request is allowed per capture. An identical retry returns the existing state without resending, including after completion/cancellation. A conflicting client or new request ID is rejected. Closing a capture preserves its last status, but a replay still needs the owning session; starting another capture initializes a new job.

The scheduler makes at most one SDK call per poll and at most six per request. Frames alternate AP-to-client/client-to-AP while retaining the AP BSSID. Spacing is measured from the previous SDK call's return, so a stalled poll or slow call never causes a catch-up burst. The deadline is the earlier of request start + 2 seconds and capture expiry. It prevents further calls once observed; it cannot preempt a driver call already in progress. No broadcast, continuous/flood, hopping or standalone transmission mode is implemented.

| Event | Remaining sends | Passive capture |
| --- | --- | --- |
| Six successful SDK returns | Complete | Continues |
| Driver error | Error; no retry of failed frame | Continues |
| `deauth stop` or request deadline | Cancelled | Continues |
| PMF becomes required | Cancelled | Continues |
| Capture stop/timeout/byte limit | Cancelled | Stops; queued data retained |
| Owner discard/USB invalidation/reset | Cancelled when serviced | Stops; ownership released/reset |

PMF evidence progresses only toward stronger valid advertisements within a capture: unknown → disabled → capable → required, allowing skipped states. Later unreadable/weaker advertisements do not erase required-PMF evidence. A new capture resets it. This is advertised capability, not proof of negotiated client protection. PMF-required observations block/cancel the job; unknown/capable does not guarantee success.

The application checks cancellation/PMF before each scheduled call. A newly arriving event can race with a call already being handed to the driver; no implementation here recalls that frame. `attempted` counts SDK calls and `accepted` counts zero returns. Neither proves air transmission, delivery or disconnection. `eapol_observed` is a target-BSSID counter delta after scheduling, not proof that the request caused authentication. Generated TX frames are not artificially inserted into the received PCAP.

The scoped SDK compatibility adapter and its exact build checks are documented in [Development](development.md#optional-driver-adapter).
