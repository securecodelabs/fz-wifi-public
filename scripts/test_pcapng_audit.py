"""Offline PCAPNG interoperability audit; never opens a serial port.

Requires both Rust release builds, the companion host fixtures, and Wireshark's
capinfos/editcap/tshark. All generated captures/reports stay in ignored .tools.
"""
import argparse
import hashlib
import json
import os
import shutil
from pathlib import Path
import struct
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
PROJECTS = ROOT.parent
HEADER = struct.pack('<IHHIIII', 0xA1B2C3D4, 2, 4, 0, 0, 2319, 127)
RADIO = bytes.fromhex('00000f002a000000006c09800000d6')


def run(args, codes=(0,)):
    result = subprocess.run([str(arg) for arg in args], capture_output=True,
                            text=True, encoding='utf-8', errors='replace', timeout=90)
    if result.returncode not in codes:
        raise AssertionError(f'{args[0]} failed ({result.returncode}): {result.stderr}')
    return result


def pcap_packets(data):
    endian = '<' if data[:4] == bytes.fromhex('d4c3b2a1') else '>'
    assert struct.unpack_from(endian + 'I', data)[0] == 0xA1B2C3D4
    assert struct.unpack_from(endian + 'I', data, 20)[0] == 127
    pos, packets = 24, []
    while pos < len(data):
        seconds, micros, caplen, origlen = struct.unpack_from(endian + 'IIII', data, pos)
        payload = data[pos + 16:pos + 16 + caplen]
        assert len(payload) == caplen
        packets.append((seconds * 1000000 + micros, caplen, origlen, payload))
        pos += 16 + caplen
    assert pos == len(data)
    return packets


def inspect_ng(data):
    pos, packets, metadata, kinds = 0, [], [], []
    while pos < len(data):
        kind, length = struct.unpack_from('<II', data, pos)
        assert length >= 12 and length % 4 == 0 and pos + length <= len(data)
        assert struct.unpack_from('<I', data, pos + length - 4)[0] == length
        kinds.append(kind)
        if kind == 1:
            link, reserved, snaplen = struct.unpack_from('<HHI', data, pos + 8)
            assert (link, reserved, snaplen) == (127, 0, 2319)
            assert data[pos + 16:pos + 28] == bytes.fromhex('090001000600000000000000')
        elif kind == 6:
            interface, hi, lo, caplen, origlen = struct.unpack_from('<IIIII', data, pos + 8)
            assert interface == 0 and caplen == origlen
            assert length == 32 + ((caplen + 3) & ~3)
            packets.append(((hi << 32) | lo, caplen, origlen, data[pos + 28:pos + 28 + caplen]))
            assert not any(data[pos + 28 + caplen:pos + length - 4])
        elif kind == 5:
            code, size = struct.unpack_from('<HH', data, pos + 20)
            assert code == 1 and size <= 16384
            value = data[pos + 24:pos + 24 + size]
            assert value.startswith(b'FZWIFI_META_V1\n')
            metadata.append(json.loads(value[15:]))
        pos += length
    assert pos == len(data) and kinds[:2] == [0x0A0D0D0A, 1] and kinds[-1] == 5
    assert kinds.count(1) == 1 and kinds.count(0x0A0D0D0A) == 1 and len(metadata) == 1
    assert metadata[0]['source_records'] == len(packets)
    assert metadata[0]['source_bytes'] == 24 + sum(16 + p[1] for p in packets)
    return packets, metadata[0]


def make_pcap(frames):
    data = bytearray(HEADER)
    for timestamp, packet in frames:
        seconds, micros = divmod(timestamp, 1000000)
        data.extend(struct.pack('<IIII', seconds, micros, len(packet), len(packet)))
        data.extend(packet)
    return data


def check_batch(output, converter):
    """Check directory discovery and embedded metadata without JSON sidecars."""
    inputs, results = output / 'batch-input', output / 'batch-output'
    inputs.mkdir()
    expected = {}
    for path in sorted(output.glob('*.pcapng')):
        if not path.stem.endswith(('.c', '.rust')):
            continue
        source = output / (path.stem.rsplit('.', 1)[0] + '.pcap')
        if source not in expected:
            expected[source] = run([converter, source], codes=(0, 2)).stdout
        shutil.copyfile(path, inputs / path.name)
    run([converter, '--directory', inputs, '--output-dir', results], codes=(0, 2))
    captures = list(inputs.glob('*.pcapng'))
    for path in captures:
        source = output / (path.stem.rsplit('.', 1)[0] + '.pcap')
        hashes = results / (path.stem + '.hc22000')
        if expected[source]:
            assert hashes.read_text(encoding='utf-8') == expected[source]
        else:
            assert not hashes.exists()
        report = json.loads((results / (path.stem + '.conversion.json')).read_text(encoding='utf-8'))
        assert len(report['embedded_metadata']) == 1
        assert 'capture_metadata' not in report  # no external JSON sidecar
        assert path.read_bytes() == (output / path.name).read_bytes()
    return len(captures)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--wireshark-dir', type=Path, required=True)
    parser.add_argument('--include-existing', action='store_true',
                        help='Also read existing captures/*.pcap locally; no upload or modification')
    args = parser.parse_args()
    tools = {name: args.wireshark_dir / (name + '.exe') for name in ('capinfos', 'editcap', 'tshark')}
    assert all(path.is_file() for path in tools.values())
    stage = ROOT / '.tools/pcapng-audit'
    stage.mkdir(exist_ok=True, parents=True)
    os.environ['ZIG_GLOBAL_CACHE_DIR'] = str(stage / 'zig-global')
    os.environ['ZIG_LOCAL_CACHE_DIR'] = str(stage / 'zig-local')
    output = Path(tempfile.mkdtemp(prefix='interop-', dir=stage))
    c_writer = output / 'pcapng-file.exe'
    # Compile the actual Flipper serializer against stdio, without hardware stubs.
    run([ROOT / '.tools/zig-x86_64-windows-0.14.1/zig.exe', 'cc', '-std=c17',
         '-Wall', '-Wextra', '-Werror', '-pedantic', '-O0',
         '-I' + str(PROJECTS / 'fz-wifi-companion-public/src'),
         PROJECTS / 'fz-wifi-companion-public/src/pcapng.c',
         PROJECTS / 'fz-wifi-companion-public/tests/pcapng_file.c', '-o', c_writer])
    writer = PROJECTS / 'putty-log2pcap-public/target/release/putty-log2pcap.exe'
    converter = PROJECTS / 'wifi-cap2hashcat-public/target/release/wifi-cap2hashcat.exe'
    cases = []
    fixture_path = PROJECTS / 'wifi-cap2hashcat-public/tests/fixtures/security-profiles.txt'
    for line in fixture_path.read_text(encoding='utf-8').splitlines():
        if line.startswith('CASE '):
            name, frames = line.split()[1], []
        elif line.startswith('FRAME '):
            _, time, _attempt, frame = line.split()
            frames.append((1700000000000000 + int(time), RADIO + bytes.fromhex(frame)))
        elif line == 'END':
            cases.append((name, bytes(make_pcap(frames))))
    cases.append(('empty', HEADER))
    cases.append(('all-lengths', bytes(make_pcap(
        (i, RADIO + bytes([i % 256]) * (i - 15)) for i in range(15, 2320)))))
    cases.append(('timestamp-extremes', bytes(make_pcap(
        (t, RADIO + b'\x80' * 42) for t in (0, 1, 999999, 1000000,
            1700000000123456, 4294967295999999, 2)))))
    capacity = 3 * 1048576
    lengths = [2319] * (capacity // 2335)
    remaining = capacity % 2335
    if 0 < remaining < 31:
        lengths[-1] -= 31 - remaining
        remaining = 31
    if remaining:
        lengths.append(remaining - 16)
    maximum = bytes(make_pcap((i, RADIO + bytes(n - 15)) for i, n in enumerate(lengths)))
    assert len(maximum) == capacity + 24
    cases.append(('maximum-source', maximum))
    existing = []
    original_digests = {}
    if args.include_existing:
        existing = sorted((ROOT / 'captures').glob('*.pcap'))
        original_digests = {path: hashlib.sha256(path.read_bytes()).digest() for path in existing}
        cases.extend(('existing-' + path.stem, path.read_bytes()) for path in existing)
    fields = ['frame.time_epoch', 'frame.cap_len', 'frame.len', 'radiotap.dbm_antsignal',
              'radiotap.channel.freq', 'wlan.bssid', 'wlan.ssid', 'eapol.type']
    results, classic_timestamp_limits = [], []
    for name, data in cases:
        source = output / (name + '.pcap')
        source.write_bytes(data)
        expected = pcap_packets(data)
        base = run([converter, source], codes=(0, 2))
        decoded = None
        if len(expected) < 1000:
            decoded = run([tools['tshark'], '-r', source, '-T', 'fields',
                           *[arg for field in fields for arg in ('-e', field)]]).stdout
        for kind, command in (
            ('rust', lambda dest: [writer, source, '--input-pcap', '--output', dest]),
            ('c', lambda dest: [c_writer, source, dest]),
        ):
            dest = output / (name + '.' + kind + '.pcapng')
            run(command(dest))
            found, _metadata = inspect_ng(dest.read_bytes())
            assert found == expected, (name, kind, 'packet equality')
            run([tools['capinfos'], '-t', '-c', '-E', '-I', dest])
            roundtrip = output / (name + '.' + kind + '.roundtrip.pcap')
            rewrite = run([tools['editcap'], '-F', 'pcap', dest, roundtrip], codes=(0, 2))
            if rewrite.returncode:
                # Wireshark reads full unsigned-32-bit PCAP seconds, but its
                # classic-PCAP writer rejects the extreme future timestamp.
                assert name == 'timestamp-extremes' and "record's time stamp" in rewrite.stderr
                reference = run([tools['editcap'], '-F', 'pcap', source,
                                 output / (name + '.' + kind + '.reference.pcap')], codes=(2,))
                assert "record's time stamp" in reference.stderr
                classic_timestamp_limits.append(kind)
            else:
                assert pcap_packets(roundtrip.read_bytes()) == expected, (name, kind, 'Wireshark roundtrip')
            converted = run([converter, dest], codes=(0, 2))
            assert (converted.returncode, converted.stdout) == (base.returncode, base.stdout), (name, kind, 'HC22000')
            if decoded is not None:
                actual = run([tools['tshark'], '-r', dest, '-T', 'fields',
                              *[arg for field in fields for arg in ('-e', field)]]).stdout
                assert actual == decoded, (name, kind, 'Wireshark dissection')
        results.append({'case': name, 'packets': len(expected), 'source_bytes': len(data), 'passed': True})
    oversized = output / 'oversized.pcap'
    oversized.write_bytes(maximum + b'\0')
    dest = output / 'oversized.pcapng'
    assert run([writer, oversized, '--input-pcap', '--output', dest], codes=(1,)).returncode == 1
    assert not dest.exists() and not Path(str(dest) + '.partial').exists()
    sd_results = []
    for name in ('sd-fixture', 'sd-multi-attempt'):
        path = PROJECTS / 'fz-wifi-companion-public/.tools/tests' / (name + '.pcapng')
        packets, metadata = inspect_ng(path.read_bytes())
        run([tools['capinfos'], '-I', path])
        report = output / (name + '.report.json')
        run([converter, path, '--report', report], codes=(0, 2))
        found = json.loads(report.read_text(encoding='utf-8'))['embedded_metadata'][0]['data']
        assert found == metadata
        if name == 'sd-multi-attempt':
            assert len(packets) == 3 and metadata['capture']['traffic_attempt'] == 3
            assert len(metadata['capture']['attempts']) == 3
        sd_results.append(name)
    batch_count = check_batch(output, converter)
    assert batch_count == 2 * len(cases)
    result = {'cases': results, 'writers': ['production C', 'Rust'],
              'wireshark': run([tools['capinfos'], '--version']).stdout.splitlines()[0],
              'sd_fixtures': sd_results, 'oversize_rejected': True, 'artifacts': str(output)}
    result['batch_files_verified'] = batch_count
    result['wireshark_classic_writer_timestamp_limit'] = classic_timestamp_limits
    assert all(hashlib.sha256(path.read_bytes()).digest() == digest
               for path, digest in original_digests.items())
    (stage / 'audit-results.json').write_text(json.dumps(result, indent=2), encoding='utf-8')
    print(f'PASS: {len(cases)} sources through both writers; Wireshark reads/roundtrips, packets, '
          f'timestamps, radio fields and HC22000 agree; {len(sd_results)} SD fixtures verified.')
    print(f'Existing inputs checked locally without modification: {len(existing)}')
    if classic_timestamp_limits:
        print('Known external limit: editcap rejects the extreme future timestamp when writing classic PCAP; '
              'both formats read correctly and the same rejection occurs for the original PCAP.')
    print(f'Report: {stage / "audit-results.json"}')


if __name__ == '__main__':
    main()
