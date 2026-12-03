# tools/smoke.ps1 - drives the built app against the stub agents.
#
#   powershell -ExecutionPolicy Bypass -File tools/smoke.ps1
#
# Compiles both stubs (tools/stub/fake_claude.cs as claude.exe,
# tools/stub/fake_acp.cs as opencode.exe) with the .NET Framework's csc, then
# runs one pass per backend: launch the exe with ABL_DATA_DIR on a scratch
# folder and the stubs first on PATH, click Launch, type a prompt, and check
# that the prompt reached the agent's stdin. Screenshots land in tools/out.
#
# No API key, no npm install, and the real settings under %APPDATA% are not
# touched: everything the run writes lives under tools/out.
param(
    [string]$Exe = "",
    [string]$Out = ""
)
$ErrorActionPreference = "Stop"
$here = Split-Path -Parent $MyInvocation.MyCommand.Path
if (-not $Exe) { $Exe = Join-Path $here "..\bin\Release\okjailbreak.exe" }
if (-not $Out) { $Out = Join-Path $here "out" }
$Exe = [System.IO.Path]::GetFullPath($Exe)
$Out = [System.IO.Path]::GetFullPath($Out)

function Fail($msg) { Write-Host "fail  $msg" -ForegroundColor Red; exit 1 }
function Ok($msg) { Write-Host "ok    $msg" -ForegroundColor Green }

if (-not (Test-Path $Exe)) { Fail "no exe at $Exe - build Release x64 first" }


Add-Type -AssemblyName System.Drawing
Add-Type -TypeDefinition @"
using System;
using System.Runtime.InteropServices;
public class W {
  [DllImport("user32.dll")] public static extern bool SetWindowPos(IntPtr h, IntPtr a, int x, int y, int cx, int cy, uint f);
  [DllImport("user32.dll")] public static extern bool SetForegroundWindow(IntPtr h);
  [DllImport("user32.dll")] public static extern bool SetCursorPos(int x, int y);
  [DllImport("user32.dll")] public static extern void mouse_event(uint f, int dx, int dy, int d, UIntPtr extra);
  [DllImport("user32.dll")] public static extern bool GetWindowRect(IntPtr h, out RECT r);
  [DllImport("user32.dll")] public static extern bool PrintWindow(IntPtr h, IntPtr dc, uint flags);
  [DllImport("user32.dll")] public static extern uint SendInput(uint n, INPUT[] i, int cb);
  [StructLayout(LayoutKind.Sequential)] public struct RECT { public int L,T,R,B; }
  [StructLayout(LayoutKind.Explicit, Size = 40)] public struct INPUT {
    [FieldOffset(0)] public uint type;
    [FieldOffset(8)] public ushort wVk;
    [FieldOffset(10)] public ushort wScan;
    [FieldOffset(12)] public uint dwFlags;
    [FieldOffset(16)] public uint time;
    [FieldOffset(24)] public IntPtr extra;
  }
}
"@

function GetRect($h) { $r = New-Object W+RECT; [void][W]::GetWindowRect($h, [ref]$r); return $r }
function Width($h) { $r = GetRect $h; return $r.R - $r.L }
function Shot($h, $path) {
  $r = GetRect $h
  $bmp = New-Object System.Drawing.Bitmap ($r.R-$r.L), ($r.B-$r.T)
  $g = [System.Drawing.Graphics]::FromImage($bmp); $dc = $g.GetHdc()
  [void][W]::PrintWindow($h, $dc, 2); $g.ReleaseHdc($dc)
  $bmp.Save($path, [System.Drawing.Imaging.ImageFormat]::Png)
  $bmp.Dispose(); $g.Dispose()
}
function ClickRel($h, $fx, $fy) {
  [void][W]::SetForegroundWindow($h)
  $r = GetRect $h
  [void][W]::SetCursorPos([int]($r.L + ($r.R-$r.L) * $fx), [int]($r.T + ($r.B-$r.T) * $fy))
  Start-Sleep -Milliseconds 160
  [W]::mouse_event(0x0002, 0, 0, 0, [UIntPtr]::Zero)
  Start-Sleep -Milliseconds 80
  [W]::mouse_event(0x0004, 0, 0, 0, [UIntPtr]::Zero)
  Start-Sleep -Milliseconds 450
}
function TypeText($s) {
  foreach ($ch in $s.ToCharArray()) {
    $in = New-Object W+INPUT
    $in.type = 1; $in.wScan = [uint16][char]$ch; $in.dwFlags = 4
    [void][W]::SendInput(1, @($in), [Runtime.InteropServices.Marshal]::SizeOf([type][W+INPUT]))
    Start-Sleep -Milliseconds 10
  }
}
function Key($vk) {
  $d = New-Object W+INPUT; $d.type = 1; $d.wVk = $vk
  $u = New-Object W+INPUT; $u.type = 1; $u.wVk = $vk; $u.dwFlags = 2
  [void][W]::SendInput(1, @($d), [Runtime.InteropServices.Marshal]::SizeOf([type][W+INPUT]))
  Start-Sleep -Milliseconds 50
  [void][W]::SendInput(1, @($u), [Runtime.InteropServices.Marshal]::SizeOf([type][W+INPUT]))
  Start-Sleep -Milliseconds 80
}

# ---- the stubs, both in one bin so PATH serves claude and opencode
$bin = Join-Path $Out "stub"
New-Item -ItemType Directory -Force -Path $bin | Out-Null
$csc = Join-Path $env:WINDIR "Microsoft.NET\Framework64\v4.0.30319\csc.exe"
if (-not (Test-Path $csc)) { $csc = Join-Path $env:WINDIR "Microsoft.NET\Framework\v4.0.30319\csc.exe" }
if (-not (Test-Path $csc)) { Fail "no csc.exe in the .NET Framework folder" }
$built = 0
foreach ($s in @(
  @{ src = "fake_claude.cs"; exe = "claude.exe" },
  @{ src = "fake_acp.cs";    exe = "opencode.exe" }
)) {
  & $csc /nologo /optimize /target:exe "/out:$(Join-Path $bin $s.exe)" (Join-Path $here ("stub\" + $s.src)) | Out-Null
  if ($LASTEXITCODE -ne 0) { Fail ("the stub " + $s.src + " did not compile") }
  $built++
}
Ok "stubs compiled: $built"

# One backend per pass. tool is the launcher's card index: 0 opencode
# (ACP), 1 claude (stream-json), 2 oh-my-pi (ACP, same driver).
function RunPass($tool, $label, $prompt)
{
  $data = Join-Path $Out ("data-" + $label)
  $work = Join-Path $Out ("work-" + $label)
  foreach ($d in @($data, $work)) { New-Item -ItemType Directory -Force -Path $d | Out-Null }
  $settings = @(
    "tool=$tool", "opencodeModel=", "planMode=0", "skipPrompt=1", "claudeModel=0",
    "claudeModelId=claude-opus-4-7", "claudePerm=0", "chatW=980", "chatH=740",
    "folder=$work"
) -join [char]13 + [char]10
  Set-Content -Path (Join-Path $data "settings.txt") -Value $settings -Encoding ASCII
  $log = Join-Path $bin "prompts.log"
  Remove-Item $log -ErrorAction SilentlyContinue

$env:ABL_DATA_DIR = $data
$env:PATH = $bin + ";" + $env:PATH
  # The previous pass may still be letting go of the single-instance mutex,
  # so an immediate exit is retried instead of failing the run.
  $h = [IntPtr]::Zero
  $p = $null
  for ($try = 1; $try -le 5; $try++) {
    $p = Start-Process -FilePath $Exe -WorkingDirectory $work -PassThru
    for ($i = 0; $i -lt 40 -and $h -eq [IntPtr]::Zero -and -not $p.HasExited; $i++) {
      Start-Sleep -Milliseconds 100; $p.Refresh()
      $h = $p.MainWindowHandle
    }
    if (-not $p.HasExited) { break }
    Write-Host ("      the app exited at once (code " + $p.ExitCode + "), retrying")
    Start-Sleep -Milliseconds 700
  }
  if ($p.HasExited) { Fail "the app kept exiting at once - another copy may be running" }
  if ($h -eq [IntPtr]::Zero) { Fail "no window after 4s" }

  try {
    Start-Sleep -Milliseconds 900
    $w0 = Width $h
    Ok "[$label] launcher, $w0 px wide"
    ClickRel $h 0.5 0.828
    $w1 = $w0
    for ($i = 0; $i -lt 60; $i++) {
      Start-Sleep -Milliseconds 150
      $w1 = Width $h
      if ($w1 -gt $w0 + 100) { break }
    }
    if ($w1 -le $w0 + 100) { Fail "the window did not grow into the chat ($w0 -> $w1)" }
    Ok "[$label] chat opened, $w1 px wide"
    Start-Sleep -Milliseconds 1500

    ClickRel $h 0.5 0.88
    TypeText $prompt
    Key 0x0D
    Start-Sleep -Milliseconds 2500

    $shot = Join-Path $Out ("chat-" + $label + ".png")
    Shot $h $shot
    if (-not (Test-Path $shot)) { Fail "no screenshot for $label" }
    if ((Get-Item $shot).Length -lt 10000) { Fail "the screenshot for $label looks empty" }
    Ok "[$label] screenshot at $shot"

    if (-not (Test-Path $log)) { Fail "the $label agent never got a prompt" }
$said = Get-Content -Raw $log
    if ($said -notmatch [regex]::Escape($prompt)) { Fail "the prompt never reached the $label agent" }
    Ok "[$label] the prompt reached the agent through the app"
  }
  finally {
    if (-not $p.HasExited) { Stop-Process -Id $p.Id -Force -ErrorAction SilentlyContinue }
    Wait-Process -Id $p.Id -Timeout 10 -ErrorAction SilentlyContinue
  }
}

RunPass 1 "claude" "smoke check"
RunPass 0 "acp" "smoke check acp"

Write-Host "smoke passed" -ForegroundColor Green
