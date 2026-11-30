# tools/smoke.ps1 - drives the built app against a stub agent.
#
#   powershell -ExecutionPolicy Bypass -File tools/smoke.ps1
#
# It compiles tools/stub/fake_claude.cs into a throwaway bin with the .NET
# Framework's csc (no Visual Studio needed), launches the Release exe with
# ABL_DATA_DIR pointed at a scratch folder and the stub first on PATH, clicks
# Launch, types a prompt, and checks that the prompt reached the stub's stdin.
# A screenshot of the chat lands in tools/out/chat.png.
#
# No API key, no npm install, and the real settings under %APPDATA% are not
# touched: everything the run writes lives under tools/out.
param(
    [string]$Exe = "",
    [string]$Out = ""
)
$ErrorActionPreference = "Stop"
$here = Split-Path -Parent $MyInvocation.MyCommand.Path
if (-not $Exe) { $Exe = Join-Path $here "..\bin\Release\abliterated.exe" }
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

# ---- scratch folders: the stub, its log, the app's data, a folder to open
$bin = Join-Path $Out "stub"
$data = Join-Path $Out "data"
$work = Join-Path $Out "work"
foreach ($d in @($bin, $data, $work)) { New-Item -ItemType Directory -Force -Path $d | Out-Null }

$csc = Join-Path $env:WINDIR "Microsoft.NET\Framework64\v4.0.30319\csc.exe"
if (-not (Test-Path $csc)) { $csc = Join-Path $env:WINDIR "Microsoft.NET\Framework\v4.0.30319\csc.exe" }
if (-not (Test-Path $csc)) { Fail "no csc.exe in the .NET Framework folder" }
$stub = Join-Path $bin "claude.exe"
$src = Join-Path $here "stub\fake_claude.cs"
& $csc /nologo /optimize /target:exe "/out:$stub" $src | Out-Null
if ($LASTEXITCODE -ne 0 -or -not (Test-Path $stub)) { Fail "the stub did not compile" }
Ok "stub compiled"
$log = Join-Path $bin "prompts.log"
Remove-Item $log -ErrorAction SilentlyContinue

# ---- settings the run starts from: the stub tool, the scratch folder
$settings = @(
  "tool=1", "opencodeModel=", "planMode=0", "skipPrompt=1", "claudeModel=0",
  "claudeModelId=claude-opus-4-7", "claudePerm=0", "chatW=980", "chatH=740",
  "folder=$work"
) -join [char]13 + [char]10
Set-Content -Path (Join-Path $data "settings.txt") -Value $settings -Encoding ASCII

$env:ABL_DATA_DIR = $data
$env:PATH = $bin + ";" + $env:PATH
$p = Start-Process -FilePath $Exe -WorkingDirectory $work -PassThru
$h = [IntPtr]::Zero
for ($i = 0; $i -lt 100 -and $h -eq [IntPtr]::Zero; $i++) {
  Start-Sleep -Milliseconds 100; $p.Refresh()
  if ($p.HasExited) { Fail "the app exited at once (code $($p.ExitCode)) - another copy may be running" }
  $h = $p.MainWindowHandle
}
if ($h -eq [IntPtr]::Zero) { Fail "no window after 10s" }

try {
  Start-Sleep -Milliseconds 900
  $w0 = Width $h
  Ok "launcher window $w0 px wide"
  ClickRel $h 0.5 0.828
  $w1 = $w0
  for ($i = 0; $i -lt 60; $i++) {
    Start-Sleep -Milliseconds 150
    $w1 = Width $h
    if ($w1 -gt $w0 + 100) { break }
  }
  if ($w1 -le $w0 + 100) { Fail "the window did not grow into the chat ($w0 -> $w1)" }
  Ok "chat opened, $w1 px wide"
  Start-Sleep -Milliseconds 1500

  ClickRel $h 0.5 0.88
  TypeText "smoke check"
  Key 0x0D
  Start-Sleep -Milliseconds 2500

  $shot = Join-Path $Out "chat.png"
  Shot $h $shot
  if (-not (Test-Path $shot)) { Fail "no screenshot" }
  if ((Get-Item $shot).Length -lt 10000) { Fail "screenshot looks empty" }
  Ok "screenshot at $shot"

  if (-not (Test-Path $log)) { Fail "the stub never got a prompt (no prompts.log)" }
$said = Get-Content -Raw $log
  if ($said -notmatch "smoke check") { Fail "the prompt never reached the stub stdin" }
  Ok "the prompt reached the stub through the app"

  Write-Host "smoke passed" -ForegroundColor Green
}
finally {
  if (-not $p.HasExited) { Stop-Process -Id $p.Id -Force -ErrorAction SilentlyContinue }
}
