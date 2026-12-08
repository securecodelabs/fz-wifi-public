# Forward arguments unchanged, e.g. .\scripts\wifi.ps1 --port COM6 scan
. "$PSScriptRoot\common.ps1"
Invoke-ProjectPython -Arguments (@((Join-Path $PSScriptRoot 'wifi_console.py')) + $args)
