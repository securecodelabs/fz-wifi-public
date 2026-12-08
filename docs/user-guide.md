# Windows user guide

[Project overview](../README.md) Â· [Architecture](architecture.md) Â· [Protocol](protocol.md) Â· [Development](development.md) Â· [Tests](testing.md)

## Requirements

- Official Flipper Zero Wi-Fi Developer Board V1, a USB **data** cable, and Windows PowerShell.
- Git for Windows on PATH. Internet access for initial tool and SDK installation.
- Optional: PuTTY for manual commands; Flipper Zero for the stock USB-UART bridge or the separate companion app with direct SD recording.

Run all PowerShell examples from the repository root. COM numbers and addresses below are examples; substitute your board and authorized test network.

```powershell
.\scripts\setup.ps1
.\scripts\setup-tests.ps1
.\scripts\build.ps1
.\scripts\test.ps1
```

Setup installs Python and PlatformIO inside `.tools`; no administrator installation or global PATH change is required. `build.ps1` defaults to `wifi` and does not run tests or flash. Build once before running tests to install the project-local CMake used by the configuration checks. For the stock-driver fallback, use `build.ps1 -Environment wifi_legacy`; the old `wifi_standard` / `wifi_counter` names are no longer accepted. The former `wifi_deauth` profile is now `wifi`.

## Flash and connect

Flashing replaces the **Wi-Fi board's** firmware. Disconnect it from Flipper and connect its USB port directly to the PC. Close PuTTY and other applications holding the board's port.

1. Hold **BOOT**, press and release **RESET**, then release BOOT.
2. Run `scripts/ports.ps1` to identify the ROM download port.
3. Flash the chosen profile, replacing COM5 below.
4. Press **RESET without BOOT** after flashing. The uploader deliberately leaves the board in download mode.
5. Run `scripts/ports.ps1` again and use the application COM port for commands.

```powershell
.\scripts\ports.ps1
.\scripts\flash.ps1 -Port COM5
# Stock-driver fallback without deauth support:
.\scripts\flash.ps1 -Port COM5 -Environment wifi_legacy
```

Choose one flash command. Omitting `-Environment` selects `wifi`, which includes all standard features and only transmits deauth when explicitly requested. ROM USB identifies as `303A:0002`; application USB is `303A:4001`, serial `FZWIFI-...`. Windows can assign different ports to them.

### Direct USB and PuTTY

Open the application port at **115200 baud, 8 data bits, no parity, 1 stop bit, no flow control**. USB clients must assert DTR. In PuTTY, set **Terminal â†’ Local echo â†’ Force on** and **Local line editing â†’ Force on**; firmware does not echo typed characters.

```text
show
help
status
help capture
```

`show` replies `hi, world`. `reset` replies `restarting` and reboots; reconnect to the application port afterward.

### Through Flipper Zero

Attach the board while Flipper is off, connect Flipper to Windows, then open **GPIO â†’ USB-UART Bridge**. Select USB channel 0 (CLI), UART pins 13/14, 115200 baud, RTS/DTR pins None, and DE/RE None if offered. Keep the bridge open. Use **Flipper's** COM port, not the board's direct USB port.

| Board UART1 signal | Board GPIO | Flipper connection |
| --- | ---: | --- |
| TX | 43 | RX, pin 14 |
| RX | 44 | TX, pin 13 |
| Ground | GND | Common ground |

Signals are 3.3 V. The plugged-in board provides these connections. The stock bridge carries the board text protocol. For direct SD recording, exit the bridge and use the separate [Flipper companion application](flipper-companion.md); its local `sd capture` command writes binary PCAP without PuTTY logging. The Wi-Fi board firmware remains the same.

## Complete workflow directly in PuTTY

The firmware has terminal-oriented commands alongside its acknowledged transfer protocol. Entering `wifi`, `target`, `clients`, `capture` or `deauth` alone shows that command's usage. `help <command>`, `<group> help` and `<command> --help` also work. These help requests do not start radio operations.

The `> ` symbol is the input prompt; type your command after it, without typing another `>`. It appears on connection and after replies. During a scan, `clients watch` or `capture stream`, it returns after that job finishes printing its results. Input is still serviced during these jobs, so `stop` remains available. The firmware does not echo typed characters; keep PuTTY's local echo setting if you use it to see your input.

After connecting, enter each step separately:

```text
show
scan
```

Wait for the AP rows, which print automatically with `type=AP`, BSSID, channel, RSSI, authentication type and readable SSID. SSID control/non-ASCII bytes are escaped as `\xNN`. Choose the desired row number (1 below is an example), then observe its clients:

```text
target select 1
clients watch 30
```

Wait for the client table to print automatically. `clients status` and `clients list` work during observation, and `clients stop` prints the partial table and ends the job. Scan row numbers change on each scan; `target set <bssid> <channel>` still allows exact selection. `scan active` explicitly opts into probe requests; plain `scan` is passive.

After every command or help request, lines beginning `Next:` offer alternatives that are valid in the current state. Choose one; they are not a sequence to run together. The full `help` output remains a syntax reference, while `Next:` lines use known AP/client numbers and actual capture IDs/sequences. Suggestions never run a command.

After `target select`, the board suggests `clients watch 30`, `clients start 30`, passive `capture stream 60`, and `audit`. It does **not** suggest a request to an undiscovered client. Once discovery has finished and rows exist, the `wifi` build can show runnable choices such as `capture stream 60 deauth 2`, with the corresponding MAC address and logging reminder. A new discovery, clear or target change invalidates the old choices.

| Command / options | Available next steps |
| --- | --- |
| `show`, `status`, `audit`, `help`, topic help and `--help` | Commands allowed by the current radio, target and capture state. |
| `scan [passive\|active]`, `wifi scan [passive\|active]` | While running: `status` or `stop`. After completion without a target: concrete `target select N` choices from actual scan rows, or a new scan. |
| `wifi aps`, `wifi ap N` | Target selection when no target is selected; otherwise actions for the current selected target. |
| `target select N`, `target set MAC [channel]`, `target show`, `target clear` | Discovery and passive capture only when a target exists. Clearing the target offers only an available scan selection, a new scan or help. |
| `clients start [seconds]`, `clients watch [seconds]` | During discovery: `clients status`, `clients list`, or `clients stop`. A watch prints fresh suggestions after its final table. |
| `clients status`, `clients list`, `clients stop`, `clients clear` | Choices reflect active discovery or the saved table. Empty/cleared tables never produce numbered request suggestions. Passive capture remains available with a selected AP. |
| `capture start [seconds] [epoch]`, `capture read ID SEQ`, `capture ack ID SEQ` | For the owning console: read the actual current sequence, ACK pending DATA after validation/saving, or close a fully drained capture. No premature ACK or close. |
| `capture stream [seconds] [epoch]`, combined stream/request | Inspect or stop the capture; no manual read/ACK/close during automatic streaming. Completion restores idle choices. |
| `capture status`, `capture stop`, `capture discard`, `capture close ID` | Suggestions reflect retained data, current ownership and whether the session has been released. |
| `deauth status`, `deauth stop`, both `deauth once` forms | A new request appears only for an owned, active, unexpired capture with its header acknowledged, known clients, supported backend, no required PMF evidence and no previous request. Otherwise only valid capture/status/cancellation choices appear. |
| `stop` | Progress/status while cancellation or draining is pending; idle choices once the job is released. |
| `reset` | After reboot/reconnection: `scan` and `help`; old targets and client numbers are gone. |

The same filtering applies after command errors. Another console's capture never produces read/ACK/close/discard or new-request suggestions for this connection. Commands may still fail if hardware fails or state changes after the suggestion was printed. Typed MAC arguments remain supported; suggestions use only observed clients and never invent a MAC or select a client automatically.

To save a capture, first enable **Session â†’ Logging â†’ All session output** in PuTTY and choose a new log file, such as `putty-session.log` in this project's `captures` directory. Use a log directory that already exists. PuTTY can enable logging through Change Settings on an open connection. See the [official logging reference](https://the.earth.li/~sgtatham/putty/0.85/htmldoc/Chapter4.html#config-logging).

For a passive capture, enter:

```text
capture stream 60
```

The board streams text lines beginning `PCAP BEGIN`, `PCAP DATA` and finally `PCAP END`. After timeout it drains pending data, prints a summary and releases the radio. To end early, enter `capture stop` and wait for `PCAP END`. A terminal stream needs no manual read/ACK commands. The optional second argument is Unix seconds, for example `capture stream 60 1700000000`; without it the PCAP uses epoch 0 plus elapsed time.

For capture with one request to your explicitly chosen client, use this **instead of the passive start command**:

```text
capture stream 60 deauth 02:00:00:00:00:02
```

Replace the synthetic MAC with your test client's current address from `clients watch`. Enable logging first, enter this one command, then leave it running. This avoids trying to type another command while PCAP data scrolls through PuTTY. The board validates the full command, starts capture, emits its global header and schedules request ID 1 through the existing request handler. The next service poll checks capture/PMF state before the first SDK call; there is no added delay. The existing six-call limit, spacing, two-second deadline and cancellation behavior apply. Both `CAPTURE` and `DEAUTH` summaries print automatically after `PCAP END`.

You can use the displayed client number instead of its MAC. For example, if your chosen device is `CLIENT 2`, the combined command is:

```text
capture stream 60 deauth 2
```

All board commands accepting a client support this choice: `capture stream 60 deauth 2`, `deauth once 2`, and `deauth once <capture-id> 2 <request-id>`. Their MAC forms continue to work. Numbers are 1-based rows in the latest discovery table for the selected BSSID/channel, with a maximum of 32. Run `clients list` to review them. A new discovery replaces the table; `clients clear`, target set/select/clear (even reselecting the same AP), or reboot clears it. Choose again after those operations. AP scan numbers and client numbers are separate lists.

The board resolves a number to its MAC before scheduling, and `DEAUTH client=...` always reports that MAC. Retrying by number or by its equivalent MAC refers to the same request. Invalid/missing numbers cannot start a combined capture or request. An explicit MAC does not require discovery.

The `wifi` build (the default) is required; an unsupported request or invalid client is rejected before capture starts. Optional Unix seconds go last: `capture stream 60 deauth 02:00:00:00:00:02 1700000000`. An error after capture has started (such as newly observed required PMF) leaves passive capture running. The existing `deauth once <client>` shortcut remains available after the first `PCAP DATA` line; retries with the same MAC report the same request and cannot schedule another burst. `deauth stop` cancels remaining calls while capture continues. There is no need to type status queries during streaming; inspect the automatic summaries afterward.

After `PCAP END`, close the log (close PuTTY or disable logging), then convert it **offline** in PowerShell:

```powershell
# Once: build/install the sibling ../putty-log2pcap Rust project (requires Rust).
.\scripts\setup-log-exporter.ps1
.\scripts\wifi.ps1 export-log captures\putty-session.log --output captures\terminal.pcap
```

`export-log` now invokes the standalone **[Rust `putty-log2pcap`](https://github.com/securecodelabs/putty-log2pcap-public/blob/main/README.md)** executable. Keep its source beside this repository at `../putty-log2pcap-public/`, relative to the repository root. The Python module is only an adapter; there is no Python conversion fallback. Setup installs the release executable at `.tools/putty-log2pcap/putty-log2pcap.exe`. Supply `-SourcePath <directory>` to setup to build an alternate checkout, or set `FZWIFI_LOG_EXPORTER` to an existing executable. Re-run setup after changing Rust sources.

This export does not open a COM port. It checks stream identity, chunk sequence, CRC, final byte/record counts and PCAP framing, then creates the PCAP and JSON sidecar. For multiple streams in one log, use `--capture-index 2` to select the second occurrence, independently of capture IDs that can repeat after reboot. Use a new output name for each export. Sidecars now also identify the exporter and metadata schema version. Framing validation does not validate an EAPOL exchange.

The installed tool can also run directly, without Python:

```powershell
& .\.tools\putty-log2pcap\putty-log2pcap.exe captures\putty-session.log --capture-index 2 --output captures\terminal-2.pcap
```

Terminal streaming releases each chunk after attempting console output. It has **no host acknowledgement or retransmission**; incomplete/corrupted logs are rejected, and failed exports may leave a `.partial` file. Closing USB, resetting or `capture discard` before the end marker invalidates the export. Use PuTTY's original session log, with no added line prefixes; copying visually wrapped text from the screen may damage the data. The existing Windows `capture` command retains its acknowledged/retryable transfer behavior.

## Scan access points

The Windows client is a Python **command-line program**, launched with the project-local interpreter by `wifi.ps1`. It supports `scan`, `clients`, `capture`, and offline `export-log` (delegated to Rust). PuTTY provides the direct board workflow above.

```powershell
.\scripts\wifi.ps1 --help
.\scripts\wifi.ps1 capture --help
.\scripts\wifi.ps1 --port COM6 scan
```

The global `--port` precedes the subcommand. Without it, the client accepts exactly one matching FZWIFI USB device. A Flipper bridge port must be supplied explicitly. Only one Windows application can hold a port at a time.

```text
 1 type=AP 02:00:00:00:00:01 ch=6 RSSI=-42 WPA2 SSID='My test network'
```

Each row is an **access point**, not a discovered client. `ch` is its primary channel; RSSI is signed received signal strength in dBm. Less negative readings mean a stronger received signal under comparable conditions. Scan IDs are temporary; BSSID identifies the AP radio. The board reports up to 32 APs. It reports observed channels, not a spectrum survey or a list of free channels.

Scanning is passive by default. `scan --active` explicitly enables probe requests. This ESP32-S2 project only covers 2.4 GHz. A dual-band network may advertise the same SSID on different BSSIDs; a phone connected at 5180 MHz is using 5 GHz and its exchange will not be captured here.

## Discover clients of a selected AP

After scanning, select the AP's BSSID and channel and listen for its client traffic:

```powershell
.\scripts\wifi.ps1 --port COM6 clients --bssid 02:00:00:00:00:01 --channel 6 --seconds 30
# Alternatively, require a unique SSID/channel scan match:
.\scripts\wifi.ps1 --port COM6 clients --ssid "My test network" --channel 6 --seconds 30
```

Discovery is passive, defaults to 30 seconds and accepts 1â€“600 seconds. During that window, ordinary use of your test device (for example, browsing a page) can make it visible. The result is printed when observation finishes:

```text
 1 type=CLIENT 02:00:00:00:00:02 ch=6 RSSI=-55 tx=12 rx=8 age_ms=300 evidence=data
 2 type=CLIENT 02:00:00:00:00:03 ch=6 RSSI=unknown tx=0 rx=4 age_ms=1200 evidence=data
```

`tx` counts observed client-to-AP frames; `rx` counts AP-to-client frames, including retries. RSSI is the last signal measurement from a frame **sent by the client**. It stays `unknown` if only AP-to-client frames were heard. `age_ms` is time since the last observed frame, measured when the table is read.

The table holds the first 32 distinct client addresses, keeps updating existing rows when full, and reports `overflow` for additional eligible frames it cannot add. It stores no payloads or PCAP. These are address observations, not a verified list of currently associated devices: sleeping clients can be missed, MACs can be randomized or spoofed, and downlink-only observations do not establish that a client replied. Management frames, including injected deauthentication frames, do not create entries.

To use a discovered client in a bounded test, explicitly choose its MAC or number for the [capture request option](#optional-targeted-request-during-capture). Discovery itself never schedules a request. Displayed row IDs are temporary and belong to that AP's latest table.

For PuTTY or the Flipper bridge, the corresponding commands are:

```text
target set 02:00:00:00:00:01 6
clients start 30
clients status
clients list
```

`clients list` also works while observation is active. `clients stop` ends it early and retains results; `clients clear` removes the completed table. Starting discovery again or setting/clearing the target clears old results. Discovery occupies the radio, so finish or stop it before scanning or starting capture. Timeout releases the radio immediately after the next service poll; there is no capture stream to drain. Ctrl+C asks discovery to stop and closes the Windows port. A lost start acknowledgement also triggers cleanup.

Both firmware profiles support this command. Build and flash matching firmware before using the updated client. Physical discovery and transport behavior need separate device validation; see [testing limits](testing.md).

## Save a passive capture

```powershell
# Select an unambiguous SSID from a passive scan:
.\scripts\wifi.ps1 --port COM6 capture --ssid "My test network" --seconds 60 --output captures\test.pcap

# Require the SSID to match a particular channel:
.\scripts\wifi.ps1 --port COM6 capture --ssid "My test network" --channel 6 --seconds 60 --output captures\channel6.pcap

# Skip the initial scan when both BSSID and channel are known:
.\scripts\wifi.ps1 --port COM6 capture --bssid 02:00:00:00:00:01 --channel 6 --seconds 60 --output captures\selected.pcap
```

Supply exactly one of `--ssid` and `--bssid`. SSID selection requires exactly one matching AP after any channel filter. BSSID without a channel also scans to find it. If selection is absent or ambiguous, supply the exact 2.4 GHz BSSID and channel. Channels accepted by the parser are 1â€“14; the SDK's country settings can further restrict actual operation.

The client supplies PC UTC as the timestamp anchor, starts capture, and drains records continuously. Duration defaults to 60 seconds and accepts 1â€“600. Capturing does not force a reconnect: EAPOL may remain zero unless authentication traffic occurs on that BSSID/channel. For a manual reconnect test, start capture first, then disconnect/reconnect your test client while it is running.

Successful output includes:

| File | Contents |
| --- | --- |
| `selected.pcap` | Classic PCAP, with radiotap channel/RSSI per packet |
| `selected.pcap.json` | BSSID/channel, timestamp anchor, counts, SHA-256 and board status |

The client first writes `selected.pcap.partial` exclusively. It verifies chunk CRCs and final session, byte, packet and PCAP framing checks before producing the final file. It does not intentionally overwrite existing final, partial or sidecar files. Use a new output name for every attempt. See [file format and metadata](protocol.md#capture-file-format).

### Interpreting results

- `seen`: frames presented to the capture engine while active.
- `retained`: records stored; `bytes` excludes the 24-byte file header.
- `filtered`: traffic outside the selected profile, including sampled-out context.
- `invalid`: malformed or oversized input; `dropped`: eligible records lost to a full RAM queue.
- `eapol`, `m1`â€“`m4`: observations before queue admission, so they can include duplicates or packets subsequently dropped.
- `pmf_ap`: strongest valid PMF advertisement observed during this capture; it is not a client's negotiated state.
- `validation=unvalidated`: authentication exchanges have **not** been cryptographically validated.

A successful transfer proves file/transport consistency, not that a usable password-verification exchange was captured. This repository does not convert captures to Hashcat format or crack passwords. Open PCAP in an external analyzer for further inspection.

## Optional targeted request during capture

Requires the `wifi` firmware and a chosen client MAC or discovery-table number. Use the client's current per-network address; phones may randomize it. This command operates the radio and is intended for an authorized test network:

```powershell
.\scripts\wifi.ps1 --port COM6 capture --bssid 02:00:00:00:00:01 --channel 6 --seconds 60 --output captures\reconnect.pcap --deauth-client 02:00:00:00:00:02 --deauth-after 2
```

`--deauth-client 2` is also accepted when client 2 exists in the board's completed discovery table for the requested BSSID/channel. The Windows client reads and validates that table, prints the resolved MAC, and retains it before `target set` clears the board's table. It sends the MAC for the actual request and retries. It does not start discovery automatically; a missing, active or mismatched table is an error. The MAC form continues to work without a table.

The client uses the **same serial connection** for capture and the optional request. It checks firmware capability, stores and ACKs the capture header, then requests one burst after the delay. `--deauth-after` defaults to 2 seconds and must be nonnegative and shorter than the capture. Identical retries use request ID 1 and cannot schedule a second burst.

The job makes at most six SDK TX calls with a two-second scheduling deadline; this is not a measurement of all physical transmissions or responses. An SDK call already in progress cannot be recalled or given a hard return-time guarantee. `accepted` means the SDK returned success, not that the client disconnected. Known required-PMF evidence blocks/cancels pending sends. The sidecar records final state, counters and `delivery=unverified`. If capture ends before the delay, it records `state=not_requested`.

Request replies can briefly pause stream draining; inspect `dropped`. The optional backend is pinned to one SDK archive. Live targeted testing retained a fresh handshake after a reported 2.4 GHz reconnect and verified it against the known password. Independent TX measurement and hardware cancellation/PMF checks remain pending. See [architecture](architecture.md#optional-request-lifecycle) for timing, cancellation and concurrency limits.

A phone may reconnect to the same SSID on **5 GHz** after the request. The board remains on its selected 2.4 GHz channel and cannot capture that new exchange. Verify the phone's BSSID/frequency after reconnection; for a subsequent handshake-capture test, use a 2.4 GHz-only test SSID.

## Stop, recover and release the radio

Press **Ctrl+C** in the Windows client to interrupt. It attempts `capture discard`, closes the port and leaves any `.partial` file for inspection. A partial file is not a validated final capture and cannot be resumed across sessions.

| Action | Capture | Pending request | Ownership/data |
| --- | --- | --- | --- |
| `deauth stop` | Continues | Cancelled | Preserved |
| `capture stop` or `stop` | Stops | Cancelled | Queued bytes retained; drain and close |
| `capture discard` from owner | Stops | Cancelled | Released; old bytes no longer readable |
| Close/unplug direct USB | Stops on session invalidation | Cancelled when serviced | Owner released |
| Close UART terminal | Not detectable by board | Deadlines still apply | Reopen the same transport to drain/discard |
| `reset` | Stops, then board reboots | Cancelled | RAM state lost |

`stop` also requests asynchronous scan cancellation and stops client discovery. Either console can stop; only the owner can consume or discard its capture. A stopped, undrained capture still blocks scans, discovery and target changes. In PuTTY on its owning transport, use `capture discard` when you do not need those bytes.

Cleanup also runs if a start reply is lost: the board may have started even when the client did not receive confirmation. A disk/rename failure can leave both partial data and a sidecar because metadata is written before the final rename; keep them together for diagnosis, then select a fresh output name.

## Troubleshooting

| Symptom | Check/action |
| --- | --- |
| No application port | Use a data cable; RESET without BOOT; distinguish ROM/application ports with `ports.ps1` |
| Port cannot open | Close PuTTY, qFlipper or another client; pass `--port` explicitly |
| Typed characters invisible | Enable PuTTY local echo and local line editing |
| No USB command replies | Ensure DTR is asserted and the application firmware is running |
| Unknown `wifi` or `capture` | Flash a compatible current build; building alone does not update the board |
| Busy after timeout | Drain and close, or discard through the owner; timeout does not release unread data |
| No EAPOL after reconnect | Verify the client's actual BSSID and 2.4 GHz channel; reconnect inside the capture window |
| `dropped` grows | Drain continuously; avoid competing port users and long host stalls |
| Target absent/ambiguous | Check scan/channel; use exact BSSID plus channel; scan list is capped at 32 |
| Incomplete listing/retries exhausted | Inspect cable/port and retry to a new filename; malformed replies are rejected |
| Optional request unsupported | Build **and flash** `wifi`; query `deauth status` |
| Request completes but no reconnect | API acceptance is not delivery; PMF or client behavior can prevent the effect |
| VS Code include underlines | Follow [IntelliSense setup](development.md#editor-configuration) |
