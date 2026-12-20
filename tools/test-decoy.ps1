# SPDX-License-Identifier: GPL-3.0-only
# see LICENSE (additional term on the name)
# DECOY FOREGROUND TEST (the foreground guard, end to end). NOT run by executors: it changes the REAL foreground of the desktop for a
# few seconds. Close or save what you are working on first; run it from a console you do not need.
#   powershell -NoProfile -ExecutionPolicy Bypass -File tools\test-decoy.ps1 -Out <dir> -ConfirmForegroundChange
# Cases (each on fresh test targets; the "app" is a vcursor-testtarget attached with --handback):
#   1 previous window alive : decoy has the real foreground, the app takes it (real SetForegroundWindow via AppActivate from this
#                             script) -> the guard must give it back to the decoy.
#   2 previous window hidden: same, but the decoy is hidden right before the app takes the foreground -> the guard must pick the
#                             topmost eligible foreign window or the shell (the log says which one it was).
#   3 previous window gone  : same, the decoy process is killed.
# Output: <dir>\decoy.log (what had the real foreground after each step, the DLL's give-back log lines, `status` counters) and
# <dir>\fgwatch.log (every real foreground change seen by the event watcher). Verdict lines: "RESULT case N: ...".
param([Parameter(Mandatory)][string]$Out, [switch]$ConfirmForegroundChange)
if (-not $ConfirmForegroundChange) { Write-Host "This test changes the real foreground for a few seconds. Re-run with -ConfirmForegroundChange."; exit 2 }
$ErrorActionPreference = "Stop"
$root = Split-Path $PSScriptRoot -Parent
$v = Join-Path $root "build\vcursor.exe"; $tt = Join-Path $root "build\vcursor-testtarget.exe"
New-Item -ItemType Directory -Force $Out | Out-Null
$Out = (Resolve-Path $Out).Path
$log = Join-Path $Out "decoy.log"; $fglog = Join-Path $Out "fgwatch.log"; $fgstop = Join-Path $Out "fgwatch.stop"
foreach ($f in $log, $fglog, $fgstop) { if (Test-Path $f) { Remove-Item $f } }
Add-Type -TypeDefinition @"
using System; using System.Runtime.InteropServices; using System.Text;
public static class DC {
    [DllImport("user32.dll")] public static extern IntPtr GetForegroundWindow();
    [DllImport("user32.dll")] public static extern uint GetWindowThreadProcessId(IntPtr h, out uint pid);
    [DllImport("user32.dll", CharSet = CharSet.Unicode)] public static extern int GetWindowTextW(IntPtr h, StringBuilder s, int n);
    [DllImport("user32.dll")] public static extern bool ShowWindow(IntPtr h, int c);
}
"@
$sh = New-Object -ComObject WScript.Shell
function L([string]$s) { Add-Content $log ((Get-Date).ToString("HH:mm:ss.fff") + " " + $s); Write-Host $s }
function Fg { $h = [DC]::GetForegroundWindow(); $pid2 = 0; [void][DC]::GetWindowThreadProcessId($h, [ref]$pid2); $sb = New-Object System.Text.StringBuilder 120; [void][DC]::GetWindowTextW($h, $sb, 120); return [pscustomobject]@{ Pid = $pid2; Text = "hwnd=0x$($h.ToInt64().ToString('X')) pid=$pid2 title='$sb'" } }
function VC([string[]]$a) { $ErrorActionPreference = "Continue"; $o = & $v @a 2>&1 | % { "$_" }; $ErrorActionPreference = "Stop"; return ($o | Out-String).Trim() }
function Start-Tt([string]$tag, [int]$x, [int]$y) {
    $p = Start-Process $tt -ArgumentList "--log", (Join-Path $Out "target-$tag.log"), "--pos", $x, $y -PassThru
    Start-Sleep -Milliseconds 900
    return $p
}
$fgw = Start-Process powershell -ArgumentList "-NoProfile", "-File", (Join-Path $PSScriptRoot "fgwatch.ps1"), "-Out", $fglog, "-StopFile", $fgstop, "-Seconds", 200 -PassThru -WindowStyle Hidden
for ($i = 0; $i -lt 100 -and -not ((Test-Path $fglog) -and ((Get-Content $fglog -Raw) -match "READY")); $i++) { Start-Sleep -Milliseconds 100 }
L "start: real foreground = $((Fg).Text)"

foreach ($case in 1, 2, 3) {
    L "=== case $case"
    $decoy = Start-Tt "decoy$case" 200 200
    $app = Start-Tt "app$case" 320 320
    $att = VC @('attach', '--pid', $app.Id, '--name', 'decoy-test', '--no-overlay', '--handback')
    L "app attach: $($att.Substring(0, [Math]::Min(120, $att.Length)))"
    [void]$sh.AppActivate($decoy.Id); Start-Sleep -Milliseconds 700
    L "decoy activated: real foreground = $((Fg).Text)"
    if ($case -eq 2) { [void][DC]::ShowWindow((Get-Process -Id $decoy.Id).MainWindowHandle, 0); Start-Sleep -Milliseconds 300; L "decoy hidden" }
    if ($case -eq 3) { Stop-Process -Id $decoy.Id -Force; Start-Sleep -Milliseconds 500; L "decoy killed" }
    [void]$sh.AppActivate($app.Id); Start-Sleep -Milliseconds 900   # the app takes the real foreground
    $now = Fg
    L "after the app took the foreground and the guard ran: real foreground = $($now.Text)"
    L "status: $(VC @('status', '--pid', $app.Id))"
    $ok = $now.Pid -ne $app.Id
    if ($case -eq 1) { $ok = $ok -and $now.Pid -eq $decoy.Id }
    L "RESULT case ${case}: $(if ($ok) { 'PASS' } else { 'FAIL' }) (real foreground is $(if ($now.Pid -eq $app.Id) { 'the app: the give-back failed' } elseif ($case -eq 1 -and $now.Pid -ne $decoy.Id) { 'another window, not the decoy' } else { 'not the app' }))"
    $dll = Join-Path $env:TEMP "vcursor-dll-$($app.Id).log"
    if (Test-Path $dll) { Get-Content $dll | Select-String "give-back|contested|auto-detach" | % { L "  dll: $($_.Line)" } }
    VC @("detach", "--pid", $app.Id) | Out-Null
    Stop-Process -Id $app.Id -Force -ErrorAction SilentlyContinue
    Stop-Process -Id $decoy.Id -Force -ErrorAction SilentlyContinue
    Start-Sleep -Milliseconds 500
}
New-Item -ItemType File $fgstop -Force | Out-Null
[void]$fgw.WaitForExit(5000)
L "end: real foreground = $((Fg).Text)"
"done: $log"
