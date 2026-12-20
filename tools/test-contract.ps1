# SPDX-License-Identifier: GPL-3.0-only
# see LICENSE (additional term on the name)
# One script for the session invariants that need no human and no real desktop input.
# Every case runs on a fresh vcursor-testtarget.exe started with VCURSOR_TEST=1 (the DLL then accepts the `_sim` / `_unit` /
# `_race` / `_conv` / `_stats` seam commands: a fake real desktop for the foreground guard, never the real foreground).
#   powershell -NoProfile -ExecutionPolicy Bypass -File tools\test-contract.ps1 -Out <dir> [-Only abort,fg-guard]   (the section names: the Want "..." lines below)
# Output: <Out>\results.txt (one PASS / FAIL / INFO line per check), commands.log, one target log per case.
# A preflight stops the script (exit 3) before any case when the input filter does not install; the real cursor is logged at start and end.
# Not covered here (the owner does them): the decoy-window foreground test and the HUMAN checklist (README).
param([Parameter(Mandatory)][string]$Out, [string[]]$Only = @(), [int]$PosX = [int]::MinValue, [int]$PosY = [int]::MinValue)
$ErrorActionPreference = "Stop"
$env:VCURSOR_COORDS = "client"   # this script gives client-area coordinates; the default is the picture of `shot` (tools\test-batch2.ps1)
$root = Split-Path $PSScriptRoot -Parent
$v = Join-Path $root "build\vcursor.exe"; $tt = Join-Path $root "build\vcursor-testtarget.exe"
New-Item -ItemType Directory -Force $Out | Out-Null
$Out = (Resolve-Path $Out).Path
$results = Join-Path $Out "results.txt"; $cmdlog = Join-Path $Out "commands.log"
foreach ($f in $results, $cmdlog) { if (Test-Path $f) { Remove-Item $f } }
$env:VCURSOR_TEST = "1"

Add-Type -TypeDefinition @"
using System; using System.Runtime.InteropServices;
public static class K {
    [DllImport("kernel32.dll")] public static extern ulong GetTickCount64();
    [DllImport("user32.dll")] public static extern bool SetProcessDpiAwarenessContext(IntPtr c);
    [DllImport("user32.dll")] public static extern bool GetCursorPos(out POINT p);
    [DllImport("user32.dll")] public static extern bool GetWindowRect(IntPtr h, out RECT r);
    [StructLayout(LayoutKind.Sequential)] public struct RECT { public int L, T, R, B; }
    [DllImport("user32.dll")] public static extern bool PostMessageW(IntPtr h, uint m, IntPtr w, IntPtr l);
    [DllImport("user32.dll")] public static extern bool SetWindowPos(IntPtr h, IntPtr a, int x, int y, int w, int h2, uint f);
    [StructLayout(LayoutKind.Sequential)] public struct POINT { public int X, Y; }
}
"@
Add-Type -TypeDefinition @"
using System; using System.Collections.Generic; using System.Runtime.InteropServices; using System.Text;
public static class PW {
    public delegate bool EnumProc(IntPtr h, IntPtr l);
    [StructLayout(LayoutKind.Sequential)] public struct RC { public int L, T, R, B; }
    [DllImport("user32.dll")] static extern bool EnumWindows(EnumProc p, IntPtr l);
    [DllImport("user32.dll")] static extern uint GetWindowThreadProcessId(IntPtr h, out uint pid);
    [DllImport("user32.dll")] static extern bool GetWindowRect(IntPtr h, out RC r);
    [DllImport("user32.dll")] static extern bool IsWindowVisible(IntPtr h);
    [DllImport("user32.dll")] public static extern bool IsZoomed(IntPtr h);
    [DllImport("user32.dll")] public static extern bool IsIconic(IntPtr h);
    [DllImport("user32.dll")] public static extern bool ShowWindow(IntPtr h, int c);
    [DllImport("user32.dll")] public static extern bool IsWindowEnabled(IntPtr h);
    [DllImport("user32.dll", CharSet = CharSet.Unicode)] static extern int GetClassNameW(IntPtr h, StringBuilder s, int n);
    // "hwnd|class|L|T|R|B" of the visible top-level windows of a process
    public static string[] Windows(uint pid) {
        var l = new List<string>();
        EnumWindows((h, p) => {
            uint q; GetWindowThreadProcessId(h, out q);
            if (q == pid && IsWindowVisible(h)) { RC r; GetWindowRect(h, out r); var s = new StringBuilder(64); GetClassNameW(h, s, 64); l.Add(h.ToInt64().ToString("X") + "|" + s + "|" + r.L + "|" + r.T + "|" + r.R + "|" + r.B); }
            return true; }, IntPtr.Zero);
        return l.ToArray();
    }
}
"@
[void][K]::SetProcessDpiAwarenessContext([IntPtr](-4))
. (Join-Path $PSScriptRoot "monitor-guard.ps1")   # Get-Monitors, Assert-*OffAvoided: no test window on a monitor the policy keeps them off (monitors.keep_off)
if ($PosX -eq [int]::MinValue -or $PosY -eq [int]::MinValue) { $tp = Get-TestPos; $PosX = $tp[0]; $PosY = $tp[1] }   # the leftmost monitor test windows may use
function Wins([int]$p) { return @([PW]::Windows([uint32]$p) | % { $f = $_.Split("|"); [pscustomobject]@{ H = $f[0]; Cls = $f[1]; L = [int]$f[2]; T = [int]$f[3]; R = [int]$f[4]; B = [int]$f[5] } }) }
function VDesk($t) { $c = Raw $t.Pid "_conv 0 0 ctx=unaware"; $m = [regex]::Match($c.Text, "virtdesk=(-?\d+),(-?\d+),(-?\d+),(-?\d+)"); return [pscustomobject]@{ L = [int]$m.Groups[1].Value; T = [int]$m.Groups[2].Value; R = [int]$m.Groups[3].Value; B = [int]$m.Groups[4].Value } }

function L([string]$s) { Add-Content $cmdlog ((Get-Date).ToString("HH:mm:ss.fff") + " " + $s) }
function Res([string]$s) { Add-Content $results $s; Write-Host $s }
function Check([string]$id, [string]$what, [bool]$ok, [string]$detail = "") { Res ("{0} {1} {2}{3}" -f ($(if ($ok) { "PASS" } else { "FAIL" }), $id, $what, $(if ($detail) { " :: $detail" } else { "" }))) }
function Info([string]$id, [string]$what) { Res "INFO $id $what" }
function VC([string]$what, [string[]]$a) {
    $ErrorActionPreference = "Continue"
    $o = & $v @a 2>&1 | % { "$_" }; $code = $LASTEXITCODE
    $ErrorActionPreference = "Stop"
    $t = (($o | Out-String).Trim())
    L "[$what] vcursor $($a -join ' ') -> exit $code : $t"
    return [pscustomobject]@{ Code = $code; Text = $t }
}
function Raw([int]$tp, [string]$line) { return (VC "raw" (@("raw", "--pid", "$tp") + @($line.Split(" ") | ? { $_ }))) }
function Want([string]$id) { $o = @($Only | % { $_ -split "," }); return ($o.Count -eq 0) -or ($o -contains $id) }
# the other monitors test windows may use than the one the targets start on: where a window goes to cover another DPI (read now)
function OtherMonPos { return @(Get-Monitors | ? { -not $_.Avoid -and -not ($PosX -ge $_.L -and $PosX -lt $_.R -and $PosY -ge $_.T -and $PosY -lt $_.B) } | % { ,@(($_.L + 150), ($_.T + 150)) }) }
# a variant that needs an avoided monitor's DPI is dropped: say so, and whether some other monitor has that DPI anyway
function AvoidedNotCovered([string]$id) {
    foreach ($a in @(Get-Monitors | ? { $_.Avoid })) {
        $same = @(Get-Monitors | ? { -not $_.Avoid -and $_.Dpi -eq $a.Dpi }).Count -gt 0
        Info $id "the monitor $($a.Device) ($($a.R - $a.L)x$($a.B - $a.T), $([int]($a.Dpi * 100 / 96)) %) is not covered: test windows stay off it (policy monitors.keep_off)$(if ($same) { ' (another monitor has the same DPI, so that DPI is still covered)' } else { ' (no other monitor has its DPI)' })"
    }
}
function Field([string]$text, [string]$name) { $m = [regex]::Match($text, "(?:^|\s)$([regex]::Escape($name))=(\S*)"); if ($m.Success) { return $m.Groups[1].Value } else { return $null } }

function NewTarget([string[]]$extra = @(), [string]$tag = "t") {
    $tlog = Join-Path $Out ("target-$tag.log")
    if (Test-Path $tlog) { Remove-Item $tlog }
    $argl = @(@("--log", $tlog, "--pos", $PosX, $PosY) + $extra)
    $at = Get-TargetPos ($argl | % { "$_" }) @(200, 200)
    Assert-NewWindowOffAvoided $at[0] $at[1] 700 420 "target '$tag' main window"   # the target's main window is 700 x 420; checked before it exists
    $p = Start-Process $tt -ArgumentList $argl -PassThru
    Start-Sleep -Milliseconds 900
    $hw = ""
    for ($i = 0; $i -lt 30 -and -not $hw; $i++) {   # the main window as the target logs it (MainWindowHandle may be the mixed-DPI window)
        $m = if (Test-Path $tlog) { [regex]::Match((Get-Content $tlog -Raw), "main hwnd=(\w+)") } else { $null }
        if ($m -and $m.Success) { $hw = "0x" + $m.Groups[1].Value } else { Start-Sleep -Milliseconds 100 }
    }
    if ($hw) { Assert-WindowOffAvoided ([IntPtr][int64]$hw) "target '$tag' main window" $p.Id }   # where it really is now
    return [pscustomobject]@{ Pid = $p.Id; Log = $tlog; Proc = $p; Hwnd = $hw }
}
function KillT($t) { Stop-Process -Id $t.Pid -Force -ErrorAction SilentlyContinue; Start-Sleep -Milliseconds 300 }
function Attach($t, [string[]]$extra = @()) { return (VC "attach" (@("attach", "--pid", "$($t.Pid)", "--name", "invariants", "--no-overlay") + $extra)) }
function TLog($t) { if (Test-Path $t.Log) { return @(Get-Content $t.Log) } else { return @() } }
function RealCursor { $p = New-Object K+POINT; [void][K]::GetCursorPos([ref]$p); return "$($p.X),$($p.Y)" }
# the target's DLL log since this process loaded the DLL (the file is named by pid and may still hold an older process's lines)
function DllLogNow($t) {
    $p = Join-Path $env:TEMP "vcursor-dll-$($t.Pid).log"
    if (-not (Test-Path $p)) { return @() }
    $l = @(Get-Content $p); $i = -1
    for ($k = $l.Count - 1; $k -ge 0; $k--) { if ($l[$k] -match "vcursor\.dll loaded in pid") { $i = $k; break } }
    if ($i -ge $l.Count - 1) { return @() }
    return @($l[($i + 1)..($l.Count - 1)])
}

# ---- preflight: no case that makes the target call real-cursor or foreground APIs runs unless the input filter installs ----------
$cursorStart = RealCursor
Info "preflight" "real cursor at start: $cursorStart (read-only GetCursorPos)"
$t = NewTarget @() "preflight"
$a = Attach $t
$fl = @(DllLogNow $t | ? { $_ -match "input filter:" })
$preOk = $a.Code -eq 0 -and @($fl | ? { $_ -match "installed" }).Count -ge 1 -and @($fl | ? { $_ -match "FAILED" }).Count -eq 0
VC "detach" @("detach", "--pid", "$($t.Pid)") | Out-Null; KillT $t
Check "preflight" "the input filter installs on a fresh target (attach ok, 'installed', no 'FAILED' in the DLL log)" $preOk "$($fl -join ' | ') :: $($a.Text -replace 'hooks=".*"', '')"
if (-not $preOk) { Res "STOP: the input filter does not install here: the cases are not run"; exit 3 }

# ---- states: every state names its reason ----------------------------------------------------------------
if (Want "states") {
    $t = NewTarget @() "states"
    $s = VC "status" @("status", "--pid", "$($t.Pid)")   # not attached yet: the DLL is not even in the process
    $a = Attach $t
    $st = (VC "status" @("status", "--pid", "$($t.Pid)")).Text
    Check "states" "attached: state=attached gen=1 and the status fields exist" ((Field $st "state") -eq "attached" -and (Field $st "gen") -eq "1" -and $st -match "fg-restored=" -and $st -match "since=") $st
    $d = VC "detach" @("detach", "--pid", "$($t.Pid)")
    Check "states" "detach reports drained=all and leaves state=detached reason=cmd" ($d.Text -match "drained=all" -and $d.Text -match "state=detached" -and $d.Text -match "reason=cmd") $d.Text
    $c = Raw $t.Pid "click 90 90"   # the protocol line: the CLI itself would attach first (commands attach by themselves)
    Check "states" "a command while detached is refused with 'detached'" ($c.Code -ne 0 -and $c.Text -match "^detached") $c.Text
    Attach $t @("--idle", "3") | Out-Null
    Start-Sleep -Seconds 6
    $st = (VC "status" @("status", "--pid", "$($t.Pid)")).Text
    Check "states" "idle timeout drains: state=detached reason=idle" ((Field $st "state") -eq "detached" -and (Field $st "reason") -eq "idle") $st
    $c = Raw $t.Pid "click 90 90"
    Check "states" "a command after the idle timeout says idle-released" ($c.Code -ne 0 -and $c.Text -match "idle-released") $c.Text
    $u = Raw $t.Pid "_unit"
    Check "states" "chooseGiveBack unit tests (dead / hidden / iconic / cloaked / own / noactivate / tool / duplicates)" ($u.Text -match "unit (\d+)/(\d+)$" -and $Matches[1] -eq $Matches[2]) $u.Text
    KillT $t
}

# ---- abort: abort of a running command ------------------------------------------------------------------------
if (Want "abort") {
    $t = NewTarget @("--slow", "30") "abort"
    Attach $t | Out-Null
    $drag = Start-Process $v -ArgumentList "drag", "--pid", $t.Pid, "90", "90", "600", "90", "--steps", "50", "--delay", "40" -PassThru -WindowStyle Hidden -RedirectStandardOutput (Join-Path $Out "s1-drag.out") -RedirectStandardError (Join-Path $Out "s1-drag.err")
    Start-Sleep -Milliseconds 900
    $t0 = [K]::GetTickCount64()
    $d = VC "detach mid-drag" @("detach", "--pid", "$($t.Pid)")
    $abortTick = [K]::GetTickCount64()
    [void]$drag.WaitForExit(15000)
    $err = ""; if (Test-Path (Join-Path $Out "s1-drag.err")) { $err = (Get-Content (Join-Path $Out "s1-drag.err") -Raw) }
    Check "abort" "the running drag returns 'aborted:cmd'" ($err -match "aborted:cmd") $err.Trim()
    Check "abort" "detach returned within 1.5 s of the request" (($abortTick - $t0) -lt 1500) "$($abortTick - $t0) ms"
    Start-Sleep -Milliseconds 600
    $late = @(TLog $t | ? { $_ -match "^(\d+) (track WM_MOUSEMOVE|main mouse msg|track WM_LBUTTON)" -and [uint64]$Matches[1] -gt $abortTick })
    Check "abort" "no input message handled by the target after the abort tick" ($late.Count -eq 0) "$($late.Count) late lines"
    $st = (VC "status" @("status", "--pid", "$($t.Pid)")).Text
    Check "abort" "after the drain: btn=0, state=detached" ((Field $st "btn") -eq "0" -and (Field $st "state") -eq "detached") $st
    KillT $t
}

# ---- late-warp: the late warp and the late capture ---------------------------------------------------------------------
if (Want "late-warp") {
    $t = NewTarget @("--slow", "20", "--upwarp") "late-warp"
    Attach $t | Out-Null
    $before = RealCursor
    $drag = Start-Process $v -ArgumentList "drag", "--pid", $t.Pid, "90", "90", "400", "90", "--steps", "40", "--delay", "40" -PassThru -WindowStyle Hidden -RedirectStandardError (Join-Path $Out "s3-drag.err")
    Start-Sleep -Milliseconds 800
    $d = VC "detach mid-drag" @("detach", "--pid", "$($t.Pid)")
    [void]$drag.WaitForExit(15000)
    Start-Sleep -Milliseconds 400
    $after = RealCursor
    Check "late-warp" "drain completed with drained=all (every release message retrieved while virtual)" ($d.Text -match "drained=all") $d.Text
    # the handler warps to 150,150: a leak would leave the real cursor exactly there (the human may move the real cursor meanwhile, so "unchanged" alone is too strict)
    Check "late-warp" "the real cursor was not warped by the button-up handler's SetCursorPos (answered virtually)" ($after -ne "150,150") "before=$before after=$after"
    $up = @(TLog $t | ? { $_ -match "LBUTTONUP after SetCursorPos" })
    Info "late-warp" "target saw the button-up handler run $($up.Count) time(s): $(($up | Select-Object -First 1))"
    $h = VC "hit" @("hit", "--pid", "$($t.Pid)", "90", "90", "--screen")
    $s = Raw $t.Pid "_stats"
    Check "late-warp" "buttons=0 and no key held after the drain" ($s.Text -match "buttons=0") $s.Text
    KillT $t
    # a UI thread that does not come back within the hard bound
    $t = NewTarget @("--slow", "9000") "late-warp-slow"
    Attach $t | Out-Null
    VC "drag (UI thread will be stuck)" @("drag", "--pid", "$($t.Pid)", "90", "90", "200", "90", "--steps", "4", "--delay", "10") | Out-Null
    $t0 = [K]::GetTickCount64()
    $d = VC "detach with a stuck UI thread" @("detach", "--pid", "$($t.Pid)")
    $dt = [K]::GetTickCount64() - $t0
    Check "late-warp" "a stuck UI thread: drain-abandoned (drained=timeout) after about 5 s" ($d.Text -match "drained=timeout" -and $dt -ge 4500 -and $dt -lt 8500) "$dt ms; $($d.Text)"
    KillT $t
}

# ---- attach-race: attach vs abort race ------------------------------------------------------------------------------------------
if (Want "attach-race") {
    $t = NewTarget @() "attach-race"
    Attach $t | Out-Null
    VC "detach" @("detach", "--pid", "$($t.Pid)") | Out-Null
    $r = Raw $t.Pid "_race attach-vs-abort 300"
    Check "attach-race" "300 attach / abort rounds: every button-down has its button-up, nothing left held" ($r.Text -match "bad=0 " -and $r.Text -match "attach-failed=0") $r.Text
    KillT $t
}

# ---- fg-guard: the foreground guard on a fake real desktop ----------------------------------------------------------------
if (Want "fg-guard") {
    $t = NewTarget @() "fg-guard"
    $o = NewTarget @("--pos", "$($PosX + 40)", "$($PosY + 40)") "fg-guard-other"
    $first = Attach $t
    VC "detach" @("detach", "--pid", "$($t.Pid)") | Out-Null
    # history: the other window was the foreground before the target took it
    Raw $t.Pid "_sim fg=$($o.Hwnd) fire=1" | Out-Null
    Raw $t.Pid "_sim fg=$($t.Hwnd)" | Out-Null
    $a = Attach $t
    Check "fg-guard" "realFg is the target: attach refused" ($a.Code -ne 0 -and $a.Text -match "real foreground") $a.Text
    $a = Attach $t @("--handback")
    $sim = Raw $t.Pid "_sim"
    Check "fg-guard" "attach --handback gives the foreground back first (give-back to the previous foreign window), then attaches" ($a.Code -eq 0 -and $sim.Text -match "fg=0*$($o.Hwnd -replace '^0x','')") "$($a.Text) | $($sim.Text)"
    # The verified give-back, and the counters
    Raw $t.Pid "_sim clear=1 fg=$($o.Hwnd) fire=1" | Out-Null
    $g = Raw $t.Pid "_sim fg=$($t.Hwnd) fire=1"
    $st = (VC "status" @("status", "--pid", "$($t.Pid)")).Text
    Check "fg-guard" "the app took the foreground while attached: given back, fg-restored=1" ((Field $st "fg-restored") -eq "1" -and $g.Text -match "giveback-calls=1") "$st | $($g.Text)"
    # The previous window cannot take it (SetForegroundWindow returns TRUE but the foreground stays ours): next candidate
    Raw $t.Pid "_sim clear=1 fg=$($o.Hwnd) fire=1" | Out-Null
    Raw $t.Pid "_sim fail=$($o.Hwnd)" | Out-Null
    $g = Raw $t.Pid "_sim fg=$($t.Hwnd) fire=1"
    Check "fg-guard" "when the first candidate fails the next one is tried (more than one give-back call)" ($g.Text -match "giveback-calls=([2-9])") $g.Text
    # A flood
    Raw $t.Pid "_sim clear=1 fg=$($o.Hwnd) fire=1" | Out-Null
    $g = Raw $t.Pid "_sim fg=$($t.Hwnd) fire=1 repeat=40"
    $st = (VC "status" @("status", "--pid", "$($t.Pid)")).Text
    Check "fg-guard" "more than 25 give-backs in 3 s: state=contested (still virtual, active=1)" ((Field $st "state") -eq "contested" -and (Field $st "active") -eq "1") $st
    $c = VC "click while contested" @("click", "--pid", "$($t.Pid)", "90", "90")
    Check "fg-guard" "a command while contested says contested" ($c.Code -ne 0 -and $c.Text -match "^contested") $c.Text
    VC "detach" @("detach", "--pid", "$($t.Pid)") | Out-Null
    # Never in Detached
    Raw $t.Pid "_sim clear=1 fg=$($o.Hwnd) fire=1" | Out-Null
    $g = Raw $t.Pid "_sim fg=$($t.Hwnd) fire=1"
    Check "fg-guard" "detached: the foreground event gives nothing back" ($g.Text -match "giveback-calls=0") $g.Text
    # A real button is down over the app at the foreground event
    Raw $t.Pid "_sim clear=1 fg=$($o.Hwnd) fire=1" | Out-Null
    Attach $t @("--handback") | Out-Null
    Raw $t.Pid "_sim clear=1 fg=$($o.Hwnd) fire=1" | Out-Null
    Raw $t.Pid "_sim fg=$($t.Hwnd) btn=L over=own fire=1" | Out-Null
    Start-Sleep -Milliseconds 300
    $st = (VC "status" @("status", "--pid", "$($t.Pid)")).Text
    Check "fg-guard" "real button down over the app at the foreground event: auto-detach (state=auto-detached reason=human), no give-back" ((Field $st "state") -eq "auto-detached" -and (Field $st "reason") -eq "human") $st
    $c = Raw $t.Pid "click 90 90"
    Check "fg-guard" "the next command says auto-detached with the time" ($c.Code -ne 0 -and $c.Text -match "^auto-detached: human used the app at \d\d:\d\d:\d\d") $c.Text
    $c = VC "click after auto-detach (CLI)" @("click", "--pid", "$($t.Pid)", "90", "90")
    Check "fg-guard" "the CLI's own attach-first does not get round it: the attach is refused (auto-detached), the click never runs" ($c.Code -ne 0 -and $c.Text -match "auto-detached") $c.Text
    # The human used the app: auto-detach
    Raw $t.Pid "_sim clear=1 fg=$($t.Hwnd)" | Out-Null
    $a = Attach $t
    Check "fg-guard" "auto-detached and the app still has the real foreground: attach refused" ($a.Code -ne 0 -and $a.Text -match "auto-detached") $a.Text
    Raw $t.Pid "_sim clear=1 fg=$($o.Hwnd) lastinput=60000" | Out-Null
    # The gate is open now (foreground elsewhere, no real input for 60 s), but only an explicit attach resumes: a command's attach-first must refuse
    $c = VC "click with the gate open (CLI)" @("click", "--pid", "$($t.Pid)", "90", "90")
    $st = (VC "status" @("status", "--pid", "$($t.Pid)")).Text
    Check "fg-guard" "auto-detached and the attach gate open: a CLI command is refused with an auto-detached message that names attach, the session stays auto-detached (no silent re-attach)" ($c.Code -ne 0 -and $c.Text -match "^auto-detached" -and $c.Text -match "attach" -and (Field $st "state") -eq "auto-detached") "$($c.Text) | $st"
    $a = Attach $t
    Check "fg-guard" "foreground elsewhere and no real input for 60 s: attach allowed" ($a.Code -eq 0) $a.Text
    # A taskbar / task-switcher switch
    Raw $t.Pid "_sim clear=1 fg=$($o.Hwnd) fire=1" | Out-Null
    Raw $t.Pid "_sim fg=$($t.Hwnd) alt=1 fire=1" | Out-Null
    Start-Sleep -Milliseconds 300
    $st = (VC "status" @("status", "--pid", "$($t.Pid)")).Text
    Check "fg-guard" "Alt / Win / Tab really down at the foreground event: auto-detach" ((Field $st "state") -eq "auto-detached" -and (Field $st "reason") -eq "human") $st
    KillT $t; KillT $o
}

# ---- input-filter: what the input filter sees of posted messages (measurement) ------------------------------------------------------
if (Want "input-filter") {
    $t = NewTarget @() "input-filter"
    Attach $t | Out-Null
    VC "click" @("click", "--pid", "$($t.Pid)", "90", "90") | Out-Null
    VC "drag" @("drag", "--pid", "$($t.Pid)", "90", "90", "200", "90", "--steps", "6") | Out-Null
    VC "type" @("type", "--pid", "$($t.Pid)", "abc", "--any-focus") | Out-Null
    $s = Raw $t.Pid "_stats"
    $hw = Field $s.Text "src-hw"; $po = Field $s.Text "src-posted"; $unk = Field $s.Text "src-unknown"; $inj = Field $s.Text "src-injected"
    Info "input-filter" "posted clicks / moves / keys seen by the WH_GETMESSAGE filter: hardware=$hw posted=$po injected=$inj unknown=$unk (posted messages are NOT classified as hardware: $($hw -eq '0'))"
    Check "input-filter" "none of our posts is classified as injected / system input either (only IMO_UNAVAILABLE passes the filter)" ((Field $s.Text "src-injected") -eq "0" -and (Field $s.Text "src-system") -eq "0") $s.Text
    Check "input-filter" "no posted message was classified as real hardware input (the filter never discards or auto-detaches on our own posts)" ($hw -eq "0") $s.Text
    $st = (VC "status" @("status", "--pid", "$($t.Pid)")).Text
    Check "input-filter" "still attached after posted input" ((Field $st "state") -eq "attached") $st
    KillT $t
}

# ---- virtual-focus: virtual foreground / focus ------------------------------------------------------------------------------------
if (Want "virtual-focus") {
    $t = NewTarget @() "virtual-focus"
    Attach $t | Out-Null
    function KeyTo($t, [string]$key) { VC "key $key" @("key", "--pid", "$($t.Pid)", $key) | Out-Null; Start-Sleep -Milliseconds 200 }
    VC "show modeless" @("menu", "--pid", "$($t.Pid)", "File>Modeless dialog show") | Out-Null; Start-Sleep -Milliseconds 500
    KeyTo $t "x"
    VC "hide modeless" @("menu", "--pid", "$($t.Pid)", "File>Modeless dialog hide") | Out-Null; Start-Sleep -Milliseconds 300
    KeyTo $t "y"
    VC "show modeless again" @("menu", "--pid", "$($t.Pid)", "File>Modeless dialog show") | Out-Null; Start-Sleep -Milliseconds 500
    KeyTo $t "z"
    $log = TLog $t
    $kx = @($log | ? { $_ -match "dlg .* WM_KEYDOWN wp=0x58" }).Count; $ky = @($log | ? { $_ -match "main WM_KEYDOWN wp=0x59" }).Count; $kz = @($log | ? { $_ -match "dlg .* WM_KEYDOWN wp=0x5a" }).Count
    Check "virtual-focus" "modeless dialog shown: its keys; hidden: the keys go back to the main window; shown again: to the dialog again" ($kx -ge 1 -and $ky -ge 1 -and $kz -ge 1) "x->dlg=$kx y->main=$ky z->dlg=$kz"
    VC "hide modeless" @("menu", "--pid", "$($t.Pid)", "File>Modeless dialog hide") | Out-Null
    VC "modal unowned" @("menu", "--pid", "$($t.Pid)", "File>Modal unowned") | Out-Null; Start-Sleep -Milliseconds 1200
    KeyTo $t "enter"; Start-Sleep -Milliseconds 500
    Check "virtual-focus" "a modal dialog that is not owned by the anchor takes the Enter (result=1)" (@(TLog $t | ? { $_ -match "unowned modal result=1" }).Count -eq 1)
    VC "modal nested" @("menu", "--pid", "$($t.Pid)", "File>Modal nested") | Out-Null; Start-Sleep -Milliseconds 2000
    KeyTo $t "enter"; Start-Sleep -Milliseconds 600; KeyTo $t "enter"; Start-Sleep -Milliseconds 600
    $log = TLog $t
    Check "virtual-focus" "nested modals: the first Enter closes the inner one, the second the outer one" (@($log | ? { $_ -match "inner modal result=1" }).Count -eq 1 -and @($log | ? { $_ -match "outer modal result=1" }).Count -eq 1) (($log | ? { $_ -match "modal result" }) -join " | ")
    # The focus fight
    VC "focus fight on" @("menu", "--pid", "$($t.Pid)", "File>Focus fight toggle") | Out-Null; Start-Sleep -Milliseconds 300
    VC "click the button (moves the focus away from the edit)" @("click", "--pid", "$($t.Pid)", "370", "23") | Out-Null; Start-Sleep -Milliseconds 500
    $st = (VC "status" @("status", "--pid", "$($t.Pid)")).Text
    $editHwnd = [regex]::Match((TLog $t | ? { $_ -match "main hwnd=" } | Select-Object -First 1), "edit=(\w+)").Groups[1].Value
    $focus = Field $st "focus"
    Check "virtual-focus" "a KILLFOCUS handler that calls SetFocus: no loop, the focus ends where the handler put it (the edit)" ((@(TLog $t | ? { $_ -match "edit WM_KILLFOCUS" }).Count -ge 1) -and $focus -and ($focus.ToUpper() -match $editHwnd.ToUpper().TrimStart("0"))) "focus=$focus edit=$editHwnd"
    KillT $t
}

# ---- dpi: DPI views ---------------------------------------------------------------------------------------------------------
if (Want "dpi") {
    foreach ($mode in @("unaware", "system", "pmv2")) {
        $t = NewTarget @("--dpi", $mode, "--mixed") "d-$mode"
        # calibration, read-only: the real cursor in each awareness context, from the target's own threads, against _conv
        $a = Attach $t
        VC "detach" @("detach", "--pid", "$($t.Pid)") | Out-Null
        [void][K]::PostMessageW([IntPtr][int64]$t.Hwnd, 0x111, [IntPtr]225, [IntPtr]::Zero)   # WM_COMMAND ID_DPI_PROBE: the real values, DLL passing through
        Start-Sleep -Milliseconds 600
        $pm2 = [regex]::Match((TLog $t | ? { $_ -match "dpi-probe switch-pmv2 " } | Select-Object -Last 1), "GetCursorPos=(-?\d+),(-?\d+)")
        if (-not $pm2.Success) { Info "dpi" "no probe for $mode"; KillT $t; continue }
        $x = $pm2.Groups[1].Value; $y = $pm2.Groups[2].Value; $cur = "$x,$y"   # the target's own per-monitor reading of the real cursor, taken in the same handler
        foreach ($ctx in @("unaware", "system")) {
            $c = Raw $t.Pid "_conv $x $y ctx=$ctx"
            $view = [regex]::Match($c.Text, "view=(-?\d+),(-?\d+)")
            $probe = @(TLog $t | ? { $_ -match "dpi-probe switch-$ctx " } | Select-Object -Last 1)
            $pm = [regex]::Match(($probe -join ""), "GetCursorPos=(-?\d+),(-?\d+)")
            if ($pm.Success -and $view.Success) {
                $dx = [math]::Abs([int]$pm.Groups[1].Value - [int]$view.Groups[1].Value); $dy = [math]::Abs([int]$pm.Groups[2].Value - [int]$view.Groups[2].Value)
                Check "dpi" "target process $mode, real cursor at ${cur}; _conv ctx=$ctx matches the system's own GetCursorPos of a $ctx thread (+-2 px; the human may have moved the cursor)" ($dx -le 2 -and $dy -le 2) "conv=$($view.Value) system=$($pm.Value)"
            } else { Info "dpi" "no comparable probe for $mode/$ctx" }
            $back = [regex]::Match($c.Text, "back=(-?\d+),(-?\d+)")
            if ($back.Success) { Check "dpi" "round trip $ctx within 1 view pixel" ([math]::Abs([int]$back.Groups[1].Value - [int]$x) -le 2 -and [math]::Abs([int]$back.Groups[2].Value - [int]$y) -le 2) $c.Text }
        }
        KillT $t
    }
    # Attached, a click into the window of the UNAWARE thread (the process itself is per-monitor aware)
    $t = NewTarget @("--mixed") "dpi-mixed"
    $mixedHwnd = ""
    for ($i = 0; $i -lt 20 -and -not $mixedHwnd; $i++) { $m = [regex]::Match((TLog $t | ? { $_ -match "mixed window" } | Select-Object -First 1), "mixed window (\w+)"); if ($m.Success) { $mixedHwnd = $m.Groups[1].Value } else { Start-Sleep -Milliseconds 200 } }
    $mh = "0x$mixedHwnd"
    Attach $t @() | Out-Null
    VC "set main = the mixed window" @("raw", "--pid", "$($t.Pid)", "set", "main=$mh") | Out-Null
    AvoidedNotCovered "dpi"
    foreach ($pos in @(,@(($PosX + 120), ($PosY + 120)) + @(OtherMonPos))) {   # the test monitor, then each other monitor test windows may use (read now)
        Assert-MoveOffAvoided ([IntPtr][int64]$mh) $pos[0] $pos[1] "D: the mixed window"
        [void][K]::SetWindowPos([IntPtr][int64]$mh, [IntPtr]::Zero, $pos[0], $pos[1], 0, 0, 0x0001 -bor 0x0004 -bor 0x0010)
        Start-Sleep -Milliseconds 700
        # calibration: the unaware thread's own GetWindowRect against the conversion applied to the physical rectangle
        [void][K]::PostMessageW([IntPtr][int64]$mh, 0x0402, [IntPtr]::Zero, [IntPtr]::Zero)   # WM_USER+2
        Start-Sleep -Milliseconds 300
        $pr = New-Object K+RECT; [void][K]::GetWindowRect([IntPtr][int64]$mh, [ref]$pr)
        $c1 = Raw $t.Pid "_conv $($pr.L) $($pr.T) ctx=unaware"; $c2 = Raw $t.Pid "_conv $($pr.R) $($pr.B) ctx=unaware"
        $vl = [regex]::Match((TLog $t | ? { $_ -match "mixed rect view=" } | Select-Object -Last 1), "view=(-?\d+),(-?\d+),(-?\d+),(-?\d+)")
        $v1 = [regex]::Match($c1.Text, "view=(-?\d+),(-?\d+)"); $v2 = [regex]::Match($c2.Text, "view=(-?\d+),(-?\d+)")
        if ($vl.Success -and $v1.Success -and $v2.Success) {
            $d = @([math]::Abs([int]$vl.Groups[1].Value - [int]$v1.Groups[1].Value), [math]::Abs([int]$vl.Groups[2].Value - [int]$v1.Groups[2].Value), [math]::Abs([int]$vl.Groups[3].Value - [int]$v2.Groups[1].Value), [math]::Abs([int]$vl.Groups[4].Value - [int]$v2.Groups[2].Value))
            Check "dpi" "window at physical $($pr.L),$($pr.T),$($pr.R),$($pr.B): _conv ctx=unaware of its corners equals the unaware thread's own GetWindowRect (+-2 px)" (($d | Measure-Object -Maximum).Maximum -le 2) "system view=$($vl.Value) conv=$($v1.Groups[1].Value),$($v1.Groups[2].Value) / $($v2.Groups[1].Value),$($v2.Groups[2].Value)"
        } else { Info "dpi" "no rect calibration at $pos" }
        VC "click into the unaware thread's window" @("click", "--pid", "$($t.Pid)", "--hwnd", $mh, "60", "50") | Out-Null
        Start-Sleep -Milliseconds 500
    }
    $ml = @(TLog $t | ? { $_ -match "mixed msg=0x201" })
    foreach ($line in $ml) {
        $m = [regex]::Match($line, "lParam=(-?\d+),(-?\d+) GetCursorPos=(-?\d+),(-?\d+) ScreenToClient\(GetCursorPos\)=(-?\d+),(-?\d+)")
        if ($m.Success) { Check "dpi" "posted lParam equals ScreenToClient(GetCursorPos) in the window's own (unaware) view" ([math]::Abs([int]$m.Groups[1].Value - [int]$m.Groups[5].Value) -le 1 -and [math]::Abs([int]$m.Groups[2].Value - [int]$m.Groups[6].Value) -le 1) $line }
    }
    $rt = @(TLog $t | ? { $_ -match "mixed SetCursorPos" })
    foreach ($line in $rt) {
        $m = [regex]::Match($line, "SetCursorPos\((-?\d+),(-?\d+)\) -> GetCursorPos=(-?\d+),(-?\d+)")
        if ($m.Success) { Check "dpi" "SetCursorPos / GetCursorPos round trip on the unaware thread within 1 px" ([math]::Abs([int]$m.Groups[1].Value - [int]$m.Groups[3].Value) -le 1 -and [math]::Abs([int]$m.Groups[2].Value - [int]$m.Groups[4].Value) -le 1) $line }
    }
    if ($ml.Count -eq 0) { Check "dpi" "the mixed window received the clicks" $false "no mixed msg lines" }
    KillT $t
}

# ---- maximise: no real maximise while attached ---------------------------------------------------------------------------------------
if (Want "maximise") {
    $t = NewTarget @() "m"
    Attach $t | Out-Null
    foreach ($item in @("Maximize (ShowWindow)", "Maximize (ShowWindowAsync)", "Maximize (SetWindowPlacement)", "Restore (ShowWindow)")) {
        VC "menu $item" @("menu", "--pid", "$($t.Pid)", "File>$item") | Out-Null; Start-Sleep -Milliseconds 800
    }
    $log = TLog $t
    $z = @($log | ? { $_ -match "zoomed=" })
    Info "maximise" (($z) -join " | ")
    Check "maximise" "ShowWindow(SW_MAXIMIZE) answers IsZoomed=1 while attached, SW_RESTORE gives it back (IsZoomed=0)" (($z | ? { $_ -match "SW_MAXIMIZE\) zoomed=1" }).Count -eq 1 -and ($z | ? { $_ -match "SW_RESTORE\) zoomed=0" }).Count -eq 1)
    Check "maximise" "no WM_ACTIVATE (the maximise never activated the window)" (@($log | ? { $_ -match "main WM_ACTIVATE" }).Count -eq 0) (($log | ? { $_ -match "main WM_ACTIVATE" }) -join " | ")
    KillT $t
}

# ---- parking and other session edges ---------------------------------------------------------------------------------------------------------
if (Want "park-return") {   # parking: windows born off-screen come back; cross-DPI parking: size and position survive park + detach
    AvoidedNotCovered "park-return"
    foreach ($pos in @(,@($PosX, $PosY) + @(OtherMonPos))) {   # the test monitor, then each other monitor test windows may use (read now)
        $t = NewTarget @("--pos", "$($pos[0])", "$($pos[1])") "park-return-$($pos[0])"
        $hw = [IntPtr][int64]$t.Hwnd
        $r0 = New-Object K+RECT; [void][K]::GetWindowRect($hw, [ref]$r0)
        $a = Attach $t @("--experimental-park")
        Start-Sleep -Milliseconds 700
        VC "owner dialog" @("menu", "--pid", "$($t.Pid)", "File>Owner dialog") | Out-Null
        VC "modal dialog (MessageBox centred on the parked owner)" @("menu", "--pid", "$($t.Pid)", "File>Modal dialog") | Out-Null
        Start-Sleep -Milliseconds 1200
        $vd = VDesk $t
        $parked = @(Wins $t.Pid)
        $shot = VC "shot while parked" @("shot", "--pid", "$($t.Pid)", "--out", (Join-Path $Out "p1-$($pos[0])-parked.png"))
        $pr = New-Object K+RECT; [void][K]::GetWindowRect($hw, [ref]$pr)
        Check "park-return" "at $($pos[0]),$($pos[1]): every visible window of the app is right of the virtual desktop while parked ($($parked.Count) windows)" (@($parked | ? { $_.L -lt $vd.R }).Count -eq 0 -and $parked.Count -ge 3) (($parked | % { "$($_.Cls)@$($_.L),$($_.T)" }) -join " ")
        Check "park-return" "parking keeps the window size on the monitor it came from (no WM_DPICHANGED resize while off-screen)" (($pr.R - $pr.L) -eq ($r0.R - $r0.L) -and ($pr.B - $pr.T) -eq ($r0.B - $r0.T)) "before $($r0.R - $r0.L)x$($r0.B - $r0.T) parked $($pr.R - $pr.L)x$($pr.B - $pr.T)"
        $sz = [regex]::Match($shot.Text, "size=(\d+)x(\d+)")
        Check "park-return" "shot of the parked window works (WGC) and has about the window's size" ($sz.Success -and [math]::Abs([int]$sz.Groups[1].Value - ($r0.R - $r0.L)) -le 40) $shot.Text
        VC "detach" @("detach", "--pid", "$($t.Pid)") | Out-Null
        Start-Sleep -Milliseconds 900
        $after = @(Wins $t.Pid)
        $off = @($after | ? { $_.R -le $vd.L -or $_.L -ge $vd.R -or $_.B -le $vd.T -or $_.T -ge $vd.B })
        Check "park-return" "after detach no visible window of the app is left outside the desktop (the dialogs born parked are back)" ($off.Count -eq 0 -and $after.Count -ge 3) ("windows=$($after.Count) outside=$($off.Count) " + (($after | % { "$($_.Cls)@$($_.L),$($_.T)" }) -join " "))
        $r1 = New-Object K+RECT; [void][K]::GetWindowRect($hw, [ref]$r1)
        Check "park-return" "the main window is exactly where it was (rect and size)" ($r1.L -eq $r0.L -and $r1.T -eq $r0.T -and $r1.R -eq $r0.R -and $r1.B -eq $r0.B) "before $($r0.L),$($r0.T),$($r0.R),$($r0.B) after $($r1.L),$($r1.T),$($r1.R),$($r1.B)"
        KillT $t
    }
}

if (Want "park-popup") {   # parked: a popup menu sits on its parked owner and shows in `shot`; maximise stays off-screen
    $t = NewTarget @() "park-popup"
    $hw = [IntPtr][int64]$t.Hwnd
    $r0 = New-Object K+RECT; [void][K]::GetWindowRect($hw, [ref]$r0)
    Attach $t @("--experimental-park") | Out-Null
    Start-Sleep -Milliseconds 700
    $vd = VDesk $t
    $mainP = New-Object K+RECT; [void][K]::GetWindowRect($hw, [ref]$mainP)
    VC "right click the track (native popup menu)" @("rclick", "--pid", "$($t.Pid)", "90", "90") | Out-Null
    $seen = $false; $menuOn = $false; $menuAt = ""
    for ($i = 0; $i -lt 10; $i++) {   # the system may clamp the menu onto a monitor first: it must end up on the parked owner
        Start-Sleep -Milliseconds 150
        $m = @(Wins $t.Pid | ? { $_.Cls -eq "#32768" })
        if ($m.Count) { $seen = $true; $menuAt = "$($m[0].L),$($m[0].T),$($m[0].R),$($m[0].B)"; $menuOn = ($m[0].R -gt $vd.L -and $m[0].L -lt $vd.R) }
    }
    $mm = @(Wins $t.Pid | ? { $_.Cls -eq "#32768" })
    $onOwner = $mm.Count -gt 0 -and $mm[0].L -ge $mainP.L -and $mm[0].L -le $mainP.R -and $mm[0].T -ge $mainP.T -and $mm[0].T -le $mainP.B
    $shot = VC "shot with the menu open" @("shot", "--pid", "$($t.Pid)", "--out", (Join-Path $Out "p2-menu.png"))
    Check "park-popup" "popup menu while parked: seen, settled inside the parked owner's rectangle (not on a monitor, not far away)" ($seen -and $onOwner) "menu=$menuAt owner=$($mainP.L),$($mainP.T),$($mainP.R),$($mainP.B)"
    Check "park-popup" "`shot` composes the menu into the picture" ($shot.Text -match "\+window:") $shot.Text
    VC "esc" @("key", "--pid", "$($t.Pid)", "esc") | Out-Null; Start-Sleep -Milliseconds 400
    # maximise while parked: the window must never touch a monitor
    VC "maximise" @("menu", "--pid", "$($t.Pid)", "File>Maximize (ShowWindow)") | Out-Null
    $touched = $false
    for ($i = 0; $i -lt 12; $i++) { Start-Sleep -Milliseconds 60; $w = @(Wins $t.Pid | ? { $_.Cls -eq "VCTestMain" }); if ($w.Count -and $w[0].L -lt $vd.R) { $touched = $true } }
    $rm = New-Object K+RECT; [void][K]::GetWindowRect($hw, [ref]$rm)
    Check "park-popup" "maximise while parked: the window grows to a work area but stays right of the desktop (never on a monitor)" (-not $touched -and $rm.L -ge $vd.R -and ($rm.R - $rm.L) -gt ($r0.R - $r0.L)) "parked-maximised $($rm.L),$($rm.T),$($rm.R),$($rm.B) touched-a-monitor=$touched"
    VC "detach" @("detach", "--pid", "$($t.Pid)") | Out-Null; Start-Sleep -Milliseconds 800
    $r1 = New-Object K+RECT; [void][K]::GetWindowRect($hw, [ref]$r1)
    Check "park-popup" "detach: the main window is back at its original rectangle" ($r1.L -eq $r0.L -and $r1.T -eq $r0.T -and $r1.R -eq $r0.R -and $r1.B -eq $r0.B) "before $($r0.L),$($r0.T),$($r0.R),$($r0.B) after $($r1.L),$($r1.T),$($r1.R),$($r1.B)"
    KillT $t
}

# bounded vcursor call: a hung command is a result, not a hung test
function VCT([string]$what, [string[]]$a, [int]$ms = 8000) {
    $so = Join-Path $Out "vct.out"; $se = Join-Path $Out "vct.err"
    foreach ($f in $so, $se) { if (Test-Path $f) { Remove-Item $f } }
    $q = ($a | % { if ($_ -match '\s') { '"' + $_ + '"' } else { $_ } }) -join " "
    $sw = [Diagnostics.Stopwatch]::StartNew()
    $p = Start-Process $v -ArgumentList $q -PassThru -NoNewWindow -RedirectStandardOutput $so -RedirectStandardError $se
    $null = $p.Handle   # keeps the exit code readable after WaitForExit(ms)
    $done = $p.WaitForExit($ms)
    $el = [int]$sw.ElapsedMilliseconds
    if (-not $done) { Stop-Process -Id $p.Id -Force -ErrorAction SilentlyContinue; L "[$what] vcursor $q -> TIMEOUT after $el ms"; return [pscustomobject]@{ Code = -1; Text = "TIMEOUT"; Ms = $el } }
    $t = ((@(Get-Content $so -ErrorAction SilentlyContinue) + @(Get-Content $se -ErrorAction SilentlyContinue)) -join " ").Trim()
    L "[$what] vcursor $q -> exit $($p.ExitCode) in $el ms : $t"
    return [pscustomobject]@{ Code = $p.ExitCode; Text = $t; Ms = $el }
}

if (Want "park-busy") {   # an app thread that is busy (not pumping) longer than a park tick, shows an on-monitor window while parked and closes it
    $cycles = 6
    $t = NewTarget @() "park-busy"
    $slow = 0; $hung = 0; $maxMs = 0
    for ($i = 1; $i -le $cycles; $i++) {
        $r = VCT "attach park" @("attach", "--pid", "$($t.Pid)", "--name", "park-busy", "--no-overlay", "--experimental-park") 10000
        if ($r.Code -eq -1) { $hung++ }; $maxMs = [math]::Max($maxMs, $r.Ms)
        Start-Sleep -Milliseconds 80
        VCT "stress" @("menu", "--pid", "$($t.Pid)", "File>Stress close (busy window)") 10000 | Out-Null
        Start-Sleep -Milliseconds (40 * $i)   # the target is busy for 400 ms from here: park ticks, status, detach and attach run inside that time
        foreach ($c in @(@("status", "--pid", "$($t.Pid)"), @("detach", "--pid", "$($t.Pid)"), @("attach", "--pid", "$($t.Pid)", "--name", "park-busy", "--no-overlay", "--experimental-park"), @("status", "--pid", "$($t.Pid)"))) {
            $r = VCT "during busy" $c 10000
            if ($r.Code -eq -1) { $hung++ }; $maxMs = [math]::Max($maxMs, $r.Ms)
        }
        for ($k = 0; $k -lt 60 -and (@(TLog $t | ? { $_ -match "stress window closed" }).Count -lt $i); $k++) { Start-Sleep -Milliseconds 100 }
        $r = VCT "detach" @("detach", "--pid", "$($t.Pid)") 10000
        if ($r.Code -eq -1) { $hung++ }; $maxMs = [math]::Max($maxMs, $r.Ms)
    }
    $closed = @(TLog $t | ? { $_ -match "stress window closed alive=0" }).Count
    Check "park-busy" "$cycles x (attach --experimental-park, busy window closed by SendMessage while status / detach / attach run): every command returned in time (slowest $maxMs ms), none hung" ($hung -eq 0 -and $maxMs -lt 6000) "failed-or-timed-out=$hung slowest=$maxMs ms"
    Check "park-busy" "the busy window was closed every time (the app thread was never stuck in the DLL)" ($closed -eq $cycles) "closed=$closed of $cycles"
    $r = VCT "attach" @("attach", "--pid", "$($t.Pid)", "--name", "park-busy", "--no-overlay") 10000
    $before = @(TLog $t | ? { $_ -match "track WM_LBUTTONDOWN" }).Count
    VCT "click" @("click", "--pid", "$($t.Pid)", "90", "90") 10000 | Out-Null
    Start-Sleep -Milliseconds 300
    $after = @(TLog $t | ? { $_ -match "track WM_LBUTTONDOWN" }).Count
    Check "park-busy" "the target still pumps and answers input afterwards" ($after -eq $before + 1) "clicks before=$before after=$after"
    VCT "detach" @("detach", "--pid", "$($t.Pid)") 10000 | Out-Null
    $vd = VDesk $t
    $w = @(Wins $t.Pid)
    Check "park-busy" "after the last detach the app's windows are on the desktop" (@($w | ? { $_.L -ge $vd.R }).Count -eq 0) (($w | % { "$($_.Cls)@$($_.L),$($_.T)" }) -join " ")
    KillT $t
}

if (Want "attach-fg-race") {   # attach while the app gets the real foreground between the gate and the state change
    $t = NewTarget @() "attach-fg-race"; $o = NewTarget @("--pos", "$($PosX + 40)", "$($PosY + 40)") "attach-fg-race-other"
    Attach $t | Out-Null; VC "detach" @("detach", "--pid", "$($t.Pid)") | Out-Null
    Raw $t.Pid "_sim clear=1 fg=$($o.Hwnd) fire=1" | Out-Null
    Raw $t.Pid "_sim fg=$($o.Hwnd) latefg=$($t.Hwnd)" | Out-Null
    $a = Attach $t
    $sim = Raw $t.Pid "_sim"
    $st = (VC "status" @("status", "--pid", "$($t.Pid)")).Text
    Check "attach-fg-race" "the app owns the real foreground right after the state became Attached: given back at once (no silent attached-but-foreground)" ($a.Code -eq 0 -and (Field $st "state") -eq "attached" -and $sim.Text -match "giveback-calls=1" -and (Field $st "fg-restored") -eq "1") "$($a.Text) | $($sim.Text) | $st"
    VC "detach" @("detach", "--pid", "$($t.Pid)") | Out-Null
    Raw $t.Pid "_sim clear=1 fg=$($o.Hwnd) fire=1" | Out-Null
    Raw $t.Pid "_sim fg=$($o.Hwnd) latefg=$($t.Hwnd) btn=L over=own" | Out-Null
    $a = Attach $t
    $st = (VC "status" @("status", "--pid", "$($t.Pid)")).Text
    Check "attach-fg-race" "...and when a real button is down over it at that moment: the attach is refused as human (auto-detached)" ($a.Code -ne 0 -and (Field $st "state") -eq "auto-detached") "$($a.Text) | $st"
    KillT $t; KillT $o
}

if (Want "contested") {   # Contested still classifies the human and still times out
    $t = NewTarget @() "contested"; $o = NewTarget @("--pos", "$($PosX + 40)", "$($PosY + 40)") "contested-other"
    Attach $t @("--idle", "20") | Out-Null
    Raw $t.Pid "_sim clear=1 fg=$($o.Hwnd) fire=1" | Out-Null
    Raw $t.Pid "_sim fg=$($t.Hwnd) fire=1 repeat=40" | Out-Null
    $st = (VC "status" @("status", "--pid", "$($t.Pid)")).Text
    Check "contested" "flood: contested" ((Field $st "state") -eq "contested") $st
    Raw $t.Pid "_sim clear=1 fg=$($t.Hwnd) alt=1 fire=1" | Out-Null
    Start-Sleep -Milliseconds 400
    $st = (VC "status" @("status", "--pid", "$($t.Pid)")).Text
    Check "contested" "Alt/Win/Tab while contested: auto-detached (human) instead of being bounced forever" ((Field $st "state") -eq "auto-detached" -and (Field $st "reason") -eq "human") $st
    Raw $t.Pid "_sim clear=1 fg=$($o.Hwnd) lastinput=60000" | Out-Null
    Attach $t @("--idle", "3") | Out-Null
    Raw $t.Pid "_sim clear=1 fg=$($o.Hwnd) fire=1" | Out-Null
    Raw $t.Pid "_sim fg=$($t.Hwnd) fire=1 repeat=40" | Out-Null
    Start-Sleep -Seconds 6
    $st = (VC "status" @("status", "--pid", "$($t.Pid)")).Text
    Check "contested" "the controller is gone while contested: the idle timeout ends it (state=detached reason=idle)" ((Field $st "state") -eq "detached" -and (Field $st "reason") -eq "idle") $st
    KillT $t; KillT $o
}

if (Want "switch-up") {   # taskbar / Alt+Tab: the key or button is up again when the async event arrives
    $t = NewTarget @() "switch-up"; $o = NewTarget @("--pos", "$($PosX + 40)", "$($PosY + 40)") "switch-up-other"
    Attach $t | Out-Null
    foreach ($case in @(
        @("task switcher was the previous foreground window", "cls=XamlExplorerHostIslandWindow", "", $true),
        @("taskbar was the previous foreground window", "cls=Shell_TrayWnd", "", $true),
        @("a real click landed on the taskbar 200 ms ago, button already up", "cls=Chrome_WidgetWin_1", "over=taskbar clickago=200", $true),
        @("a real click landed on a taskbar thumbnail 500 ms ago", "cls=Chrome_WidgetWin_1", "over=foreign clickago=500", $true),
        @("fast Alt+Tab without switcher UI: the switch keys were down 150 ms ago", "cls=Chrome_WidgetWin_1", "swago=150", $true),
        @("Win+digit: Win was down 300 ms ago", "cls=none", "swago=300", $true),
        @("control: previous foreground was an ordinary window", "cls=Chrome_WidgetWin_1", "", $false),
        @("control: the click on the taskbar was 5 s ago", "cls=none", "over=taskbar clickago=5000", $false),
        @("control: cursor resting over the taskbar, he types elsewhere (real input 100 ms ago, no click, no switch keys), the app activates itself", "cls=Chrome_WidgetWin_1", "over=taskbar inputago=100", $false),
        @("control: same, previous foreground unknown", "cls=none", "over=taskbar inputago=50", $false))) {
        Raw $t.Pid "_sim clear=1 $($case[1]) fg=$($o.Hwnd) fire=1" | Out-Null
        Raw $t.Pid "_sim $($case[2]) fg=$($t.Hwnd) fire=1" | Out-Null
        Start-Sleep -Milliseconds 400
        $st = (VC "status" @("status", "--pid", "$($t.Pid)")).Text
        $human = (Field $st "state") -eq "auto-detached" -and (Field $st "reason") -eq "human"
        Check "switch-up" "$($case[0]): $(if ($case[3]) { 'auto-detach (human)' } else { 'not human, given back' })" ($human -eq $case[3]) $st
        Raw $t.Pid "_sim clear=1 fg=$($o.Hwnd) lastinput=60000" | Out-Null
        if ($human) { Attach $t | Out-Null }
    }
    $u = Raw $t.Pid "_unit"
    Check "switch-up" "classifier and origin unit tests (taskbar up-after-release timing, switcher, message origins)" ($u.Text -match "unit (\d+)/(\d+)$" -and $Matches[1] -eq $Matches[2]) $u.Text
    Info "switch-up" "real Alt+Tab / taskbar click / thumbnail / Win+digit cannot be produced without real input: HUMAN checklist steps 2, 5, 7, 8, 9, look for 'auto-detach signal=c details: down= where= alt= clickAgo= swKeyAgo= prev=...' in %TEMP%\vcursor-dll-<pid>.log"
    KillT $t; KillT $o
}

if (Want "maximise-ends") {   # virtual maximise does not outlive the session
    $t = NewTarget @() "maximise-ends"
    $hw = [IntPtr][int64]$t.Hwnd
    $r0 = New-Object K+RECT; [void][K]::GetWindowRect($hw, [ref]$r0)
    Attach $t | Out-Null
    VC "maximise" @("menu", "--pid", "$($t.Pid)", "File>Maximize (ShowWindow)") | Out-Null; Start-Sleep -Milliseconds 800
    $rm = New-Object K+RECT; [void][K]::GetWindowRect($hw, [ref]$rm)
    Check "maximise-ends" "attached: the window is work-area sized" ((($rm.R - $rm.L) -gt ($r0.R - $r0.L)) -and (@(TLog $t | ? { $_ -match "zoomed=1" }).Count -ge 1)) "before $($r0.R - $r0.L)x$($r0.B - $r0.T) maximised $($rm.R - $rm.L)x$($rm.B - $rm.T)"
    VC "detach" @("detach", "--pid", "$($t.Pid)") | Out-Null; Start-Sleep -Milliseconds 700
    $r1 = New-Object K+RECT; [void][K]::GetWindowRect($hw, [ref]$r1)
    Check "maximise-ends" "after detach the window is back at its normal rectangle (decision: restored, not left at work-area size; not really maximised)" ($r1.L -eq $r0.L -and $r1.T -eq $r0.T -and $r1.R -eq $r0.R -and $r1.B -eq $r0.B -and -not [PW]::IsZoomed($hw)) "before $($r0.L),$($r0.T),$($r0.R),$($r0.B) after $($r1.L),$($r1.T),$($r1.R),$($r1.B)"
    Attach $t | Out-Null
    VC "log state" @("menu", "--pid", "$($t.Pid)", "File>Log state") | Out-Null; Start-Sleep -Milliseconds 400
    $last = (TLog $t | ? { $_ -match " state fg=" } | Select-Object -Last 1)
    Check "maximise-ends" "re-attach: IsZoomed answers 0 (no stale entry)" ($last -match "zoomed=0") $last
    KillT $t
}

if (Want "drain-char") {   # a character made behind the drain sentinel must not be handled in pass-through
    $t = NewTarget @() "drain-char"
    Attach $t | Out-Null
    VC "click the edit" @("click", "--pid", "$($t.Pid)", "100", "23") | Out-Null
    $typ = Start-Process $v -ArgumentList "type", "--pid", $t.Pid, ("x" * 200) -PassThru -WindowStyle Hidden
    Start-Sleep -Milliseconds 600
    VC "detach mid-type" @("detach", "--pid", "$($t.Pid)") | Out-Null
    $abortTick = [K]::GetTickCount64()
    [void]$typ.WaitForExit(15000); Start-Sleep -Milliseconds 500
    $late = @(TLog $t | ? { $_ -match "^(\d+) edit .* WM_CHAR" -and [uint64]$Matches[1] -gt $abortTick })
    $n = @(TLog $t | ? { $_ -match " edit .* WM_CHAR" }).Count
    Check "drain-char" "characters typed before the abort arrive ($n), none is handled after the drain finished" ($n -ge 3 -and $late.Count -eq 0) "late=$($late.Count)"
    KillT $t
}

function DllLog($t) { $p = Join-Path $env:TEMP "vcursor-dll-$($t.Pid).log"; if (Test-Path $p) { return @(Get-Content $p) } else { return @() } }

if (Want "park-scope") {   # park scope: minimised and cloaked windows are not ours to move
    $t = NewTarget @() "park-scope"
    $hw = [IntPtr][int64]$t.Hwnd
    [void][PW]::ShowWindow($hw, 7); Start-Sleep -Milliseconds 600   # SW_SHOWMINNOACTIVE
    $r0 = New-Object K+RECT; [void][K]::GetWindowRect($hw, [ref]$r0)
    Attach $t @("--experimental-park") | Out-Null; Start-Sleep -Milliseconds 600
    $rp = New-Object K+RECT; [void][K]::GetWindowRect($hw, [ref]$rp)
    VC "detach" @("detach", "--pid", "$($t.Pid)") | Out-Null; Start-Sleep -Milliseconds 700
    $r1 = New-Object K+RECT; [void][K]::GetWindowRect($hw, [ref]$r1)
    Check "park-scope" "a minimised window is neither parked nor, at detach, moved to the primary monitor (still iconic, same rectangle)" ([PW]::IsIconic($hw) -and $rp.L -eq $r0.L -and $r1.L -eq $r0.L -and $r1.T -eq $r0.T) "minimised $($r0.L),$($r0.T) parked $($rp.L),$($rp.T) detached $($r1.L),$($r1.T) iconic=$([PW]::IsIconic($hw))"
    Check "park-scope" "no 'moved to the primary monitor' in the DLL log" (@(DllLog $t | ? { $_ -match "moved to the primary monitor" }).Count -eq 0) ""
    KillT $t
    $t = NewTarget @() "park-scope-cloak"
    $hw = [IntPtr][int64]$t.Hwnd
    $r0 = New-Object K+RECT; [void][K]::GetWindowRect($hw, [ref]$r0)
    Attach $t | Out-Null
    VC "cloak" @("menu", "--pid", "$($t.Pid)", "File>Cloak toggle") | Out-Null; Start-Sleep -Milliseconds 500
    VC "detach" @("detach", "--pid", "$($t.Pid)") | Out-Null
    $cl = @(TLog $t | ? { $_ -match "cloak=1 hr=(0x[0-9a-f]+)" } | Select-Object -Last 1)
    if ($cl.Count -and $cl[0] -match "hr=0x0$") {
        Attach $t @("--experimental-park") | Out-Null; Start-Sleep -Milliseconds 600
        $rp = New-Object K+RECT; [void][K]::GetWindowRect($hw, [ref]$rp)
        VC "detach" @("detach", "--pid", "$($t.Pid)") | Out-Null; Start-Sleep -Milliseconds 700
        $r1 = New-Object K+RECT; [void][K]::GetWindowRect($hw, [ref]$r1)
        Check "park-scope" "a cloaked window is not parked and not moved at detach" ($rp.L -eq $r0.L -and $r1.L -eq $r0.L -and $r1.T -eq $r0.T) "before $($r0.L),$($r0.T) parked $($rp.L),$($rp.T) detached $($r1.L),$($r1.T)"
    } else { Info "park-scope" "cloaking the test window is not possible here ($($cl -join ' ')): cloaked case not run" }
    KillT $t
}

if (Want "park-once") {   # a window that is still on the desktop after one shift is parked once and restored exactly
    $t = NewTarget @() "park-once"
    $hw = [IntPtr][int64]$t.Hwnd
    Attach $t | Out-Null; $vd = VDesk $t; VC "detach" @("detach", "--pid", "$($t.Pid)") | Out-Null
    $w10 = New-Object K+RECT; [void][K]::GetWindowRect($hw, [ref]$w10); $w10w = $w10.R - $w10.L; $w10h = $w10.B - $w10.T
    $dx10 = $vd.R + 64 - $vd.L   # the one shift that parks it
    if (Test-RectOnAvoided ($vd.L - 600) 450 ($vd.L - 600 + $w10w) (450 + $w10h)) { Info "park-once" "not run: the leftmost monitor is avoided (policy monitors.keep_off), so a window 100 px inside the left edge of the desktop would be on it"; KillT $t }
    elseif (Test-RectOnAvoided ($vd.L - 600 + $dx10) 450 ($vd.L - 600 + $dx10 + $w10w) (450 + $w10h)) { Info "park-once" "not run: after the one shift that parks it the window still overlaps the desktop's right edge, which is an avoided monitor here (that is what this case checks; policy monitors.keep_off)"; KillT $t }
    else {
        Assert-MoveOffAvoided $hw ($vd.L - 600) 450 "the window to park once"
        [void][K]::SetWindowPos($hw, [IntPtr]::Zero, $vd.L - 600, 450, 0, 0, 0x0215)   # NOSIZE | NOZORDER | NOACTIVATE | NOOWNERZORDER: 600 px past the left edge, 100 px on it
        Start-Sleep -Milliseconds 300
        $r0 = New-Object K+RECT; [void][K]::GetWindowRect($hw, [ref]$r0)
        Attach $t @("--experimental-park") | Out-Null; Start-Sleep -Milliseconds 1200   # many worker ticks
        $rp = New-Object K+RECT; [void][K]::GetWindowRect($hw, [ref]$rp)
        $d = $vd.R + 64 - $vd.L
        Check "park-once" "parked exactly once however many ticks pass (left = left + DX)" ($rp.L -eq $r0.L + $d) "before $($r0.L) DX=$d parked $($rp.L)"
        VC "detach" @("detach", "--pid", "$($t.Pid)") | Out-Null; Start-Sleep -Milliseconds 700
        $r1 = New-Object K+RECT; [void][K]::GetWindowRect($hw, [ref]$r1)
        Check "park-once" "detach puts it back exactly where it was" ($r1.L -eq $r0.L -and $r1.T -eq $r0.T) "before $($r0.L),$($r0.T) after $($r1.L),$($r1.T)"
        KillT $t
    }
}

if (Want "drain-human") {   # the human shows up while a drain for another reason is waiting for a busy thread: it ends as human, no 'bug'
    $t = NewTarget @() "drain-human"
    Attach $t | Out-Null
    $bugs0 = @(DllLog $t | ? { $_ -match "\(bug\)" }).Count
    VCT "busy" @("menu", "--pid", "$($t.Pid)", "File>Stress close (busy window)") 10000 | Out-Null
    Start-Sleep -Milliseconds 60
    $dp = Start-Process $v -ArgumentList "detach", "--pid", $t.Pid -PassThru -WindowStyle Hidden
    Start-Sleep -Milliseconds 150
    Raw $t.Pid "_sim clear=1 fg=$($t.Hwnd) btn=L over=own fire=1" | Out-Null
    [void]$dp.WaitForExit(10000); Start-Sleep -Milliseconds 400
    $st = (VC "status" @("status", "--pid", "$($t.Pid)")).Text
    $log = DllLog $t
    Check "drain-human" "the drain that was waiting ends as auto-detached reason=human (escalated), not detached/cmd" ((Field $st "state") -eq "auto-detached" -and (Field $st "reason") -eq "human") $st
    Check "drain-human" "no 'word changed under the drain owner (bug)' in the DLL log; the escalation is logged" (@($log | ? { $_ -match "\(bug\)" }).Count -eq $bugs0 -and @($log | ? { $_ -match "drain escalated to human" }).Count -ge 1) (($log | ? { $_ -match "escalated|bug" }) -join " | ")
    $h = Field $st "human-at"
    Check "drain-human" "the human's time is set (human-at shows HH:MM:SS)" ($h -match "^\d\d:\d\d:\d\d$") "human-at=$h"
    KillT $t
}

if (Want "drain-sentinel") {   # the drain's sentinel goes to a window that exists
    $t = NewTarget @() "drain-sentinel"
    Attach $t | Out-Null
    VC "dialog" @("menu", "--pid", "$($t.Pid)", "File>Modeless dialog show") | Out-Null; Start-Sleep -Milliseconds 500
    VCT "busy (destroys the dialog when it is done)" @("menu", "--pid", "$($t.Pid)", "File>Stress close (busy window)") 10000 | Out-Null
    Start-Sleep -Milliseconds 60
    VC "key to the dialog" @("key", "--pid", "$($t.Pid)", "a") | Out-Null   # the last window we posted to is the dialog
    $dp = VCT "detach" @("detach", "--pid", "$($t.Pid)") 12000
    $log = DllLog $t
    Check "drain-sentinel" "detach finished with every sentinel retrieved (drained=all)" ($dp.Code -eq 0 -and $dp.Text -match "drained=all") $dp.Text
    Check "drain-sentinel" "the sentinel that was queued to the destroyed dialog was re-posted to another window of the thread" (@($log | ? { $_ -match "sentinel re-posted" }).Count -ge 1) (($log | ? { $_ -match "sentinel" } | Select-Object -Last 4) -join " | ")
    KillT $t
}

if (Want "attach-clean") {   # attach whose re-check ends in Contested leaves the session clean
    $t = NewTarget @() "attach-clean"; $o = NewTarget @("--pos", "$($PosX + 40)", "$($PosY + 40)") "attach-clean-other"
    Attach $t | Out-Null; VC "detach" @("detach", "--pid", "$($t.Pid)") | Out-Null
    Raw $t.Pid "_sim clear=1 fg=$($o.Hwnd) fire=1" | Out-Null
    Raw $t.Pid "_sim fg=$($o.Hwnd) latefg=$($t.Hwnd) failall=1" | Out-Null
    $a = Attach $t
    $st = (VC "status" @("status", "--pid", "$($t.Pid)")).Text
    Check "attach-clean" "the app owns the foreground right after the state change and the give-back fails: attach refused, session not virtual (detached), not contested" ($a.Code -ne 0 -and (Field $st "state") -ne "contested" -and (Field $st "active") -eq "0") "$($a.Text) | $st"
    Raw $t.Pid "_sim clear=1 fg=$($o.Hwnd) lastinput=60000" | Out-Null
    $a = Attach $t
    Check "attach-clean" "and the next attach works" ($a.Code -eq 0) $a.Text
    KillT $t; KillT $o
}

if (Want "close-cancel") {   # a close the app cancels must not flash the parked window onto the owner's screen
    $t = NewTarget @() "close-cancel"
    Attach $t @("--experimental-park") | Out-Null; $vd = VDesk $t
    VC "keep window" @("menu", "--pid", "$($t.Pid)", "File>Keep window (refuses to close)") | Out-Null; Start-Sleep -Milliseconds 700
    $kw = @(Wins $t.Pid | ? { $_.Cls -eq "VCTestKeep" })
    if (-not $kw.Count) { Check "close-cancel" "the window to close exists" $false "no VCTestKeep window" } else {
        $kh = [IntPtr][Convert]::ToInt64($kw[0].H, 16)
        $flash = 0
        [void][K]::PostMessageW($kh, 0x112, [IntPtr]0xF060, [IntPtr]::Zero)   # WM_SYSCOMMAND SC_CLOSE
        for ($i = 0; $i -lt 250; $i++) { $r = New-Object K+RECT; [void][K]::GetWindowRect($kh, [ref]$r); if ($r.L -lt $vd.R) { $flash++ }; Start-Sleep -Milliseconds 1 }
        $rr = New-Object K+RECT; [void][K]::GetWindowRect($kh, [ref]$rr)
        Check "close-cancel" "the app cancelled the close: the window never touched a monitor (0 of 250 samples) and is still parked" ($flash -eq 0 -and $rr.L -ge $vd.R -and @(TLog $t | ? { $_ -match "WM_CLOSE cancelled" }).Count -ge 1) "samples on a monitor=$flash now at $($rr.L),$($rr.T)"
    }
    VC "detach" @("detach", "--pid", "$($t.Pid)") | Out-Null
    KillT $t
}

if (Want "submenu") {   # a cascaded submenu sits beside its parent, not on top of it, and is parked
    $t = NewTarget @() "submenu"
    Attach $t @("--experimental-park") | Out-Null; $vd = VDesk $t
    VC "right click" @("rclick", "--pid", "$($t.Pid)", "90", "90") | Out-Null; Start-Sleep -Milliseconds 600
    $m1 = @(Wins $t.Pid | ? { $_.Cls -eq "#32768" })
    if ($m1.Count -ne 1) { Check "submenu" "the context menu is open (one #32768 window)" $false "found $($m1.Count)" } else {
        $itemH = ($m1[0].B - $m1[0].T - 6) / 3
        $x = $m1[0].L + 40; $y = [int]($m1[0].T + 3 + 2.5 * $itemH)   # the third item: the submenu
        VC "hover the submenu item" @("move", "--pid", "$($t.Pid)", "--screen", "$x", "$y") | Out-Null
        $two = $false
        for ($i = 0; $i -lt 20 -and -not $two; $i++) { Start-Sleep -Milliseconds 150; $two = (@(Wins $t.Pid | ? { $_.Cls -eq "#32768" }).Count -ge 2) }
        $ms = @(Wins $t.Pid | ? { $_.Cls -eq "#32768" })
        if (-not $two) { Info "submenu" "the submenu did not open from a posted hover here ($($ms.Count) menu windows): submenu placement not measured" } else {
            $p = $ms | Sort-Object L | Select-Object -First 1; $c = $ms | Sort-Object L | Select-Object -Last 1   # left one, right one (the system may open the submenu on either side)
            $overlap = [math]::Max(0, $p.R - $c.L)
            Check "submenu" "the menu and its submenu overlap by at most the border (overlap $overlap px) and both are right of the desktop" ($overlap -le 6 -and $p.L -ge $vd.R -and $c.L -ge $vd.R) "left $($p.L),$($p.T),$($p.R),$($p.B) right $($c.L),$($c.T),$($c.R),$($c.B)"
        }
        VC "esc" @("key", "--pid", "$($t.Pid)", "esc") | Out-Null; Start-Sleep -Milliseconds 300; VC "esc" @("key", "--pid", "$($t.Pid)", "esc") | Out-Null
    }
    VC "detach" @("detach", "--pid", "$($t.Pid)") | Out-Null
    KillT $t
}

if (Want "park-refused") {   # parking is experimental: plain --park / park=1 is refused on both sides and nothing moves
    $t = NewTarget @() "park-refused"
    $hw = [IntPtr][int64]$t.Hwnd
    Attach $t | Out-Null; VC "detach" @("detach", "--pid", "$($t.Pid)") | Out-Null   # the DLL is resident from here on
    $r0 = New-Object K+RECT; [void][K]::GetWindowRect($hw, [ref]$r0)
    $a = Attach $t @("--park")
    Check "park-refused" "CLI: plain --park is refused with a one-line error that says experimental, names --experimental-park and the README list" ($a.Code -ne 0 -and $a.Text -match "experimental" -and $a.Text -match "--experimental-park" -and $a.Text -match "README" -and @($a.Text -split "`n").Count -eq 1) $a.Text
    $b = Raw $t.Pid "attach name=raw park=1"
    Check "park-refused" "DLL: a raw pipe client / old controller sending park=1 is refused the same way" ($b.Code -ne 0 -and $b.Text -match "experimental" -and $b.Text -match "--experimental-park") $b.Text
    $c = Raw $t.Pid "attach name=raw park=true"
    Check "park-refused" "DLL: any other park value is refused too" ($c.Code -ne 0 -and $c.Text -match "experimental") $c.Text
    Start-Sleep -Milliseconds 800
    $st = (VC "status" @("status", "--pid", "$($t.Pid)")).Text
    $r1 = New-Object K+RECT; [void][K]::GetWindowRect($hw, [ref]$r1)
    Check "park-refused" "nothing moved and nothing attached (state=detached, same rectangle)" ((Field $st "state") -eq "detached" -and $r1.L -eq $r0.L -and $r1.T -eq $r0.T) "$st | before $($r0.L),$($r0.T) after $($r1.L),$($r1.T)"
    $d = Attach $t @("--experimental-park"); Start-Sleep -Milliseconds 600
    $rp = New-Object K+RECT; [void][K]::GetWindowRect($hw, [ref]$rp)
    Check "park-refused" "the opt-in parks (parked=1, window right of its old place)" ($d.Code -eq 0 -and $d.Text -match "parked=1" -and $rp.L -gt $r0.L + 1000) "$($d.Text.Substring(0, [math]::Min(60, $d.Text.Length))) parked left=$($rp.L)"
    VC "detach" @("detach", "--pid", "$($t.Pid)") | Out-Null; Start-Sleep -Milliseconds 700
    $r2 = New-Object K+RECT; [void][K]::GetWindowRect($hw, [ref]$r2)
    Check "park-refused" "and detach puts it back" ($r2.L -eq $r0.L -and $r2.T -eq $r0.T) "after $($r2.L),$($r2.T)"
    KillT $t
}

# ---- host-exit: the host exits in the middle of a drag -----------------------------------------------------------------------------------------
if (Want "host-exit") {
    $t = NewTarget @("--slow", "20") "host-exit"
    Attach $t | Out-Null
    $drag = Start-Process $v -ArgumentList "drag", "--pid", $t.Pid, "90", "90", "600", "90", "--steps", "60", "--delay", "50" -PassThru -WindowStyle Hidden -RedirectStandardError (Join-Path $Out "e8-drag.err")
    Start-Sleep -Milliseconds 900
    [void][K]::PostMessageW([IntPtr][int64]$t.Hwnd, 0x111, [IntPtr]202, [IntPtr]::Zero)   # WM_COMMAND ID_FILE_EXIT: the app quits by itself
    $exited = $t.Proc.WaitForExit(10000)
    Check "host-exit" "the target exits by itself mid-drag with the DLL attached (no hang, exit code 0)" ($exited -and $t.Proc.ExitCode -eq 0) "exited=$exited code=$(if ($exited) { $t.Proc.ExitCode })"
    [void]$drag.WaitForExit(15000)
    $dll = Join-Path $env:TEMP "vcursor-dll-$($t.Pid).log"
    $tail = if (Test-Path $dll) { (Get-Content $dll -Tail 3) -join " | " } else { "" }
    Info "host-exit" "last DLL log lines: $tail"
    Check "host-exit" "the controller was told (the drag returned, with an error or ok)" ($drag.HasExited)
}

# ---- filter-cover: fail closed without the input filter (test seam: installs fail with the error the system gave, 126) ------------------------
# The first case runs --upwarp like late-warp: a click that got through and was handled after a release would warp the real cursor to 150,150. The cursor
# check is that (the owner may move the real cursor meanwhile, so before = after is reported, not required).
function CursorCheck([string]$id, $t, [string]$c0) {
    $c1 = RealCursor
    $warps = @(TLog $t | ? { $_ -match "SetCursorPos" })
    Check $id "the real cursor was not warped by the app (not at 150,150, no SetCursorPos ran in the target)" ($c1 -ne "150,150" -and $warps.Count -eq 0) "before=$c0 after=$c1"
    Info $id "real cursor before=$c0 after=$c1 $(if ($c0 -eq $c1) { '(same)' } else { '(moved: the owner)' })"
}
if (Want "filter-cover") {
    $c0 = RealCursor
    $env:VCURSOR_TEST_FILTERFAIL = "1"
    $t = NewTarget @("--upwarp") "filter-warp"
    Remove-Item Env:\VCURSOR_TEST_FILTERFAIL
    $a = Attach $t
    $st = (VC "status" @("status", "--pid", "$($t.Pid)")).Text
    Check "filter-cover" "attach is refused when the filter cannot be installed: a clear error, the state stays detached, status says filter=failed" ($a.Code -ne 0 -and $a.Text -match "input filter not installed on thread \d+ \(error 126\)" -and (Field $st "state") -eq "detached" -and (Field $st "filter") -match "^failed:\d+/126") "$($a.Text) | $st"
    $c = VC "click (attaches by itself: refused again)" @("click", "--pid", "$($t.Pid)", "90", "90")
    Start-Sleep -Milliseconds 600
    $btn = @(TLog $t | ? { $_ -match "BUTTON(DOWN|UP)" })
    Check "filter-cover" "a click is refused too and nothing reaches the app (no button message in the target log)" ($c.Code -ne 0 -and $btn.Count -eq 0) "$($c.Text) | $($btn -join ' | ')"
    Raw $t.Pid "_sim clear=1 fg=$($t.Hwnd)" | Out-Null   # a fake real desktop on which the target has the foreground: handback would give it away
    $a = Attach $t @("--handback")
    $sim = Raw $t.Pid "_sim"
    Check "filter-cover" "attach --handback is refused for the filter before the foreground gate: nothing was given back (giveback-calls=0)" ($a.Code -ne 0 -and $a.Text -match "input filter not installed" -and $sim.Text -match "giveback-calls=0") "$($a.Text) | $($sim.Text)"
    Raw $t.Pid "_sim clear=1" | Out-Null
    CursorCheck "filter-cover" $t $c0
    KillT $t

    $c0 = RealCursor
    $t = NewTarget @() "filter-cover"
    $a = Attach $t
    Raw $t.Pid "_sim filterfail=1" | Out-Null
    VC "menu: a window on a new thread" @("menu", "--pid", "$($t.Pid)", "File>Window on new thread") | Out-Null
    Start-Sleep -Milliseconds 800
    $st = (VC "status" @("status", "--pid", "$($t.Pid)")).Text
    $made = @(TLog $t | ? { $_ -match "thread window \w+ created on thread" }).Count -eq 1
    $ended = @(DllLogNow $t | ? { $_ -match "drain requested \(abort\): the input filter could not be installed on thread \d+ \(error 126\)" }).Count -ge 1
    Check "filter-cover" "a GUI thread that appears while attached and gets no filter ends the session: detached, reason=abort, filter=failed:<tid>/126, logged" ($a.Code -eq 0 -and $made -and $ended -and (Field $st "state") -eq "detached" -and (Field $st "reason") -eq "abort" -and (Field $st "filter") -match "^failed:\d+/126$") "made=$made logged=$ended | $st"
    $k = VC "key (attaches by itself: refused while that thread has no filter)" @("key", "--pid", "$($t.Pid)", "a")
    Check "filter-cover" "attach is refused while that thread has no filter" ($k.Code -ne 0 -and $k.Text -match "input filter not installed on thread \d+") $k.Text
    Raw $t.Pid "_sim filterfail=0" | Out-Null
    $a2 = Attach $t
    $st2 = (VC "status" @("status", "--pid", "$($t.Pid)")).Text
    Check "filter-cover" "once installs work again, attach installs the filter on the new thread and succeeds (filter=ok)" ($a2.Code -eq 0 -and (Field $st2 "filter") -eq "ok") "$($a2.Text -replace 'hooks=".*"', '') | $st2"
    VC "detach" @("detach", "--pid", "$($t.Pid)") | Out-Null
    CursorCheck "filter-cover" $t $c0
    KillT $t

    # A thread whose install failed and that has no window any more is not a GUI thread: status says what attach does
    $t = NewTarget @() "filter-gone"
    Attach $t | Out-Null
    Raw $t.Pid "_sim filterfail=1" | Out-Null
    VC "menu: a window on a new thread" @("menu", "--pid", "$($t.Pid)", "File>Window on new thread") | Out-Null
    Start-Sleep -Milliseconds 800
    $st1 = (VC "status" @("status", "--pid", "$($t.Pid)")).Text
    $tw = [regex]::Match(((TLog $t | ? { $_ -match "thread window \w+ created on thread" }) -join ""), "thread window (\w+) created")
    if ($tw.Success) { [void][K]::PostMessageW([IntPtr][Convert]::ToInt64($tw.Groups[1].Value, 16), 0x10, [IntPtr]::Zero, [IntPtr]::Zero) }   # WM_CLOSE: the window goes, its thread keeps pumping
    Start-Sleep -Milliseconds 500
    $st2 = (VC "status" @("status", "--pid", "$($t.Pid)")).Text
    $a = Attach $t
    Check "filter-cover" "the thread's window closed (thread alive): status says filter=ok, as attach does (it succeeds)" ((Field $st1 "filter") -match "^failed:" -and (Field $st2 "filter") -eq "ok" -and $a.Code -eq 0) "before close: $(Field $st1 'filter') | after: $(Field $st2 'filter') | attach: $($a.Text -replace 'hooks=".*"', '')"
    Raw $t.Pid "_sim filterfail=0" | Out-Null
    VC "detach" @("detach", "--pid", "$($t.Pid)") | Out-Null
    KillT $t
}

# ---- the input filter on more threads (none moves the real cursor: no --upwarp, no knob) ----
function InstalledOn($t, [string]$tid, [string]$extra = "") { return @(DllLogNow $t | ? { $_ -match "WH_GETMESSAGE on thread $tid`: installed \(error 0\)$extra" }).Count }
if (Want "filter-locks") {   # nothing waits for the worker under the post / keyboard locks
    # A key whose target thread has no filter while the worker is slow and has a post of its own to make: the main thread is busy, so
    # the worker's hit test waits 150 ms for it, then it posts a WM_MOUSELEAVE (another thread asks for one every 5 ms). The build before
    # the fix waited for the worker under the post lock while the worker waited for that lock: the key took the whole bound (>= 400 ms)
    # and ended the session. Now the wait is before the lock: at most the worker's one hit test. The thread without a filter: here the
    # hold seam; the build before the fix never filtered a thread that owns only a child window (and no IME window).
    $c0 = RealCursor
    $t = NewTarget @() "filter-locks"
    Attach $t | Out-Null
    Raw $t.Pid "_sim filterhold=1" | Out-Null
    VC "move over the main window's own client area" @("move", "--pid", "$($t.Pid)", "400", "250") | Out-Null
    $sw = [Diagnostics.Stopwatch]::StartNew(); VC "key to a filtered window (baseline)" @("key", "--pid", "$($t.Pid)", "b") | Out-Null; $base = $sw.ElapsedMilliseconds
    VC "child window on a new thread" @("menu", "--pid", "$($t.Pid)", "File>Child window on new thread") | Out-Null
    Start-Sleep -Milliseconds 500
    VC "it takes the (virtual) focus" @("menu", "--pid", "$($t.Pid)", "File>Child window takes the focus") | Out-Null
    Start-Sleep -Milliseconds 400
    $ctid = [regex]::Match(((TLog $t | ? { $_ -match "child-thread window \w+ created on thread" }) -join ""), "on thread (\d+)").Groups[1].Value
    VC "leaves from another thread" @("menu", "--pid", "$($t.Pid)", "File>Track leave from another thread toggle") | Out-Null
    VC "main thread busy 700 ms" @("menu", "--pid", "$($t.Pid)", "File>Busy 700 ms") | Out-Null
    $sw = [Diagnostics.Stopwatch]::StartNew(); $k = VC "key to the child-thread window (no filter)" @("key", "--pid", "$($t.Pid)", "a"); $ms = $sw.ElapsedMilliseconds
    $st = (VC "status" @("status", "--pid", "$($t.Pid)")).Text
    $pre = (InstalledOn $t $ctid) -eq 0 -and @(TLog $t | ? { $_ -match "child-thread .* SetFocus" }).Count -ge 1
    Info "filter-locks" "precondition (the focus is on a thread without the filter, $ctid): $pre"
    Check "filter-locks" "the key to it returns after at most the worker's one hit test (150 ms), not the bound: nothing waits under the post / keyboard locks (key $ms ms, a key to a filtered window $base ms)" ($pre -and ($ms - $base) -lt 300) "$($k.Text) | $st"
    Info "filter-locks" "DLL: $((DllLogNow $t | ? { $_ -match 'gpost: no input filter|drain requested' }) -join ' | ')"
    Raw $t.Pid "_sim filterhold=0" | Out-Null
    CursorCheck "filter-locks" $t $c0
    KillT $t
}

if (Want "filter-tid-reuse") {   # a thread id that a new thread reuses is not "filtered" because the old thread was
    $c0 = RealCursor
    $t = NewTarget @() "filter-tid-reuse"
    $hw = [IntPtr][int64]$t.Hwnd
    [void][K]::PostMessageW($hw, 0x111, [IntPtr]283, [IntPtr]::Zero)   # WM_COMMAND "Reuse: thread A window" (a posted command, not input)
    Start-Sleep -Milliseconds 600
    $atid = [regex]::Match(((TLog $t | ? { $_ -match "reuse window \w+ on thread" }) -join ""), "on thread (\d+)").Groups[1].Value
    $a = Attach $t
    $instA = InstalledOn $t $atid
    VC "detach" @("detach", "--pid", "$($t.Pid)") | Out-Null
    [void][K]::PostMessageW($hw, 0x111, [IntPtr]284, [IntPtr]::Zero)   # detached: A ends, short threads until one gets A's id, that one is B
    $bl = ""
    for ($i = 0; $i -lt 70 -and -not $bl; $i++) { Start-Sleep -Milliseconds 100; $bl = (TLog $t | ? { $_ -match "reuse B thread=" } | Select-Object -Last 1) }
    $btid = [regex]::Match("$bl", "B thread=(\d+)").Groups[1].Value
    Start-Sleep -Milliseconds 300
    $bw = [regex]::Match(((TLog $t | ? { $_ -match "reuse window \w+ on thread $btid$" } | Select-Object -Last 1) -join ""), "reuse window (\w+)").Groups[1].Value
    $a2 = Attach $t
    $need = if ($btid -eq $atid) { $instA + 1 } else { 1 }
    $instB = InstalledOn $t $btid
    Info "filter-tid-reuse" "A thread $atid (installed $instA), $bl"
    Check "filter-tid-reuse" "thread B ($btid) has its own filter after attach (installs on that id: $instB, needed $need)" ($a.Code -eq 0 -and $instA -ge 1 -and $a2.Code -eq 0 -and $btid -and $instB -ge $need) ($a2.Text -replace 'hooks=".*"', '')
    VC "click into B's window" @("click", "--pid", "$($t.Pid)", "--hwnd", "0x$bw", "50", "40") | Out-Null
    Start-Sleep -Milliseconds 400
    $got = @(TLog $t | ? { $_ -match "reuse window .* WM_LBUTTONDOWN thread=$btid" }).Count
    $d = VCT "detach" @("detach", "--pid", "$($t.Pid)") 12000
    Check "filter-tid-reuse" "a click into B's window arrives and the drain sees it retrieved (drained=all, not abandoned)" ($got -ge 1 -and $d.Text -match "drained=all") "clicks=$got | $($d.Text)"
    CursorCheck "filter-tid-reuse" $t $c0
    KillT $t
}

if (Want "filter-child-thread") {   # a thread that owns only a child window of the main window gets the filter
    $c0 = RealCursor
    $t = NewTarget @() "filter-child-thread"
    Attach $t | Out-Null; VC "detach" @("detach", "--pid", "$($t.Pid)") | Out-Null
    [void][K]::PostMessageW([IntPtr][int64]$t.Hwnd, 0x111, [IntPtr]280, [IntPtr]::Zero)   # detached: "Child window on new thread"
    Start-Sleep -Milliseconds 600
    $ctid = [regex]::Match(((TLog $t | ? { $_ -match "child-thread window \w+ created on thread" }) -join ""), "on thread (\d+)").Groups[1].Value
    $a = Attach $t
    Check "filter-child-thread" "attach installs the filter on a thread ($ctid) that owns only a child window of another thread's window" ($a.Code -eq 0 -and $ctid -and (InstalledOn $t $ctid) -ge 1) ($a.Text -replace 'hooks=".*"', '')
    $c = VC "click into the child-thread window" @("click", "--pid", "$($t.Pid)", "620", "330")
    Start-Sleep -Milliseconds 400
    $got = @(TLog $t | ? { $_ -match "child-thread .* msg=0x201 .* thread=$ctid" }).Count
    $d = VCT "detach" @("detach", "--pid", "$($t.Pid)") 12000
    Check "filter-child-thread" "a click into it arrives and the drain sees it retrieved (drained=all)" ($c.Code -eq 0 -and $got -ge 1 -and $d.Text -match "drained=all") "$($c.Text) | clicks=$got | $($d.Text)"
    Attach $t | Out-Null
    VC "child window on a new thread, attached" @("menu", "--pid", "$($t.Pid)", "File>Child window on new thread") | Out-Null
    Start-Sleep -Milliseconds 500
    $c2tid = [regex]::Match(((TLog $t | ? { $_ -match "child-thread window \w+ created on thread" } | Select-Object -Last 1) -join ""), "on thread (\d+)").Groups[1].Value
    $self = InstalledOn $t $c2tid " by the thread itself"
    $c = VC "click into it" @("click", "--pid", "$($t.Pid)", "620", "260")
    Start-Sleep -Milliseconds 400
    $got = @(TLog $t | ? { $_ -match "child-thread .* msg=0x201 .* thread=$c2tid" }).Count
    $d = VCT "detach" @("detach", "--pid", "$($t.Pid)") 12000
    Check "filter-child-thread" "one made while attached ($c2tid) installs its own filter in CreateWindowEx, its click arrives, drained=all" ($c2tid -and $c2tid -ne $ctid -and $self -ge 1 -and $got -ge 1 -and $d.Text -match "drained=all") "self-installs=$self | $($c.Text) | clicks=$got | $($d.Text)"
    CursorCheck "filter-child-thread" $t $c0
    KillT $t
}
Info "preflight" "real cursor at end: $(RealCursor) (start $cursorStart; the owner may have moved it meanwhile)"
"results: $results"
