Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'
$ProjectRoot = Split-Path -Parent $PSScriptRoot
$ToolsRoot = Join-Path $ProjectRoot '.tools'
$PythonExe = Join-Path $ToolsRoot 'python\tools\python.exe'
$env:PLATFORMIO_CORE_DIR = Join-Path $ToolsRoot 'platformio'
$env:PLATFORMIO_SETTING_ENABLE_TELEMETRY = 'No'
$env:PIP_CACHE_DIR = Join-Path $ToolsRoot 'pip-cache'
$env:IDF_COMPONENT_CACHE_PATH = Join-Path $ToolsRoot 'idf-component-cache'

function Invoke-ProjectPython {
    param([Parameter(Mandatory = $true)][string[]]$Arguments)
    if (-not (Test-Path -LiteralPath $PythonExe)) {
        throw 'Toolchain missing. Run .\scripts\setup.ps1 first.'
    }
    & $PythonExe @Arguments
    if ($LASTEXITCODE -ne 0) { throw "Python command failed (exit $LASTEXITCODE)." }
}
