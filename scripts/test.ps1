# Compile the actual firmware sources against host-only ESP-IDF fakes, then run.
. "$PSScriptRoot\common.ps1"
& "$PSScriptRoot\setup-log-exporter.ps1" -RunTests
$compiler = Join-Path $ToolsRoot 'zig-x86_64-windows-0.14.1\zig.exe'
if (-not (Test-Path -LiteralPath $compiler)) {
    throw 'Run .\scripts\setup-tests.ps1 to install the test compiler first.'
}
$cmake = Join-Path $ToolsRoot 'platformio\packages\tool-cmake\bin\cmake.exe'
if (-not (Test-Path -LiteralPath $cmake)) {
    throw 'Run .\scripts\build.ps1 once to install the project-local CMake used by USB configuration checks.'
}
$buildDirectory = Join-Path $ToolsRoot 'test-build'
$env:ZIG_GLOBAL_CACHE_DIR = Join-Path $ToolsRoot 'zig-global-cache'
$env:ZIG_LOCAL_CACHE_DIR = Join-Path $ToolsRoot 'zig-local-cache'
New-Item -ItemType Directory -Force -Path $buildDirectory | Out-Null
$testExecutable = Join-Path $buildDirectory 'firmware-tests.exe'
Push-Location -LiteralPath $ProjectRoot
try {
    Invoke-ProjectPython -Arguments @('tests/host/test_build_info.py')
    $radioScanExecutable = Join-Path $buildDirectory 'scan-tests.exe'
    & $compiler cc -std=c17 -Wall -Wextra -Werror -pedantic -g -O0 `
        -Itests/host/scan_include -Itests/host/include -Imain main/wifi_radio.c main/wifi_scan.c `
        tests/host/test_scan.c -o $radioScanExecutable
    if ($LASTEXITCODE -ne 0) { throw 'Radio scan test compilation failed.' }
    & $radioScanExecutable
    if ($LASTEXITCODE -ne 0) { throw 'Radio scan tests failed.' }
    & $compiler cc -std=c17 -Wall -Wextra -Werror -pedantic -g -O0 `
        -Itests/host/include -Imain main/main.c main/commands.c main/console.c main/uart_console.c main/usb_console.c `
        main/wifi_service.c main/wifi_frames.c main/wifi_clients.c main/capture.c main/deauth.c tests/host/fake_radio.c `
        tests/host/test_firmware.c -o $testExecutable
    if ($LASTEXITCODE -ne 0) { throw "Test compilation failed (exit $LASTEXITCODE)." }
    & $testExecutable
    if ($LASTEXITCODE -ne 0) { throw "Tests failed (exit $LASTEXITCODE)." }
    $captureExecutable = Join-Path $buildDirectory 'capture-tests.exe'
    $fixture = Join-Path $buildDirectory 'capture-fixture.pcap'
    $scanFixture = Join-Path $buildDirectory 'scan-fixture.txt'
    & $compiler cc -std=c17 -Wall -Wextra -Werror -pedantic -g -O0 `
        -Itests/host/include -Imain main/commands.c main/wifi_service.c main/wifi_frames.c main/wifi_clients.c main/capture.c main/deauth.c `
        tests/host/fake_radio.c tests/host/test_capture.c -o $captureExecutable
    if ($LASTEXITCODE -ne 0) { throw "Capture test compilation failed (exit $LASTEXITCODE)." }
    & $captureExecutable $fixture $scanFixture
    if ($LASTEXITCODE -ne 0) { throw "Capture tests failed (exit $LASTEXITCODE)." }
    $deauthExecutable = Join-Path $buildDirectory 'deauth-tests.exe'
    & $compiler cc -std=c17 -Wall -Wextra -Werror -pedantic -g -O0 -DFZWIFI_DEAUTH_TX=1 `
        -Itests/host/radio_include -Itests/host/include -Imain main/commands.c main/wifi_service.c `
        main/wifi_frames.c main/wifi_clients.c main/capture.c main/deauth.c main/radio_tx_gate.c `
        tests/host/fake_radio.c tests/host/test_deauth.c -o $deauthExecutable
    if ($LASTEXITCODE -ne 0) { throw "Deauth test compilation failed (exit $LASTEXITCODE)." }
    & $deauthExecutable
    if ($LASTEXITCODE -ne 0) { throw "Deauth tests failed (exit $LASTEXITCODE)." }
    $clientsExecutable = Join-Path $buildDirectory 'clients-tests.exe'
    $clientsFixture = Join-Path $buildDirectory 'clients-fixture.txt'
    & $compiler cc -std=c17 -Wall -Wextra -Werror -pedantic -g -O0 `
        -Itests/host/include -Imain main/commands.c main/wifi_service.c main/wifi_frames.c main/wifi_clients.c `
        main/capture.c main/deauth.c tests/host/fake_radio.c tests/host/test_clients.c -o $clientsExecutable
    if ($LASTEXITCODE -ne 0) { throw "Client discovery test compilation failed (exit $LASTEXITCODE)." }
    & $clientsExecutable $clientsFixture
    if ($LASTEXITCODE -ne 0) { throw "Client discovery tests failed (exit $LASTEXITCODE)." }
    $terminalExecutable = Join-Path $buildDirectory 'terminal-tests.exe'
    $terminalFixture = Join-Path $buildDirectory 'terminal-fixture.log'
    & $compiler cc -std=c17 -Wall -Wextra -Werror -pedantic -g -O0 `
        -Itests/host/include -Imain main/commands.c main/wifi_service.c main/wifi_frames.c main/wifi_clients.c `
        main/capture.c main/deauth.c tests/host/fake_radio.c tests/host/test_terminal.c -o $terminalExecutable
    if ($LASTEXITCODE -ne 0) { throw "Terminal test compilation failed (exit $LASTEXITCODE)." }
    & $terminalExecutable $terminalFixture
    if ($LASTEXITCODE -ne 0) { throw "Terminal tests failed (exit $LASTEXITCODE)." }
    Invoke-ProjectPython -Arguments @('tests/host/test_wifi_client.py')
    Invoke-ProjectPython -Arguments @('tests/host/test_usb_integrity.py')
    $guidanceExecutable = Join-Path $buildDirectory 'guidance-tests.exe'
    & $compiler cc -std=c17 -Wall -Wextra -Werror -pedantic -g -O0 `
        -Itests/host/include -Imain main/commands.c main/wifi_service.c main/wifi_frames.c main/wifi_clients.c `
        main/capture.c main/deauth.c tests/host/fake_radio.c tests/host/test_guidance.c -o $guidanceExecutable
    if ($LASTEXITCODE -ne 0) { throw "Guidance test compilation failed (exit $LASTEXITCODE)." }
    & $guidanceExecutable
    if ($LASTEXITCODE -ne 0) { throw "Guidance tests failed (exit $LASTEXITCODE)." }
    Invoke-ProjectPython -Arguments @('tests/host/test_client_discovery.py')
    Invoke-ProjectPython -Arguments @('tests/host/test_terminal_capture.py')
    Invoke-ProjectPython -Arguments @('tests/host/test_radio_backend.py')
} finally {
    Pop-Location
}
