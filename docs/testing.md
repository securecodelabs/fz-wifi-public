# Testing and validation

This public snapshot includes source and synthetic host fixtures. Private device
logs, captures and historical installation reports are intentionally excluded.
No historical test count is presented as validation of this prepared snapshot.

The portable test definitions are in `.github/host-tests.json`; the CI workflow
shows pinned tooling and commands. `scripts/ci_host.py` runs those definitions.
The PowerShell test runner is `scripts/test.ps1`. Tests are separate from builds.

On Windows, install the documented test toolchain and use native host tooling.
For Linux development on Windows, prefer WSL Containers (`wslc.exe`) when available.
Host simulations do not open serial ports or operate physical hardware.

Optional cross-project checks require the reviewed sibling public source tree
explicitly. Do not copy private fixtures or tool caches into the repository.

Physical validation remains separate: check firmware/API compatibility, transport
load and interruption behavior, SD errors and power-loss recovery on a supported
device. Successful host tests do not establish RF behavior, lossless capture or
filesystem durability. See the architecture and protocol documentation for limits.
