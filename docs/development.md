# Development guide

[Overview](../README.md) · [User guide](user-guide.md) · [Architecture](architecture.md) · [Protocol](protocol.md) · [Tests](testing.md)

## Toolchain and build profiles

Firmware and Python scripts use project-local tools. The standalone Rust log exporter beside this repository at `../putty-log2pcap-public/` uses the installed Rust toolchain, with its build artifacts and installed executable under this project's `.tools` directory.

| Layer | Version / configuration | Defined by |
| --- | --- | --- |
| Setup Python | 3.11.9, project-local NuGet package | [setup.ps1](../scripts/setup.ps1) |
| PlatformIO Core | 6.1.18 | [setup.ps1](../scripts/setup.ps1) |
| Platform | `espressif32@6.10.0` | [platformio.ini](../platformio.ini) |
| Firmware SDK | ESP-IDF 5.4.0 in validated installation | Platform packages; optional backend checks exact version |
| Firmware compiler | Xtensa ESP32-S2 GCC 14.2.0 in validated installation | Platform toolchain package |
| Board profile | `esp32-s2-saola-1`, DIO, 40 MHz flash, 4 MB flash settings | [platformio.ini](../platformio.ini) |
| Host compiler | Zig 0.14.1 `cc`, Windows x64 | [setup-tests.ps1](../scripts/setup-tests.ps1) |
| Log exporter | Sibling `../putty-log2pcap-public/` Rust project; Rust 1.85+ (validated with 1.99.0) | [setup-log-exporter.ps1](../scripts/setup-log-exporter.ps1); sibling [Cargo manifest](https://github.com/securecodelabs/putty-log2pcap-public/blob/main/Cargo.toml)/lockfile |
| USB component | `esp_tinyusb` ^1.7.6, IDF >=5.4 and <5.5 | [component manifest](../main/idf_component.yml), [lockfile](../dependencies.lock) |

The Saola build profile provides compatible ESP32-S2 settings; GPIO and USB behavior are explicitly implemented for the official Flipper board. PSRAM is not enabled. Do not assume another ESP32 family board or another driver archive is interchangeable.

```powershell
.\scripts\setup.ps1
.\scripts\setup-tests.ps1
.\scripts\build.ps1
.\scripts\test.ps1
.\scripts\build.ps1 -Environment wifi_legacy
```

`common.ps1` places PlatformIO, pip and IDF component caches under `.tools`. Build output and generated compilation databases live under `.pio/build/<profile>`. Generated SDK configurations are not the configuration source; make persistent defaults changes in [sdkconfig.defaults](../sdkconfig.defaults). Dependency/build directories and capture artifacts are ignored by Git.

The full test runner also requires Rust and uses the sibling `../putty-log2pcap-public/` source project. It runs Rust formatting, Clippy and tests, builds a locked release executable, installs it under `.tools/putty-log2pcap`, then runs the C/Python suites against that executable. Cargo build artifacts are under `.tools/putty-log2pcap-build`; dependencies use Cargo's normal user cache. Installation from an alternate checkout supports `scripts/setup-log-exporter.ps1 -SourcePath <directory> -RunTests`.

USB uses TinyUSB **Slave/IRQ mode**, selected by `CONFIG_TINYUSB_MODE_SLAVE=y`. The revision-0 ESP32-S2 has a documented [USB DMA arbitration erratum (USB-105)](https://docs.espressif.com/projects/esp-chip-errata/en/latest/esp32s2/03-errata-description/esp32s2/usb-otg-abnormal-data-ahb-arbitration.html). Avoiding USB DMA is a mitigation for that hardware path, not proof that it caused every observed log error. The [CMake guard](../cmake/usb_transport.cmake) rejects a resolved configuration that enables DMA or fails to select Slave/IRQ, including stale generated configuration overrides. Existing checkouts must set `CONFIG_TINYUSB_MODE_SLAVE=y` and `# CONFIG_TINYUSB_MODE_DMA is not set` in each generated `sdkconfig.wifi_legacy` / `sdkconfig.wifi`, or regenerate those files from the defaults. No SDK or managed-component source patches are required. The first firmware build installs the project-local CMake used by the offline configuration tests.

`wifi` is the default for PlatformIO and the build/flash scripts. It enables `FZWIFI_DEAUTH_TX` through the optional CMake path plus a PlatformIO post-link audit. `wifi_legacy` explicitly disables that backend and retains the stock driver as a fallback for debugging and SDK upgrades. Both share console, capture and client protocol logic. Host tests are a separate script and are never implicitly run by `build.ps1`.

The environment names are now `wifi` (formerly `wifi_deauth`) and `wifi_legacy` (formerly `wifi_standard`, originally `wifi_counter`). Update saved commands to use the new names. Old generated SDK configurations and build directories remain ignored. Each new profile builds in `.pio/build/<profile>` and uses `sdkconfig.<profile>`. To preserve local SDK settings, copy `sdkconfig.wifi_deauth` to `sdkconfig.wifi`, and `sdkconfig.wifi_standard` to `sdkconfig.wifi_legacy`, before the first build if the new files do not already exist; otherwise a new configuration is generated from `sdkconfig.defaults`. Direct ESP-IDF/CMake builds still require an explicit `-DFZWIFI_DEAUTH_TX=ON` to include the adapter.

## Related checkouts

Keep `fz-wifi`, `fz-wifi-companion`, `putty-log2pcap` and `wifi-cap2hashcat` as sibling repositories. The companion has its own C sources, manifest, scripts and tests; it is not built into this ESP32 firmware. Its default SDK is official Flipper 1.5.1 / API 88.2 with uFBT 0.2.6 and toolchain 39. Use the version matching the device when building its FAP. An outdated-app warning after a Flipper firmware upgrade requires rebuilding and reinstalling the companion against the matching SDK; older 1.4.3 devices can use an explicit `-FirmwareVersion 1.4.3`.

Companion host integration tests compile this repository's actual command, service and capture sources with fake radio calls. Its recorder uses the existing read/write-before-ACK protocol over UART. A protocol change therefore needs verification in both the Windows client and [companion tests](https://github.com/securecodelabs/fz-wifi-companion-public/blob/main/docs/testing.md). The [workflow guide](flipper-companion.md) explains the separate log-export and SD-PCAP paths.

## Repository map

| Path | Responsibility |
| --- | --- |
| [main/main.c](../main/main.c) | Application initialization and serialized polling |
| [main/console.c](../main/console.c) | Shared bounded line parser |
| [main/uart_console.c](../main/uart_console.c) | UART configuration, bounded I/O, independent parser |
| [main/usb_console.c](../main/usb_console.c) | TinyUSB descriptors, DTR epochs, independent parser and output |
| [main/commands.c](../main/commands.c) | Single command registry, generated help/banner, dispatch |
| [main/wifi_service.c](../main/wifi_service.c) | Scan results, target, owner/session checks and jobs |
| [main/wifi_radio.c](../main/wifi_radio.c) | Real ESP-IDF worker, RX callback, lock and SDK TX adapter |
| [main/wifi_scan.c](../main/wifi_scan.c) | BSSID deduplication and strongest-32 scan results with bounded identity storage |
| [main/wifi_frames.c](../main/wifi_frames.c) | Bounded 802.11, EAPOL and RSN-PMF parsing |
| [main/wifi_clients.c](../main/wifi_clients.c) | Passive data-header client observations, bounded table, RSSI and expiry |
| [main/capture.c](../main/capture.c) | Queue, time/byte limits, PCAP/radiotap, CRC and ACK state |
| [main/deauth.c](../main/deauth.c) | Frame validation, request identity and bounded scheduler |
| [main/radio_tx_gate.c](../main/radio_tx_gate.c) | Optional scoped permission and original-driver fallback |
| [scripts/wifi_console.py](../scripts/wifi_console.py) | Windows CLI, transfer checks, file finalization and cleanup |
| [scripts/terminal_capture.py](../scripts/terminal_capture.py) | Thin subprocess/JSON adapter to the separate Rust log exporter |
| [scripts/setup-log-exporter.ps1](../scripts/setup-log-exporter.ps1) | Build/test/install `putty-log2pcap`; no global PATH changes |
| Sibling [../putty-log2pcap](https://github.com/securecodelabs/putty-log2pcap-public/blob/main/README.md) | Separate Rust log parser, PCAP exporter, CLI and tests |
| [cmake/deauth_backend.cmake](../cmake/deauth_backend.cmake) | Exact SDK/target checks and private object linking |
| [scripts/prepare_radio_backend.py](../scripts/prepare_radio_backend.py) | Pinned SDK object preparation without changing installed archive |
| [scripts/verify_radio_backend.py](../scripts/verify_radio_backend.py) | Final-ELF call-path and archive-hash audit |
| [tests/host](../tests/host) | Host C/Python tests, fake SDK headers, deterministic radio |

## Editor configuration

Open the repository root in VS Code. Build once after setup or moving the
directory so generated include paths and compile commands exist. Configure the
C/C++ extension locally to use `.pio/build/<profile>/compile_commands.json` and
the project-local Xtensa compiler. Personal `.vscode` settings are ignored.
Setup/build/test scripts work without a VS Code extension; actual compiler and
test output is the verification authority.

## Making changes

For a new command, add its name, usage and handler to `command_registry` in `commands.c`; help, startup and suggestions then update together. Keep parameter parsing bounded, reply through the supplied `console_output_t`, and preserve the 63-character input limit. Long work should become a service job polled from the application loop, not a blocking command or callback.

For packet changes, keep `wifi_frames.c` and `capture.c` independent of SDK headers. Validate lengths before offset reads and account for rejected input. Capture state accessed by both the application and RX callback must use the adapter's lock. Do not perform console/file I/O, wait for host replies, or call SDK TX while holding it.

For protocol changes, update both firmware and client parsing, the [protocol guide](protocol.md), and tests for observable failure/retry behavior. Use existing C-generated fixtures where possible to avoid validating only two copies of a handwritten assumption. Preserve response identity checks, write-before-ACK ordering and uncertain-start cleanup. Keep driver acceptance separate from delivery/handshake validation.

After changes, run `test.ps1`, then build affected firmware profiles. Tests use production logic with fake hardware; a passing host suite does not replace the real SDK compile. See [coverage and boundaries](testing.md).

## Optional driver adapter

This profile depends on a **private ESP-IDF driver ABI**, not an Espressif-supported capability. It deliberately refuses unknown versions rather than guessing offsets or disabling the driver's check globally.

```mermaid
flowchart TD
    PROFILE["wifi selected"] --> VERSION["Require ESP32-S2 and ESP-IDF 5.4.0"]
    SDK["Installed libnet80211.a: read only"] --> HASH["Verify pinned SHA-256"]
    VERSION --> HASH
    HASH --> COPY["Extract ieee80211_output.o into build directory"]
    COPY --> EDIT["Weaken sanity-check symbol; preserve strong original alias"]
    EDIT --> LINK["Link explicit object before SDK archives"]
    GATE["Application scoped gate"] --> LINK
    LINK --> ELF["Final firmware.elf"]
    ELF --> AUDIT["Audit strong symbols and actual call destinations"]
    SDK --> AUDIT
    AUDIT --> PASS["Verified build; no hardware claim"]
    HASH -->|"mismatch"| FAIL["Stop build"]
    VERSION -->|"mismatch"| FAIL
    AUDIT -->|"mismatch"| FAIL
```

[Open build diagram as SVG](diagrams/build.svg).

Pinned archive: `components/esp_wifi/lib/esp32s2/libnet80211.a` inside the installed framework package.

```text
SHA-256 E667EEAD8BEF00D755FFA0E47ABD60F5DD2962ACF138CC7B27C6FD9072ECD290
```

Preparation copies the archive member to the build directory, weakens `ieee80211_raw_frame_sanity_check`, and adds `fzwifi_original_raw_frame_sanity_check` at the checked section offset. The installed archive is never modified. CMake places the explicit object before archives via a linker option because PlatformIO's imported build model drops CMake external-object sources.

At runtime the adapter validates the exact frame shape, initialized radio, active capture callback, scan completion and matching channel. It opens a grant for one exact frame pointer and current task, calls SDK TX, then closes the grant. The gate checks interface, length, system-sequence mode and frame content and consumes the grant once. Other calls delegate to the preserved original check with its four-argument ABI. This is an internal compatibility boundary, not an application authentication mechanism.

The PlatformIO hook audits the final ELF: the raw TX function must call the application gate and that gate must retain its original-check fallback. It verifies strong, distinct symbols and rechecks the installed SDK archive hash. The auditor strips only debugger metadata from a temporary inspection copy to make disassembly reliable; it does not alter shipped firmware. Incremental builds may reuse a previously audited ELF; use the auditor explicitly when collecting fresh evidence.

Changing SDK/compiler packages requires reviewing the private ABI, object layout, scoped behavior and final linkage again. Do not update the pinned hash merely to suppress a failure. The `wifi_legacy` profile has no private driver adapter and reports optional TX unsupported.

## Documentation maintenance

Use [README](../README.md) as the entry point; keep usage, architecture, protocol, development and test evidence in their respective guides. Mermaid code fences are the editable diagram source and render directly on GitHub. Linked SVG exports allow viewing/zooming without a Mermaid extension. Regenerate the corresponding SVG when changing a diagram. This review rendered all seven locally using Mermaid 10.9.1 and headless Chrome, then inspected their previews. See [Mermaid usage documentation](https://mermaid.js.org/config/usage.html) for local renderer integration; no project content needs to be sent to an external rendering service.

When changing constants or wire formats, update related tables/diagrams and check relative links and anchors. Keep validation dates/counts tied to actual runs. Hardware procedure examples are instructions for a future operator, not evidence that a live test occurred.
