"""Offline regression tests for USB configuration and wire-corruption detection."""
import contextlib
import io
from pathlib import Path
import subprocess
import os
import shutil
import sys
import unittest

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "scripts"))
import verify_usb as verify


class FakeWire(io.BytesIO):
    def __init__(self, data):
        super().__init__(data)
        self.sent = bytearray()

    def write(self, data):
        self.sent.extend(data)
        return len(data)


HELP = (b"\r\nshow - connection check\r\nhelp [command] - generated command reference\r\n"
        b"Next: scan - scan for access points\r\n> ")


class UsbBuildTests(unittest.TestCase):
    def configure(self, definitions):
        local = ROOT / ".tools/platformio/packages/tool-cmake/bin/cmake.exe"
        cmake = os.environ.get("CMAKE") or (str(local) if local.is_file() else shutil.which("cmake"))
        if not cmake:
            self.fail("CMake is required for USB configuration checks")
        result = subprocess.run([str(cmake), *[f"-D{k}={v}" for k, v in definitions.items()],
                                 "-P", str(ROOT / "cmake/usb_transport.cmake")],
                                capture_output=True, text=True, timeout=15)
        return result.returncode, result.stdout + result.stderr

    def test_irq_mode_passes_with_dma_false_or_unset(self):
        for values in ({"CONFIG_TINYUSB_MODE_SLAVE": "y"},
                       {"CONFIG_TINYUSB_MODE_SLAVE": "ON", "CONFIG_TINYUSB_MODE_DMA": "OFF"}):
            with self.subTest(values=values):
                code, output = self.configure(values)
                self.assertEqual(code, 0, output)

    def test_dma_rejected_even_if_irq_is_also_enabled(self):
        for slave in ("OFF", "ON"):
            with self.subTest(slave=slave):
                code, output = self.configure({"CONFIG_TINYUSB_MODE_SLAVE": slave,
                                               "CONFIG_TINYUSB_MODE_DMA": "ON"})
                self.assertNotEqual(code, 0)
                self.assertIn("USB-105", output)

    def test_missing_resolved_mode_fails(self):
        code, output = self.configure({})
        self.assertNotEqual(code, 0)
        self.assertIn("CONFIG_TINYUSB_MODE_SLAVE=y", output)

    def test_idf_dependency_discovery_does_not_require_config_yet(self):
        code, output = self.configure({"CMAKE_BUILD_EARLY_EXPANSION": "ON"})
        self.assertEqual(code, 0, output)


class UsbIntegrityTests(unittest.TestCase):
    def test_logged_non_ascii_corruption_is_rejected(self):
        wire = b"Next: deauth stop - cancel the remainingPw\xfe?uest calls\r\n> "
        with self.assertRaisesRegex(AssertionError, "Invalid guidance bytes"):
            verify.presentation(io.BytesIO(wire))

    def test_control_byte_in_guidance_is_rejected(self):
        for byte in (b"\x00", b"\x1b", b"\x7f", b"\r"):
            with self.subTest(byte=byte), self.assertRaises(AssertionError):
                verify.presentation(io.BytesIO(b"Next: help - sy" + byte + b"ntax\r\n> "))

    def test_corrupt_guidance_between_batched_replies_is_rejected(self):
        wire = FakeWire(verify.GREETING + b"Next: help - sy\xfentax\r\n" + verify.GREETING + b"> ")
        with self.assertRaisesRegex(AssertionError, "Invalid guidance bytes"):
            verify.exchange(wire, b"show\rshow\r", verify.GREETING * 2)

    def test_stress_compares_every_reply_and_sends_only_help(self):
        wire = FakeWire(HELP * 4)
        with contextlib.redirect_stdout(io.StringIO()):
            self.assertEqual(verify.stress_output(wire, 3), len(HELP) * 4)
        self.assertEqual(wire.sent, b"help\r" * 4)
        self.assertEqual(wire.read(), b"")

    def test_stress_detects_ascii_corruption_in_guidance(self):
        wire = FakeWire(HELP + HELP.replace(b"access", b"acXess"))
        with self.assertRaisesRegex(AssertionError, "round 1 at byte"):
            verify.stress_output(wire, 1)

    def test_stress_detects_non_ascii_corruption(self):
        wire = FakeWire(HELP + HELP.replace(b"access", b"ac\xfecess"))
        with self.assertRaisesRegex(AssertionError, "Non-printable USB byte"):
            verify.stress_output(wire, 1)

    def test_stress_detects_truncation_and_missing_prompt(self):
        for reply in (HELP[:-1], HELP[:-4], HELP.replace(b"points", b"point")):
            with self.subTest(reply=reply), self.assertRaises(AssertionError):
                verify.stress_output(FakeWire(HELP + reply), 1)

    def test_prompt_reader_keeps_inline_angle_brackets(self):
        reply = b"\r\nhelp <topic> - syntax\r\nNext: help - syntax\r\n> "
        wire = io.BytesIO(reply + b"remaining")
        self.assertEqual(verify.prompt_reply(wire), reply)
        self.assertEqual(wire.read(), b"remaining")

    def test_prompt_reader_rejects_oversized_response(self):
        with self.assertRaisesRegex(AssertionError, "Oversized"):
            verify.prompt_reply(io.BytesIO(b"x" * 65536 + b"\r\n> "))

    def test_stress_rejects_bounds_before_writing(self):
        for rounds in (0, -1, 10001):
            wire = FakeWire(HELP)
            with self.subTest(rounds=rounds), self.assertRaises(ValueError):
                verify.stress_output(wire, rounds)
            self.assertFalse(wire.sent)

    def test_stress_rejects_non_help_reference(self):
        with self.assertRaisesRegex(AssertionError, "Unexpected help reply"):
            verify.stress_output(FakeWire(b"\r\nerror: unknown command\r\n> "), 1)


if __name__ == "__main__":
    unittest.main()
