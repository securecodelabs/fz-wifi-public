param(
    [ValidatePattern('^COM[1-9][0-9]*$')]
    [string]$Port,
    [ValidateRange(0, 10000)]
    [int]$StressRounds = 0
)
. "$PSScriptRoot\common.ps1"
$testArguments = @((Join-Path $PSScriptRoot 'verify_usb.py'))
if ($Port) { $testArguments += @('--port', $Port) }
if ($StressRounds) { $testArguments += @('--stress-rounds', "$StressRounds") }
Invoke-ProjectPython -Arguments $testArguments
