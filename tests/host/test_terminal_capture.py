"""Offline terminal-log export checks; importing/using the exporter never opens COM."""
import contextlib
import io
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest
from unittest import mock

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "scripts"))
import wifi_console as client
from terminal_capture import export_log
import terminal_capture as adapter

FIXTURE = ROOT / ".tools/test-build/terminal-fixture.log"


class TerminalExportTests(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.root = Path(self.temp.name)
        self.log = self.root / "putty.log"
        self.output = self.root / "capture.pcap"
        self.text = FIXTURE.read_text(encoding="ascii")
        self.log.write_text(self.text, encoding="ascii")

    def export(self, text=None, **kwargs):
        if text is not None:
            self.log.write_text(text, encoding="ascii")
        return export_log(self.log, self.output, **kwargs)

    def test_pcapng_export_embeds_metadata_without_sidecar(self):
        self.output = self.root / "capture.pcapng"
        result = self.export()
        data = self.output.read_bytes()
        self.assertEqual(data[:4], bytes.fromhex("0a0d0d0a"))
        self.assertIn(b"FZWIFI_META_V1\n", data)
        self.assertEqual(result["format"], "pcapng-radiotap")
        self.assertEqual(result["bytes"], len(data))
        self.assertEqual(result["source_bytes"], 655)
        self.assertFalse(Path(str(self.output) + ".json").exists())

    def test_pcapng_conversion_verifies_published_file(self):
        self.export()
        destination = self.root / "verified.pcapng"
        result = adapter.convert_pcap(self.output, destination, Path(str(self.output) + ".json"))
        self.assertEqual(result["records"], 1)
        self.assertEqual(result["source_bytes"], self.output.stat().st_size)
        self.assertEqual(result["bytes"], destination.stat().st_size)

    def test_pcapng_conversion_rejects_malformed_or_inconsistent_success(self):
        self.export()
        metadata = Path(str(self.output) + ".json")
        destination = self.root / "checked.pcapng"
        result = adapter.convert_pcap(self.output, destination, metadata)
        source = self.output.read_bytes()
        responses = ["not JSON", "[]", "null", "{}"]
        for key, value in (("records", 0), ("source_bytes", 1), ("bytes", 1),
                           ("sha256", "wrong"), ("schema_version", 2), ("bytes", True)):
            changed = dict(result, **{key: value})
            responses.append(json.dumps(changed))
        for response in responses:
            with self.subTest(response=response), mock.patch.object(adapter.subprocess, "run",
                    return_value=subprocess.CompletedProcess([], 0, response, "")):
                with self.assertRaises(client.ProtocolError):
                    adapter.convert_pcap(self.output, destination, metadata)
                self.assertEqual(self.output.read_bytes(), source)

    def test_pcapng_conversion_rejects_missing_or_corrupt_published_file(self):
        self.export()
        metadata = Path(str(self.output) + ".json")
        destination = self.root / "checked.pcapng"
        result = adapter.convert_pcap(self.output, destination, metadata)
        original = destination.read_bytes()
        for data in (None, b"", original[:-1], b"oops" + original[4:]):
            if destination.exists():
                destination.unlink()
            if data is not None:
                destination.write_bytes(data)
            with self.subTest(length=None if data is None else len(data)), mock.patch.object(
                    adapter.subprocess, "run", return_value=subprocess.CompletedProcess([], 0, json.dumps(result), "")):
                with self.assertRaises(client.ProtocolError):
                    adapter.convert_pcap(self.output, destination, metadata)
            self.assertTrue(self.output.exists() and metadata.exists())

    def test_c_firmware_stream_exports_real_pcap(self):
        result = self.export()
        self.assertEqual(client.validate_pcap(self.output), 1)
        self.assertEqual(self.output.stat().st_size, 655)
        self.assertEqual(result["epoch"], 1700000000)
        self.assertEqual(result["bssid"], "02:00:00:00:00:01")
        self.assertEqual(result["transport"], "terminal-log")
        self.assertEqual(json.loads(Path(str(self.output) + ".json").read_text()), result)
        self.assertFalse(Path(str(self.output) + ".partial").exists())

    def test_transport_prompt_fixture_exports_without_marker_prefixes(self):
        raw = (ROOT / ".tools/test-build/prompt-fixture.log").read_text(encoding="ascii")
        self.assertTrue(raw.endswith("> "))
        self.assertNotIn("> PCAP", raw)
        result = self.export(raw)
        self.assertEqual(result["records"], 0)
        self.assertEqual(result["bytes"], 24)
        self.assertEqual(client.validate_pcap(self.output), 0)

    def test_putty_preamble_echo_and_status_are_ignored(self):
        result = self.export("=~=~= PuTTY log =~=~=\nshow\nhi, world\n" + self.text.replace("PCAP DATA 1 1", "deauth status\nDEAUTH state=idle\nPCAP DATA 1 1"))
        self.assertEqual(result["records"], 1)

    def test_multiple_sessions_choose_occurrence_even_if_ids_repeat(self):
        result = self.export(self.text + "reset\nready: ...\n" + self.text, capture_index=2)
        self.assertEqual(result["capture_index"], 2)

    def test_missing_occurrence_fails_without_output(self):
        with self.assertRaises(client.ProtocolError):
            self.export(capture_index=2)
        self.assertFalse(self.output.exists())

    def test_negative_index_rejected(self):
        with self.assertRaises(ValueError):
            self.export(capture_index=0)

    def test_missing_begin_rejected(self):
        with self.assertRaises(client.ProtocolError):
            self.export("\n".join(line for line in self.text.splitlines() if not line.startswith("PCAP BEGIN")))
        self.assertFalse(self.output.exists())

    def test_missing_end_keeps_only_partial(self):
        with self.assertRaises(client.ProtocolError):
            self.export("\n".join(line for line in self.text.splitlines() if not line.startswith("PCAP END")))
        self.assertTrue(Path(str(self.output) + ".partial").exists())
        self.assertFalse(self.output.exists())
        self.assertFalse(Path(str(self.output) + ".json").exists())

    def test_new_begin_before_end_rejects_interrupted_capture(self):
        with self.assertRaises(client.ProtocolError):
            self.export(self.text.split("PCAP END")[0] + self.text)

    def test_crc_failure_rejected(self):
        lines = self.text.splitlines()
        index = next(i for i, line in enumerate(lines) if line.startswith("PCAP DATA"))
        fields = lines[index].split()
        fields[5] = f"{int(fields[5], 16) ^ 1:08x}"
        lines[index] = " ".join(fields)
        with self.assertRaises(client.ProtocolError):
            self.export("\n".join(lines))
        self.assertFalse(self.output.exists())

    def test_missing_duplicate_or_reordered_chunks_rejected(self):
        lines = self.text.splitlines()
        index = next(i for i, line in enumerate(lines) if line.startswith("PCAP DATA 1 1 "))
        cases = [lines[:index] + lines[index + 1:], lines[:index] + [lines[index]] + lines[index:],
                 lines[:index] + [lines[index + 1], lines[index]] + lines[index + 2:]]
        for case in cases:
            with self.subTest(case=case), tempfile.TemporaryDirectory() as folder, self.assertRaises(client.ProtocolError):
                self.log.write_text("\n".join(case))
                export_log(self.log, Path(folder) / "out.pcap")

    def test_wrong_session_chunk_rejected(self):
        with self.assertRaises(client.ProtocolError):
            self.export(self.text.replace("PCAP DATA 1 1", "PCAP DATA 2 1"))

    def test_interleaved_or_wrapped_data_rejected(self):
        for replacement in ("typedPCAP DATA", "PCAP DAXA"):
            with self.subTest(replacement=replacement), tempfile.TemporaryDirectory() as folder, self.assertRaises(client.ProtocolError):
                self.log.write_text(self.text.replace("PCAP DATA", replacement, 1))
                export_log(self.log, Path(folder) / "out.pcap")

    def test_invalid_begin_fields_rejected(self):
        for before, after in (("id=1 bssid", "id=0 bssid"), ("channel=6", "channel=15"),
                              ("epoch=1700000000", "epoch=9999999999"),
                              ("bssid=02:", "bssid=03:")):
            with self.subTest(after=after), self.assertRaises(client.ProtocolError):
                self.export(self.text.replace(before, after))

    def test_end_must_match_bytes_sequence_session_records_and_reason(self):
        for before, after in (("bytes=655", "bytes=654"), ("sequence=4", "sequence=5"),
                              ("END id=1", "END id=2"), ("records=1", "records=2"),
                              ("reason=timeout", "reason=running"), ("dropped=0", "dropped=4294967296")):
            with self.subTest(after=after), tempfile.TemporaryDirectory() as folder, self.assertRaises(client.ProtocolError):
                self.log.write_text(self.text.replace(before, after))
                export_log(self.log, Path(folder) / "out.pcap")

    def test_existing_outputs_are_never_overwritten(self):
        for suffix in ("", ".partial", ".json"):
            with self.subTest(suffix=suffix), tempfile.TemporaryDirectory() as folder:
                output = Path(folder) / "out.pcap"
                existing = Path(str(output) + suffix)
                existing.write_bytes(b"preserve")
                with self.assertRaises(FileExistsError):
                    export_log(self.log, output)
                self.assertEqual(existing.read_bytes(), b"preserve")

    def test_oversized_line_rejected(self):
        with self.assertRaises(client.ProtocolError):
            self.export("x" * 2048 + "\n" + self.text)

    def test_cli_export_never_opens_serial_port(self):
        with mock.patch("sys.argv", ["wifi_console.py", "export-log", str(self.log), "--output", str(self.output)]), \
             mock.patch.object(client, "open_console") as opened, contextlib.redirect_stdout(io.StringIO()) as display:
            client.main()
        opened.assert_not_called()
        self.assertIn("Saved 1 packets, 655 bytes", display.getvalue())

    def test_cli_invalid_index_never_opens_port_or_writes_output(self):
        with mock.patch("sys.argv", ["wifi_console.py", "export-log", str(self.log), "--output", str(self.output), "--capture-index", "0"]), \
             mock.patch.object(client, "open_console") as opened, contextlib.redirect_stderr(io.StringIO()), self.assertRaises(SystemExit):
            client.main()
        opened.assert_not_called()
        self.assertFalse(self.output.exists())

    def test_rust_metadata_identifies_exporter(self):
        result = self.export()
        self.assertEqual(result["schema_version"], 1)
        self.assertTrue(result["exporter"].startswith("putty-log2pcap "))

    def test_missing_executable_reports_install_step_without_fallback(self):
        with mock.patch.dict(os.environ, {"FZWIFI_LOG_EXPORTER": str(self.root / "missing.exe")}):
            with self.assertRaisesRegex(FileNotFoundError, "setup-log-exporter"):
                self.export()
        self.assertFalse(self.output.exists())

    def test_adapter_passes_paths_and_index_as_separate_arguments(self):
        response = self.export()
        command = subprocess.CompletedProcess([], 0, json.dumps(response), "")
        with mock.patch.object(adapter.subprocess, "run", return_value=command) as run:
            export_log(self.root / "input with spaces.log", self.root / "output with spaces.pcap")
        args = run.call_args.args[0]
        self.assertEqual(args[1], str((self.root / "input with spaces.log").resolve()))
        self.assertEqual(args[3], str((self.root / "output with spaces.pcap").resolve()))
        self.assertEqual(args[4:], ["--capture-index", "1", "--json"])
        self.assertNotIn("shell", run.call_args.kwargs)

    def test_adapter_rejects_invalid_or_unknown_metadata(self):
        for text in ("not JSON", "[]", '{"schema_version": 2}', '{"schema_version": 1}'):
            with self.subTest(text=text), mock.patch.object(adapter.subprocess, "run", return_value=subprocess.CompletedProcess([], 0, text, "")):
                with self.assertRaises(client.ProtocolError):
                    self.export()

    def test_adapter_reports_process_failure_and_io_error(self):
        cases = [("process failed", client.ProtocolError), ("[]", client.ProtocolError),
                 ('{"kind":"io","message":"disk full"}', OSError)]
        for text, exception in cases:
            with self.subTest(text=text), mock.patch.object(adapter.subprocess, "run", return_value=subprocess.CompletedProcess([], 1, "", text)):
                with self.assertRaises(exception):
                    self.export()

    def test_out_of_range_index_does_not_launch_exporter(self):
        with mock.patch.object(adapter.subprocess, "run") as run:
            with self.assertRaises(ValueError):
                self.export(capture_index=0x100000000)
        run.assert_not_called()


if __name__ == "__main__":
    unittest.main()
