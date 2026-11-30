<#
  Builds the portable folder and the zip that goes with it: the exe, the assets
  it reads at startup and the readme. Nothing is installed and nothing is
  written outside the folder except the usual %APPDATA%\abliterated.cli, so the
  zip can be unpacked anywhere and run from there.

    pwsh -File tools/package.ps1

  The version comes from kVersion in ui/ui.cpp unless -Version is given.
#>
param(
    [string]$Exe = (Join-Path $PSScriptRoot '..\bin\Release\abliterated.exe'),
    [string]$Out = (Join-Path $PSScriptRoot '..\dist'),
    [string]$Version
)

$ErrorActionPreference = "Stop"
$root = Resolve-Path (Join-Path $PSScriptRoot "..")
$exe = Resolve-Path -ErrorAction SilentlyContinue $Exe
if (-not $exe) {
    Write-Host "no build at $Exe - run msbuild on abliterated.sln first" -ForegroundColor Red
    exit 1
}

if (-not $Version) {
    $src = Get-Content -Raw (Join-Path $root "ui\ui.cpp")
    if ($src -match 'kVersion\s*=\s*"v?([0-9.]+)"') { $Version = $Matches[1] }
    else { $Version = "0.0" }
}

$name = "abliterated-$Version"
$stage = Join-Path $Out $name
$zip = Join-Path $Out "$name.zip"

if (Test-Path $stage) { Remove-Item -Recurse -Force $stage }
New-Item -ItemType Directory -Force -Path $stage | Out-Null
Copy-Item $exe $stage
Copy-Item -Recurse (Join-Path $root "assets") $stage
Copy-Item (Join-Path $root "README.md") $stage
  # The readme's screenshots live in docs/; without them the zip shows two broken images.
if (Test-Path (Join-Path $root "docs")) { Copy-Item -Recurse (Join-Path $root "docs") $stage }

if (Test-Path $zip) { Remove-Item -Force $zip }
Compress-Archive -Path (Join-Path $stage "*") -DestinationPath $zip -CompressionLevel Optimal

$files = Get-ChildItem -Recurse -File $stage
$mb = [math]::Round((($files | Measure-Object -Property Length -Sum).Sum) / 1MB, 2)
$zb = [math]::Round((Get-Item $zip).Length / 1MB, 2)
$sha = (Get-FileHash -Algorithm SHA256 $zip).Hash.ToLower()
Write-Host ("ok    {0} files, {1} MB folded into {2} MB" -f $files.Count, $mb, $zb)
Write-Host ("ok    {0}" -f $zip)
Write-Host ("ok    sha256 {0}" -f $sha)
