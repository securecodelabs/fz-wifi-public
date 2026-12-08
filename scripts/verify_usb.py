"""Exercise the physical USB console, including a board reboot and reconnection."""
import argparse
import time

import serial
from serial.tools import list_ports

READY = b"ready: show, reset, help, status, wifi, scan, target, clients, capture, stop, audit, deauth\r\n"
GREETING = b"hi, world\r\n"
UNKNOWN = b"error: unknown command; use show or reset or help or status or wifi or scan or target or clients or capture or stop or audit or deauth\r\n"
INVALID = b"error: invalid or too long command\r\n"


def board_ports(identity=None):
    return [
        port for port in list_ports.comports()
        if port.vid == 0x303A and port.pid == 0x4001
        and (port.serial_number or "").startswith("FZWIFI-")
        and (identity is None or port.serial_number == identity)
    ]


def open_board(port):
    connection = serial.Serial()
    connection.port = port
    connection.baudrate = 115200
    connection.timeout = 5
    connection.write_timeout = 5
    connection.dtr = True  # CDC console sessions require DTR, as PuTTY normally supplies.
    connection.rts = False
    connection.open()
    return connection


def expect(connection, expected):
    actual = connection.read(len(expected))
    if actual != expected:
        raise AssertionError(f"Expected {expected!r}; received {actual!r}")


def quiet(connection):
    connection.timeout = 1.2
    try:
        unexpected = connection.read(1)
        if unexpected:
            raise AssertionError(f"Unexpected output while idle: {unexpected!r}")
    finally:
        connection.timeout = 5


def check_guidance(line):
    """Do not silently accept the non-ASCII corruption seen in terminal logs."""
    if (not line.startswith(b"Next: ") or not line.endswith(b"\r\n") or
            len(line) >= 1024 or any(byte < 32 or byte > 126 for byte in line[:-2])):
        raise AssertionError(f"Invalid guidance bytes: {line!r}")


def presentation(connection):
    """Consume complete guidance lines and exactly one unterminated prompt."""
    pending = bytearray()
    while True:
        byte = connection.read(1)
        if not byte:
            raise AssertionError(f"Missing final prompt; received {bytes(pending)!r}")
        pending.extend(byte)
        if pending == b"> ":
            return
        if len(pending) >= 1024:
            raise AssertionError("Oversized presentation line")
        if pending.endswith(b"\n"):
            check_guidance(bytes(pending))
            pending.clear()


def startup(connection):
    expect(connection, READY)
    presentation(connection)


def exchange(connection, data, expected):
    connection.write(data)
    # Prompts between batched replies are presentation lines, never prefixes on data.
    for wanted in expected.splitlines(keepends=True):
        actual = connection.readline()
        while actual in (b"> \r\n", b"\r\n") or actual.startswith(b"Next: "):
            if actual.startswith(b"Next: "):
                check_guidance(actual)
            actual = connection.readline()
        if actual != wanted:
            raise AssertionError(f"Expected {wanted!r}; received {actual!r}")
    if expected != b"restarting\r\n":
        presentation(connection)


def prompt_reply(connection):
    """Read a complete printable reply without mistaking help's <args> for a prompt."""
    reply = bytearray()
    line = bytearray()
    while len(reply) < 65536:
        byte = connection.read(1)
        if not byte:
            raise AssertionError(f"Incomplete USB reply: {bytes(reply[-160:])!r}")
        if byte not in (b"\r", b"\n") and not 32 <= byte[0] <= 126:
            raise AssertionError(f"Non-printable USB byte at offset {len(reply)}: {byte!r}")
        reply.extend(byte)
        line.extend(byte)
        if line == b"> ":
            return bytes(reply)
        if byte == b"\n":
            line.clear()
    raise AssertionError("Oversized USB reply")


def stress_output(connection, rounds):
    """Compare repeated help replies byte for byte; does not start radio jobs."""
    if not 1 <= rounds <= 10000:
        raise ValueError("Stress rounds must be 1..10000")
    connection.write(b"help\r")
    reference = prompt_reply(connection)
    if not reference.startswith(b"\r\nshow - connection check\r\n") or b"Next: " not in reference:
        raise AssertionError("Unexpected help reply for USB stress check")
    total = len(reference)
    for index in range(rounds):
        connection.write(b"help\r")
        actual = prompt_reply(connection)
        if actual != reference:
            offset = next((i for i, pair in enumerate(zip(reference, actual)) if pair[0] != pair[1]),
                          min(len(reference), len(actual)))
            raise AssertionError(f"USB help changed in round {index + 1} at byte {offset}: "
                                 f"expected {reference[offset:offset + 32]!r}, got {actual[offset:offset + 32]!r}")
        total += len(actual)
        if (index + 1) % 100 == 0:
            print(f"USB stress: {index + 1}/{rounds} replies matched", flush=True)
    print(f"PASS USB output stress: {rounds} replies matched reference, {total} bytes checked", flush=True)
    return total


def reconnect(identity):
    deadline = time.monotonic() + 20
    last_error = None
    while time.monotonic() < deadline:
        ports = board_ports(identity)
        if len(ports) == 1:
            connection = None
            try:
                connection = open_board(ports[0].device)
                startup(connection)
                return connection
            except (serial.SerialException, AssertionError, OSError) as error:
                last_error = error
                if connection is not None:
                    connection.close()
        time.sleep(0.25)
    raise RuntimeError(f"USB board did not reconnect: {last_error}")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--port", help="Application COM port; omitted means auto-detect one FZWIFI device")
    parser.add_argument("--stress-rounds", type=int, default=0,
                        help="After reboot, compare this many help replies byte for byte (0..10000)")
    args = parser.parse_args()
    if not 0 <= args.stress_rounds <= 10000:
        parser.error("--stress-rounds must be 0..10000")
    ports = [port for port in board_ports() if args.port is None or port.device.upper() == args.port.upper()]
    if len(ports) != 1:
        raise RuntimeError("Expected one FZ Wi-Fi Commands USB device. Press RESET after flashing, close PuTTY, and check the port.")
    identity = ports[0].serial_number
    print(f"Testing {ports[0].device} ({identity})", flush=True)
    connection = open_board(ports[0].device)
    try:
        startup(connection)
        quiet(connection)
        print("PASS USB enumeration, startup banner, and idle silence", flush=True)
        for ending in (b"\r", b"\n", b"\r\n"):
            exchange(connection, b"show" + ending, GREETING)
        connection.write(b"sh")
        quiet(connection)
        exchange(connection, b"ow\r", GREETING)
        exchange(connection, b"shox\bw\rshox\x7fw\n", GREETING * 2)
        exchange(connection, b"show\n" * 100, GREETING * 100)
        print("PASS line endings, no input echo, editing, and a 100-command burst", flush=True)
        exchange(connection, b"unknown\n", UNKNOWN)
        exchange(connection, b"x" * 63 + b"\n", UNKNOWN)
        exchange(connection, b"x" * 64 + b"reset\rshow\r", INVALID + GREETING)
        exchange(connection, b"reset\x00\rshow\r", INVALID + GREETING)
        print("PASS command matching, size limits, and invalid-input recovery", flush=True)

        connection.write(b"res")
        quiet(connection)
        connection.close()
        connection = reconnect(identity)
        exchange(connection, b"et\rshow\r", UNKNOWN + GREETING)
        print("PASS reopening the terminal discards its unfinished command", flush=True)

        print("Testing reset: the Wi-Fi board will reboot.", flush=True)
        exchange(connection, b"reset\r", b"restarting\r\n")
        # Let the device reboot before attempting to open its new Windows handle.
        connection.close()
        time.sleep(1)
        connection = reconnect(identity)
        exchange(connection, b"show\r", GREETING)
        quiet(connection)
        print(f"PASS reset acknowledgement, USB re-enumeration, and show after reboot on {connection.port}", flush=True)
        if args.stress_rounds:
            stress_output(connection, args.stress_rounds)
            quiet(connection)
        print("PASS all physical USB checks", flush=True)
    finally:
        connection.close()


if __name__ == "__main__":
    main()
