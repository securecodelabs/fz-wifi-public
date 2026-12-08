"""Offline tests for fail-closed build tooling; no SDK mutation or hardware."""
import contextlib
import hashlib
import io
from pathlib import Path
import sys
import tempfile
import unittest
from unittest import mock

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "scripts"))
import prepare_radio_backend as prepare
import verify_radio_backend as verify


class BackendTests(unittest.TestCase):
    def test_unrecognized_archive_rejected_before_tools_or_output(self):
        with tempfile.TemporaryDirectory(dir=ROOT / ".tools" / "test-build") as temporary:
            archive, output = Path(temporary) / "sdk.a", Path(temporary) / "private.o"
            archive.write_bytes(b"different SDK")
            with mock.patch.object(prepare.subprocess, "run") as run, self.assertRaises(RuntimeError):
                prepare.prepare(archive, output, "ar", "objcopy", "nm")
            run.assert_not_called()
            self.assertFalse(output.exists())
            self.assertEqual(archive.read_bytes(), b"different SDK")

    def test_refuse_sdk_as_output(self):
        with tempfile.TemporaryDirectory(dir=ROOT / ".tools" / "test-build") as temporary:
            archive = Path(temporary) / "sdk.a"
            archive.write_bytes(b"fixture")
            with mock.patch.object(prepare, "DRIVER_SHA256", hashlib.sha256(b"fixture").hexdigest()), \
                 self.assertRaises(ValueError):
                prepare.prepare(archive, archive, "ar", "objcopy", "nm")
            self.assertEqual(archive.read_bytes(), b"fixture")

    def audit(self, symbols=None, raw_call=None, gate_call=None, bad_hash=False):
        with tempfile.TemporaryDirectory(dir=ROOT / ".tools" / "test-build") as temporary:
            archive, elf = Path(temporary) / "sdk.a", Path(temporary) / "firmware.elf"
            archive.write_bytes(b"SDK fixture")
            elf.write_bytes(b"ELF fixture")
            symbols = symbols or ("40081000 T ieee80211_raw_frame_sanity_check\n"
                                  "40082000 T fzwifi_original_raw_frame_sanity_check\n"
                                  "40083000 T esp_wifi_80211_tx\n40084000 T radio_tx_gate_open\n")
            raw_call = raw_call or "40083010: 000000 call8 40081000 <ieee80211_raw_frame_sanity_check>"
            gate_call = gate_call or "40081010: 000000 call8 40082000 <fzwifi_original_raw_frame_sanity_check>"
            with mock.patch.object(verify, "DRIVER_SHA256", "wrong" if bad_hash else hashlib.sha256(archive.read_bytes()).hexdigest()), \
                 mock.patch.object(verify.subprocess, "check_output", side_effect=[symbols, raw_call, gate_call]), \
                 mock.patch.object(verify.subprocess, "run") as run, contextlib.redirect_stdout(io.StringIO()):
                verify.verify(elf, archive, "nm", "objdump", "objcopy")
            self.assertEqual(elf.read_bytes(), b"ELF fixture")
            self.assertEqual(archive.read_bytes(), b"SDK fixture")
            self.assertNotEqual(Path(run.call_args.args[0][-1]), elf)

    def test_audit_follows_both_calls_without_mutating_firmware(self):
        self.audit()

    def test_audit_rejects_driver_hash_change(self):
        with self.assertRaisesRegex(RuntimeError, "archive changed"):
            self.audit(bad_hash=True)

    def test_audit_rejects_missing_or_weak_gate(self):
        with self.assertRaisesRegex(RuntimeError, "Missing strong"):
            self.audit(symbols="40081000 W ieee80211_raw_frame_sanity_check\n")

    def test_audit_rejects_raw_tx_calling_original_directly(self):
        with self.assertRaisesRegex(RuntimeError, "Raw TX does not call"):
            self.audit(raw_call="call8 40082000 <fzwifi_original_raw_frame_sanity_check>")

    def test_audit_rejects_gate_without_original_fallback(self):
        with self.assertRaisesRegex(RuntimeError, "does not delegate"):
            self.audit(gate_call="retw.n")


if __name__ == "__main__":
    unittest.main()
