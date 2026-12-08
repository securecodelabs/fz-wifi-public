param(
    [Parameter(Mandatory = $true)]
    [ValidatePattern('^COM[1-9][0-9]*$')]
    [string]$Port
)
Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'
$serial = New-Object System.IO.Ports.SerialPort $Port, 115200, None, 8, One
$serial.Handshake = [System.IO.Ports.Handshake]::None
$serial.DtrEnable = $false
$serial.RtsEnable = $false
$serial.ReadTimeout = 5000
$serial.WriteTimeout = 5000
$serial.NewLine = "`n"

function Expect-Line([string]$Expected) {
    $actual = $serial.ReadLine().TrimEnd([char]13)
    while ($actual -ceq '> ' -or $actual -ceq '' -or $actual.StartsWith('Next: ')) {
        $actual = $serial.ReadLine().TrimEnd([char]13)
    }
    if ($actual -cne $Expected) { throw "Expected '$Expected'; received '$actual'." }
    Write-Host "OK: $actual"
}

function Expect-Quiet {
    $serial.ReadTimeout = 1200
    $pendingPrompt = ''
    try {
        while ($true) {
            $pendingPrompt += [char]$serial.ReadByte()
            if ($pendingPrompt.EndsWith("`n") -and $pendingPrompt.StartsWith('Next: ')) {
                $pendingPrompt = ''
                continue
            }
            if ($pendingPrompt.Length -ge 1024 -or
                ($pendingPrompt -cne '>' -and $pendingPrompt -cne '> ' -and
                 -not 'Next: '.StartsWith($pendingPrompt) -and -not $pendingPrompt.StartsWith('Next: '))) {
                throw "Unexpected output while idle: '$pendingPrompt'"
            }
        }
    } catch [System.TimeoutException] {
        if ($pendingPrompt -cne '' -and $pendingPrompt -cne '> ') { throw 'Incomplete guidance or input prompt.' }
        # Guidance and one trailing prompt are allowed; no other idle output.
    } finally {
        $serial.ReadTimeout = 5000
    }
}

try {
    $serial.Open()
    $serial.DiscardInBuffer()
    # Synchronize with a complete command, ignoring a possible startup banner.
    $serial.Write("`rshow`r")
    $deadline = [System.Diagnostics.Stopwatch]::StartNew()
    $synchronized = $false
    while ($deadline.Elapsed.TotalSeconds -lt 5) {
        if ($serial.ReadLine().TrimEnd([char]13) -ceq 'hi, world') {
            $synchronized = $true
            break
        }
    }
    if (-not $synchronized) { throw 'No show response. Check firmware, bridge, and COM port.' }
    Expect-Quiet
    foreach ($ending in @("`r", "`n", "`r`n")) {
        $serial.Write('show' + $ending)
        Expect-Line 'hi, world'
    }
    $serial.Write('sh')
    Expect-Quiet
    $serial.Write("ow`r")
    Expect-Line 'hi, world'
    $serial.Write("`r`nshox`bw`rshow`r")
    Expect-Line 'hi, world'
    Expect-Line 'hi, world'
    $serial.Write("unknown`r")
    Expect-Line 'error: unknown command; use show or reset or help or status or wifi or scan or target or clients or capture or stop or audit or deauth'
    $serial.Write(('x' * 80) + "reset`rshow`r")
    Expect-Line 'error: invalid or too long command'
    Expect-Line 'hi, world'
    $serial.Write("reset`0`rshow`r")
    Expect-Line 'error: invalid or too long command'
    Expect-Line 'hi, world'
    Write-Host 'Testing reset: the Wi-Fi board will reboot.'
    $serial.Write("reset`r")
    Expect-Line 'restarting'
    # ROM boot text may precede the application's startup banner.
    $deadline.Restart()
    $rebooted = $false
    while ($deadline.Elapsed.TotalSeconds -lt 10) {
        if ($serial.ReadLine().TrimEnd([char]13) -ceq 'ready: show, reset, help, status, wifi, scan, target, clients, capture, stop, audit, deauth') {
            $rebooted = $true
            break
        }
    }
    if (-not $rebooted) { throw 'The board did not announce startup after reset.' }
    $serial.Write("show`r")
    Expect-Line 'hi, world'
    Expect-Quiet
    Write-Host 'PASS: commands, line endings, editing, invalid input recovery, idle silence, and reboot.'
} finally {
    if ($serial.IsOpen) { $serial.Close() }
    $serial.Dispose()
}
