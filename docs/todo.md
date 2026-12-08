# System feature roadmap

Updated: 2026-10-26. This is a backlog, not a claim that the features are implemented.
Cipher work is tracked separately in [cipher-todo.md](cipher-todo.md).

The system already provides AP/client discovery, capture to Flipper SD, structural
handshake validation, single-AP Auto and Batch Auto, and Windows conversion tools.

## Recommended order

- [ ] Detailed security profiles: distinguish AP-advertised choices from the
  client's selected AKM and pairwise/group ciphers; show PMF and WPS advertisement.
- [ ] Capture diagnostics: explain missing messages, unsupported profiles,
  conflicting pairs, missing SSIDs, transfer drops and storage failures.
  Keep observed, structurally validated, exportable and password-verified separate.
- [ ] Flipper capture browser: list sessions by AP/UTC and show client, packet
  counts, M1-M4 indicators, validation, reports and file paths.
- [ ] Portable C HC22000 exporter: convert saved supported captures directly on
  Flipper SD with bounded memory and fixtures shared with the Rust converter.
  Preserve source packets; GPU password checks remain a Windows operation.
- [ ] Interrupted-session recovery: salvage complete records from partial files
  into a new file; offer explicit continuation from trustworthy batch checkpoints.
- [ ] Windows session manager: download, checksum, browse and convert selected
  captures; consolidate existing TXT/JSON reports into a readable HTML report.
- [ ] Passive survey/history: compare saved BSSID inventories, security settings,
  channels and signal trends. Changes are observations, not proof of compromise.
- [ ] Capture health: expose queue drops, UART failures, SD failures and free space
  while recording, with final authoritative counts in the report.

## Later options

- [x] PCAPNG output and embedded recorder metadata; classic PCAP compatibility retained.
  Offline migration checks pass; companion 0.19 is installed and basic device
  checks pass. A short physical SD capture and two 600-second passive recordings
  passed independent validation. The hardware test session was closed;
  multi-attempt capture and SD/power-loss recovery remain unverified.
  See [audit results and limitations](pcapng-audit.md).
- [ ] Channel survey view: sampled AP counts, RSSI and packet activity per channel.
  This is not a complete interference measurement. Survey and channel-locked
  capture must have explicit ownership of the single radio.
- [ ] Protocol capability negotiation and version checks across firmware/app/tools.
- [ ] General timezone/UTC configuration instead of a fixed Lithuania RTC policy.

5 GHz reception requires different radio hardware; the official ESP32-S2 board is
2.4 GHz only. Broadening cipher parsing does not change radio capabilities.

## References

- [ESP32-S2 datasheet](https://www.espressif.com/sites/default/files/documentation/esp32-s2_datasheet_en.pdf)
- [PCAPNG format work](https://datatracker.ietf.org/doc/draft-ietf-opsawg-pcapng/)
