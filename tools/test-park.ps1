# SPDX-License-Identifier: GPL-3.0-only
# see LICENSE (additional term on the name)
# Off-screen parking (`attach --experimental-park`, EXPERIMENTAL) on a target: where do its windows go, does input still work, do `shot` captures work, where do
# popups / dialogs appear, does detach bring everything back. Drives only through vcursor.exe (+ EnumWindows / GetWindowRect reads); an event-driven
# foreground watcher (tools\fgwatch.ps1) records every real foreground change.
#   powershell -NoProfile -ExecutionPolicy Bypass -File tools\test-park.ps1 -TargetPid <pid of an attached vcursor-testtarget.exe> -Out <dir>
# Output: <Out>\park.log (everything), <Out>\results.txt (PASS / FAIL / INFO), the pictures. Exit code = number of FAILs.
param([Parameter(Mandatory)][int]$TargetPid, [Parameter(Mandatory)][string]$Out)
$ErrorActionPreference = "Stop"
$root = Split-Path $PSScriptRoot -Parent
$v = Join-Path $root "build\vcursor.exe"
New-Item -ItemType Directory -Force $Out | Out-Null
$Out = (Resolve-Path $Out).Path
$log = Join-Path $Out "park.log"; $results = Join-Path $Out "results.txt"; $fglog = Join-Path $Out "fgwatch.log"; $fgstop = Join-Path $Out "fgwatch.stop"
foreach ($f in $log, $results, $fglog, $fgstop) { if (Test-Path $f) { Remove-Item $f } }
[Console]::OutputEncoding = New-Object System.Text.UTF8Encoding($false)
Add-Type -TypeDefinition @"
using System; using System.Collections.Generic; using System.Runtime.InteropServices; using System.Text;
public static class PK {
    public delegate bool EnumProc(IntPtr h, IntPtr l);
    delegate bool MonProc(IntPtr m, IntPtr dc, ref RECT r, IntPtr d);
    [DllImport("user32.dll")] static extern bool EnumWindows(EnumProc p, IntPtr l);
    [DllImport("user32.dll")] static extern uint GetWindowThreadProcessId(IntPtr h, out uint pid);
    [DllImport("user32.dll")] static extern bool GetWindowRect(IntPtr h, out RECT r);
    [DllImport("user32.dll")] static extern bool IsWindowVisible(IntPtr h);
    [DllImport("user32.dll")] static extern bool EnumDisplayMonitors(IntPtr dc, IntPtr clip, MonProc p, IntPtr d);
    [DllImport("user32.dll", CharSet = CharSet.Unicode)] static extern int GetClassNameW(IntPtr h, StringBuilder s, int n);
    [DllImport("user32.dll")] public static extern bool SetProcessDpiAwarenessContext(IntPtr c);
    [StructLayout(LayoutKind.Sequential)] public struct RECT { public int L, T, R, B; }
    // "hwnd|class|L,T,R,B" of the visible top-levels of a process
    public static string[] Windows(uint pid) {
        var l = new List<string>();
        EnumWindows((h, p) => {
            uint q; GetWindowThreadProcessId(h, out q);
            if (q == pid && IsWindowVisible(h)) { RECT r; GetWindowRect(h, out r); var s = new StringBuilder(128); GetClassNameW(h, s, 128); l.Add(h.ToInt64().ToString("X") + "|" + s + "|" + r.L + "," + r.T + "," + r.R + "," + r.B); }
            return true; }, IntPtr.Zero);
        return l.ToArray();
    }
    public static string[] Monitors() {
        var l = new List<string>();
        EnumDisplayMonitors(IntPtr.Zero, IntPtr.Zero, (IntPtr m, IntPtr dc, ref RECT r, IntPtr d) => { l.Add(r.L + "," + r.T + "," + r.R + "," + r.B); return true; }, IntPtr.Zero);
        return l.ToArray();
    }
}
"@
[void][PK]::SetProcessDpiAwarenessContext([IntPtr](-4))
function L([string]$s) { Add-Content $log ((Get-Date).ToString("HH:mm:ss.fff") + " " + $s) }
function Res([string]$s) { Add-Content $results $s; Write-Host $s }
$script:fails = 0
function Check([string]$id, [string]$what, [bool]$ok, [string]$detail = "") { if (-not $ok) { $script:fails++ }; Res ("{0} {1} {2}{3}" -f ($(if ($ok) { "PASS" } else { "FAIL" }), $id, $what, $(if ($detail) { " :: $detail" } else { "" }))) }
function Info([string]$id, [string]$what) { Res "INFO $id $what" }
function VC([string[]]$a) { $ErrorActionPreference = "Continue"; $o = & $v @a 2>&1 | % { "$_" }; $c = $LASTEXITCODE; $ErrorActionPreference = "Stop"; $t = ($o | Out-String).Trim(); L "vcursor $($a -join ' ') -> exit $c : $($t -replace 'hooks=\"[^\"]*\"', 'hooks=...')"; return [pscustomobject]@{ Code = $c; Text = $t } }
function Win() { return @([PK]::Windows([uint32]$TargetPid) | % { $f = $_.Split("|"); $r = $f[2].Split(","); [pscustomobject]@{ H = $f[0]; Class = $f[1]; L = [int]$r[0]; T = [int]$r[1]; R = [int]$r[2]; B = [int]$r[3]; Rect = $f[2] } }) }
$mons = @([PK]::Monitors() | % { $r = $_.Split(","); [pscustomobject]@{ L = [int]$r[0]; T = [int]$r[1]; R = [int]$r[2]; B = [int]$r[3] } })
function OnMonitor($w) { foreach ($m in $mons) { if ($w.L -lt $m.R -and $w.R -gt $m.L -and $w.T -lt $m.B -and $w.B -gt $m.T) { return $true } }; return $false }
function Wins([string]$what) { L "windows ($what):"; foreach ($w in @(Win)) { L ("   {0} {1} {2} onMonitor={3}" -f $w.H, $w.Class, $w.Rect, (OnMonitor $w)) } }
function Shot([string]$n) { $f = Join-Path $Out "$n.png"; $r = VC @("shot", "--pid", $TargetPid, "--out", $f, "--no-cursor"); return $f }
function Act([string]$what, [string[]]$a) { $r = VC (@($a[0], "--pid", $TargetPid) + $a[1..($a.Count - 1)]); Check "exit" "$what exits 0" ($r.Code -eq 0) $r.Text; return $r }

function SelectedRowPk($L1, $Lay) {
    if (-not $L1) { return -1 }
    for ($i = 0; $i -lt $L1.Rows.Count; $i++) {
        $sum = 0; foreach ($dx in (2.0, 2.6, 3.2 | % { [int]($_ * $L1.RowH) })) { $sum += [SU]::Lum($L1.Img, $L1.NameX + $dx, $L1.Rows[$i] + $L1.NameDy) }
        if ($sum / 3 -gt 120) { return $i }
    }
    return -1
}

$fgw = Start-Process powershell -ArgumentList "-NoProfile", "-File", (Join-Path $PSScriptRoot "fgwatch.ps1"), "-Out", $fglog, "-StopFile", $fgstop, "-Seconds", 600 -PassThru -WindowStyle Hidden
for ($i = 0; $i -lt 100 -and -not ((Test-Path $fglog) -and ((Get-Content $fglog -Raw) -match "READY")); $i++) { Start-Sleep -Milliseconds 100 }

VC @("detach", "--pid", $TargetPid) | Out-Null   # start from pass-through
$before = @(Win); Wins "before parking"
$vis = @($before | ? { OnMonitor $_ })
Info "park" "$($before.Count) visible top-level windows, $($vis.Count) of them on a monitor; monitors: $(($mons | % { "$($_.L),$($_.T),$($_.R),$($_.B)" }) -join ' | ')"
$a = Act "attach --experimental-park" @("attach", "--name", "park", "--no-overlay", "--experimental-park")
Start-Sleep -Milliseconds 1000
$parked = @(Win); Wins "parked"
$stay = @($parked | ? { OnMonitor $_ })
Check "park" "parked: no visible window of the target is on a monitor any more" ($parked.Count -gt 0 -and $stay.Count -eq 0) "windows=$($parked.Count) still on a monitor: $(($stay | % { $_.H }) -join ',')"
$p1 = Shot "p1-parked-shot"
Start-Sleep -Milliseconds 1500
$late = @(Win); Wins "after 1.5 s (did anything slip back on screen?)"
$slip = @($late | ? { OnMonitor $_ })
Check "park" "nothing slipped back onto a monitor while parked (popups, dialogs)" ($slip.Count -eq 0) "on a monitor: $(($slip | % { "$($_.H) $($_.Class)" }) -join ', ')"
L "status: $((VC @('status', '--pid', $TargetPid)).Text)"
VC @("detach", "--pid", $TargetPid) | Out-Null
Start-Sleep -Milliseconds 1200
$after = @(Win); Wins "after detach (back where they were?)"
$bad = @()
foreach ($b in $before) {
    $n = $after | ? { $_.H -eq $b.H }
    if (-not $n) { $bad += "$($b.H) gone"; continue }
    if ([Math]::Abs($n.L - $b.L) -gt 3 -or [Math]::Abs($n.T - $b.T) -gt 3 -or [Math]::Abs($n.R - $b.R) -gt 3 -or [Math]::Abs($n.B - $b.B) -gt 3) { $bad += "$($b.H) $($b.Rect) -> $($n.Rect)" }
}
$stranded = @($after | ? { -not (OnMonitor $_) })
Check "park" "detach: every window is on a monitor again (none left parked / stranded)" ($stranded.Count -eq 0) "off-monitor: $(($stranded | % { $_.H }) -join ',')"
Check "park" "detach brings every window back to its exact rectangle" ($bad.Count -eq 0) ($bad -join "; ")
New-Item -ItemType File $fgstop -Force | Out-Null
[void]$fgw.WaitForExit(5000)
$ours = @(Get-Content $fglog | ? { $_ -match "pid=$TargetPid " })
Check "park" "the real foreground never went to the target during the run (event watcher)" ($ours.Count -eq 0) "events: $($ours.Count)"
$ours | % { L "  $_" }
Res "done: $Out; FAILs: $script:fails"
exit $script:fails
