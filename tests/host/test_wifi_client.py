"""Offline tests only: no serial device is opened and no radio is used."""
import contextlib
import hashlib
import json
from unittest import mock
import importlib.util
import itertools
import io
from pathlib import Path
import struct
import sys
import tempfile
import unittest
import zlib

ROOT = Path(__file__).resolve().parents[2]
# Match execution from scripts/wifi_console.py for its sibling module imports.
sys.path.insert(0, str(ROOT / "scripts"))
SPEC = importlib.util.spec_from_file_location("wifi_console", ROOT / "scripts" / "wifi_console.py")
client = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(client)
from terminal_capture import exporter_path
VERIFY_SPEC = importlib.util.spec_from_file_location("verify_usb", ROOT / "scripts" / "verify_usb.py")
usb_verifier = importlib.util.module_from_spec(VERIFY_SPEC)
VERIFY_SPEC.loader.exec_module(usb_verifier)
FIXTURE = ROOT / ".tools" / "test-build" / "capture-fixture.pcap"


def capture_line(data, **overrides):
    fields = dict(id=1, active=0, queued=0, sequence=4, reason="timeout", seen=4, retained=4,
                  bytes=len(data) - 24, dropped=0, invalid=0, filtered=0, eapol=3,
                  m1=1, m2=1, m3=1, m4=0, validation="unvalidated", pmf_ap="unknown")
    fields.update(overrides)
    return "CAPTURE " + " ".join(f"{key}={value}" for key, value in fields.items())


class FakeConsole:
    def __init__(self, chunks, corrupt_once=False, lose_ack=False):
        self.chunks = chunks
        self.corrupt_once = corrupt_once
        self.lose_ack = lose_ack
        self.commands = []
        self.pending = []
        self.acks = []

    def send(self, command):
        self.commands.append(command)
        words = command.split()
        sequence = int(words[-1])
        if words[1] == "read":
            if sequence == len(self.chunks):
                self.pending.append(f"END 1 {sequence}")
            else:
                payload = self.chunks[sequence]
                crc = zlib.crc32(payload)
                if self.corrupt_once:
                    crc ^= 1
                    self.corrupt_once = False
                self.pending.append(f"DATA 1 {sequence} {len(payload)} {crc:08x} {payload.hex()}")
        else:
            self.acks.append(sequence)
            if self.lose_ack:
                self.lose_ack = False
                self.pending.append(None)
            else:
                self.pending.append(f"ACK 1 {sequence}")

    def line(self):
        return self.pending.pop(0) if self.pending else None

    def wait(self, prefix, timeout=5, exact=False):
        result = self.line()
        if result is None:
            raise TimeoutError()
        if result != prefix:
            raise AssertionError(result)
        return result


class FakeSerial:
    def __init__(self, lines=()):
        self.lines = list(lines)
        self.written = bytearray()
        self.closed = False

    def write(self, data):
        self.written.extend(data)

    def read_until(self, delimiter, size):
        return self.lines.pop(0) if self.lines else b""

    def close(self):
        self.closed = True


class ClientTests(unittest.TestCase):
    def test_usb_verifier_consumes_guidance_and_exact_final_prompt(self):
        wire = io.BytesIO(usb_verifier.READY + b"Next: scan - scan for access points\r\nNext: help - syntax\r\n> ")
        usb_verifier.startup(wire)
        self.assertEqual(wire.read(), b"")

    def test_usb_verifier_rejects_missing_prompt_or_unexpected_output(self):
        for wire in (b"Next: scan - scan\r\n", b">", b"error: bad\r\n> ", b"Next: scan", b"x" * 1024):
            with self.subTest(wire=wire[:40]), self.assertRaises(AssertionError):
                usb_verifier.presentation(io.BytesIO(wire))

    def test_fragmented_guidance_is_separate_from_replies(self):
        serial = FakeSerial([b"Nex", b"t: capture read 1 0 - read current chunk\r", b"\n", b"ACK 1 0\r\n"])
        console = client.Console(serial)
        self.assertIsNone(console.line())
        self.assertIsNone(console.line())
        self.assertIsNone(console.line())
        self.assertEqual(console.line(), "ACK 1 0")

    def test_guidance_cannot_hide_a_following_protocol_error(self):
        serial = FakeSerial([b"Next: help - list command syntax\r\n", b"error: wrong sequence\r\n"])
        with self.assertRaisesRegex(client.ProtocolError, "wrong sequence"):
            client.Console(serial).wait("ACK ")

    def test_prompt_fragment_does_not_prefix_a_reply(self):
        port = FakeSerial([b">", b" ", b"\r\n", b"OK target selected\r\n"])
        console = client.Console(port)
        self.assertIsNone(console.line())
        self.assertIsNone(console.line())
        self.assertIsNone(console.line())
        self.assertEqual(console.line(), "OK target selected")

    def test_prompt_does_not_hide_command_errors(self):
        console = client.Console(FakeSerial([b"> \r\n", b"error: busy\r\n"]))
        with self.assertRaisesRegex(client.ProtocolError, "busy"):
            console.command("capture start 60")

    def test_prompt_does_not_change_chunk_or_ack_validation(self):
        console = client.Console(FakeSerial([b"> \r\n", b"DATA 1 2 3 352441c2 616263\r\n", b"> \r\n", b"ACK 1 2\r\n"]))
        self.assertEqual(client.read_chunk(console, 1, 2), ("data", b"abc"))
        client.acknowledge(console, 1, 2)

    def test_decode(self):
        self.assertEqual(client.decode_chunk("DATA 1 2 3 352441c2 616263", 1, 2), b"abc")

    def test_reject_bad_crc(self):
        with self.assertRaises(client.ProtocolError):
            client.decode_chunk("DATA 1 2 3 00000000 616263", 1, 2)

    def test_reject_bad_lengths(self):
        for size in (0, 2, 257):
            with self.subTest(size=size), self.assertRaises(client.ProtocolError):
                client.decode_chunk(f"DATA 1 2 {size} 352441c2 616263", 1, 2)

    def test_reject_wrong_session_or_sequence(self):
        for identifier, sequence in ((2, 2), (1, 3)):
            with self.subTest(identifier=identifier, sequence=sequence), self.assertRaises(client.ProtocolError):
                client.decode_chunk(f"DATA {identifier} {sequence} 3 352441c2 616263", 1, 2)

    def test_reject_bad_encoding(self):
        for line in ("DATA", "DATA 1 2 3 xxxx 616263", "DATA 1 2 3 352441c2 badhex"):
            with self.subTest(line=line), self.assertRaises(client.ProtocolError):
                client.decode_chunk(line, 1, 2)

    def test_corruption_is_retried_before_writing(self):
        console = FakeConsole([b"abc"], corrupt_once=True)
        sink = io.BytesIO()
        self.assertEqual(client.receive_capture(console, 1, sink, 5), 3)
        self.assertEqual(sink.getvalue(), b"abc")
        self.assertEqual(console.commands.count("capture read 1 0"), 2)

    def test_lost_ack_does_not_duplicate_file_bytes(self):
        console = FakeConsole([b"abc", b"def"], lose_ack=True)
        sink = io.BytesIO()
        client.receive_capture(console, 1, sink, 5)
        self.assertEqual(sink.getvalue(), b"abcdef")
        self.assertEqual(console.acks, [0, 0, 1])

    def test_partial_serial_line_is_not_accepted(self):
        console = client.Console(FakeSerial([b"DATA 1 0 3 352441c2 616263"]))
        self.assertIsNone(console.line())

    def test_ack_requires_exact_sequence(self):
        console = client.Console(FakeSerial([b"ACK 1 10\r\n", b"ACK 1 1\r\n"]))
        self.assertEqual(console.wait("ACK 1 1", exact=True), "ACK 1 1")

    def test_command_limit_and_injection(self):
        console = client.Console(FakeSerial())
        for command in ("x" * 64, "show\nreset", "show\rreset"):
            with self.subTest(command=command), self.assertRaises(ValueError):
                console.send(command)
        console.send("show")
        self.assertEqual(console.serial.written, b"show\r")

    def test_sdk_error_is_not_ignored(self):
        console = client.Console(FakeSerial([b"error: radio start 123\r\n"]))
        with self.assertRaises(client.ProtocolError):
            console.wait("OK")

    def test_scan_decodes_ssid_without_terminal_injection(self):
        serial = FakeSerial([b"OK scan started\r\n", b"SCAN done count=1 total=1 cancelled=0 error=0\r\n",
                             b"APS count=1 total=1 scanning=0\r\n",
                             b"AP 1 bssid=02:00:00:00:00:01 channel=6 rssi=-42 auth=WPA2 auth_id=3 wps=0 ssid_hex=6c61621b\r\n",
                             b"OK aps\r\n"])
        aps = client.scan(client.Console(serial))
        self.assertEqual(aps[0]["ssid"], "lab\x1b")
        self.assertNotIn("\x1b", repr(aps[0]["ssid"]))
        self.assertEqual(serial.written, b"wifi scan passive\rwifi aps\r")

    def test_scan_progress_is_not_mistaken_for_completion(self):
        for active in (False, True):
            with self.subTest(active=active):
                mode = b"active" if active else b"passive"
                serial = FakeSerial([
                    b"OK scan started\r\n",
                    b"SCAN progress completed=0 total=11 channel=1 mode=" + mode + b"\r\n",
                    b"SCAN progress completed=5 total=11 channel=6 mode=" + mode + b"\r\n",
                    b"SCAN progress completed=11 total=11 channel=11 mode=" + mode + b"\r\n",
                    b"SCAN done count=0 total=0 cancelled=0 error=0\r\n",
                    b"APS count=0 total=0 scanning=0\r\n", b"OK aps\r\n"])
                self.assertEqual(client.scan(client.Console(serial), active=active), [])
                self.assertEqual(serial.written, b"wifi scan " + mode + b"\rwifi aps\r")

    def test_firmware_fixture_independent_parser(self):
        self.assertEqual(client.validate_pcap(FIXTURE), 4)
        data = FIXTURE.read_bytes()
        fields = struct.unpack_from("<IIII", data, 24)
        self.assertEqual(fields, (1700000000, 250000, 57, 57))
        self.assertEqual(struct.unpack_from("<b", data, 24 + 16 + 14)[0], -42)

    def test_full_fixture_transfers_with_retry(self):
        expected = FIXTURE.read_bytes()
        chunks = [expected[i:i + 256] for i in range(0, len(expected), 256)]
        console = FakeConsole(chunks, corrupt_once=True, lose_ack=True)
        sink = io.BytesIO()
        client.receive_capture(console, 1, sink, 5)
        self.assertEqual(sink.getvalue(), expected)

    def test_truncated_pcap_rejected(self):
        data = FIXTURE.read_bytes()
        with tempfile.TemporaryDirectory(dir=ROOT / ".tools" / "test-build") as directory:
            path = Path(directory) / "bad.pcap"
            for length in (0, 23, 25, len(data) - 1):
                path.write_bytes(data[:length])
                with self.subTest(length=length), self.assertRaises(client.ProtocolError):
                    client.validate_pcap(path)

    def test_serial_line_survives_timeout_between_fragments(self):
        console = client.Console(FakeSerial([b"ACK 1 ", b"", b"2\r\n"]))
        self.assertIsNone(console.line())
        self.assertIsNone(console.line())
        self.assertEqual(console.line(), "ACK 1 2")

    def test_oversized_line_tail_cannot_become_a_reply(self):
        console = client.Console(FakeSerial([b"x" * 1024, b"ACK 1 2\r\n", b"ACK 1 3\r\n"]))
        self.assertIsNone(console.line())
        self.assertIsNone(console.line())
        self.assertEqual(console.line(), "ACK 1 3")

    def test_scan_rejects_missing_ap_rows(self):
        serial = FakeSerial([b"OK scan started\r\n",
                             b"SCAN done count=1 total=1 cancelled=0 error=0\r\n",
                             b"APS count=1 total=1 scanning=0\r\n", b"OK aps\r\n"])
        with self.assertRaises(client.ProtocolError):
            client.scan(client.Console(serial))

    def test_scan_rejects_invalid_completion(self):
        for fields in ("count=0 total=0 cancelled=0 error=01",
                       "count=33 total=33 cancelled=0 error=0",
                       "count=1 total=0 cancelled=0 error=0"):
            serial = FakeSerial([b"OK scan started\r\n",
                                 ("SCAN done " + fields + "\r\n").encode(), b"OK aps\r\n"])
            with self.subTest(fields=fields), self.assertRaises(client.ProtocolError):
                client.scan(client.Console(serial))

    def test_scan_rejects_bad_or_duplicate_rows(self):
        row = b"AP 1 bssid=02:00:00:00:00:01 channel=6 rssi=-42 auth=WPA2 auth_id=3 wps=0 ssid_hex=6c6162\r\n"
        for rows in ([row, row], [row.replace(b"6c6162", b"zz")],
                     [row.replace(b"AP 1", b"AP 0")],
                     [row.replace(b"channel=6", b"channel=99")],
                     [row.replace(b"bssid=02:00:00:00:00:01", b"bssid=oops")]):
            serial = FakeSerial([b"OK scan started\r\n",
                                 b"SCAN done count=1 total=1 cancelled=0 error=0\r\n",
                                 b"APS count=1 total=1 scanning=0\r\n", *rows, b"OK aps\r\n"])
            with self.subTest(rows=rows), self.assertRaises(client.ProtocolError):
                client.scan(client.Console(serial))

    def test_scan_empty_listing_is_valid(self):
        serial = FakeSerial([b"OK scan started\r\n",
                             b"SCAN done count=0 total=0 cancelled=0 error=0\r\n",
                             b"APS count=0 total=0 scanning=0\r\n", b"OK aps\r\n"])
        self.assertEqual(client.scan(client.Console(serial)), [])

    def test_short_file_write_is_never_acknowledged(self):
        class ShortSink(io.BytesIO):
            def write(self, data):
                return super().write(data[:1])
        console = FakeConsole([b"abc"])
        with self.assertRaises(OSError):
            client.receive_capture(console, 1, ShortSink(), 5)
        self.assertEqual(console.acks, [])

    def test_file_flush_failure_is_never_acknowledged(self):
        class BrokenSink(io.BytesIO):
            def flush(self):
                raise OSError("disk failure")
        console = FakeConsole([b"abc"])
        with self.assertRaises(OSError):
            client.receive_capture(console, 1, BrokenSink(), 5)
        self.assertEqual(console.acks, [])

    def test_permanent_corruption_exhausts_retries_without_ack(self):
        class CorruptConsole(FakeConsole):
            def send(self, command):
                self.corrupt_once = True
                super().send(command)
        console = CorruptConsole([b"abc"])
        with self.assertRaises(client.ProtocolError):
            client.read_chunk(console, 1, 0, retries=3)
        self.assertEqual(console.commands, ["capture read 1 0"] * 3)
        self.assertEqual(console.acks, [])

    def test_scan_requires_matching_header(self):
        for header in (b"", b"APS count=0 total=1 scanning=0\r\n",
                       b"APS count=0 total=0 scanning=1\r\n"):
            serial = FakeSerial([b"OK scan started\r\n",
                                 b"SCAN done count=0 total=0 cancelled=0 error=0\r\n",
                                 header, b"OK aps\r\n"])
            with self.subTest(header=header), self.assertRaises(client.ProtocolError):
                client.scan(client.Console(serial))

    def test_fragmented_chunk_uses_one_request_until_response_deadline(self):
        reply = b"DATA 1 0 3 352441c2 616263\r\n"
        serial = FakeSerial([bytes([byte]) for byte in reply])
        self.assertEqual(client.read_chunk(client.Console(serial), 1, 0), ("data", b"abc"))
        self.assertEqual(serial.written, b"capture read 1 0\r")

    def test_silent_chunk_response_has_bounded_retries(self):
        serial = FakeSerial()
        with mock.patch.object(client.time, "monotonic", side_effect=itertools.count()):
            with self.assertRaises(client.ProtocolError):
                client.read_chunk(client.Console(serial), 1, 0, retries=2)
        self.assertEqual(serial.written, b"capture read 1 0\r" * 2)


class ClientWorkflowTests(unittest.TestCase):
    def run_capture(self, output, bad_count=False, selection=None, aps=None, selection_error=False,
                    start_error=None, start_response=None, status_fields=None, status_extra=""):
        data = FIXTURE.read_bytes()

        class Session(FakeConsole):
            def command(self, command, prefix="OK", timeout=5):
                self.commands.append(command)
                if command == "show":
                    return "hi, world"
                if command.startswith("capture start"):
                    if start_error:
                        raise start_error
                    return "OK capture id=1" if start_response is None else start_response
                if command == "capture status":
                    size = len(data) - 24 + int(bad_count)
                    return capture_line(data, **({"bytes": size} | (status_fields or {}))) + status_extra
                return "OK"

        session = Session([data[i:i + 256] for i in range(0, len(data), 256)])
        connection = mock.Mock()
        selection = selection or ["--bssid", "02:00:00:00:00:01", "--channel", "6"]
        argv = ["wifi_console", "--port", "FAKE", "capture", *selection,
                "--seconds", "1", "--output", str(output)]
        with mock.patch("sys.argv", argv), mock.patch.object(client, "open_console", return_value=connection), \
             mock.patch.object(client, "Console", return_value=session), mock.patch.object(client, "scan", return_value=aps), \
             contextlib.redirect_stdout(io.StringIO()):
            if bad_count or selection_error or start_error or start_response is not None or status_fields or status_extra:
                with self.assertRaises((RuntimeError, TimeoutError, ValueError)):
                    client.main()
            else:
                client.main()
        connection.close.assert_called_once()
        return session

    def test_success_finalizes_pcap_and_metadata(self):
        with tempfile.TemporaryDirectory(dir=ROOT / ".tools" / "test-build") as directory:
            output = Path(directory) / "saved.pcap"
            session = self.run_capture(output)
            self.assertEqual(output.read_bytes(), FIXTURE.read_bytes())
            self.assertFalse(Path(str(output) + ".partial").exists())
            metadata = json.loads(Path(str(output) + ".json").read_text())
            self.assertEqual(metadata["records"], 4)
            self.assertEqual(metadata["sha256"], hashlib.sha256(output.read_bytes()).hexdigest())
            self.assertIn("capture close 1", session.commands)
            self.assertNotIn("capture discard", session.commands)

    def test_incomplete_transfer_keeps_partial_and_releases_board(self):
        with tempfile.TemporaryDirectory(dir=ROOT / ".tools" / "test-build") as directory:
            output = Path(directory) / "saved.pcap"
            session = self.run_capture(output, bad_count=True)
            self.assertFalse(output.exists())
            self.assertFalse(Path(str(output) + ".json").exists())
            self.assertEqual(Path(str(output) + ".partial").read_bytes(), FIXTURE.read_bytes())
            self.assertIn("capture discard", session.commands)

    def test_existing_output_is_rejected_before_opening_port(self):
        with tempfile.TemporaryDirectory(dir=ROOT / ".tools" / "test-build") as directory:
            output = Path(directory) / "saved.pcap"
            output.write_bytes(b"keep me")
            argv = ["wifi_console", "capture", "--bssid", "02:00:00:00:00:01", "--output", str(output)]
            with mock.patch("sys.argv", argv), mock.patch.object(client, "open_console") as opened, \
                 contextlib.redirect_stderr(io.StringIO()), self.assertRaises(SystemExit):
                client.main()
            opened.assert_not_called()
            self.assertEqual(output.read_bytes(), b"keep me")

    def test_ssid_selection_honors_requested_channel(self):
        aps = [{"ssid": "lab", "bssid": "02:00:00:00:00:01", "channel": "6"},
               {"ssid": "lab", "bssid": "02:00:00:00:00:02", "channel": "11"}]
        with tempfile.TemporaryDirectory(dir=ROOT / ".tools" / "test-build") as directory:
            output = Path(directory) / "selected.pcap"
            session = self.run_capture(output, selection=["--ssid", "lab", "--channel", "6"], aps=aps)
            self.assertIn("target set 02:00:00:00:00:01 6", session.commands)
            self.assertEqual(json.loads(Path(str(output) + ".json").read_text())["channel"], 6)

    def test_ssid_channel_mismatch_never_starts_capture(self):
        aps = [{"ssid": "lab", "bssid": "02:00:00:00:00:02", "channel": "11"}]
        with tempfile.TemporaryDirectory(dir=ROOT / ".tools" / "test-build") as directory:
            output = Path(directory) / "selected.pcap"
            session = self.run_capture(output, selection=["--ssid", "lab", "--channel", "6"],
                                       aps=aps, selection_error=True)
            self.assertFalse(any(c.startswith(("target set", "capture start")) for c in session.commands))
            self.assertFalse(output.exists())
            self.assertFalse(Path(str(output) + ".partial").exists())

    def test_lost_start_reply_still_discards_possible_uart_capture(self):
        with tempfile.TemporaryDirectory(dir=ROOT / ".tools" / "test-build") as directory:
            session = self.run_capture(Path(directory) / "lost.pcap", start_error=TimeoutError("reply lost"))
            self.assertEqual(sum(c.startswith("capture start") for c in session.commands), 1)
            self.assertIn("capture discard", session.commands)

    def test_malformed_start_reply_still_discards_possible_capture(self):
        with tempfile.TemporaryDirectory(dir=ROOT / ".tools" / "test-build") as directory:
            session = self.run_capture(Path(directory) / "bad.pcap", start_response="OK capture id=invalid")
            self.assertIn("capture discard", session.commands)

    def test_invalid_start_session_ids_are_rejected_and_cleaned_up(self):
        for identifier in ("0", "-1", "4294967296", "1junk"):
            with self.subTest(identifier=identifier), tempfile.TemporaryDirectory(dir=ROOT / ".tools" / "test-build") as directory:
                path = Path(directory) / "invalid.pcap"
                session = self.run_capture(path, start_response=f"OK capture id={identifier}")
                self.assertIn("capture discard", session.commands)
                self.assertFalse(any(c.startswith("capture read") for c in session.commands))

    def test_wrong_capture_status_never_finalizes_file(self):
        for fields in ({"id": 2}, {"active": 1}, {"queued": 1}, {"sequence": 0}, {"retained": 5},
                       {"bytes": -1}, {"bytes": "broken"}, {"id": 4294967296}):
            with self.subTest(fields=fields), tempfile.TemporaryDirectory(dir=ROOT / ".tools" / "test-build") as directory:
                path = Path(directory) / "bad.pcap"
                session = self.run_capture(path, status_fields=fields)
                self.assertIn("capture discard", session.commands)
                self.assertFalse(path.exists())
                self.assertFalse(Path(str(path) + ".json").exists())
                self.assertEqual(Path(str(path) + ".partial").read_bytes(), FIXTURE.read_bytes())

    def test_duplicate_capture_status_field_rejected(self):
        with tempfile.TemporaryDirectory(dir=ROOT / ".tools" / "test-build") as directory:
            path = Path(directory) / "bad.pcap"
            session = self.run_capture(path, status_extra=" id=1")
            self.assertIn("capture discard", session.commands)
            self.assertFalse(path.exists())

    def test_capture_status_accepts_previous_firmware_without_pmf_field(self):
        line = capture_line(FIXTURE.read_bytes()).replace(" pmf_ap=unknown", "")
        self.assertEqual(client.parse_capture_status(line, 1)["id"], "1")

    def test_capture_status_rejects_missing_malformed_or_out_of_range_metadata(self):
        base = capture_line(FIXTURE.read_bytes())
        variants = [base.replace(" queued=0", ""), base.replace("queued=0", "queued"),
                    base.replace("reason=timeout", "reason=running"),
                    base.replace("validation=unvalidated", "validation=verified"),
                    base.replace("pmf_ap=unknown", "pmf_ap=protected"),
                    base.replace("seen=4", "seen=4294967296"),
                    capture_line(FIXTURE.read_bytes(), bytes=1048577), "BAD " + base]
        for line in variants:
            with self.subTest(line=line), self.assertRaises(client.ProtocolError):
                client.parse_capture_status(line, 1)

    def test_capture_status_accepts_empty_drained_capture(self):
        data = FIXTURE.read_bytes()[:24]
        fields = client.parse_capture_status(capture_line(data, seen=0, retained=0, sequence=1, eapol=0, m1=0, m2=0, m3=0), 1)
        self.assertEqual(fields["retained"], "0")

    def test_port_is_closed_even_if_cleanup_is_interrupted(self):
        connection, console = mock.Mock(), mock.Mock()
        def command(text, *args):
            if text.startswith("capture start"):
                raise TimeoutError("lost reply")
            if text == "capture discard":
                raise KeyboardInterrupt()
            return "OK"
        console.command.side_effect = command
        with tempfile.TemporaryDirectory(dir=ROOT / ".tools" / "test-build") as directory:
            argv = ["wifi_console", "capture", "--bssid", "02:00:00:00:00:01", "--channel", "6",
                    "--output", str(Path(directory) / "interrupted.pcap")]
            with mock.patch("sys.argv", argv), mock.patch.object(client, "open_console", return_value=connection), \
                 mock.patch.object(client, "Console", return_value=console), self.assertRaises(KeyboardInterrupt):
                client.main()
        connection.close.assert_called_once()

    def test_late_start_reply_cannot_masquerade_as_discard_confirmation(self):
        class DelayedSerial(FakeSerial):
            def write(self, data):
                super().write(data)
                if data == b"show\r":
                    self.lines.append(b"hi, world\r\n")
                elif data.startswith(b"target set"):
                    self.lines.append(b"OK target selected\r\n")
                elif data == b"capture discard\r":
                    self.lines.extend([b"OK capture id=1\r\n", b"OK capture discarded\r\n"])
        serial = DelayedSerial()
        with tempfile.TemporaryDirectory(dir=ROOT / ".tools" / "test-build") as directory:
            argv = ["wifi_console", "capture", "--bssid", "02:00:00:00:00:01", "--channel", "6",
                    "--output", str(Path(directory) / "lost.pcap")]
            with mock.patch("sys.argv", argv), mock.patch.object(client, "open_console", return_value=serial), \
                 mock.patch.object(client.time, "monotonic", side_effect=itertools.count(step=0.1)), \
                 self.assertRaises(TimeoutError):
                client.main()
        self.assertTrue(serial.closed)
        self.assertIn(b"capture discard\r", serial.written)
        self.assertEqual(serial.lines, [])

SCAN_FIXTURE = ROOT / ".tools" / "test-build" / "scan-fixture.txt"


class ScanTests(unittest.TestCase):
    @staticmethod
    def row(channel=6, rssi=-42, ssid_hex="6c6162"):
        return (f"AP 1 bssid=02:00:00:00:00:01 channel={channel} rssi={rssi} "
                f"auth=WPA2 auth_id=3 wps=0 ssid_hex={ssid_hex}")

    def fixture_lines(self):
        return [b"OK scan started\r\n", b"SCAN done count=32 total=40 cancelled=0 error=0\r\n",
                *SCAN_FIXTURE.read_bytes().splitlines(keepends=True)]

    def test_scan_accepts_firmware_generated_full_listing(self):
        serial = FakeSerial(self.fixture_lines())
        aps = client.scan(client.Console(serial))
        self.assertEqual(len(aps), 32)
        self.assertEqual(aps[0]["ssid"], "")
        self.assertEqual(aps[0]["channel"], "1")
        self.assertEqual(aps[0]["rssi"], "-30")
        self.assertEqual(aps[-1]["id"], 32)
        self.assertEqual(aps[-1]["bssid"], "02:00:00:00:00:20")
        self.assertEqual(aps[-1]["channel"], "14")
        self.assertEqual(aps[-1]["rssi"], "-90")
        self.assertEqual(aps[-1]["auth"], "OTHER")
        self.assertEqual(aps[-1]["ssid"], "z" * 32)

    def test_parse_ap_accepts_channel_and_signal_boundaries(self):
        for channel, rssi in ((1, -128), (14, 127), (6, 0)):
            with self.subTest(channel=channel, rssi=rssi):
                ap = client.parse_ap(self.row(channel, rssi))
                self.assertEqual(int(ap["channel"]), channel)
                self.assertEqual(int(ap["rssi"]), rssi)

    def test_parse_ap_rejects_invalid_channel_and_signal_ranges(self):
        for channel, rssi in ((0, -42), (15, -42), (6, -129), (6, 128)):
            with self.subTest(channel=channel, rssi=rssi), self.assertRaises(client.ProtocolError):
                client.parse_ap(self.row(channel, rssi))

    def test_parse_ap_handles_hidden_unicode_and_maximum_byte_length_ssids(self):
        for name in ("", "Network with spaces", "Tinklas-ą", "ą" * 16):
            with self.subTest(name=name):
                ap = client.parse_ap(self.row(ssid_hex=name.encode("utf-8").hex()))
                self.assertEqual(ap["ssid"], name)

    def test_parse_ap_rejects_oversized_or_odd_length_ssid_hex(self):
        for encoded in ("61" * 33, "6"):
            with self.subTest(encoded=encoded), self.assertRaises(client.ProtocolError):
                client.parse_ap(self.row(ssid_hex=encoded))

    def test_invalid_utf8_ssid_is_displayable(self):
        self.assertEqual(client.parse_ap(self.row(ssid_hex="fffe"))["ssid"], "\ufffd\ufffd")

    def test_cancelled_scan_never_requests_ap_listing(self):
        serial = FakeSerial([b"OK scan started\r\n",
                             b"SCAN done count=0 total=0 cancelled=1 error=0\r\n"])
        with self.assertRaises(client.ProtocolError):
            client.scan(client.Console(serial))
        self.assertEqual(serial.written, b"wifi scan passive\r")

    def test_failed_scan_never_requests_ap_listing(self):
        serial = FakeSerial([b"OK scan started\r\n",
                             b"SCAN done count=0 total=0 cancelled=0 error=-1\r\n"])
        with self.assertRaises(client.ProtocolError):
            client.scan(client.Console(serial))
        self.assertEqual(serial.written, b"wifi scan passive\r")

    def test_scan_completion_timeout_is_bounded(self):
        serial = FakeSerial([b"OK scan started\r\n"])
        with mock.patch.object(client.time, "monotonic", side_effect=itertools.count()):
            with self.assertRaises(TimeoutError):
                client.scan(client.Console(serial))
        self.assertEqual(serial.written, b"wifi scan passive\r")

    def test_full_listing_without_terminator_times_out(self):
        serial = FakeSerial([line for line in self.fixture_lines() if line != b"OK aps\r\n"])
        with mock.patch.object(client.time, "monotonic", side_effect=itertools.count(step=0.1)):
            with self.assertRaises(TimeoutError):
                client.scan(client.Console(serial))
        self.assertEqual(serial.written, b"wifi scan passive\rwifi aps\r")

    def run_scan_cli(self, active=False, lines=None, error=None):
        serial = FakeSerial([b"hi, world\r\n", *(self.fixture_lines() if lines is None else lines)])
        argv = ["wifi_console", "--port", "FAKE", "scan"] + (["--active"] if active else [])
        screen = io.StringIO()
        with mock.patch("sys.argv", argv), mock.patch.object(client, "open_console", return_value=serial), \
             contextlib.redirect_stdout(screen):
            if error is None:
                client.main()
            else:
                with self.assertRaises(error):
                    client.main()
        self.assertTrue(serial.closed)
        return screen.getvalue(), serial.written

    def test_scan_cli_prints_ap_type_channel_signal_security_and_name_from_firmware(self):
        screen, written = self.run_scan_cli()
        self.assertEqual(len(screen.splitlines()), 32)
        self.assertIn(" 1 type=AP 02:00:00:00:00:01 ch=1 RSSI=-30 WPA2 SSID=''", screen)
        self.assertIn("32 type=AP 02:00:00:00:00:20 ch=14 RSSI=-90 OTHER SSID='" + "z" * 32 + "'", screen)
        self.assertEqual(written, b"show\rwifi scan passive\rwifi aps\r")

    def test_scan_cli_active_option_is_forwarded(self):
        _, written = self.run_scan_cli(active=True)
        self.assertEqual(written, b"show\rwifi scan active\rwifi aps\r")

    def test_scan_cli_closes_connection_on_failure(self):
        screen, written = self.run_scan_cli(
            lines=[b"error: scan start 123\r\n"], error=client.ProtocolError)
        self.assertEqual(screen, "")
        self.assertEqual(written, b"show\rwifi scan passive\r")


def deauth_line(state="running", supported=1, capture=1, request=1, client_mac="02:00:00:00:00:02"):
    if state == "idle":
        capture = request = 0
        client_mac = "00:00:00:00:00:00"
    attempted, accepted, error = (6, 6, 0) if state == "complete" else (1, 0, -1) if state == "error" else (0, 0, 0)
    reason = {"idle": "none", "running": "scheduled", "complete": "limit", "cancelled": "stop", "error": "driver"}[state]
    return (f"DEAUTH supported={supported} capture={capture} request={request} state={state} reason={reason} "
            f"client={client_mac} attempted={attempted} accepted={accepted} error={error} limit=6 eapol_observed=0 "
            "pmf_ap=unknown delivery=unverified")


class DeauthTests(unittest.TestCase):
    def test_each_valid_state_accepts_firmware_counter_semantics(self):
        for state in ("idle", "running", "complete", "cancelled", "error"):
            with self.subTest(state=state):
                self.assertEqual(client.parse_deauth(deauth_line(state))["state"], state)
        for state in ("running", "cancelled"):
            line = deauth_line(state).replace("attempted=0 accepted=0", "attempted=5 accepted=5")
            self.assertEqual(client.parse_deauth(line)["accepted"], 5)
        self.assertEqual(client.parse_deauth(deauth_line("idle", supported=0))["supported"], 0)

    def test_inconsistent_state_counters_are_rejected(self):
        cases = [
            deauth_line("complete").replace("attempted=6 accepted=6", "attempted=5 accepted=5"),
            deauth_line().replace("attempted=0 accepted=0", "attempted=6 accepted=6"),
            deauth_line("cancelled").replace("attempted=0 accepted=0", "attempted=6 accepted=6"),
            deauth_line().replace("error=0", "error=-1"),
            deauth_line("error").replace("error=-1", "error=0"),
            deauth_line("error").replace("attempted=1", "attempted=0"),
            deauth_line("error").replace("accepted=0", "accepted=1"),
            deauth_line("cancelled").replace("attempted=0", "attempted=1"),
        ]
        for line in cases:
            with self.subTest(line=line), self.assertRaises(client.ProtocolError):
                client.parse_deauth(line)

    def test_idle_has_no_request_identity_or_activity(self):
        base = deauth_line("idle")
        for old, new in (("capture=0", "capture=1"), ("request=0", "request=1"),
                         ("client=00:00:00:00:00:00", "client=02:00:00:00:00:02"),
                         ("attempted=0", "attempted=1"), ("error=0", "error=-1"),
                         ("eapol_observed=0", "eapol_observed=1")):
            with self.subTest(field=old), self.assertRaises(client.ProtocolError):
                client.parse_deauth(base.replace(old, new))

    def test_nonidle_requires_supported_firmware_and_valid_request_identity(self):
        for state in ("running", "complete", "cancelled", "error"):
            base = deauth_line(state)
            for old, new in (("supported=1", "supported=0"), ("capture=1", "capture=0"),
                             ("request=1", "request=0"), ("02:00:00:00:00:02", "00:00:00:00:00:00"),
                             ("02:00:00:00:00:02", "ff:ff:ff:ff:ff:ff")):
                with self.subTest(state=state, field=old), self.assertRaises(client.ProtocolError):
                    client.parse_deauth(base.replace(old, new))

    def test_error_code_and_integer_width_are_bounded(self):
        for code in (-2147483648, 2147483647):
            self.assertEqual(client.parse_deauth(deauth_line("error").replace("error=-1", f"error={code}"))["error"], code)
        for field, value in (("error", "2147483648"), ("error", "-2147483649"),
                             ("attempted", "9" * 5000), ("capture", "0" * 5000 + "1")):
            old = "error=-1" if field == "error" else f"{field}=1"
            with self.subTest(field=field), self.assertRaises(client.ProtocolError):
                client.parse_deauth(deauth_line("error").replace(old, f"{field}={value}"))

    def test_status_preserves_acceptance_and_pmf_semantics(self):
        line = deauth_line("complete").replace("attempted=0 accepted=0", "attempted=6 accepted=6")
        status = client.parse_deauth(line.replace("pmf_ap=unknown", "pmf_ap=capable"))
        self.assertEqual(status["accepted"], 6)
        self.assertEqual(status["delivery"], "unverified")
        self.assertEqual(status["pmf_ap"], "capable")

    def test_malformed_status_and_impossible_counters_rejected(self):
        base = deauth_line()
        for line in (base.replace("accepted=0", "accepted=1"), base.replace("attempted=0", "attempted=7"),
                     base.replace("capture=1", "capture=4294967296"), base.replace("limit=6", "limit=100"),
                     base.replace("delivery=unverified", "delivery=confirmed"), base + " extra=1",
                     base.replace("pmf_ap=unknown", "pmf_ap=negotiated"), "DEAUTH bad"):
            with self.subTest(line=line), self.assertRaises(client.ProtocolError):
                client.parse_deauth(line)

    def test_once_ignores_stale_reply(self):
        serial = FakeSerial([(deauth_line(capture=2) + "\r\n").encode(),
                             (deauth_line(request=2) + "\r\n").encode(),
                             (deauth_line() + "\r\n").encode()])
        result = client.deauth_once(client.Console(serial), 1, "02:00:00:00:00:02")
        self.assertEqual(result["request"], 1)
        self.assertEqual(serial.written, b"deauth once 1 02:00:00:00:00:02 1\r")

    def test_once_retries_identical_request_after_lost_reply(self):
        class LostReply(FakeSerial):
            def write(self, data):
                super().write(data)
                if self.written.count(b"\r") == 2:
                    self.lines.append((deauth_line("complete") + "\r\n").encode())
        serial = LostReply()
        with mock.patch.object(client.time, "monotonic", side_effect=itertools.count(step=0.1)):
            status = client.deauth_once(client.Console(serial), 1, "02:00:00:00:00:02")
        self.assertEqual(status["state"], "complete")
        self.assertEqual(serial.written, b"deauth once 1 02:00:00:00:00:02 1\r" * 2)

    def test_once_silent_connection_has_bounded_retries(self):
        serial = FakeSerial()
        with mock.patch.object(client.time, "monotonic", side_effect=itertools.count(step=0.1)), \
             self.assertRaises(client.ProtocolError):
            client.deauth_once(client.Console(serial), 1, "02:00:00:00:00:02")
        self.assertEqual(serial.written.count(b"deauth once"), 3)

    def test_once_rejects_conflicting_client_or_unsupported_reply(self):
        for line in (deauth_line(client_mac="02:00:00:00:00:04"), deauth_line(supported=0),
                     "error: request ID conflicts", "UNSUPPORTED deauth"):
            serial = FakeSerial([(line + "\r\n").encode()])
            with self.subTest(line=line), self.assertRaises(client.ProtocolError):
                client.deauth_once(client.Console(serial), 1, "02:00:00:00:00:02")
            self.assertEqual(serial.written.count(b"deauth once"), 1)

    def test_progress_runs_only_after_bytes_are_stored_and_acknowledged(self):
        console, sink = FakeConsole([b"abc", b"def"]), io.BytesIO()
        seen = []
        client.receive_capture(console, 1, sink, 5,
                               on_progress=lambda: seen.append((sink.getvalue(), console.acks.copy())))
        self.assertEqual(seen, [(b"abc", [0]), (b"abcdef", [0, 1])])

    def test_progress_is_not_called_after_file_write_failure(self):
        sink = mock.Mock()
        sink.write.side_effect = OSError("disk full")
        callback = mock.Mock()
        with self.assertRaises(OSError):
            client.receive_capture(FakeConsole([b"abc"]), 1, sink, 5, on_progress=callback)
        callback.assert_not_called()

    def test_wait_after_header_can_trigger_without_more_packets(self):
        console = FakeConsole([b"abc"])
        callback = mock.Mock()
        with mock.patch.object(client, "read_chunk", side_effect=[("data", b"abc"), ("wait", b""), ("end", b"")]), \
             mock.patch.object(client, "acknowledge"), mock.patch.object(client.time, "sleep"):
            client.receive_capture(console, 1, io.BytesIO(), 5, on_progress=callback)
        self.assertEqual(callback.call_count, 2)

    def test_trigger_delays_and_sends_only_once(self):
        with mock.patch.object(client.time, "monotonic", return_value=10) as clock, \
             mock.patch.object(client, "deauth_once", return_value={"state": "running"}) as once, \
             contextlib.redirect_stdout(io.StringIO()):
            trigger = client.DeauthTrigger(mock.Mock(), 1, "02:00:00:00:00:02", 2)
            trigger()
            once.assert_not_called()
            clock.return_value = 12
            trigger(); trigger()
            once.assert_called_once()

    def test_early_end_reports_no_request(self):
        console = mock.Mock()
        trigger = client.DeauthTrigger(console, 1, "02:00:00:00:00:02", 2)
        self.assertEqual(trigger.result()["state"], "not_requested")
        console.command.assert_not_called()

    def test_final_status_rejects_stale_or_running_job(self):
        for line in (deauth_line(), deauth_line("complete", capture=2),
                     deauth_line("complete", client_mac="02:00:00:00:00:04")):
            console = mock.Mock()
            console.command.return_value = line
            trigger = client.DeauthTrigger(console, 1, "02:00:00:00:00:02", 0)
            trigger.requested = True
            with self.subTest(line=line), self.assertRaises(client.ProtocolError):
                trigger.result()

    def test_cli_validates_deauth_options_before_port_open(self):
        cases = [["--deauth-client", mac] for mac in ("bad", "ff:ff:ff:ff:ff:ff", "00:00:00:00:00:00", "01:00:00:00:00:02",
                                                       "0", "33", "-1", "1x", "1.0", "4294967296", "\u0661")]
        cases += [["--deauth-after", "1"], ["--deauth-client", "02:00:00:00:00:02", "--deauth-after", "-1"],
                  ["--deauth-client", "02:00:00:00:00:02", "--deauth-after", "60"]]
        for options in cases:
            argv = ["wifi_console", "capture", "--bssid", "02:00:00:00:00:01", "--output", "unused.pcap", *options]
            with self.subTest(options=options), mock.patch("sys.argv", argv), \
                 mock.patch.object(client, "open_console") as opened, contextlib.redirect_stderr(io.StringIO()), \
                 self.assertRaises(SystemExit):
                client.main()
            opened.assert_not_called()

    def run_active_capture(self, output, supported=True, fail_request=False, same_mac=False, selection=None, list_bssid=None, list_count=1):
        data = FIXTURE.read_bytes()

        class Session(FakeConsole):
            def command(self, command, prefix="OK", timeout=5):
                self.commands.append(command)
                if command == "show": return "hi, world"
                if command == "deauth status":
                    return deauth_line("complete" if any(c.startswith("deauth once") for c in self.commands) else "idle",
                                       supported=int(supported))
                if command.startswith("capture start"): return "OK capture id=1"
                if command == "capture status": return capture_line(data)
                return "OK"

            def send(self, command):
                if command == "clients list":
                    self.commands.append(command)
                    self.pending.extend([
                        f"CLIENTS active=0 count={list_count} limit=32 overflow=0 reason=timeout bssid={list_bssid or '02:00:00:00:00:01'} channel=6",
                        *(["CLIENT 1 mac=02:00:00:00:00:02 rssi=-50 tx=1 rx=0 age_ms=10 evidence=data"] if list_count else []),
                        "OK clients"])
                elif command.startswith("deauth once"):
                    self.commands.append(command)
                    self.pending.append("error: PMF required" if fail_request else deauth_line())
                else:
                    super().send(command)

        session = Session([data[i:i + 256] for i in range(0, len(data), 256)])
        serial = FakeSerial()
        argv = ["wifi_console", "capture", "--bssid", "02:00:00:00:00:01", "--channel", "6",
                "--seconds", "1", "--output", str(output), "--deauth-client",
                selection or ("02:00:00:00:00:01" if same_mac else "02:00:00:00:00:02"), "--deauth-after", "0"]
        with mock.patch("sys.argv", argv), mock.patch.object(client, "open_console", return_value=serial), \
             mock.patch.object(client, "Console", return_value=session), contextlib.redirect_stdout(io.StringIO()):
            if not supported or fail_request or same_mac or list_bssid or not list_count:
                with self.assertRaises((client.ProtocolError, ValueError)):
                    client.main()
            else:
                client.main()
        self.assertTrue(serial.closed)
        return session

    @unittest.skipUnless(exporter_path().is_file(), "requires Rust exporter; covered by suite integration CI")
    def test_pcapng_workflow_uses_rust_writer_and_preserves_ack_sequence(self):
        with tempfile.TemporaryDirectory(dir=ROOT / ".tools" / "test-build") as directory:
            path = Path(directory) / "capture.pcapng"
            session = self.run_active_capture(path)
            data = path.read_bytes()
            self.assertEqual(data[:4], bytes.fromhex("0a0d0d0a"))
            self.assertIn(b"FZWIFI_META_V1\n", data)
            self.assertIn(b'"deauth"', data)
            self.assertIn("capture close 1", session.commands)
            self.assertFalse(Path(str(path) + ".source.pcap.partial").exists())
            self.assertFalse(Path(str(path) + ".source.pcap.json").exists())
            self.assertFalse(Path(str(path) + ".json").exists())

    @unittest.skipUnless(exporter_path().is_file(), "requires Rust exporter; covered by suite integration CI")
    def test_pcapng_conversion_failure_keeps_recoverable_source(self):
        with tempfile.TemporaryDirectory(dir=ROOT / ".tools" / "test-build") as directory:
            path = Path(directory) / "failed.pcapng"
            with mock.patch("terminal_capture.convert_pcap", side_effect=client.ProtocolError("disk full")):
                with self.assertRaisesRegex(client.ProtocolError, "disk full"):
                    self.run_active_capture(path)
            self.assertFalse(path.exists())
            self.assertEqual(Path(str(path) + ".source.pcap.partial").read_bytes(), FIXTURE.read_bytes())
            metadata = json.loads(Path(str(path) + ".source.pcap.json").read_text())
            self.assertEqual(metadata["bytes"], len(FIXTURE.read_bytes()))

    def test_active_workflow_uses_same_connection_and_saves_job_metadata(self):
        with tempfile.TemporaryDirectory(dir=ROOT / ".tools" / "test-build") as directory:
            path = Path(directory) / "active.pcap"
            session = self.run_active_capture(path)
            self.assertEqual(path.read_bytes(), FIXTURE.read_bytes())
            self.assertLess(session.commands.index("capture ack 1 0"), session.commands.index("deauth once 1 02:00:00:00:00:02 1"))
            self.assertEqual(sum(c.startswith("deauth once") for c in session.commands), 1)
            metadata = json.loads(Path(str(path) + ".json").read_text())
            self.assertEqual(metadata["deauth"]["state"], "complete")
            self.assertEqual(metadata["deauth"]["delivery"], "unverified")
            self.assertNotIn("capture discard", session.commands)

    def test_numeric_cli_resolves_before_target_set_and_sends_mac(self):
        with tempfile.TemporaryDirectory(dir=ROOT / ".tools" / "test-build") as directory:
            path = Path(directory) / "number.pcap"
            session = self.run_active_capture(path, selection="1")
            self.assertLess(session.commands.index("clients list"), session.commands.index("target set 02:00:00:00:00:01 6"))
            self.assertIn("deauth once 1 02:00:00:00:00:02 1", session.commands)
            self.assertFalse(any(c == "deauth once 1 1 1" for c in session.commands))
            self.assertEqual(json.loads(Path(str(path) + ".json").read_text())["deauth"]["client"], "02:00:00:00:00:02")

    def test_numeric_cli_rejects_stale_or_empty_table_before_capture(self):
        for options in (dict(list_bssid="02:00:00:00:00:04"), dict(list_count=0)):
            with self.subTest(options=options), tempfile.TemporaryDirectory(dir=ROOT / ".tools" / "test-build") as directory:
                path = Path(directory) / "invalid.pcap"
                session = self.run_active_capture(path, selection="1", **options)
                self.assertFalse(any(c.startswith(("target set", "capture start", "deauth once")) for c in session.commands))
                self.assertFalse(path.exists())
                self.assertFalse(Path(str(path) + ".partial").exists())

    def test_unsupported_firmware_never_starts_capture(self):
        with tempfile.TemporaryDirectory(dir=ROOT / ".tools" / "test-build") as directory:
            session = self.run_active_capture(Path(directory) / "active.pcap", supported=False)
            self.assertFalse(any(c.startswith(("target set", "capture start", "deauth once")) for c in session.commands))

    def test_request_failure_discards_capture_and_preserves_partial(self):
        with tempfile.TemporaryDirectory(dir=ROOT / ".tools" / "test-build") as directory:
            path = Path(directory) / "active.pcap"
            session = self.run_active_capture(path, fail_request=True)
            self.assertIn("capture discard", session.commands)
            self.assertTrue(Path(str(path) + ".partial").exists())
            self.assertFalse(path.exists())

    def test_client_equal_to_ap_rejected_before_target_change(self):
        with tempfile.TemporaryDirectory(dir=ROOT / ".tools" / "test-build") as directory:
            session = self.run_active_capture(Path(directory) / "active.pcap", same_mac=True)
            self.assertFalse(any(c.startswith(("target set", "capture start", "deauth once")) for c in session.commands))


if __name__ == "__main__":
    unittest.main()
