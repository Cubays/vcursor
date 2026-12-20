# SPDX-License-Identifier: GPL-3.0-only
# see LICENSE (additional term on the name)
# End-to-end check of vcursor on the generic Win32 test target (vcursor-testtarget.exe). Drives it only through vcursor.exe,
# logs the REAL cursor position and real foreground window (tools\realstate.ps1, a separate process) before and after every
# phase, and writes screenshots + the target's own input log into -Out.
#   powershell -NoProfile -ExecutionPolicy Bypass -File tools\test-generic.ps1 -Out <dir> [-PosX x -PosY y]   (default: the leftmost monitor test windows may use)
# Nothing here generates real input: no SendInput, no SetCursorPos, no SendKeys. Moving the test window uses SetWindowPos on
# our own test target.
param(
    [string]$Out = (Join-Path $PSScriptRoot "..\build\evidence"),
    [int]$PosX = [int]::MinValue, [int]$PosY = [int]::MinValue
)
$ErrorActionPreference = "Stop"
$env:VCURSOR_COORDS = "client"   # this script gives client-area coordinates; the default is the picture of `shot` (tools\test-batch2.ps1)
$root = Split-Path $PSScriptRoot -Parent
$v = Join-Path $root "build\vcursor.exe"
$tt = Join-Path $root "build\vcursor-testtarget.exe"
$rs = Join-Path $PSScriptRoot "realstate.ps1"
New-Item -ItemType Directory -Force $Out | Out-Null
$Out = (Resolve-Path $Out).Path
$real = Join-Path $Out "realstate.log"
$tlog = Join-Path $Out "target.log"
$cmdlog = Join-Path $Out "commands.log"
$fglog = Join-Path $Out "fgwatch.log"
$fgstop = Join-Path $Out "fgwatch.stop"
foreach ($f in $real, $tlog, $cmdlog, $fglog, $fgstop) { if (Test-Path $f) { Remove-Item $f } }

Add-Type -TypeDefinition @"
using System; using System.Runtime.InteropServices;
public static class TT {
    [DllImport("user32.dll")] public static extern bool SetWindowPos(IntPtr h, IntPtr a, int x, int y, int w, int h2, uint f);
    [DllImport("user32.dll")] public static extern bool SetProcessDpiAwarenessContext(IntPtr c);
    [DllImport("user32.dll")] public static extern bool GetWindowRect(IntPtr h, out RECT r);
    [StructLayout(LayoutKind.Sequential)] public struct RECT { public int L, T, R, B; }
}
"@
[void][TT]::SetProcessDpiAwarenessContext([IntPtr](-4))
. (Join-Path $PSScriptRoot "monitor-guard.ps1")   # Get-Monitors, Assert-*OffAvoided: no test window on a monitor the policy keeps them off (monitors.keep_off)
if ($PosX -eq [int]::MinValue -or $PosY -eq [int]::MinValue) { $tp = Get-TestPos; $PosX = $tp[0]; $PosY = $tp[1] }   # the leftmost monitor test windows may use

function Snap([string]$label) { & powershell -NoProfile -File $rs -Mode Snap -Label $label -Out $real }
function VC([string]$what, [string[]]$a) {
    $t0 = (Get-Date).ToString("HH:mm:ss.fff")
    $ErrorActionPreference = "Continue"   # a failing vcursor call writes to stderr: that is a result, not a script error
    $o = & $v @a 2>&1
    $code = $LASTEXITCODE
    $ErrorActionPreference = "Stop"
    $t1 = (Get-Date).ToString("HH:mm:ss.fff")
    Add-Content $cmdlog "$t0..$t1 [$what] vcursor $($a -join ' ') -> exit $code : $(($o | Out-String).Trim())"
    if ($code -ne 0) { Write-Warning "[$what] exit $code : $o" }
    return $o
}
function Phase([string]$name, [scriptblock]$body) {
    Snap "BEFORE $name"
    & $body
    Start-Sleep -Milliseconds 400
    Snap "AFTER  $name"
}
function TargetLog { Get-Content $tlog -ErrorAction SilentlyContinue }

# ---- event-driven foreground watcher (separate process) ---------------------------------------------------
$fgw = Start-Process powershell -ArgumentList "-NoProfile", "-File", (Join-Path $PSScriptRoot "fgwatch.ps1"), "-Out", $fglog, "-StopFile", $fgstop, "-Seconds", 900 -PassThru -WindowStyle Hidden
for ($i = 0; $i -lt 100 -and -not ((Test-Path $fglog) -and ((Get-Content $fglog -Raw) -match "READY")); $i++) { Start-Sleep -Milliseconds 100 }

# ---- start ------------------------------------------------------------------------------------------------
Snap "run start (target not launched yet)"
Assert-NewWindowOffAvoided $PosX $PosY 700 420 "target main window"   # the target's main window is 700 x 420; checked before it exists
$p = Start-Process $tt -ArgumentList "--log", $tlog, "--pos", $PosX, $PosY -PassThru
Start-Sleep -Milliseconds 900
$tp = $p.Id
VC "attach" @("attach", "--pid", $tp, "--name", "generic-agent", "--color", "E67E22") | Out-Null
Snap "attached"
VC "shot" @("shot", "--pid", $tp, "--out", "$Out\g0-initial.png") | Out-Null

Phase "click a track event (select)" { VC "click" @("click", "--pid", $tp, "90", "90") | Out-Null; VC "shot" @("shot", "--pid", $tp, "--out", "$Out\g1-click.png") | Out-Null }
Phase "double-click" { VC "dblclick" @("dblclick", "--pid", $tp, "90", "90") | Out-Null }
Phase "right-click opens a native popup menu; pick item B with the keyboard" {
    VC "rclick" @("rclick", "--pid", $tp, "90", "90") | Out-Null
    Start-Sleep -Milliseconds 400
    VC "shot menu" @("shot", "--pid", $tp, "--out", "$Out\g3-context-menu.png") | Out-Null
    VC "key down" @("key", "--pid", $tp, "down") | Out-Null
    VC "key down" @("key", "--pid", $tp, "down") | Out-Null
    VC "key enter" @("key", "--pid", $tp, "enter") | Out-Null
}
Phase "right-click then a MOUSE click on a popup item (while a menu is open lParam carries screen coordinates)" {
    VC "rclick" @("rclick", "--pid", $tp, "90", "90") | Out-Null
    Start-Sleep -Milliseconds 400
    $st = (VC "status" @("status", "--pid", $tp)) -join " "
    $x = [int]([regex]::Match($st, "x=(-?\d+)").Groups[1].Value) + 22; $y = [int]([regex]::Match($st, "y=(-?\d+)").Groups[1].Value) + 12
    VC "click on item A" @("click", "--pid", $tp, "$x", "$y", "--screen") | Out-Null
    Start-Sleep -Milliseconds 300
    VC "esc (close whatever is left)" @("key", "--pid", $tp, "esc") | Out-Null
}
Phase "drag an event along the lane" { VC "drag" @("drag", "--pid", $tp, "90", "90", "240", "90", "--steps", "10") | Out-Null; VC "shot" @("shot", "--pid", $tp, "--out", "$Out\g4-drag.png") | Out-Null }
Phase "Alt pressed in the middle of a drag duplicates" { VC "drag+alt" @("drag", "--pid", $tp, "250", "90", "250", "140", "--steps", "10", "--press-mid", "alt") | Out-Null; VC "shot" @("shot", "--pid", $tp, "--out", "$Out\g5-alt-drag.png") | Out-Null }
Phase "knob drag (the app warps the cursor with SetCursorPos on every move)" { VC "drag knob" @("drag", "--pid", $tp, "60", "240", "60", "200", "--steps", "8") | Out-Null; VC "shot" @("shot", "--pid", $tp, "--out", "$Out\g6-knob.png") | Out-Null }
Phase "mouse wheel" { VC "wheel" @("wheel", "--pid", $tp, "300", "100", "120", "--count", "3") | Out-Null }
Phase "type text into the Edit control, key combos" {
    VC "click edit" @("click", "--pid", $tp, "100", "23") | Out-Null
    VC "type" @("type", "--pid", $tp, "Hello, World 123!") | Out-Null
    VC "ctrl+a" @("key", "--pid", $tp, "ctrl+a") | Out-Null
    VC "ctrl+z" @("key", "--pid", $tp, "ctrl+z") | Out-Null
    VC "type again" @("type", "--pid", $tp, "vcursor") | Out-Null
    VC "shot" @("shot", "--pid", $tp, "--out", "$Out\g7-typed.png") | Out-Null
}
Phase "native menu bar: Alt+F then Enter (File > Harmless item)" {
    VC "alt+f" @("key", "--pid", $tp, "alt+f") | Out-Null
    Start-Sleep -Milliseconds 400
    VC "shot menubar" @("shot", "--pid", $tp, "--out", "$Out\g8-menubar.png") | Out-Null
    VC "enter" @("key", "--pid", $tp, "enter") | Out-Null
}
Phase "native menu bar by command (menu File>Harmless item)" { VC "menu" @("menu", "--pid", $tp, "File>Harmless item") | Out-Null }
Phase "click a button" { VC "click button" @("click", "--pid", $tp, "370", "23") | Out-Null }

# ---- overlay: styles, click-through, follows the window --------------------------------------------------
$hw = (Get-Process -Id $tp).MainWindowHandle
& powershell -NoProfile -File (Join-Path $PSScriptRoot "overlay-check.ps1") -TargetPid $tp -GrabTo "$Out\overlay-screengrab-1.png" | Tee-Object -FilePath (Join-Path $Out "overlay-check-1.txt")
$st1 = VC "status" @("status", "--pid", $tp)
$r = New-Object TT+RECT; [void][TT]::GetWindowRect($hw, [ref]$r)
Assert-MoveOffAvoided $hw ($r.L + 120) ($r.T + 60) "target main window"
[void][TT]::SetWindowPos($hw, [IntPtr]::Zero, $r.L + 120, $r.T + 60, 0, 0, 0x0001 -bor 0x0004 -bor 0x0010)   # SWP_NOSIZE|NOZORDER|NOACTIVATE
Start-Sleep -Milliseconds 600
$st2 = VC "status after the window moved by +120,+60" @("status", "--pid", $tp)
& powershell -NoProfile -File (Join-Path $PSScriptRoot "overlay-check.ps1") -TargetPid $tp -GrabTo "$Out\overlay-screengrab-2.png" | Tee-Object -FilePath (Join-Path $Out "overlay-check-2.txt")
"window moved +120,+60: cursor before: $($st1 -join ' ')`n                      cursor after : $($st2 -join ' ')" | Tee-Object -FilePath (Join-Path $Out "overlay-follow.txt")
VC "shot" @("shot", "--pid", $tp, "--out", "$Out\g9-after-move.png") | Out-Null

# ---- two processes at once --------------------------------------------------------------------------------
Assert-NewWindowOffAvoided ($PosX + 300) ($PosY + 250) 700 420 "second target main window"
$p2 = Start-Process $tt -ArgumentList "--log", "$Out\target2.log", "--pos", ($PosX + 300), ($PosY + 250) -PassThru
Start-Sleep -Milliseconds 900
$tp2 = $p2.Id
VC "attach #2" @("attach", "--pid", $tp2, "--name", "second-agent", "--color", "27AE60") | Out-Null
Phase "two processes: drive #2 only, then #1 only" {
    VC "#2 click event" @("click", "--pid", $tp2, "90", "90") | Out-Null
    VC "#2 click edit" @("click", "--pid", $tp2, "100", "23") | Out-Null
    VC "#2 type" @("type", "--pid", $tp2, "two") | Out-Null
    VC "#1 move" @("move", "--pid", $tp, "500", "150") | Out-Null
    VC "status #1" @("status", "--pid", $tp) | Out-Null
    VC "status #2" @("status", "--pid", $tp2) | Out-Null
}
Add-Content $cmdlog "--- two-process check: independent cursors"
Add-Content $cmdlog ("#1 " + ((& $v status --pid $tp) -join " "))
Add-Content $cmdlog ("#2 " + ((& $v status --pid $tp2) -join " "))
VC "shot #1" @("shot", "--pid", $tp, "--out", "$Out\g10-two-1.png") | Out-Null
VC "shot #2" @("shot", "--pid", $tp2, "--out", "$Out\g10-two-2.png") | Out-Null
VC "calls #1" @("calls", "--pid", $tp) | Out-Null

# ---- detach, still usable, second attach ------------------------------------------------------------------
Phase "detach #2 (pass-through again), the app still works, then attach again" {
    VC "detach #2" @("detach", "--pid", $tp2) | Out-Null
    Start-Sleep -Milliseconds 600
    $pr = Get-Process -Id $tp2
    # the DLL is never unloaded: it stays mapped (idle, pass-through) and answers status with active=0
    Add-Content $cmdlog "after detach: responding=$($pr.Responding) vcursor DLL still mapped in the target (tasklist /m, expected True): $(((tasklist /m /fi "pid eq $tp2" /nh) -join ' ') -match 'vcursor')"
    VC "status after detach (expect: active=0)" @("status", "--pid", $tp2) | Out-Null
    VC "attach #2 again" @("attach", "--pid", $tp2, "--name", "second-agent", "--color", "27AE60") | Out-Null
    VC "click #2 again" @("click", "--pid", $tp2, "370", "23") | Out-Null
}
Add-Content $cmdlog "button clicks logged by #2 after the second attach: $((Get-Content "$Out\target2.log" | ? { $_ -match 'WM_COMMAND id=2' }).Count)"

VC "detach #1" @("detach", "--pid", $tp) | Out-Null
VC "detach #2" @("detach", "--pid", $tp2) | Out-Null
Snap "run end"
New-Item -ItemType File $fgstop -Force | Out-Null
[void]$fgw.WaitForExit(5000)
# every foreground change that went to one of the two test targets (nobody but vcursor touched them in this run)
$ours = Get-Content $fglog | ? { $_ -match "pid=($tp|$tp2) " }
Add-Content $cmdlog "foreground events for the test targets (pid $tp, $tp2) seen by the event watcher: $(@($ours).Count)"
$ours | % { Add-Content $cmdlog "  $_" }
Copy-Item $tlog "$Out\target-final.log" -ErrorAction SilentlyContinue
Stop-Process -Id $tp, $tp2 -Force -ErrorAction SilentlyContinue
"done: $Out"

