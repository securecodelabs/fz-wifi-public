param([ValidateSet('wifi_legacy', 'wifi')][string]$Environment = 'wifi')
. "$PSScriptRoot\common.ps1"
Invoke-ProjectPython -Arguments @('-m', 'platformio', 'run', '--project-dir', $ProjectRoot, '-e', $Environment)
