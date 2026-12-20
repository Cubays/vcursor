# SPDX-License-Identifier: GPL-3.0-only
# see LICENSE (additional term on the name)
# Maximise / restore of an attached target must not touch the real foreground: posts WM_SYSCOMMAND SC_MAXIMIZE /
# SC_RESTORE and a caption double click (WM_NCLBUTTONDBLCLK HTCAPTION) to the target's main window (messages to our own test
# window, not input to the desktop) while vcursor is attached, with the event-driven foreground watcher running, and records
# the window rectangle and a `shot` before and after each step.
#   powershell -NoProfile -ExecutionPolicy Bypass -File tools\test-maximize.ps1 -TargetPid <pid> -Out <dir>
param([Parameter(Mandatory)][int]$TargetPid, [Parameter(Mandatory)][string]$Out)
$ErrorActionPreference = "Stop"
$root = Split-Path $PSScriptRoot -Parent
$v = Join-Path $root "build\vcursor.exe"
New-Item -ItemType Directory -Force $Out | Out-Null
$Out = (Resolve-Path $Out).Path
$log = Join-Path $Out "maximize.log"; $fglog = Join-Path $Out "fgwatch.log"; $fgstop = Join-Path $Out "fgwatch.stop"
foreach ($f in $log, $fglog, $fgstop) { if (Test-Path $f) { Remove-Item $f } }
Add-Type -TypeDefinition @"
using System; using System.Runtime.InteropServices;
public static class MX {
    [DllImport("user32.dll")] public static extern bool PostMessageW(IntPtr h, uint m, IntPtr w, IntPtr l);
    [DllImport("user32.dll")] public static extern bool GetWindowRect(IntPtr h, out RECT r);
    [DllImport("user32.dll")] public static extern bool IsZoomed(IntPtr h);
    [DllImport("user32.dll")] public static extern bool SetProcessDpiAwarenessContext(IntPtr c);
    [StructLayout(LayoutKind.Sequential)] public struct RECT { public int L, T, R, B; }
}
"@
[void][MX]::SetProcessDpiAwarenessContext([IntPtr](-4))
function L([string]$s) { Add-Content $log ((Get-Date).ToString("HH:mm:ss.fff") + " " + $s) }
function VC([string[]]$a) { $ErrorActionPreference = "Continue"; $o = & $v @a 2>&1 | % { "$_" }; $ErrorActionPreference = "Stop"; return ($o | Out-String).Trim() }
$fgw = Start-Process powershell -ArgumentList "-NoProfile", "-File", (Join-Path $PSScriptRoot "fgwatch.ps1"), "-Out", $fglog, "-StopFile", $fgstop, "-Seconds", 300 -PassThru -WindowStyle Hidden
for ($i = 0; $i -lt 100 -and -not ((Test-Path $fglog) -and ((Get-Content $fglog -Raw) -match "READY")); $i++) { Start-Sleep -Milliseconds 100 }
$st = VC @("status", "--pid", $TargetPid)
$main = [regex]::Match($st, "main=(0x[0-9A-Fa-f]+)").Groups[1].Value
if (-not $main) { throw "not attached: $st" }
$h = [IntPtr][int64]$main
# what the app itself is told: `windows` asks the DLL, which calls IsZoomed / GetWindowPlacement inside the target through the hooks
function Inproc { $w = VC @("windows", "--pid", $TargetPid); $m = [regex]::Match($w, "$main [^\r\n]*zoomed=(\d) show=(\d)"); if ($m.Success) { return "$($m.Groups[1].Value) (showCmd $($m.Groups[2].Value))" } else { return "?" } }
function Rect { $r = New-Object MX+RECT; [void][MX]::GetWindowRect($h, [ref]$r); return "$($r.L),$($r.T),$($r.R),$($r.B) IsZoomed(this process, real style: never virtual)=$([MX]::IsZoomed($h)) IsZoomed(inside the target, through the hooks)=$(Inproc)" }
function Step([string]$name, [uint32]$msg, [int]$wp) {
    $before = @(Get-Content $fglog | ? { $_ -match "pid=$TargetPid " }).Count
    $tag = $name -replace '[^A-Za-z0-9]', ''
    L "[$name] before: rect=$(Rect)"
    VC @("shot", "--pid", $TargetPid, "--out", (Join-Path $Out "$tag-before.png"), "--scale", "0.4") | Out-Null
    [void][MX]::PostMessageW($h, $msg, [IntPtr]$wp, [IntPtr]::Zero)
    Start-Sleep -Milliseconds 1500
    L "[$name] after:  rect=$(Rect)"
    VC @("shot", "--pid", $TargetPid, "--out", (Join-Path $Out "$tag-after.png"), "--scale", "0.4") | Out-Null
    $after = @(Get-Content $fglog | ? { $_ -match "pid=$TargetPid " }).Count
    L "[$name] foreground events for the target: $($after - $before)"
}
Step "SC_MAXIMIZE" 0x112 0xF030
Step "SC_RESTORE" 0x112 0xF120
Step "caption double click (maximise)" 0xA3 2
Step "caption double click (restore)" 0xA3 2
L "status: $(VC @('status', '--pid', $TargetPid))"
New-Item -ItemType File $fgstop -Force | Out-Null
[void]$fgw.WaitForExit(5000)
L "foreground events for pid $TargetPid in total: $(@(Get-Content $fglog | ? { $_ -match "pid=$TargetPid " }).Count)"
"done: $log"
