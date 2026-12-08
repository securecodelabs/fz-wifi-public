"""USB/UART Wi-Fi console client. Importing this module never opens a serial port."""
import argparse
import hashlib
import json
from pathlib import Path
import re
import struct
import time
import zlib


class ProtocolError(RuntimeError):
    pass


class Console:
    def __init__(self, serial_port):
        self.serial = serial_port
        self._line_buffer = bytearray()
        self._discard_line = False

    def send(self, command):
        data = command.encode("ascii")
        if len(data) > 63 or b"\n" in data or b"\r" in data:
            raise ValueError("Command exceeds the firmware's 63-character limit")
        self.serial.write(data + b"\r")

    def line(self):
        data = self.serial.read_until(b"\n", 1024)
        if self._discard_line:
            if data.endswith(b"\n"):
                self._discard_line = False
            return None
        self._line_buffer.extend(data)
        if len(self._line_buffer) >= 1024:
            self._line_buffer.clear()
            self._discard_line = not data.endswith(b"\n")
            return None  # Reject the entire oversized line, including a reply-looking suffix.
        if not self._line_buffer.endswith(b"\n"):
            return None  # Preserve fragments across serial read timeouts.
        complete = bytes(self._line_buffer)
        self._line_buffer.clear()
        if complete in (b"> \r\n", b"> \n"):
            return None  # Presentation prompt is always separate from a reply/data record.
        if complete.startswith(b"Next: "):
            return None  # State-based suggestions never count as protocol replies.
        return complete.rstrip(b"\r\n").decode("ascii", errors="replace")

    def wait(self, prefix, timeout=5, exact=False):
        deadline = time.monotonic() + timeout
        while time.monotonic() < deadline:
            line = self.line()
            if line is None:
                continue
            if line.startswith("error:") or line.startswith("UNSUPPORTED"):
                raise ProtocolError(line)
            if (line == prefix if exact else line.startswith(prefix)):
                return line
        raise TimeoutError(f"No {prefix!r} reply")

    def command(self, command, prefix="OK", timeout=5):
        self.send(command)
        return self.wait(prefix, timeout)


def decode_chunk(line, session, sequence):
    fields = line.split()
    if len(fields) != 6 or fields[0] != "DATA":
        raise ProtocolError("Malformed DATA record")
    try:
        record_id, record_seq, size = map(int, fields[1:4])
        checksum = int(fields[4], 16)
        payload = bytes.fromhex(fields[5])
    except ValueError as error:
        raise ProtocolError("Invalid DATA encoding") from error
    if record_id != session or record_seq != sequence:
        raise ProtocolError("Unexpected session or sequence")
    if size != len(payload) or not 1 <= size <= 256:
        raise ProtocolError("Invalid DATA length")
    if zlib.crc32(payload) != checksum:
        raise ProtocolError("DATA checksum mismatch")
    return payload


def read_chunk(console, session, sequence, retries=5):
    for attempt in range(retries):
        console.send(f"capture read {session} {sequence}")
        deadline = time.monotonic() + 3
        while time.monotonic() < deadline:
            line = console.line()
            if line is None:
                continue  # A partial read is not a failed request; allow the full response deadline.
            if line.startswith("error:"):
                raise ProtocolError(line)
            if line == f"WAIT {session} {sequence}":
                return "wait", b""
            if line == f"END {session} {sequence}":
                return "end", b""
            if line.startswith(f"DATA {session} {sequence} "):
                try:
                    return "data", decode_chunk(line, session, sequence)
                except ProtocolError:
                    break  # Re-read the unacknowledged chunk; never append corrupt bytes.
    raise ProtocolError("Capture chunk retries exhausted")


def acknowledge(console, session, sequence, retries=5):
    for attempt in range(retries):
        try:
            console.send(f"capture ack {session} {sequence}")
            console.wait(f"ACK {session} {sequence}", timeout=3, exact=True)
            return
        except TimeoutError:
            pass  # The board accepts the previous ACK idempotently.
    raise ProtocolError("Capture ACK retries exhausted")


def receive_capture(console, session, sink, timeout, on_progress=None):
    deadline = time.monotonic() + timeout
    sequence = 0
    total = 0
    while time.monotonic() < deadline:
        kind, payload = read_chunk(console, session, sequence)
        if kind == "end":
            return total
        if kind == "wait":
            if on_progress and sequence:
                on_progress()
            time.sleep(0.05)
            continue
        written = sink.write(payload)
        if written != len(payload):
            raise OSError("Incomplete capture file write")
        sink.flush()
        acknowledge(console, session, sequence)
        sequence += 1
        total += len(payload)
        if on_progress:
            on_progress()  # Header/data is safely stored and ACKed before any TX request.
    raise TimeoutError("Capture did not finish within its duration and drain allowance")


def unicast_mac(text):
    if not re.fullmatch(r"(?:[0-9a-fA-F]{2}:){5}[0-9a-fA-F]{2}", text):
        return False
    value = bytes.fromhex(text.replace(":", ""))
    return any(value) and not value[0] & 1


def client_number(text):
    if re.fullmatch(r"[0-9]{1,63}", text):
        index = int(text)
        if 1 <= index <= 32:
            return index
    return None


def parse_capture_status(line, session):
    """Require a stopped, drained snapshot for this session before finalization."""
    if not line.startswith("CAPTURE "):
        raise ProtocolError("Malformed CAPTURE status")
    fields = {}
    for part in line.split()[1:]:
        match = re.fullmatch(r"([a-z0-9_]+)=([^\s=]+)", part)
        if not match or match[1] in fields:
            raise ProtocolError("Malformed or duplicate CAPTURE status field")
        fields[match[1]] = match[2]
    numeric = ("id", "active", "queued", "sequence", "seen", "retained", "bytes", "dropped",
               "invalid", "filtered", "eapol", "m1", "m2", "m3", "m4")
    for name in numeric:
        value = fields.get(name, "")
        if not re.fullmatch(r"[0-9]{1,10}", value) or int(value) > 0xffffffff:
            raise ProtocolError(f"Invalid CAPTURE {name}")
    if (int(fields["id"]) != session or not session or int(fields["active"]) != 0 or
            int(fields["queued"]) != 0 or int(fields["sequence"]) == 0):
        raise ProtocolError("CAPTURE status does not match a stopped, drained session")
    if (int(fields["bytes"]) > 1024 * 1024 or fields.get("validation") != "unvalidated" or
            not re.fullmatch(r"[a-z_]+", fields.get("reason", "")) or fields["reason"] == "running" or
            fields.get("pmf_ap", "unknown") not in ("unknown", "disabled", "capable", "required")):
        raise ProtocolError("Invalid CAPTURE metadata")
    return fields


def parse_deauth(line):
    """Strict replies: a stale or malformed result must never count as a new request."""
    match = re.fullmatch(
        r"DEAUTH supported=([01]) capture=([0-9]{1,10}) request=([0-9]{1,10}) "
        r"state=(idle|running|complete|cancelled|error) reason=([a-z_]+) "
        r"client=((?:[0-9A-Fa-f]{2}:){5}[0-9A-Fa-f]{2}) attempted=([0-9]{1,10}) "
        r"accepted=([0-9]{1,10}) error=(-?[0-9]{1,10}) limit=6 eapol_observed=([0-9]{1,10}) "
        r"pmf_ap=(unknown|disabled|capable|required) delivery=unverified", line)
    if not match:
        raise ProtocolError("Malformed DEAUTH status")
    names = ("supported", "capture", "request", "state", "reason", "client", "attempted",
             "accepted", "error", "eapol_observed", "pmf_ap")
    result = dict(zip(names, match.groups()))
    for field in ("supported", "capture", "request", "attempted", "accepted", "error", "eapol_observed"):
        result[field] = int(result[field])
    if not (0 <= result["accepted"] <= result["attempted"] <= 6 and
            0 <= result["capture"] <= 0xffffffff and 0 <= result["request"] <= 0xffffffff and
            0 <= result["eapol_observed"] <= 0xffffffff and -0x80000000 <= result["error"] <= 0x7fffffff):
        raise ProtocolError("Invalid DEAUTH counters")
    state, attempted, accepted, error = (result[k] for k in ("state", "attempted", "accepted", "error"))
    if state == "idle":
        valid = (not any(result[k] for k in ("capture", "request", "attempted", "accepted", "error", "eapol_observed"))
                 and result["client"] == "00:00:00:00:00:00")
    else:
        valid = bool(result["supported"] and result["capture"] and result["request"] and unicast_mac(result["client"]))
        if state == "complete":
            valid &= attempted == accepted == 6 and error == 0
        elif state == "error":
            valid &= attempted >= 1 and accepted == attempted - 1 and error != 0
        else:  # Running and cancelled jobs have not reached the six-frame limit.
            valid &= attempted == accepted < 6 and error == 0
    if not valid:
        raise ProtocolError("Inconsistent DEAUTH state, identity or counters")
    result["limit"] = 6
    result["delivery"] = "unverified"
    return result


def deauth_once(console, session, client_mac, request=1, retries=3):
    # Retrying uses exactly the same capture/request/client tuple, including after
    # a timeout. Firmware retains the result and never schedules it twice.
    command = f"deauth once {session} {client_mac} {request}"
    for _ in range(retries):
        console.send(command)
        deadline = time.monotonic() + 1
        while time.monotonic() < deadline:
            line = console.line()
            if line is None:
                continue
            if line.startswith(("error:", "UNSUPPORTED")):
                raise ProtocolError(line)
            if line.startswith("DEAUTH "):
                status = parse_deauth(line)
                if (status["capture"], status["request"]) != (session, request):
                    continue
                if status["client"].lower() != client_mac.lower() or not status["supported"]:
                    raise ProtocolError("DEAUTH request parameters do not match")
                return status
    raise ProtocolError("DEAUTH reply retries exhausted; request may have run; capture will be stopped")


class DeauthTrigger:
    def __init__(self, console, session, client_mac, delay):
        self.console, self.session, self.client_mac = console, session, client_mac
        self.due = time.monotonic() + delay
        self.requested = False

    def __call__(self):
        if not self.requested and time.monotonic() >= self.due:
            self.requested = True
            status = deauth_once(self.console, self.session, self.client_mac)
            print(f"Deauth request 1: {status['state']} (driver acceptance is not delivery)", flush=True)

    def result(self):
        if not self.requested:
            return {"state": "not_requested", "reason": "capture_ended_before_delay", "client": self.client_mac}
        status = parse_deauth(self.console.command("deauth status", "DEAUTH "))
        if ((status["capture"], status["request"]) != (self.session, 1) or
                status["client"].lower() != self.client_mac.lower() or status["state"] == "running"):
            raise ProtocolError("Final DEAUTH status does not match completed capture")
        return status


def validate_pcap(path):
    """Independently verify file framing before declaring a transfer complete."""
    count = 0
    with Path(path).open("rb") as source:
        header = source.read(24)
        if len(header) != 24:
            raise ProtocolError("Missing PCAP header")
        magic, major, minor, zone, accuracy, snaplen, linktype = struct.unpack("<IHHIIII", header)
        if (magic, major, minor, linktype) != (0xA1B2C3D4, 2, 4, 127) or snaplen != 2319:
            raise ProtocolError("Unexpected PCAP format")
        while True:
            header = source.read(16)
            if not header:
                break
            if len(header) != 16:
                raise ProtocolError("Truncated PCAP record header")
            seconds, micros, included, original = struct.unpack("<IIII", header)
            if micros >= 1000000 or included != original or not 15 <= included <= snaplen:
                raise ProtocolError("Invalid PCAP record fields")
            packet = source.read(included)
            if len(packet) != included:
                raise ProtocolError("Truncated PCAP packet")
            version, pad, rt_length, present = struct.unpack_from("<BBHI", packet)
            if (version, pad, rt_length, present) != (0, 0, 15, 0x2A):
                raise ProtocolError("Unexpected radiotap metadata")
            count += 1
    return count


def parse_ap(line):
    match = re.fullmatch(
        r"AP (?P<id>[0-9]+) bssid=(?P<bssid>(?:[0-9A-Fa-f]{2}:){5}[0-9A-Fa-f]{2}) "
        r"channel=(?P<channel>[0-9]+) rssi=(?P<rssi>-?[0-9]+) "
        r"auth=(?P<auth>[A-Z0-9/_]+) auth_id=(?P<auth_id>[0-9]+) wps=(?P<wps>[01]) "
        r"ssid_hex=(?P<ssid_hex>(?:[0-9a-fA-F]{2}){0,32})", line)
    if match is None:
        raise ProtocolError("Malformed AP row")
    fields = match.groupdict()
    if not 1 <= int(fields["channel"]) <= 14 or not -128 <= int(fields["rssi"]) <= 127:
        raise ProtocolError("Invalid AP channel or signal level")
    fields["id"] = int(fields["id"])
    fields["ssid"] = bytes.fromhex(fields.pop("ssid_hex")).decode("utf-8", errors="replace")
    return fields


def scan(console, active=False):
    console.command("wifi scan active" if active else "wifi scan passive", "OK scan started")
    done = console.wait("SCAN done", timeout=30)
    match = re.fullmatch(r"SCAN done count=([0-9]+) total=([0-9]+) cancelled=0 error=0", done)
    if match is None:
        raise ProtocolError(done)
    count, total = map(int, match.groups())
    if not 0 <= count <= 32 or total < count:
        raise ProtocolError("Invalid scan result count")
    console.send("wifi aps")
    results = []
    have_header = False
    deadline = time.monotonic() + 10
    while time.monotonic() < deadline:
        line = console.line()
        if line is None:
            continue
        if line == "OK aps":
            if not have_header or len(results) != count:
                raise ProtocolError("Incomplete AP listing")
            return results
        if line.startswith("APS "):
            if have_header or line != f"APS count={count} total={total} scanning=0":
                raise ProtocolError("AP listing does not match completed scan")
            have_header = True
        elif line.startswith("AP "):
            fields = parse_ap(line)
            if not have_header or len(results) >= count or fields["id"] != len(results) + 1:
                raise ProtocolError("Missing, duplicate or out-of-order AP row")
            results.append(fields)
        elif line.startswith("error:"):
            raise ProtocolError(line)
    raise TimeoutError("Incomplete AP listing")


def parse_clients_status(line, bssid, channel):
    match = re.fullmatch(
        r"CLIENTS active=([01]) count=([0-9]{1,2}) limit=32 overflow=([0-9]{1,10}) "
        r"reason=(running|timeout|stopped|disconnect|reset|start_error|none) "
        r"bssid=((?:[0-9a-fA-F]{2}:){5}[0-9a-fA-F]{2}) channel=([0-9]{1,2})", line)
    if not match:
        raise ProtocolError("Malformed CLIENTS status")
    active, count, overflow, reason, observed_ap, observed_channel = match.groups()
    result = dict(active=int(active), count=int(count), overflow=int(overflow), reason=reason,
                  bssid=observed_ap.upper(), channel=int(observed_channel))
    if (result["count"] > 32 or result["overflow"] > 0xffffffff or
            bool(result["active"]) != (reason == "running") or
            not unicast_mac(observed_ap) or observed_ap.lower() != bssid.lower() or
            not 1 <= result["channel"] <= 14 or result["channel"] != channel):
        raise ProtocolError("CLIENTS state or target mismatch")
    return result


def parse_client(line):
    match = re.fullmatch(
        r"CLIENT ([0-9]{1,2}) mac=((?:[0-9a-fA-F]{2}:){5}[0-9a-fA-F]{2}) "
        r"rssi=(unknown|-?[0-9]{1,3}) tx=([0-9]{1,10}) rx=([0-9]{1,10}) "
        r"age_ms=([0-9]{1,20}) evidence=data", line)
    if not match:
        raise ProtocolError("Malformed CLIENT row")
    index, mac, rssi, tx, rx, age = match.groups()
    result = dict(id=int(index), mac=mac.upper(), rssi=None if rssi == "unknown" else int(rssi),
                  tx=int(tx), rx=int(rx), age_ms=int(age))
    if (not 1 <= result["id"] <= 32 or not unicast_mac(mac) or
            max(result["tx"], result["rx"]) > 0xffffffff or
            not (result["tx"] or result["rx"]) or result["age_ms"] > 0xffffffffffffffff or
            (result["rssi"] is not None and not -128 <= result["rssi"] <= 127) or
            bool(result["tx"]) != (result["rssi"] is not None)):
        raise ProtocolError("Invalid CLIENT address, counters or signal")
    return result


def read_clients(console, bssid, channel):
    console.send("clients list")
    rows, header, addresses = [], None, set()
    deadline = time.monotonic() + 10
    while time.monotonic() < deadline:
        line = console.line()
        if line is None:
            continue
        if line == "OK clients":
            if header is None or len(rows) != header["count"]:
                raise ProtocolError("Incomplete client listing")
            return header, rows
        if line.startswith("CLIENTS "):
            if header is not None:
                raise ProtocolError("Duplicate client listing header")
            header = parse_clients_status(line, bssid, channel)
            if header["active"]:
                raise ProtocolError("Client discovery is still active")
        elif line.startswith("CLIENT "):
            row = parse_client(line)
            if (header is None or len(rows) >= header["count"] or row["id"] != len(rows) + 1 or
                    row["mac"] in addresses or row["mac"].lower() == bssid.lower()):
                raise ProtocolError("Missing, duplicate or inconsistent CLIENT row")
            addresses.add(row["mac"])
            rows.append(row)
        elif line.startswith(("error:", "UNSUPPORTED")):
            raise ProtocolError(line)
    raise TimeoutError("Incomplete client listing")


def resolve_client(console, selection, bssid, channel):
    """Resolve once before target set clears the board's discovery table."""
    if unicast_mac(selection):
        if selection.lower() == bssid.lower():
            raise ValueError("Client MAC must differ from the AP BSSID")
        return selection
    index = client_number(selection)
    if index is None:
        raise ValueError("Client must be a unicast MAC or a client-list number 1..32")
    _, rows = read_clients(console, bssid, channel)
    if index > len(rows):
        raise ProtocolError("Client number is absent; run clients for this target and choose a listed ID")
    return rows[index - 1]["mac"]


def discover_clients(console, bssid, channel, seconds):
    # Cleanup covers a lost start reply, including UART where disconnect is invisible.
    complete = False
    try:
        try:
            response = console.command(f"clients start {seconds}", "OK clients started")
        except ProtocolError as error:
            if str(error).startswith(("error:", "UNSUPPORTED")):
                complete = True  # Explicit rejection did not start our job.
            raise
        if response != f"OK clients started seconds={seconds}":
            raise ProtocolError("Invalid client discovery start reply")
        deadline = time.monotonic() + seconds + 10
        while time.monotonic() < deadline:
            status = parse_clients_status(console.command("clients status", "CLIENTS "), bssid, channel)
            if not status["active"]:
                header, rows = read_clients(console, bssid, channel)
                if header != status:
                    raise ProtocolError("Client listing changed after discovery stopped")
                complete = True
                return header, rows
            time.sleep(0.25)
        raise TimeoutError("Client discovery did not finish")
    finally:
        if not complete:
            try:
                console.command("clients stop", "OK clients stopped")
            except (OSError, TimeoutError, ProtocolError):
                pass


def open_console(port):
    import serial
    from serial.tools import list_ports
    if port is None:
        devices = [p for p in list_ports.comports() if p.vid == 0x303A and p.pid == 0x4001
                   and (p.serial_number or "").startswith("FZWIFI-")]
        if len(devices) != 1:
            raise RuntimeError("Specify --port, or connect exactly one board running the USB console")
        port = devices[0].device
    connection = serial.Serial()
    connection.port = port
    connection.baudrate = 115200
    connection.timeout = 0.5
    connection.write_timeout = 3
    connection.dtr = True
    connection.rts = False
    connection.open()
    return connection


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--port", help="Application COM port; auto-detects the board's USB port if omitted")
    sub = parser.add_subparsers(dest="action", required=True)
    export = sub.add_parser("export-log", help="Offline: validate a PuTTY stream and save PCAPNG or PCAP")
    export.add_argument("log", type=Path)
    export.add_argument("--output", type=Path, required=True)
    export.add_argument("--format", choices=("pcap", "pcapng"), help="Otherwise inferred from output extension")
    export.add_argument("--capture-index", type=int, default=1, help="1-based stream occurrence in the log (default: 1)")
    scan_parser = sub.add_parser("scan", help="List nearby access points (APs)")
    scan_parser.add_argument("--active", action="store_true", help="Opt into probe requests; default is passive")
    cap = sub.add_parser("capture", help="Save authentication evidence as PCAPNG or PCAP")
    clients_parser = sub.add_parser("clients", help="Passively observe clients of one selected AP")
    for command_parser, duration in ((cap, 60), (clients_parser, 30)):
        target = command_parser.add_mutually_exclusive_group(required=True)
        target.add_argument("--bssid")
        target.add_argument("--ssid", help="Scan and require exactly one matching SSID")
        command_parser.add_argument("--channel", type=int, choices=range(1, 15),
                                    help="Selected channel; with --ssid, require a scan match on this channel")
        command_parser.add_argument("--seconds", type=int, default=duration, choices=range(1, 601), metavar="1..600")
    cap.add_argument("--output", type=Path, required=True)
    cap.add_argument("--format", choices=("pcap", "pcapng"), help="Otherwise inferred from output extension")
    cap.add_argument("--deauth-client", metavar="MAC_OR_ID", help="Client MAC or number from the board's latest client list for this AP; requires wifi firmware")
    cap.add_argument("--deauth-after", type=int, metavar="SECONDS", help="Delay before the burst while draining capture (default: 2)")
    args = parser.parse_args()
    if args.action == "export-log":
        if args.capture_index < 1:
            parser.error("--capture-index must be positive")
        from terminal_capture import export_log
        result = export_log(args.log, args.output, args.capture_index, args.format)
        print(f"Saved {result['records']} packets, {result['bytes']} bytes to {args.output}")
        return
    if args.action in ("capture", "clients") and args.bssid and not unicast_mac(args.bssid):
        parser.error("--bssid must be a nonzero unicast colon-separated MAC address")
    if args.action == "capture":
        if args.deauth_client and not unicast_mac(args.deauth_client) and client_number(args.deauth_client) is None:
            parser.error("--deauth-client must be a nonzero unicast MAC address or client number 1..32")
        if args.deauth_after is not None and not args.deauth_client:
            parser.error("--deauth-after requires --deauth-client")
        if args.deauth_client:
            args.deauth_after = 2 if args.deauth_after is None else args.deauth_after
            if not 0 <= args.deauth_after < args.seconds:
                parser.error("--deauth-after must be nonnegative and shorter than the capture")
        ng_output = (args.format or ("pcap" if args.output.suffix.lower() == ".pcap" else "pcapng")) == "pcapng"
        if ng_output:
            from terminal_capture import exporter_path
            if not exporter_path().is_file():
                parser.error("PCAPNG needs the Rust exporter; run scripts/setup-log-exporter.ps1")
        partial = args.output.with_name(args.output.name + (".source.pcap.partial" if ng_output else ".partial"))
        metadata_path = args.output.with_name(args.output.name + (".source.pcap.json" if ng_output else ".json"))
        if ng_output and any(p.exists() for p in (args.output.with_name(args.output.name + ".partial"), args.output.with_name(args.output.name + ".json"))):
            parser.error("Output partial or metadata already exists; choose another name")
        if any(path.exists() for path in (args.output, partial, metadata_path)):
            parser.error("Output, partial file, or metadata already exists; choose another name")
        args.output.parent.mkdir(parents=True, exist_ok=True)
    connection = open_console(args.port)
    console = Console(connection)
    started = False
    try:
        console.command("show", "hi, world")
        if args.action == "scan":
            for ap in scan(console, args.active):
                print(f"{ap['id']:2} type=AP {ap['bssid']} ch={ap['channel']} RSSI={ap['rssi']} {ap['auth']} SSID={ap['ssid']!r}")
            return
        if args.ssid is not None or args.channel is None:
            matches = [ap for ap in scan(console) if (ap["ssid"] == args.ssid if args.ssid is not None
                        else ap["bssid"].lower() == args.bssid.lower())]
            if args.channel is not None:
                matches = [ap for ap in matches if int(ap["channel"]) == args.channel]
            if len(matches) != 1:
                raise RuntimeError("Target is absent or ambiguous on the requested channel; specify --bssid and --channel explicitly")
            bssid, channel = matches[0]["bssid"], int(matches[0]["channel"])
        else:
            bssid, channel = args.bssid, args.channel
        if args.action == "capture" and args.deauth_client:
            selection = args.deauth_client
            if not parse_deauth(console.command("deauth status", "DEAUTH "))["supported"]:
                raise ProtocolError("Board does not support deauth; build and flash the wifi profile")
            args.deauth_client = resolve_client(console, selection, bssid, channel)
            if client_number(selection) is not None:
                print(f"Client {selection} resolves to {args.deauth_client} for {bssid} on channel {channel}", flush=True)
        console.command(f"target set {bssid} {channel}")
        if args.action == "clients":
            print(f"Observing {bssid} on channel {channel} for {args.seconds}s", flush=True)
            header, rows = discover_clients(console, bssid, channel, args.seconds)
            for row in rows:
                signal = "unknown" if row["rssi"] is None else row["rssi"]
                print(f"{row['id']:2} type=CLIENT {row['mac']} ch={channel} RSSI={signal} "
                      f"tx={row['tx']} rx={row['rx']} age_ms={row['age_ms']} evidence=data")
            print(f"Observed {len(rows)} clients; reason={header['reason']} overflow={header['overflow']}. "
                  "Observations do not verify current association.")
            return
        epoch = int(time.time())
        # The board can start even if its reply is lost. Cleanup must cover that
        # uncertain result, especially on UART where closing the port is invisible.
        started = True
        response = console.command(f"capture start {args.seconds} {epoch}", "OK capture id=")
        match = re.fullmatch(r"OK capture id=([0-9]{1,10})(?: .*)?", response)
        if not match or not 1 <= int(match[1]) <= 0xffffffff:
            raise ProtocolError("Invalid capture start session ID")
        session = int(match[1])
        trigger = DeauthTrigger(console, session, args.deauth_client, args.deauth_after) if args.deauth_client else None
        print(f"Capturing {bssid} on channel {channel} for {args.seconds}s; saving to {partial}", flush=True)
        with partial.open("xb") as sink:
            total = receive_capture(console, session, sink, args.seconds + 60, on_progress=trigger)
        stats = console.command("capture status", "CAPTURE ")
        fields = parse_capture_status(stats, session)
        if total != 24 + int(fields["bytes"]):
            raise ProtocolError("Capture byte count does not match the board's retained data")
        records = validate_pcap(partial)
        if records != int(fields["retained"]):
            raise ProtocolError("PCAP record count does not match the board's retained data")
        deauth_result = trigger.result() if trigger else None
        console.command(f"capture close {session}", "OK capture closed")
        started = False
        digest = hashlib.sha256(partial.read_bytes()).hexdigest()
        metadata = {"bssid": bssid, "channel": channel, "epoch": epoch, "records": records,
                    "bytes": total, "sha256": digest, "board_status": fields,
                    "exchange_validation": "not performed; EAPOL counts are observations only"}
        if deauth_result is not None:
            metadata["deauth"] = deauth_result
        with metadata_path.open("x", encoding="utf-8") as sink:
            json.dump(metadata, sink, indent=2)
            sink.write("\n")
        if args.output.exists():
            raise FileExistsError(args.output)
        if ng_output:
            from terminal_capture import convert_pcap
            result = convert_pcap(partial, args.output, metadata_path)
            total = result["bytes"]
            partial.unlink()
            metadata_path.unlink()
        else:
            partial.rename(args.output)
        print(f"Saved {records} packets, {total} bytes to {args.output}")
        print(stats)
        if deauth_result is not None:
            print("DEAUTH " + json.dumps(deauth_result, sort_keys=True))
    finally:
        try:
            if started:
                try:
                    console.command("capture discard", "OK capture discarded")
                except (OSError, TimeoutError, ProtocolError):
                    pass
        finally:
            connection.close()


if __name__ == "__main__":
    try:
        main()
    except KeyboardInterrupt:
        raise SystemExit("Interrupted; jobs were asked to stop. Any .partial capture file is incomplete and retained.")
