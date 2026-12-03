# Installs the packaged build for the current user: copies the newest
# dist/abliterated-* folder into %LOCALAPPDATA%\Programs\abliterated.cli and
# writes a Desktop and a Start Menu shortcut called OKJailbreak. Nothing
# outside the user's own profile is touched, and no admin rights are needed.
#
#   pwsh -File tools\install.ps1            # install or update, then shortcuts
#   pwsh -File tools\install.ps1 -NoStop    # refuse if the app is open
#   pwsh -File tools\install.ps1 -SkipShortcuts
param(
  [string]$Source = '',
  [string]$InstallDir = '',
  [switch]$SkipShortcuts,
  [switch]$NoStop
)
$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot -Parent

if (-not $Source) {
  $dirs = Get-ChildItem (Join-Path $root 'dist') -Directory -Filter 'abliterated-*' -ErrorAction SilentlyContinue |
          Sort-Object Name -Descending
  if (-not $dirs) { throw 'nothing packaged in dist; run tools\package.ps1 first' }
  $Source = $dirs[0].FullName
}
if (-not $InstallDir) { $InstallDir = Join-Path $env:LOCALAPPDATA 'Programs\abliterated.cli' }
if (-not (Test-Path (Join-Path $Source 'abliterated.exe'))) { throw "no abliterated.exe in $Source" }

$running = Get-Process abliterated -ErrorAction SilentlyContinue
if ($running) {
  if ($NoStop) { throw 'abliterated is running; close it or drop -NoStop' }
  $running | Stop-Process -Force
  Start-Sleep -Milliseconds 400
}

New-Item -ItemType Directory -Force $InstallDir | Out-Null
Copy-Item -Path (Join-Path $Source '*') -Destination $InstallDir -Recurse -Force
$exe = Join-Path $InstallDir 'abliterated.exe'
Write-Host ("ok " + $exe)

if (-not $SkipShortcuts) {
  $ws = New-Object -ComObject WScript.Shell
  foreach ($dir in @([Environment]::GetFolderPath('Desktop'), [Environment]::GetFolderPath('StartMenu'))) {
    $lnk = Join-Path $dir 'OKJailbreak.lnk'
    $s = $ws.CreateShortcut($lnk)
    $s.TargetPath = $exe
    $s.WorkingDirectory = $InstallDir
    $s.IconLocation = $exe + ',0'
    $s.Description = 'OKJailbreak - a clean launcher for claude / opencode / oh-my-pi'
    $s.Save()
    Write-Host ("ok " + $lnk)
  }
}
