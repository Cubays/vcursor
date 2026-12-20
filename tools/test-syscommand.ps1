# SPDX-License-Identifier: GPL-3.0-only
# see LICENSE (additional term on the name)
# Keyboard-initiated window move/size (Alt+Space, M / S) puts the REAL cursor on the title bar and clips it inside the kernel.
# With vcursor attached DefWindowProc swallows those two SC_ commands. This drives Alt+Space, M (and S) on the test target through
# vcursor.exe and logs the REAL cursor position, the real clip rectangle and the real foreground, before and after.
#   powershell -NoProfile -ExecutionPolicy Bypass -File test-syscommand.ps1 -Out <file.log>
param([string]$Out = (Join-Path $PSScriptRoot "..\build\evidence\syscommand.log"), [switch]$NoVcursor)
$ErrorActionPreference = "Stop"
$root = Split-Path $PSScriptRoot -Parent
$v = Join-Path $root "build\vcursor.exe"
$tt = Join-Path $root "build\vcursor-testtarget.exe"
Add-Type -TypeDefinition @"
using System; using System.Runtime.InteropServices;
public static class SC {
    [StructLayout(LayoutKind.Sequential)] public struct POINT { public int X, Y; }
    [StructLayout(LayoutKind.Sequential)] public struct RECT { public int L, T, R, B; }
    [DllImport("user32.dll")] public static extern bool GetCursorPos(out POINT p);
    [DllImport("user32.dll")] public static extern bool GetClipCursor(out RECT r);
    [DllImport("user32.dll")] public static extern IntPtr GetForegroundWindow();
    [DllImport("user32.dll")] public static extern bool GetWindowRect(IntPtr h, out RECT r);
    public static string State() { POINT p; GetCursorPos(out p); RECT c; GetClipCursor(out c); return "cursor=" + p.X + "," + p.Y + " clip=" + c.L + "," + c.T + "," + c.R + "," + c.B + " fg=0x" + GetForegroundWindow().ToInt64().ToString("X"); }
}
"@
. (Join-Path $PSScriptRoot "monitor-guard.ps1")   # Get-Monitors, Assert-*OffAvoided: no test window on a monitor the policy keeps them off (monitors.keep_off)
$tp = Get-TestPos   # the leftmost monitor test windows may use
New-Item -ItemType Directory -Force (Split-Path $Out) | Out-Null
if (Test-Path $Out) { Remove-Item $Out }
function L([string]$s) { Add-Content $Out ((Get-Date).ToString("HH:mm:ss.fff") + " " + $s) }
$log = Join-Path (Split-Path $Out) "syscommand-target.log"
if (Test-Path $log) { Remove-Item $log }
Assert-NewWindowOffAvoided $tp[0] $tp[1] 700 420 "target main window"   # the target's main window is 700 x 420; checked before it exists
$p = Start-Process $tt -ArgumentList "--log", $log, "--pos", $tp[0], $tp[1] -PassThru
Start-Sleep -Milliseconds 900
if (-not $NoVcursor) { & $v attach --pid $p.Id --name sc | Out-Null }
$hw = (Get-Process -Id $p.Id).MainWindowHandle
$r = New-Object SC+RECT; [void][SC]::GetWindowRect($hw, [ref]$r)
L "target pid=$($p.Id) attached=$(-not $NoVcursor) rect=$($r.L),$($r.T),$($r.R),$($r.B)"
foreach ($k in @("m", "s")) {
    L "BEFORE alt+space, $k : $([SC]::State())"
    & $v key --pid $p.Id alt+space | Out-Null
    Start-Sleep -Milliseconds 400
    L "system menu open : $([SC]::State())"
    & $v key --pid $p.Id $k | Out-Null
    Start-Sleep -Milliseconds 500
    L "after $k (kernel move/size loop would have moved the real cursor and clipped it): $([SC]::State())"
    & $v key --pid $p.Id esc | Out-Null
    Start-Sleep -Milliseconds 300
    L "after esc : $([SC]::State())"
}
$r2 = New-Object SC+RECT; [void][SC]::GetWindowRect($hw, [ref]$r2)
L "window rect after: $($r2.L),$($r2.T),$($r2.R),$($r2.B) (unchanged = nothing moved the window)"
if (-not $NoVcursor) { & $v detach --pid $p.Id | Out-Null }
Stop-Process -Id $p.Id -Force
