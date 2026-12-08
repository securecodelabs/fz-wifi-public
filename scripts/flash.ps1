param(
    [Parameter(Mandatory = $true)]
    [ValidatePattern('^COM[1-9][0-9]*$')]
    [string]$Port,
    [ValidateSet('wifi_legacy', 'wifi')]
    [string]$Environment = 'wifi'
)
. "$PSScriptRoot\common.ps1"
Write-Host "Flashing $Environment on the Wi-Fi board on $Port. Its existing firmware will be replaced."
Invoke-ProjectPython -Arguments @('-m', 'platformio', 'run', '--project-dir', $ProjectRoot,
    '-e', $Environment, '--target', 'upload', '--upload-port', $Port)
Write-Host 'Flash verified. Press RESET on the Wi-Fi board (without holding BOOT) to start the app.'
