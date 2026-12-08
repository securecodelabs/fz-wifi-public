"""Passive discovery tests use fake serial/time and the production C listing fixture."""
import contextlib
import io
import itertools
from pathlib import Path
import unittest
from unittest import mock

from test_wifi_client import client, FakeSerial

AP = "02:00:00:00:00:01"
MAC = "02:00:00:00:00:02"
ROOT = Path(__file__).resolve().parents[2]
FIXTURE = ROOT / ".tools" / "test-build" / "clients-fixture.txt"


def header(**overrides):
    fields = dict(active=0, count=1, limit=32, overflow=0, reason="timeout", bssid=AP, channel=6)
    fields.update(overrides)
    return "CLIENTS " + " ".join(f"{k}={v}" for k, v in fields.items())


def row(**overrides):
    fields = dict(mac=MAC, rssi=-52, tx=1, rx=2, age_ms=250, evidence="data")
    fields.update(overrides)
    return "CLIENT 1 " + " ".join(f"{k}={v}" for k, v in fields.items())


def serial_lines(*lines):
    return FakeSerial([(line + "\r\n").encode("ascii") if line is not None else b"" for line in lines])


class DiscoveryTests(unittest.TestCase):
    def test_c_listing_guidance_does_not_hide_the_next_command_reply(self):
        fixture = FIXTURE.read_bytes()
        self.assertIn(b"OK clients\r\nNext:", fixture)
        serial = FakeSerial(fixture.splitlines(keepends=True) + [b"hi, world\r\n"])
        console = client.Console(serial)
        status, rows = client.read_clients(console, AP, 6)
        self.assertEqual(status["count"], len(rows))
        self.assertEqual(console.command("show", "hi, world"), "hi, world")
        self.assertEqual(serial.written, b"clients list\rshow\r")

    def test_guidance_between_discovery_replies_preserves_complete_workflow(self):
        serial = serial_lines("OK clients started seconds=1", "Next: clients status - check discovery progress",
                              "      clients stop - stop discovery and keep observations",
                              header(active=1, reason="running", count=0), "Next: clients status - check discovery progress",
                              header(), "Next:", "      clients list - review saved rows",
                              header(), row(), "OK clients", "Next:", "      capture stream 60 - passive capture",
                              "hi, world")
        console = client.Console(serial)
        with mock.patch.object(client.time, "sleep"):
            status, rows = client.discover_clients(console, AP, 6, 1)
        self.assertEqual(status["reason"], "timeout")
        self.assertEqual(rows[0]["mac"], MAC)
        self.assertEqual(console.command("show", "hi, world"), "hi, world")
        self.assertEqual(serial.written, b"clients start 1\rclients status\rclients status\rclients list\rshow\r")

    def test_resolve_number_from_c_generated_listing(self):
        serial = FakeSerial(FIXTURE.read_bytes().splitlines(keepends=True))
        self.assertEqual(client.resolve_client(client.Console(serial), "1", AP, 6), MAC)
        self.assertEqual(serial.written, b"clients list\r")

    def test_resolve_explicit_mac_needs_no_discovery(self):
        console = mock.Mock()
        self.assertEqual(client.resolve_client(console, MAC, AP, 6), MAC)
        console.send.assert_not_called()
        with self.assertRaises(ValueError):
            client.resolve_client(console, AP, AP, 6)

    def test_resolve_second_number_and_last_table_slot(self):
        for index in (2, 32):
            rows = [row(mac=f"02:00:00:00:00:{i + 1:02X}").replace("CLIENT 1 ", f"CLIENT {i} ")
                    for i in range(1, index + 1)]
            serial = serial_lines(header(count=index), *rows, "OK clients")
            self.assertEqual(client.resolve_client(client.Console(serial), str(index), AP, 6), f"02:00:00:00:00:{index + 1:02X}")

    def test_resolve_missing_number_rejects_without_mutation(self):
        serial = serial_lines(header(), row(), "OK clients")
        with self.assertRaisesRegex(client.ProtocolError, "absent"):
            client.resolve_client(client.Console(serial), "2", AP, 6)
        self.assertEqual(serial.written, b"clients list\r")

    def test_resolve_number_rejects_wrong_ap_channel_or_active_table(self):
        for changes in (dict(bssid=MAC), dict(channel=1), dict(active=1, reason="running"),
                        dict(count=0, bssid="00:00:00:00:00:00", channel=0, reason="none")):
            with self.subTest(changes=changes), self.assertRaises(client.ProtocolError):
                client.resolve_client(client.Console(serial_lines(header(**changes), row(), "OK clients")), "1", AP, 6)

    def test_resolve_number_rejects_duplicate_or_incomplete_rows(self):
        for lines in ((header(count=2), row(), row(), "OK clients"), (header(count=2), row(), "OK clients")):
            with self.subTest(lines=lines), self.assertRaises(client.ProtocolError):
                client.resolve_client(client.Console(serial_lines(*lines)), "1", AP, 6)

    def test_invalid_client_number_never_reads_a_table(self):
        console = mock.Mock()
        for selection in ("0", "33", "-1", "+1", "1.0", "1x", "4294967296", "\u0661", "0" * 64 + "1"):
            with self.subTest(selection=selection), self.assertRaises(ValueError):
                client.resolve_client(console, selection, AP, 6)
        console.send.assert_not_called()

    def test_c_generated_listing(self):
        serial = FakeSerial(FIXTURE.read_bytes().splitlines(keepends=True))
        status, rows = client.read_clients(client.Console(serial), AP, 6)
        self.assertEqual(status["count"], 2)
        self.assertEqual(rows[0], dict(id=1, mac=MAC, rssi=-55, tx=1, rx=0, age_ms=1000))
        self.assertIsNone(rows[1]["rssi"])
        self.assertEqual(rows[1]["rx"], 1)
        self.assertEqual(serial.written, b"clients list\r")

    def test_status_rejects_target_and_state_mismatches(self):
        cases = [dict(active=1), dict(reason="running"), dict(count=33), dict(limit=33),
                 dict(overflow=4294967296), dict(bssid=MAC), dict(channel=1), dict(channel=15),
                 dict(reason="weird"), dict(active=2), dict(count=-1)]
        for changes in cases:
            with self.subTest(changes=changes), self.assertRaises(client.ProtocolError):
                client.parse_clients_status(header(**changes), AP, 6)

    def test_status_rejects_missing_duplicate_extra_fields(self):
        for text in (header().replace(" count=1", ""), header() + " count=1", header() + " x=y"):
            with self.subTest(text=text), self.assertRaises(client.ProtocolError):
                client.parse_clients_status(text, AP, 6)

    def test_client_bounds_and_unknown_signal(self):
        for signal in (-128, 127):
            parsed = client.parse_client(row(rssi=signal, tx=4294967295, rx=4294967295))
            self.assertEqual(parsed["rssi"], signal)
        self.assertIsNone(client.parse_client(row(rssi="unknown", tx=0))["rssi"])

    def test_client_rejects_invalid_fields(self):
        cases = [dict(mac="ff:ff:ff:ff:ff:ff"), dict(mac="00:00:00:00:00:00"), dict(rssi=-129),
                 dict(rssi=128), dict(tx=0, rx=0, rssi="unknown"), dict(tx=0), dict(rssi="unknown"),
                 dict(tx=4294967296), dict(rx=-1), dict(age_ms=2**64), dict(evidence="associated")]
        for changes in cases:
            with self.subTest(changes=changes), self.assertRaises(client.ProtocolError):
                client.parse_client(row(**changes))
        for text in (row().replace("CLIENT 1", "CLIENT 0"), row().replace("CLIENT 1", "CLIENT 33"), row() + " tx=1"):
            with self.subTest(text=text), self.assertRaises(client.ProtocolError):
                client.parse_client(text)

    def test_empty_listing(self):
        status, rows = client.read_clients(client.Console(serial_lines(header(count=0), "OK clients")), AP, 6)
        self.assertEqual(rows, [])
        self.assertEqual(status["count"], 0)

    def test_listing_rejects_incomplete_duplicate_and_out_of_order(self):
        cases = [("OK clients",), (row(), "OK clients"), (header(), "OK clients"),
                 (header(), header(), row(), "OK clients"),
                 (header(), row().replace("CLIENT 1", "CLIENT 2"), "OK clients"),
                 (header(count=2), row(), row().replace("CLIENT 1", "CLIENT 2"), "OK clients"),
                 (header(), row(mac=AP), "OK clients"), (header(count=0), row(), "OK clients"),
                 (header(active=1, reason="running"), row(), "OK clients"), ("error: busy",)]
        for lines in cases:
            with self.subTest(lines=lines), self.assertRaises(client.ProtocolError):
                client.read_clients(client.Console(serial_lines(*lines)), AP, 6)

    def test_listing_timeout(self):
        with mock.patch.object(client.time, "monotonic", side_effect=itertools.count()), self.assertRaises(TimeoutError):
            client.read_clients(client.Console(serial_lines(header(), row())), AP, 6)

    def test_discovery_polls_then_reads_stopped_snapshot(self):
        serial = serial_lines("OK clients started seconds=1", header(active=1, reason="running", count=0),
                              header(), header(), row(), "OK clients")
        with mock.patch.object(client.time, "sleep"):
            status, rows = client.discover_clients(client.Console(serial), AP, 6, 1)
        self.assertEqual(status["reason"], "timeout")
        self.assertEqual(rows[0]["mac"], MAC)
        self.assertEqual(serial.written, b"clients start 1\rclients status\rclients status\rclients list\r")

    def test_discovery_lost_start_reply_cleans_up(self):
        console = mock.Mock()
        console.command.side_effect = [TimeoutError(), "OK clients stopped"]
        with self.assertRaises(TimeoutError):
            client.discover_clients(console, AP, 6, 1)
        self.assertEqual(console.command.call_args_list[-1].args[0], "clients stop")

    def test_discovery_explicit_rejection_does_not_stop_existing_job(self):
        console = mock.Mock()
        console.command.side_effect = client.ProtocolError("error: busy")
        with self.assertRaises(client.ProtocolError):
            client.discover_clients(console, AP, 6, 1)
        console.command.assert_called_once_with("clients start 1", "OK clients started")

    def test_discovery_bad_start_reply_cleans_up(self):
        serial = serial_lines("OK clients started seconds=2", "OK clients stopped")
        with self.assertRaises(client.ProtocolError):
            client.discover_clients(client.Console(serial), AP, 6, 1)
        self.assertIn(b"clients stop\r", serial.written)

    def test_discovery_changed_listing_is_rejected(self):
        serial = serial_lines("OK clients started seconds=1", header(), header(overflow=1), row(),
                              "OK clients", "OK clients stopped")
        with self.assertRaises(client.ProtocolError):
            client.discover_clients(client.Console(serial), AP, 6, 1)
        self.assertIn(b"clients stop\r", serial.written)

    def test_discovery_deadline_cancels(self):
        console = mock.Mock()
        console.command.side_effect = lambda cmd, *args: (
            "OK clients started seconds=1" if cmd.startswith("clients start") else
            "OK clients stopped" if cmd == "clients stop" else header(active=1, reason="running"))
        with mock.patch.object(client.time, "monotonic", side_effect=itertools.count(step=5)), \
             mock.patch.object(client.time, "sleep"), self.assertRaises(TimeoutError):
            client.discover_clients(console, AP, 6, 1)
        self.assertEqual(console.command.call_args_list[-1].args[0], "clients stop")

    def run_main(self, options=(), error=None, initial_error=None):
        serial = FakeSerial()
        console = mock.Mock()
        console.command.side_effect = initial_error
        stdout = io.StringIO()
        with mock.patch("sys.argv", ["wifi_console.py", "--port", "COM_TEST", "clients", *options]), \
             mock.patch.object(client, "open_console", return_value=serial), \
             mock.patch.object(client, "Console", return_value=console), \
             mock.patch.object(client, "scan", return_value=[dict(ssid="lab", bssid=AP, channel="6")]) as scan, \
             mock.patch.object(client, "discover_clients", side_effect=error,
                               return_value=(dict(count=1, reason="timeout", overflow=0), [client.parse_client(row())])) as discovery, \
             contextlib.redirect_stdout(stdout):
            if error or initial_error:
                with self.assertRaises(type(error or initial_error)):
                    client.main()
            else:
                client.main()
        self.assertTrue(serial.closed)
        return console, scan, discovery, stdout.getvalue()

    def test_cli_direct_bssid_discovery_prints_client_type(self):
        console, scan, discovery, screen = self.run_main(["--bssid", AP, "--channel", "6", "--seconds", "1"])
        scan.assert_not_called()
        discovery.assert_called_once_with(console, AP, 6, 1)
        self.assertIn("type=CLIENT", screen)
        self.assertIn("RSSI=-52 tx=1 rx=2", screen)
        self.assertEqual([c.args[0] for c in console.command.call_args_list], ["show", f"target set {AP} 6"])

    def test_cli_ssid_uses_passive_scan_and_default_duration(self):
        console, scan, discovery, _ = self.run_main(["--ssid", "lab", "--channel", "6"])
        scan.assert_called_once_with(console)
        discovery.assert_called_once_with(console, AP, 6, 30)

    def test_cli_bssid_without_channel_scans(self):
        console, scan, discovery, _ = self.run_main(["--bssid", AP])
        scan.assert_called_once_with(console)
        discovery.assert_called_once_with(console, AP, 6, 30)

    def test_cli_discovery_failure_closes_serial(self):
        self.run_main(["--bssid", AP, "--channel", "6"], error=TimeoutError())

    def test_cli_discovery_interrupt_closes_serial(self):
        self.run_main(["--bssid", AP, "--channel", "6"], error=KeyboardInterrupt())

    def test_cli_invalid_arguments_do_not_open_port(self):
        for options in ([], ["--bssid", "ff:ff:ff:ff:ff:ff"], ["--bssid", AP, "--seconds", "0"],
                        ["--ssid", "lab", "--channel", "15"], ["--ssid", "lab", "--deauth-client", MAC]):
            with self.subTest(options=options), mock.patch("sys.argv", ["wifi_console.py", "clients", *options]), \
                 mock.patch.object(client, "open_console") as opened, contextlib.redirect_stderr(io.StringIO()), \
                 self.assertRaises(SystemExit):
                client.main()
            opened.assert_not_called()

    def test_real_interrupt_stops_job_and_closes_even_if_cleanup_interrupts(self):
        for cleanup in ("OK clients stopped", KeyboardInterrupt()):
            console = mock.Mock()
            console.command.side_effect = ["hi, world", "OK target selected", "OK clients started seconds=1", KeyboardInterrupt(), cleanup]
            serial = FakeSerial()
            with mock.patch("sys.argv", ["wifi_console.py", "clients", "--bssid", AP, "--channel", "6", "--seconds", "1"]), \
                 mock.patch.object(client, "open_console", return_value=serial), \
                 mock.patch.object(client, "Console", return_value=console), \
                 contextlib.redirect_stdout(io.StringIO()), self.assertRaises(KeyboardInterrupt):
                client.main()
            self.assertTrue(serial.closed)
            self.assertEqual(console.command.call_args_list[-1].args[0], "clients stop")


if __name__ == "__main__":
    unittest.main()
