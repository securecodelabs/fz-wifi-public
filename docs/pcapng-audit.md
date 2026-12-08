# Capture-format validation

The source contains offline tests for PCAPNG block sizes, padding, packet fields,
metadata limits and malformed input. See [the contract](pcapng.md) and
[the test guide](testing.md). The classic PCAP stream remains the transport format.

An independent reader can compare packet payloads, lengths and timestamps before
and after a format conversion. Embedded metadata records provenance and is not
proof of UTC accuracy, complete authentication or successful file finalization.

Private historical Wireshark reports and device recordings are excluded from this
public snapshot. Reproduce checks with synthetic input; do not upload real captures.
Physical multi-attempt recording, USB load and SD/power-loss durability require
separate hardware testing. This preparation claims no new device validation.
