# Flipper Wi-Fi board console and capture

ESP-IDF firmware for the official Flipper Zero Wi-Fi Developer Board V1
(ESP32-S2), with a Windows console client. The board supports 2.4 GHz scanning,
client observation and packet recording over USB CDC or the Flipper UART path.
The companion app can save recordings directly to Flipper's SD card.

This is a source snapshot prepared for public review. It contains no private Git
history, device recordings, SDK caches or prebuilt firmware. Repository URLs below
describe the intended public locations; this preparation does not publish them.

## Documentation

| Topic | Guide |
| --- | --- |
| Setup, connection and console usage | [User guide](docs/user-guide.md) |
| Companion and SD recording | [Flipper workflow](docs/flipper-companion.md) |
| Modules, ownership and cancellation | [Architecture](docs/architecture.md) |
| Console responses and stream format | [Protocol](docs/protocol.md) |
| Toolchains and profiles | [Development](docs/development.md) |
| Offline checks and hardware limits | [Testing](docs/testing.md) |
| Capture containers and metadata | [PCAPNG](docs/pcapng.md) |

## Build on Windows

Git for Windows and PowerShell are required. Initial setup downloads the pinned
project-local tools. These commands do not open a serial port or flash a device:

```powershell
.\scripts\setup.ps1
.\scripts\setup-tests.ps1
.\scripts\build.ps1
```

The profiles are `wifi` (the existing full feature profile) and `wifi_legacy`
(stock-driver profile without deauthentication transmission). Build and flash
scripts retain their existing defaults. The firmware uses Espressif32 6.10.0 and
ESP-IDF 5.4.0; host C checks use Zig 0.14.1. Outputs are local under
`.pio/build/<profile>/`.

## Related public source checkouts

Keep the public checkouts as siblings, using their `-public` directory names:

- [fz-wifi-companion-public](https://github.com/securecodelabs/fz-wifi-companion-public): Flipper UI and SD recorder.
- [putty-log2pcap-public](https://github.com/securecodelabs/putty-log2pcap-public): offline terminal-log exporter.

The log exporter setup defaults to `../putty-log2pcap-public`; `-SourcePath`
selects another checkout. The exporter works independently of the board.

## Capture format and limitations

The board wire stream is classic PCAP with Radiotap. Desktop writers and the
companion can store those packets in PCAPNG with embedded metadata. A completed
companion recording is already a binary capture and needs no log extraction.

Use only authorized networks. Reception stays on a selected 2.4 GHz channel;
there is no 5 GHz reception or channel hopping. A bounded RAM queue can drop
packets. Stream completion and authentication-message counters do not prove a
complete or cryptographically validated exchange. Hardware behavior, USB load
and SD/power-loss durability require separate physical validation.

## Continuous integration

The workflows in `.github/workflows/` run host checks and security audits on
GitHub-hosted Linux and Windows runners. Device builds use the pinned SDKs.
No private suite checkout or personal runner is required. Optional cross-project
host tests require the related public sources explicitly; see the testing guide.
CI does not validate physical hardware. Actions logs and artifacts may be public.

Release workflows are retained for a future, explicitly authorized release.
Preparing this source tree does not create a tag, release, remote repository or
hosted workflow run. See [SECURITY.md](SECURITY.md) and
[CONTRIBUTING.md](CONTRIBUTING.md).

## License

Original project code is licensed under [Apache-2.0](LICENSE). Dependencies and
upstream-derived material retain their own terms; see
[THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).
