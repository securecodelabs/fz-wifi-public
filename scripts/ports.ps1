. "$PSScriptRoot\common.ps1"
if (Test-Path -LiteralPath $PythonExe) {
    Invoke-ProjectPython -Arguments @('-m', 'serial.tools.list_ports', '-v')
} else {
    [System.IO.Ports.SerialPort]::GetPortNames() | Sort-Object
}
