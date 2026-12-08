# Downloads only into this project. No administrator or global PATH changes.
. "$PSScriptRoot\common.ps1"
[Net.ServicePointManager]::SecurityProtocol = [Net.SecurityProtocolType]::Tls12
New-Item -ItemType Directory -Force -Path $ToolsRoot | Out-Null
if (-not (Test-Path -LiteralPath $PythonExe)) {
    $archive = Join-Path $ToolsRoot 'python.zip'
    Invoke-WebRequest -UseBasicParsing -Uri 'https://www.nuget.org/api/v2/package/python/3.11.9' -OutFile $archive
    Expand-Archive -LiteralPath $archive -DestinationPath (Join-Path $ToolsRoot 'python') -Force
}
Invoke-ProjectPython -Arguments @('-m', 'pip', 'install', '--disable-pip-version-check', '--no-warn-script-location', '-r', (Join-Path $ProjectRoot 'requirements-build.txt'))
Write-Host 'Setup complete. Run .\scripts\build.ps1 (first build downloads ESP-IDF and the compiler).'
