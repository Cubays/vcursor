# SPDX-License-Identifier: GPL-3.0-only
# see LICENSE (additional term on the name)
# The app's own activation paths on the test target while attached, with the REAL foreground belonging to somebody else. Each
# case runs on a FRESH target process (once a queue has an active window later activations need no foreground change, which
# would hide a leak): modal dialog (Enter without any click must reach the dialog), maximise through ShowWindow,
# ShowWindowAsync and SetWindowPlacement, a visible top-level created by CreateWindowEx(WS_VISIBLE).
# Evidence: the target's own log (WM_ACTIVATE lines, results), the event-driven foreground watcher (tools\fgwatch.ps1), the
# DLL's foreground-guard counters, the real cursor. Nothing here generates real input; everything goes through vcursor.exe
# (WM_COMMAND via `menu`, posted keys).
#   powershell -NoProfile -ExecutionPolicy Bypass -File test-activation.ps1 -Out <dir>
param([Parameter(Mandatory)][string]$Out, [int]$PosX = [int]::MinValue, [int]$PosY = [int]::MinValue)
$ErrorActionPreference = "Stop"
$root = Split-Path $PSScriptRoot -Parent
$v = Join-Path $root "build\vcursor.exe"; $tt = Join-Path $root "build\vcursor-testtarget.exe"
New-Item -ItemType Directory -Force $Out | Out-Null
$Out = (Resolve-Path $Out).Path
. (Join-Path $PSScriptRoot "monitor-guard.ps1")   # Get-Monitors, Assert-*OffAvoided: no test window on a monitor the policy keeps them off (monitors.keep_off)
if ($PosX -eq [int]::MinValue -or $PosY -eq [int]::MinValue) { $tp = Get-TestPos; $PosX = $tp[0]; $PosY = $tp[1] }   # the leftmost monitor test windows may use
$cmdlog = Join-Path $Out "commands.log"; $fglog = Join-Path $Out "fgwatch.log"; $fgstop = Join-Path $Out "fgwatch.stop"; $real = Join-Path $Out "realstate.log"
foreach ($f in $cmdlog, $fglog, $fgstop, $real) { if (Test-Path $f) { Remove-Item $f } }
function L([string]$s) { Add-Content $cmdlog ((Get-Date).ToString("HH:mm:ss.fff") + " " + $s) }
function VC([string]$what, [string[]]$a) {
    $ErrorActionPreference = "Continue"
    $o = & $v @a 2>&1; $code = $LASTEXITCODE
    $ErrorActionPreference = "Stop"
    L "[$what] vcursor $($a -join ' ') -> exit $code : $(($o | Out-String).Trim())"
    return ($o | Out-String)
}
function Snap([string]$l) { & powershell -NoProfile -File (Join-Path $PSScriptRoot "realstate.ps1") -Mode Snap -Label $l -Out $real }

$fgw = Start-Process powershell -ArgumentList "-NoProfile", "-File", (Join-Path $PSScriptRoot "fgwatch.ps1"), "-Out", $fglog, "-StopFile", $fgstop, "-Seconds", 400 -PassThru -WindowStyle Hidden
for ($i = 0; $i -lt 100 -and -not ((Test-Path $fglog) -and ((Get-Content $fglog -Raw) -match "READY")); $i++) { Start-Sleep -Milliseconds 100 }

function Case([string]$name, [string[]]$menuItems, [scriptblock]$extra) {
    L "=== case: $name"
    $tlog = Join-Path $Out ("target-" + ($name -replace '[^A-Za-z0-9]', '') + ".log")
    if (Test-Path $tlog) { Remove-Item $tlog }
    Snap "BEFORE $name"
    Assert-NewWindowOffAvoided $PosX $PosY 700 420 "target main window"   # the target's main window is 700 x 420; checked before it exists
    $p = Start-Process $tt -ArgumentList "--log", $tlog, "--pos", $PosX, $PosY -PassThru
    Start-Sleep -Milliseconds 900
    $tp = $p.Id
    VC "attach" @("attach", "--pid", $tp, "--name", "activation", "--no-overlay") | Out-Null
    foreach ($m in $menuItems) { VC "menu $m" @("menu", "--pid", $tp, "File>$m") | Out-Null; Start-Sleep -Milliseconds 1200 }
    if ($extra) { & $extra $tp $tlog }
    Start-Sleep -Milliseconds 600
    $c = VC "calls" @("calls", "--pid", $tp)
    L "  guard counters: $([regex]::Match($c, 'fg-restored=\d+ fg-restore-failed=\d+').Value)"
    $act = @(Get-Content $tlog | Select-String "WM_ACTIVATE")
    L "  WM_ACTIVATE lines in the target log: $($act.Count) $(($act | % { $_.Line }) -join ' | ')"
    L "  results in the target log: $((Get-Content $tlog | Select-String 'modal result|ShowWindow|SetWindowPlacement|CreateWindowEx') -join ' | ')"
    $fgnow = @(Get-Content $fglog | ? { $_ -match "pid=$tp " })
    L "  foreground events for this target (pid $tp) seen by the event watcher so far: $($fgnow.Count)"
    $fgnow | % { L "    $_" }
    Snap "AFTER $name"
    Stop-Process -Id $tp -Force -ErrorAction SilentlyContinue
    Start-Sleep -Milliseconds 400
}

Case "modal dialog, Enter without a click" @("Modal dialog") {
    param($tp, $tlog)
    VC "status while the dialog is up" @("status", "--pid", $tp) | Out-Null
    VC "windows while the dialog is up" @("windows", "--pid", $tp) | Out-Null
    VC "shot (dialog)" @("shot", "--pid", $tp, "--out", "$Out\modal.png", "--scale", "0.5") | Out-Null
    VC "key enter" @("key", "--pid", $tp, "enter") | Out-Null
    Start-Sleep -Milliseconds 800
    VC "status after the dialog" @("status", "--pid", $tp) | Out-Null
}
Case "maximize through ShowWindow" @("Maximize (ShowWindow)") $null
Case "maximize through ShowWindowAsync" @("Maximize (ShowWindowAsync)") $null
Case "maximize through SetWindowPlacement" @("Maximize (SetWindowPlacement)") $null
Case "new visible top-level through CreateWindowEx" @("New window") $null

New-Item -ItemType File $fgstop -Force | Out-Null
[void]$fgw.WaitForExit(5000)
"done: $Out"
