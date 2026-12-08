# Install a pinned, project-local Windows x64 C compiler without changing PATH.
. "$PSScriptRoot\common.ps1"
[Net.ServicePointManager]::SecurityProtocol = [Net.SecurityProtocolType]::Tls12
$version = '0.14.1'
$directory = Join-Path $ToolsRoot "zig-x86_64-windows-$version"
if (Test-Path -LiteralPath (Join-Path $directory 'zig.exe')) {
    Write-Host 'Test compiler is already installed.'
    return
}
New-Item -ItemType Directory -Force -Path $ToolsRoot | Out-Null
$archive = Join-Path $ToolsRoot "zig-$version.zip"
Invoke-WebRequest -UseBasicParsing -Uri "https://ziglang.org/download/$version/zig-x86_64-windows-$version.zip" -OutFile $archive
$expectedHash = '554f5378228923ffd558eac35e21af020c73789d87afeabf4bfd16f2e6feed2c'
if ((Get-FileHash -LiteralPath $archive -Algorithm SHA256).Hash -ine $expectedHash) {
    throw 'Test compiler download failed SHA-256 verification.'
}
Expand-Archive -LiteralPath $archive -DestinationPath $ToolsRoot -Force
Write-Host 'Test compiler installed. Run .\scripts\test.ps1.'
