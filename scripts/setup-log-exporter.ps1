# Build and install the separate Rust exporter locally; no global PATH changes.
[CmdletBinding()]
param(
    [string]$SourcePath,
    [switch]$RunTests
)
. "$PSScriptRoot\common.ps1"
if (-not $SourcePath) { $SourcePath = Join-Path $PSScriptRoot '..\..\putty-log2pcap-public' }
$manifest = Join-Path $SourcePath 'Cargo.toml'
if (-not (Test-Path -LiteralPath $manifest -PathType Leaf)) {
    throw "Rust exporter source not found: $manifest. Supply -SourcePath for the separate putty-log2pcap project."
}
$manifest = (Resolve-Path -LiteralPath $manifest).Path
$cargoCommand = Get-Command cargo -ErrorAction SilentlyContinue
$cargo = if ($cargoCommand) { $cargoCommand.Source } else { Join-Path $env:USERPROFILE '.cargo\bin\cargo.exe' }
if (-not (Test-Path -LiteralPath $cargo -PathType Leaf)) { throw 'Install Rust (rustup) before building the log exporter.' }
$target = Join-Path $ToolsRoot 'putty-log2pcap-build'
if ($RunTests) {
    & $cargo fmt --manifest-path $manifest -- --check
    if ($LASTEXITCODE -ne 0) { throw 'Rust exporter formatting check failed.' }
    & $cargo clippy --manifest-path $manifest --target-dir $target --locked --all-targets -- -D warnings
    if ($LASTEXITCODE -ne 0) { throw 'Rust exporter Clippy check failed.' }
    & $cargo test --manifest-path $manifest --target-dir $target --locked
    if ($LASTEXITCODE -ne 0) { throw 'Rust exporter tests failed.' }
}
& $cargo build --manifest-path $manifest --target-dir $target --release --locked
if ($LASTEXITCODE -ne 0) { throw 'Rust log exporter build failed.' }
$install = Join-Path $ToolsRoot 'putty-log2pcap'
New-Item -ItemType Directory -Force -Path $install | Out-Null
$installed = Join-Path $install 'putty-log2pcap.exe'
Copy-Item -LiteralPath (Join-Path $target 'release\putty-log2pcap.exe') -Destination $installed -Force
& $installed --version
if ($LASTEXITCODE -ne 0) { throw 'Installed log exporter did not start.' }
Write-Host "Installed Rust log exporter: $installed"
