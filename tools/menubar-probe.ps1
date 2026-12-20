# SPDX-License-Identifier: GPL-3.0-only
# see LICENSE (additional term on the name)
# Why does the keyboard route into a native menu bar (Alt+F, SC_KEYMENU) end at once while vcursor is attached? Reads the target
# thread's own queue state (GetGUIThreadInfo: active window, focus, capture, GUI_INMENUMODE) around `menubar f` and `key alt+f`.
# Read-only on the system; the only "input" is vcursor's own posted messages.
#   powershell -NoProfile -ExecutionPolicy Bypass -File menubar-probe.ps1 -Out <file.log>
param([string]$Out = (Join-Path $PSScriptRoot "..\build\evidence\menubar-probe.log"))
$ErrorActionPreference = "Stop"
$root = Split-Path $PSScriptRoot -Parent
$v = Join-Path $root "build\vcursor.exe"
$tt = Join-Path $root "build\vcursor-testtarget.exe"
Add-Type -TypeDefinition @"
using System; using System.Runtime.InteropServices;
public static class MB {
    [StructLayout(LayoutKind.Sequential)] public struct RECT { public int L, T, R, B; }
    [StructLayout(LayoutKind.Sequential)] public struct GTI { public int cb, flags; public IntPtr active, focus, capture, menuOwner, moveSize, caret; public RECT rc; }
    [DllImport("user32.dll")] static extern bool GetGUIThreadInfo(uint tid, ref GTI g);
    [DllImport("user32.dll")] static extern uint GetWindowThreadProcessId(IntPtr h, out int pid);
    [DllImport("user32.dll")] static extern IntPtr GetForegroundWindow();
    public static string Info(IntPtr main) {
        int pid; uint tid = GetWindowThreadProcessId(main, out pid);
        GTI g = new GTI(); g.cb = System.Runtime.InteropServices.Marshal.SizeOf(typeof(GTI));
        GetGUIThreadInfo(tid, ref g);
        return string.Format("active=0x{0:X} focus=0x{1:X} capture=0x{2:X} menuOwner=0x{3:X} inMenuMode={4} thisThreadIsForeground={5}", g.active.ToInt64(), g.focus.ToInt64(), g.capture.ToInt64(), g.menuOwner.ToInt64(), (g.flags & 4) != 0, GetForegroundWindow() == main);
    }
}
"@
. (Join-Path $PSScriptRoot "monitor-guard.ps1")   # Get-Monitors, Assert-*OffAvoided: no test window on a monitor the policy keeps them off (monitors.keep_off)
$tp = Get-TestPos   # the leftmost monitor test windows may use
New-Item -ItemType Directory -Force (Split-Path $Out) | Out-Null
if (Test-Path $Out) { Remove-Item $Out }
function L([string]$s) { Add-Content $Out ((Get-Date).ToString("HH:mm:ss.fff") + " " + $s) }
$log = Join-Path (Split-Path $Out) "menubar-probe-target.log"
if (Test-Path $log) { Remove-Item $log }
Assert-NewWindowOffAvoided $tp[0] $tp[1] 700 420 "target main window"   # the target's main window is 700 x 420; checked before it exists
$p = Start-Process $tt -ArgumentList "--log", $log, "--pos", $tp[0], $tp[1] -PassThru
Start-Sleep -Milliseconds 900
$hw = (Get-Process -Id $p.Id).MainWindowHandle
L "fresh target, not attached : $([MB]::Info($hw))"
& $v attach --pid $p.Id --name probe | Out-Null
L "attached                   : $([MB]::Info($hw))"
foreach ($cmd in @(@("menubar", "f"), @("key", "alt+f"), @("key", "f10"))) {
    & $v @cmd --pid $p.Id | Out-Null
    $t = Get-Content $log -Tail 1
    for ($i = 0; $i -lt 6; $i++) { Start-Sleep -Milliseconds 40; L "after $($cmd -join ' ') +$(($i+1)*40) ms : $([MB]::Info($hw))" }
    $h = (& $v hit --pid $p.Id 20 3 --screen 2>&1) -join " "
    L "hit probe (captured=1 would mean a window holds capture) : $h"
    & $v key --pid $p.Id esc | Out-Null
    Start-Sleep -Milliseconds 300
}
Get-Content $log | Select-String "MENULOOP|SYSCOMMAND|ACTIVATE|SETFOCUS" | ForEach-Object { L "target log: $_" }
& $v detach --pid $p.Id | Out-Null
Stop-Process -Id $p.Id -Force
