"""Compatibility adapter for the standalone Rust putty-log2pcap exporter.

All log parsing, CRC/framing checks, hashing, and file publication run in Rust.
Importing or invoking this adapter never opens a serial port.
"""
import json
import hashlib
import os
from pathlib import Path
import subprocess


def exporter_path():
    override = os.environ.get("FZWIFI_LOG_EXPORTER")
    if override:
        return Path(override).expanduser().resolve()
    name = "putty-log2pcap.exe" if os.name == "nt" else "putty-log2pcap"
    return Path(__file__).resolve().parents[1] / ".tools" / "putty-log2pcap" / name


def export_log(source, output, capture_index=1, format=None):
    from wifi_console import ProtocolError

    if not 1 <= capture_index <= 0xffffffff:
        raise ValueError("Capture index must be between 1 and 4294967295")
    executable = exporter_path()
    if not executable.is_file():
        raise FileNotFoundError(
            f"Rust log exporter not found: {executable}. "
            "Run scripts/setup-log-exporter.ps1, or set FZWIFI_LOG_EXPORTER to the executable."
        )
    result = subprocess.run(
        [str(executable), str(Path(source).resolve()), "--output", str(Path(output).resolve()),
         "--capture-index", str(capture_index), "--json"] + (["--format", format] if format else []),
        capture_output=True, text=True, encoding="utf-8", errors="replace", check=False,
    )
    if result.returncode:
        try:
            error = json.loads(result.stderr)
        except (ValueError, TypeError):
            raise ProtocolError(f"Rust log exporter failed: {result.stderr.strip()}") from None
        if not isinstance(error, dict) or not isinstance(error.get("message"), str):
            raise ProtocolError("Invalid error response from Rust log exporter")
        exception = {"already_exists": FileExistsError, "io": OSError}.get(error.get("kind"), ProtocolError)
        raise exception(error["message"])
    try:
        metadata = json.loads(result.stdout)
    except ValueError:
        raise ProtocolError("Invalid JSON response from Rust log exporter") from None
    if (not isinstance(metadata, dict) or metadata.get("schema_version") != 1 or
            metadata.get("capture_index") != capture_index or
            metadata.get("transport") != "terminal-log" or
            type(metadata.get("records")) is not int or type(metadata.get("bytes")) is not int or
            not isinstance(metadata.get("sha256"), str)):
        raise ProtocolError("Unsupported or incomplete metadata from Rust log exporter")
    return metadata


def convert_pcap(source, output, metadata):
    """Offline PCAPNG publication; the Rust writer embeds source provenance."""
    from wifi_console import ProtocolError
    executable = exporter_path()
    if not executable.is_file():
        raise FileNotFoundError(f"Rust exporter not found: {executable}; run scripts/setup-log-exporter.ps1")
    result = subprocess.run(
        [str(executable), str(Path(source).resolve()), "--input-pcap", "--format", "pcapng",
         "--metadata", str(Path(metadata).resolve()), "--output", str(Path(output).resolve()), "--json"],
        capture_output=True, text=True, encoding="utf-8", errors="replace", check=False)
    if result.returncode:
        raise ProtocolError(f"PCAPNG conversion failed; source partial retained: {result.stderr.strip()}")
    try:
        value = json.loads(result.stdout)
    except (ValueError, TypeError):
        raise ProtocolError("Invalid PCAPNG exporter response") from None
    if (not isinstance(value, dict) or value.get("schema_version") != 1 or
            value.get("format") != "pcapng-radiotap" or type(value.get("bytes")) is not int or
            type(value.get("source_bytes")) is not int or type(value.get("records")) is not int or
            not isinstance(value.get("sha256"), str)):
        raise ProtocolError("Invalid PCAPNG exporter response")
    # The caller removes its source only after the published file is verified.
    # A successful process exit or an incomplete JSON response is not enough.
    source_metadata = json.loads(Path(metadata).read_text(encoding="utf-8-sig"))
    destination = Path(output)
    if not destination.is_file():
        raise ProtocolError("PCAPNG exporter did not publish a file; source retained")
    data = destination.read_bytes()
    if (data[:4] != bytes.fromhex("0a0d0d0a") or len(data) != value["bytes"] or
            hashlib.sha256(data).hexdigest() != value["sha256"] or
            value["source_bytes"] != Path(source).stat().st_size or
            value["records"] != source_metadata.get("records")):
        raise ProtocolError("PCAPNG exporter verification failed; source retained")
    return value
