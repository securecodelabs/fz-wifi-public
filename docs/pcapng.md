# PCAPNG migration and metadata contract

See the [capture-format validation guide](pcapng-audit.md) for independent reader checks,
failure-injection results, fixes and remaining hardware-validation limits.

The migration has three gates: desktop writers and metadata readers; the Flipper
SD writer; then PCAPNG defaults after compatibility and failure-path checks.
The board's classic PCAP/Radiotap stream and CRC/sequence/ACK protocol stay intact.
Existing PCAP captures remain supported. Hashcat output remains `.hc22000`.

## Container profile

Writers emit little-endian PCAPNG 1.0 with one Section Header Block, one Interface
Description Block (link type 127, snap length 2319, microsecond timestamps), and
Enhanced Packet Blocks. Packet bytes, lengths and timestamps are preserved.
Use one interface for one board; retries do not create fictitious interfaces.
No synthetic wireless frames are generated from metadata.

A final Interface Statistics Block for interface zero contains a standard UTF-8
`opt_comment` option beginning with `FZWIFI_META_V1\n`, followed by one JSON object:

```json
{
  "schema": "fz-wifi.capture",
  "version": 1,
  "source_format": "pcap-radiotap",
  "source_records": 0,
  "source_bytes": 24,
  "capture": {}
}
```

`source_records` counts packets and `source_bytes` is the classic PCAP stream size,
including its 24-byte global header. `capture` contains the recorder/exporter's
original JSON metadata, including its original schema version. Any `bytes`, `sha256` or stream offsets inside it refer to the source representation,
not the PCAPNG container. `filename` is the recorder-provided output label. Missing fields are unknown, never synthesized evidence.
An `epoch` of zero remains elapsed-only; the container does not establish UTC.

The comment is bounded to 16 KiB including its marker; duplicate envelopes in a
section are invalid. Unknown comments and ordinary third-party PCAPNG remain
supported. Readers expose this information as provenance, never as a substitute
for captured SSID/security data or independently computed validation. The
standard comment option needs no invented private-enterprise number. Tools that
rewrite captures may discard comments; packet-only conversion must remain usable.

The final block is a completion record. A partial file without it is not a
completed system capture, even if an external viewer can read earlier packets.
Custom counts such as eligible-queue drops remain in `capture`; they are not
mislabelled as total interface packet loss. Auto/Batch JSON reports remain separate.

## Required verification

- Packet payload, length, order and microsecond timestamp equality across formats.
- Identical HC22000 records from equivalent captures and all supported ciphers.
- Bounded/malformed metadata, padding, lengths, duplicate/truncated blocks.
- SD short writes, sync/close/rename failures and overwrite protection.
- Bytes saved versus bytes received accounted separately; durable ACKs retained.
- Retries retain one file and their original attempt metadata and matching rules.

References: [PCAPNG specification](https://ietf-opsawg-wg.github.io/draft-ietf-opsawg-pcap/draft-ietf-opsawg-pcapng.html),
[Wireshark output formats](https://www.wireshark.org/docs/wsug_html_chunked/ChIOSaveSection.html).


## Validation scope

The repository includes synthetic format tests. Private historical device and
Wireshark reports are excluded. Use [the validation guide](pcapng-audit.md) for
interoperability checks and [testing limits](testing.md) for hardware boundaries.
