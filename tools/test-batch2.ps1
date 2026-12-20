# SPDX-License-Identifier: GPL-3.0-only
# see LICENSE (additional term on the name)
# Checks of vcursor (CLI / DLL side): target selection and the target policy (a test policy this script writes: protected programs,
# target names, the policy file missing / broken / required), screenshot pixels = click coordinates on every monitor test windows may use and
# DPI mode, `run` / `wait` / `wait-idle`, `shot --region --scale`, clipboard isolation, virtual-maximise IsZoomed, Chinese text through `type`,
# in-process OLE drag and drop, where the hooks sit when another inline hook came first (H). Everything runs on vcursor-testtarget.exe (and
# renamed copies of it, to test the policy). Nothing here generates real desktop input; the user's real clipboard is only READ (sequence
# number and text before / after). The script runs under its own test policy, which copies monitors.keep_off from the policy in effect when
# it starts: every test window is checked against those monitors before it is shown or moved (tools\monitor-guard.ps1).
# Also: the title bar and borders, drags held open across commands.
#   powershell -NoProfile -ExecutionPolicy Bypass -File tools\test-batch2.ps1 -Out <dir> [-Only <section>,...]
#   sections: clip-posts, targets, coords, run, region, clipboard, maximise, unicode, typeguard, dragdrop, mainwin, policy, clip-edges,
#   clip-release, inject-check, drain-gap, run-identity, busy, hook-order, title-bar, held-drag, title-bar-more
#   [-Build <folder with vcursor.exe, vcursor.dll, vcursor-testtarget.exe>]   (default: ..\build; another build, e.g. an older one, to show a case fails there)
# Output: <Out>\results.txt (PASS / FAIL / INFO per check), commands.log, one target log per case, the screenshots.
param([Parameter(Mandatory)][string]$Out, [string[]]$Only = @(), [string]$Build = "")
$ErrorActionPreference = "Stop"
$root = Split-Path $PSScriptRoot -Parent
$bin = if ($Build) { (Resolve-Path $Build).Path } else { Join-Path $root "build" }
$v = Join-Path $bin "vcursor.exe"; $tt = Join-Path $bin "vcursor-testtarget.exe"
if ($env:VCURSOR_TESTTARGET) { $tt = $env:VCURSOR_TESTTARGET }   # a test target built elsewhere (e.g. the main checkout's, when this build is a worktree's)
New-Item -ItemType Directory -Force $Out | Out-Null
$Out = (Resolve-Path $Out).Path
$results = Join-Path $Out "results.txt"; $cmdlog = Join-Path $Out "commands.log"
foreach ($f in $results, $cmdlog) { if (Test-Path $f) { Remove-Item $f } }
Remove-Item Env:\VCURSOR_COORDS -ErrorAction SilentlyContinue   # the default convention (picture pixels) is what this script tests
$env:VCURSOR_TEST = "1"
[Console]::OutputEncoding = New-Object System.Text.UTF8Encoding($false)   # vcursor prints UTF-8

Add-Type -ReferencedAssemblies System.Drawing -TypeDefinition @"
using System; using System.Collections.Generic; using System.Drawing; using System.Drawing.Imaging; using System.Runtime.InteropServices;
public static class TS {
    [DllImport("user32.dll")] public static extern bool SetProcessDpiAwarenessContext(IntPtr c);
    [DllImport("user32.dll")] public static extern bool SetWindowPos(IntPtr h, IntPtr a, int x, int y, int w, int h2, uint f);
    [DllImport("user32.dll")] public static extern bool GetWindowRect(IntPtr h, out RECT r);
    [DllImport("user32.dll")] public static extern uint GetClipboardSequenceNumber();
    [DllImport("user32.dll")] public static extern int CountClipboardFormats();
    [DllImport("user32.dll")] public static extern bool PostMessageW(IntPtr h, uint m, IntPtr w, IntPtr l);
    [DllImport("user32.dll")] public static extern IntPtr SendMessageW(IntPtr h, uint m, IntPtr w, IntPtr l);
    [DllImport("user32.dll")] public static extern bool ShowWindow(IntPtr h, int c);
    [DllImport("user32.dll")] static extern IntPtr GetMenu(IntPtr h);
    [DllImport("user32.dll")] static extern IntPtr GetSubMenu(IntPtr m, int i);
    [DllImport("user32.dll")] static extern int GetMenuItemCount(IntPtr m);
    [DllImport("user32.dll")] static extern uint GetMenuItemID(IntPtr m, int i);
    [DllImport("user32.dll", CharSet = CharSet.Unicode)] static extern int GetMenuStringW(IntPtr m, uint pos, System.Text.StringBuilder s, int n, uint flags);
    // the command id of "File" > item (by text, ampersands ignored); -1 when not found. PostCmd posts the WM_COMMAND that the menu item would send: the
    // target's own handler runs, the vcursor CLI is not involved (so nothing attaches by itself)
    public static int MenuId(IntPtr hwnd, string top, string item) {
        IntPtr bar = GetMenu(hwnd);
        if (bar == IntPtr.Zero) return -1;
        for (int i = 0; i < GetMenuItemCount(bar); i++) {
            var t = new System.Text.StringBuilder(128); GetMenuStringW(bar, (uint)i, t, 128, 0x400);
            if (t.ToString().Replace("&", "") != top) continue;
            IntPtr sub = GetSubMenu(bar, i);
            for (int j = 0; j < GetMenuItemCount(sub); j++) {
                var s = new System.Text.StringBuilder(128); GetMenuStringW(sub, (uint)j, s, 128, 0x400);
                if (s.ToString().Replace("&", "") == item) return (int)GetMenuItemID(sub, j);
            }
        }
        return -1;
    }
    public static bool PostCmd(IntPtr hwnd, int id) { return id > 0 && PostMessageW(hwnd, 0x111, (IntPtr)id, IntPtr.Zero); }
    [DllImport("kernel32.dll")] public static extern ulong GetTickCount64();
    [StructLayout(LayoutKind.Sequential)] public struct RECT { public int L, T, R, B; }
    // bounding box of the pixels of one colour: "minx,miny,maxx,maxy,count,width,height" (count 0: none)
    public static string FindColor(string png, int r, int g, int b) {
        using (var bmp = new Bitmap(png)) {
            int w = bmp.Width, h = bmp.Height;
            var bd = bmp.LockBits(new Rectangle(0, 0, w, h), ImageLockMode.ReadOnly, PixelFormat.Format32bppArgb);
            byte[] buf = new byte[bd.Stride * h];
            Marshal.Copy(bd.Scan0, buf, 0, buf.Length);
            bmp.UnlockBits(bd);
            int minx = w, miny = h, maxx = -1, maxy = -1, n = 0;
            for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) {
                int o = y * bd.Stride + x * 4;
                if (buf[o + 2] == r && buf[o + 1] == g && buf[o] == b) { n++; if (x < minx) minx = x; if (x > maxx) maxx = x; if (y < miny) miny = y; if (y > maxy) maxy = y; }
            }
            return minx + "," + miny + "," + maxx + "," + maxy + "," + n + "," + w + "," + h;
        }
    }
    public static string Size(string png) { using (var bmp = new Bitmap(png)) return bmp.Width + "x" + bmp.Height; }
}
"@
[void][TS]::SetProcessDpiAwarenessContext([IntPtr](-4))
. (Join-Path $PSScriptRoot "monitor-guard.ps1")   # Get-Monitors, Assert-*OffAvoided: no test window on a monitor the policy keeps them off (monitors.keep_off)
$tp = Get-TestPos; $TPX = $tp[0]; $TPY = $tp[1]   # where the test targets go: the leftmost monitor test windows may use
# The test policy: "vctest <id>.exe" programs are targets (names: --target <id>), "vctest A.exe" / "vctest protected.exe" are protected, any other
# vctest* program and anything under a "protected-folder*" folder is refused; the caller's policy's deny rules come first (what it protects
# stays protected while this runs) and the monitors it keeps test windows off stay off.
$keepOff = @(Get-KeepOff)
$callerDeny = @(Get-DenyRules)
$testPolicy = Join-Path $Out "test-policy.json"
$tpol = [ordered]@{ vcursor_policy = 1; default = "allow"
    rules = @($callerDeny) + @(
        [ordered]@{ action = "deny"; exe = @("vctest A.exe", "vctest protected.exe"); reason = "is protected by the test policy" },
        [ordered]@{ action = "allow"; exe = "re:^vctest [a-z0-9]{1,8}\.exe$" },
        [ordered]@{ action = "deny"; exe = "vctest*"; reason = "is a vctest program the test policy does not allow" },
        [ordered]@{ action = "deny"; path = "re:(^|\\)protected-folder[^\\]*\\"; reason = "is under a protected folder" })
    targets = @([ordered]@{ name = "re:^[a-z0-9]{1,8}$"; exe = "vctest {NAME}.exe"; about = "a test id, e.g. Z" })
    monitors = [ordered]@{ keep_off = $keepOff } }
[System.IO.File]::WriteAllText($testPolicy, ($tpol | ConvertTo-Json -Depth 8), (New-Object System.Text.UTF8Encoding($false)))
$nCallerDeny = $callerDeny.Count
$callerPolicy = $env:VCURSOR_POLICY; $callerRequire = $env:VCURSOR_REQUIRE_POLICY
$env:VCURSOR_POLICY = $testPolicy; $env:VCURSOR_REQUIRE_POLICY = "1"

function L([string]$s) { Add-Content $cmdlog ((Get-Date).ToString("HH:mm:ss.fff") + " " + $s) }
function Res([string]$s) { Add-Content $results $s; Write-Host $s }
function Check([string]$id, [string]$what, [bool]$ok, [string]$detail = "") { Res ("{0} {1} {2}{3}" -f ($(if ($ok) { "PASS" } else { "FAIL" }), $id, $what, $(if ($detail) { " :: $detail" } else { "" }))) }
function Info([string]$id, [string]$what) { Res "INFO $id $what" }
function VC([string]$what, [string[]]$a, [string]$stdin = $null) {
    $ErrorActionPreference = "Continue"
    $t0 = [TS]::GetTickCount64()
    $o = if ($null -ne $stdin) { $stdin | & $v @a 2>&1 | % { "$_" } } else { & $v @a 2>&1 | % { "$_" } }
    $code = $LASTEXITCODE
    $ms = [TS]::GetTickCount64() - $t0
    $ErrorActionPreference = "Stop"
    $t = (($o | Out-String).Trim())
    L "[$what] vcursor $($a -join ' ') -> exit $code ($ms ms) : $t"
    return [pscustomobject]@{ Code = $code; Text = $t; Lines = @($o | ? { $_ -ne "" }); Ms = $ms }
}
function Want([string]$id) { $o = @($Only | % { $_ -split "," }); return ($o.Count -eq 0) -or ($o -contains $id) }
function NewTarget([string[]]$extra = @(), [string]$tag = "t", [string]$exe = $tt) {
    $tlog = Join-Path $Out ("target-$tag.log")
    if (Test-Path $tlog) { Remove-Item $tlog }
    $argl = @(@("--log", $tlog, "--pos", "$TPX", "$TPY") + $extra | % { if ("$_" -match '\s') { '"' + $_ + '"' } else { "$_" } })   # Start-Process does not quote
    $at = Get-TargetPos ($argl | % { "$_" }) @(200, 200)
    Assert-NewWindowOffAvoided $at[0] $at[1] 700 420 "target '$tag' main window"   # the target's main window is 700 x 420; checked before it exists
    $p = Start-Process $exe -ArgumentList $argl -PassThru
    $hw = ""
    for ($i = 0; $i -lt 50 -and -not $hw; $i++) {
        Start-Sleep -Milliseconds 100
        $m = if (Test-Path $tlog) { [regex]::Match((Get-Content $tlog -Raw), "main hwnd=(\w+)") } else { $null }
        if ($m -and $m.Success) { $hw = "0x" + $m.Groups[1].Value }
    }
    if ($hw) { Assert-WindowOffAvoided ([IntPtr][int64]$hw) "target '$tag' main window" $p.Id }   # where it really is now
    return [pscustomobject]@{ Pid = $p.Id; Log = $tlog; Proc = $p; Hwnd = $hw }
}
function KillT($t) { Stop-Process -Id $t.Pid -Force -ErrorAction SilentlyContinue; Start-Sleep -Milliseconds 300 }
function TLog($t) { if (Test-Path $t.Log) { return @(Get-Content $t.Log) } else { return @() } }
function Detach($t) { VC "detach" @("detach", "--pid", "$($t.Pid)") | Out-Null }
function MoveTo($t, [int]$x, [int]$y) { Assert-MoveOffAvoided ([IntPtr][int64]$t.Hwnd) $x $y "target main window"; [void][TS]::SetWindowPos([IntPtr][int64]$t.Hwnd, [IntPtr]::Zero, $x, $y, 0, 0, 0x15) }   # SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE
function Monitors { return @(Get-Monitors) }
function Field([string]$text, [string]$name) { $m = [regex]::Match($text, "(?:^|\s)$([regex]::Escape($name))=(\S*)"); if ($m.Success) { return "$name=" + $m.Groups[1].Value } else { return "$name=?" } }
$ccn = -join ([char]0x4E2D, [char]0x6587, [char]0x6D4B, [char]0x8BD5)   # Chinese test text built from code points: PS 5.1 reads this file as ANSI

# ---- clip-posts: no test script posts a clipboard-writing command to an app itself -----------------
if (Want "clip-posts") {
    $o = @(& powershell -NoProfile -ExecutionPolicy Bypass -File (Join-Path $PSScriptRoot "check-no-clip-posts.ps1") -SelfTest 2>&1 | % { "$_" })
    $code = $LASTEXITCODE
    L "[check-no-clip-posts] exit $code : $($o -join ' | ')"
    Check "clip-posts" "the checker is not blind: it flags every seeded clipboard post (copy, OLE copy, SetClipboardData, listener add, a post guarded by a status read, literal ids, raw WM_COMMAND posts) and passes the read-only ones" (@($o | ? { $_ -match "^FAIL selftest" }).Count -eq 0 -and @($o | ? { $_ -match "^PASS selftest" }).Count -ge 15) "$(@($o | ? { $_ -match '^PASS selftest' }).Count) seeded cases passed"
    Check "clip-posts" "no test script (tools\*.ps1, mcp\*.py) posts a clipboard-writing command to an app from outside vcursor" ($code -eq 0) ($o | Select-Object -Last 1)
}

# ---- targets: target selection;
if (Want "targets") {
    $fakeDir = Join-Path $Out "fake"; New-Item -ItemType Directory -Force $fakeDir | Out-Null
    foreach ($n in "vctest protected.exe", "vctest A.exe", "vctest Z.exe") { Copy-Item $tt (Join-Path $fakeDir $n) -Force }
    $real = NewTarget @("--title", "vcursor tb real") "t-real"
    $fa = NewTarget @("--title", "vcursor tb protfake") "t-fakeA" (Join-Path $fakeDir "vctest protected.exe")
    $fa2 = NewTarget @("--title", "vcursor tb protfake2") "t-fakeA2" (Join-Path $fakeDir "vctest A.exe")
    $fz = NewTarget @("--title", "vcursor tb named zz") "t-fakeZ" (Join-Path $fakeDir "vctest Z.exe")
    $pr = "$($real.Pid)"
    $r = VC "attach --pid" @("attach", "--pid", $pr, "--no-overlay"); Check "targets" "--pid attaches" ($r.Code -eq 0 -and $r.Text -match "pid=$pr ") $r.Text
    $r = VC "status --title" @("status", "--title", "tb real"); Check "targets" "--title <substring> finds the process (status of the attached target)" ($r.Code -eq 0 -and $r.Text -match "state=attached") $r.Text
    $r = VC "title click" @("click", "--title", "TB REAL", "100", "100", "--client"); Check "targets" "--title is case-insensitive and the command runs (click)" ($r.Code -eq 0) $r.Text
    $r = VC "no match" @("status", "--title", "no such window zzz"); Check "targets" "--title with no match: exit 2, a reason" ($r.Code -eq 2 -and $r.Text -match "no visible window") $r.Text
    $r = VC "two selectors" @("status", "--pid", $pr, "--title", "tb real"); Check "targets" "--pid and --title together: exit 2" ($r.Code -eq 2 -and $r.Text -match "exactly one") $r.Text
    $r = VC "no selector" @("status"); Check "targets" "no target: exit 2, the usage names the three selectors" ($r.Code -eq 2 -and $r.Text -match "--target" -and $r.Text -match "--title" -and $r.Text -match "--pid") $r.Text
    $r = VC "target A" @("attach", "--target", "A"); Check "targets" "--target A (its program is protected) is refused (exit 2), whether it runs or not" ($r.Code -eq 2 -and $r.Text -match "refused: target A \(vctest A.exe\) is protected") $r.Text
    $r = VC "target a" @("attach", "--target", "a"); Check "targets" "--target a (lower case) is refused too" ($r.Code -eq 2 -and $r.Text -match "target A") $r.Text
    $r = VC "target bad" @("status", "--target", "B!"); Check "targets" "--target with a name the policy does not define: exit 2, the names listed" ($r.Code -eq 2 -and $r.Text -match "no such name" -and $r.Text -match "a test id") $r.Text
    $r = VC "target not running" @("status", "--target", "Y"); Check "targets" "--target of a program that is not running: exit 2, says so" ($r.Code -eq 2 -and $r.Text -match "not running") $r.Text
    $r = VC "pid of protected" @("attach", "--pid", "$($fa.Pid)", "--no-overlay"); Check "targets" "a PID whose image is protected ('vctest protected.exe') is refused before anything is touched" ($r.Code -eq 2 -and $r.Text -match "is protected by the test policy") $r.Text
    $mods = @((Get-Process -Id $fa.Pid).Modules | ? { $_.ModuleName -match "vcursor" })
    Check "targets" "nothing was injected into the protected program" ($mods.Count -eq 0) "modules matching vcursor: $($mods.Count)"
    $r = VC "title of protected" @("attach", "--title", "tb protfake", "--no-overlay"); Check "targets" "--title that only matches protected programs is refused" ($r.Code -eq 2 -and $r.Text -match "is protected") $r.Text
    $r = VC "pid of A" @("attach", "--pid", "$($fa2.Pid)", "--no-overlay"); Check "targets" "'vctest A.exe' is protected as well" ($r.Code -eq 2 -and $r.Text -match "is protected") $r.Text
    $r = VC "target Z" @("attach", "--target", "Z", "--no-overlay"); Check "targets" "--target Z finds 'vctest Z.exe' and attaches it" ($r.Code -eq 0 -and $r.Text -match "pid=$($fz.Pid) ") $r.Text
    $r = VC "target z click" @("click", "--target", "z", "100", "100", "--client"); Check "targets" "--target (lower case name) drives it" ($r.Code -eq 0) $r.Text
    $r = VC "instance alias" @("status", "--instance", "Z"); Check "targets" "--instance is still read as --target (older scripts)" ($r.Code -eq 0 -and $r.Text -match "state=attached") $r.Text
    $r = VC "title Z" @("status", "--title", "named zz"); Check "targets" "--title finds the named program" ($r.Code -eq 0 -and $r.Text -match "state=attached") $r.Text
    # the policy file itself: in effect, broken, missing, required; and no policy at all (the public default: everything allowed but an unreadable image)
    $r = VC "policy" @("policy"); Check "targets" "vcursor policy names the policy in effect and its target names" ($r.Code -eq 0 -and $r.Text -match "policy=" -and $r.Text -match "rules=$(4 + $nCallerDeny) " -and $r.Text -match "target re:") $r.Text
    $r = VC "policy test" @("policy", "test", "C:\x\vctest A.exe", "C:\x\vctest Q.exe", "C:\protected-folder2\app.exe", "C:\x\app.exe")
    Check "targets" "vcursor policy test: protected / allowed / folder rule / default, one line each" ($r.Code -eq 0 -and $r.Lines.Count -eq 4 -and $r.Lines[0] -match "^deny .*is protected .*\[rule $(1 + $nCallerDeny)\]" -and $r.Lines[1] -match "^allow .*\[rule $(2 + $nCallerDeny)\]" -and $r.Lines[2] -match "^deny .*protected folder" -and $r.Lines[3] -match "^allow .*\[default\]") $r.Text
    $broken = Join-Path $Out "broken-policy.json"; [System.IO.File]::WriteAllText($broken, '{ "vcursor_policy": 1, "rules": [ { "action": "deny", "exe": "x.exe", "reson": "typo" } ] }')
    $r = VC "broken policy" @("status", "--pid", $pr, "--policy", $broken); Check "targets" "a policy file with an unknown key: every command stops (exit 2) and names the key" ($r.Code -eq 2 -and $r.Text -match "unknown key" -and $r.Text -match "reson") $r.Text
    $r = VC "missing policy" @("status", "--pid", $pr, "--policy", (Join-Path $Out "no-such-policy.json")); Check "targets" "a policy file that does not exist: every command stops (exit 2)" ($r.Code -eq 2 -and $r.Text -match "cannot read the target policy file") $r.Text
    # nothing named: the policy beside vcursor.exe and / or the per-user one still apply; only where there is neither, the no-policy cases
    $env:VCURSOR_POLICY = ""
    $unnamed = @(Get-PolicyLayers)   # what vcursor applies when nothing names a policy
    if ($unnamed.Count) {
        $r = VC "nothing named" @("policy")
        Check "targets" "nothing names a policy: vcursor applies the one beside vcursor.exe and / or the per-user one (the files the test scripts see)" ($r.Code -eq 0 -and $r.Text -match "via=(beside-exe|per-user)" -and $r.Text.Contains($unnamed[0].Path)) "$($unnamed[0].Path) :: $($r.Text)"
        Info "targets" "the no-policy cases (required and none; public mode) are not run: $(($unnamed | % { "$($_.Path) ($($_.Via))" }) -join ', ') applies here, so this account has no 'no policy' state (they run under an account without one: test-policy.ps1 -PublicMode)"
    } else {
        $r = VC "required, none" @("status", "--pid", $pr); Check "targets" "VCURSOR_REQUIRE_POLICY=1 and no policy file: every command stops (exit 2)" ($r.Code -eq 2 -and $r.Text -match "one is required") $r.Text
        $r = VC "required flag, none" @("policy", "--require-policy"); Check "targets" "--require-policy and no policy file: vcursor policy fails too (exit 2)" ($r.Code -eq 2) $r.Text
        $env:VCURSOR_REQUIRE_POLICY = ""
        $r = VC "no policy" @("policy"); Check "targets" "no policy file and none required: vcursor policy says none" ($r.Code -eq 0 -and $r.Text -match "policy=none") $r.Text
        $r = VC "no policy, protected exe" @("status", "--pid", "$($fa.Pid)"); Check "targets" "no policy file: the program the test policy protects is a target like any other (status answers, not attached)" ($r.Code -ne 2 -and $r.Text -notmatch "refused") $r.Text
        $r = VC "no policy, --target" @("status", "--target", "Z"); Check "targets" "no policy file: --target names nothing (exit 2, says a policy defines names)" ($r.Code -eq 2 -and $r.Text -match "no policy file defines target names") $r.Text
    }
    $env:VCURSOR_POLICY = $testPolicy; $env:VCURSOR_REQUIRE_POLICY = "1"   # the test policy again, required (this script's own state)
    $real2 = NewTarget @("--title", "vcursor tb real twin") "t-real2"
    $r = VC "ambiguous" @("status", "--title", "tb real"); Check "targets" "a --title that matches two processes: exit 2, lists them" ($r.Code -eq 2 -and $r.Text -match "several" -and $r.Text -match "pid $pr" -and $r.Text -match "pid $($real2.Pid)") $r.Text
    # auto attach: a fresh target, a click with no attach before
    $fresh = NewTarget @("--title", "vcursor tb fresh") "t-fresh"
    $r = VC "auto attach" @("click", "--title", "tb fresh", "100", "100", "--client", "--no-overlay"); $st = VC "status fresh" @("status", "--pid", "$($fresh.Pid)")
    Check "targets" "a command on a target that is not attached attaches it first" ($r.Code -eq 0 -and $r.Text -match "ok hwnd" -and $st.Text -match "state=attached") "$($r.Text) / $($st.Text)"
    Detach $fresh
    $r = VC "after detach" @("click", "--pid", "$($fresh.Pid)", "100", "100", "--client", "--no-overlay"); Check "targets" "after a detach the next command attaches again" ($r.Code -eq 0) $r.Text
    $r = VC "shot does not attach" @("detach", "--pid", "$($fresh.Pid)"); $r = VC "shot" @("shot", "--pid", "$($fresh.Pid)", "--out", "$Out\targets-shot.png"); $st = VC "status" @("status", "--pid", "$($fresh.Pid)")
    Check "targets" "shot does not attach (a picture is no input)" ($r.Code -eq 0 -and $st.Text -match "state=detached") $st.Text
    foreach ($x in $real, $real2, $fa, $fa2, $fz, $fresh) { KillT $x }
}

# ---- coords: screenshot pixels
if (Want "coords") {
    $mons = Monitors
    foreach ($m in $mons) { Info "coords" ("monitor {0},{1},{2},{3} dpi={4} ({5}%){6}" -f $m.L, $m.T, $m.R, $m.B, $m.Dpi, [int]($m.Dpi * 100 / 96), $(if ($m.Avoid) { " AVOIDED (policy monitors.keep_off: skipped)" } else { "" })) }
    $use = @($mons | ? { -not $_.Avoid })
    $seen100 = @($use | ? { $_.Dpi -eq 96 }).Count -gt 0
    if (-not $seen100) { Info "coords" "no 100% monitor that test windows may use: the 100% case is not covered (policy monitors.keep_off); DPI-unaware windows on a scaled monitor are the nearest stand-in (their logical pixels are 100%)" }
    $n = 0
    foreach ($m in $use) {
        foreach ($mode in "pmv2", "unaware") {
            $n++
            $t = NewTarget @("--dpi", $mode) "c$n"
            MoveTo $t ($m.L + 150) ($m.T + 150)
            Start-Sleep -Milliseconds 700
            $label = "$([int]($m.Dpi * 100 / 96))% $mode"
            $s = VC "shot $label" @("shot", "--pid", "$($t.Pid)", "--out", "$Out\c$n-shot.png", "--no-cursor")
            if ($s.Code -ne 0) { Check "coords" "[$label] shot works" $false $s.Text; KillT $t; continue }
            $mo = [regex]::Match($s.Text, "origin=(-?\d+),(-?\d+)"); $ms = [regex]::Match($s.Text, "size=(\d+)x(\d+)")
            $f = ([TS]::FindColor("$Out\c$n-shot.png", 255, 0, 255)).Split(",")
            $cnt = [int]$f[4]
            Check "coords" "[$label] the shot line gives origin and size, the picture has that size" ($mo.Success -and $ms.Success -and ([TS]::Size("$Out\c$n-shot.png")) -eq "$($ms.Groups[1].Value)x$($ms.Groups[2].Value)") $s.Text
            if ($cnt -eq 0) { Check "coords" "[$label] the magenta marker is in the picture" $false; KillT $t; continue }
            $mw = [int]$f[2] - [int]$f[0] + 1
            $expW = if ($mode -eq "pmv2") { 24 } else { [Math]::Round(24 * $m.Dpi / 96) }   # a PMv2 app paints 24 physical pixels; an unaware one 24 logical ones, scaled by the system
            Check "coords" "[$label] the picture is in physical pixels (marker $mw px wide, expected $expW at $($m.Dpi) DPI)" ([Math]::Abs($mw - $expW) -le 1) "bbox $($f[0..3] -join ',')"
            $cx = [int][Math]::Floor(([int]$f[0] + [int]$f[2]) / 2); $cy = [int][Math]::Floor(([int]$f[1] + [int]$f[3]) / 2)
            $c = VC "click marker $label" @("click", "--pid", "$($t.Pid)", "$cx", "$cy", "--no-overlay")
            Start-Sleep -Milliseconds 400
            $lp = @(TLog $t | ? { $_ -match "main mouse msg=0x201 lp=(-?\d+),(-?\d+)" } | % { [pscustomobject]@{ X = [int]$Matches[1]; Y = [int]$Matches[2] } })
            $ok = $lp.Count -ge 1 -and [Math]::Abs($lp[-1].X - 512) -le 2 -and [Math]::Abs($lp[-1].Y - 232) -le 2
            Check "coords" "[$label] clicking the marker's centre in the picture ($cx,$cy) lands on it: the app's own client coordinates are 512,232 +-2" $ok "app saw $(if ($lp.Count) { "$($lp[-1].X),$($lp[-1].Y)" } else { 'no click' })"
            # a zoomed region keeps the same coordinates
            $z = VC "region $label" @("shot", "--pid", "$($t.Pid)", "--out", "$Out\c$n-region.png", "--region", "$([int]$f[0] - 6)", "$([int]$f[1] - 6)", "$($mw + 12)", "$($mw + 12)", "--scale", "4", "--no-cursor")
            Check "coords" "[$label] shot --region x y w h --scale 4 gives a zoomed crop ($(($mw + 12) * 4) px)" ($z.Code -eq 0 -and ([TS]::Size("$Out\c$n-region.png")) -eq "$(($mw + 12) * 4)x$(($mw + 12) * 4)" -and $z.Text -match "region=") $z.Text
            $g = ([TS]::FindColor("$Out\c$n-region.png", 255, 0, 255)).Split(",")
            Check "coords" "[$label] in the zoomed crop the marker sits where the region says (x ~ 6*4, width ~ $($mw * 4))" ([int]$g[0] -ge 20 -and [int]$g[0] -le 34 -and (([int]$g[2] - [int]$g[0] + 1) -ge $mw * 4 - 14) -and (([int]$g[2] - [int]$g[0] + 1) -le $mw * 4 + 2)) "bbox $($g[0..3] -join ',')"
            Detach $t
            KillT $t
        }
    }
}

# ---- run: run / wait / wait-idle
if (Want "run") {
    $t = NewTarget @() "r"; $id = "$($t.Pid)"
    MoveTo $t $TPX $TPY
    $steps = @("# a batch", "click 100 23 --client", "type ""run ok""", "wait 50", "wait-idle", "key shift+home", "menu ""File>Log edit text""", "shot --out ""$Out\r-step.png"" --scale 0.5")
    $file = Join-Path $Out "steps.txt"; Set-Content $file -Value $steps -Encoding ASCII
    $r = VC "run file" @("run", $file, "--pid", $id, "--no-overlay")
    Check "run" "run <file>: one output line per step (7 steps), all 'step n ...: ok'" ($r.Code -eq 0 -and $r.Lines.Count -ge 7 -and @($r.Lines | ? { $_ -match "^step \d+ .*: ok" }).Count -eq 7) $r.Text
    Check "run" "the steps ran in order (the Edit holds the typed text)" (@(TLog $t | ? { $_ -match 'edit text \[run ok\]' }).Count -ge 1)
    Check "run" "a shot step wrote its picture" (Test-Path "$Out\r-step.png")
    $r = VC "run stdin" @("run", "-", "--pid", $id) "wait 20`nstatus`nwait 20`n"
    Check "run" "run - reads the steps from stdin" ($r.Code -eq 0 -and $r.Lines.Count -eq 3 -and $r.Lines[1] -match "^step 2 status: ok .*state=attached") $r.Text
    $bad = "wait 10`nclick 10`nwait 10`n"
    $r = VC "run error" @("run", "-", "--pid", $id) $bad
    Check "run" "run stops at the first error: 'err step 2 click 10: <reason>', exit non-zero, step 3 not run" ($r.Code -ne 0 -and $r.Text -match "err step 2 click 10: missing coordinates" -and $r.Text -notmatch "step 3") $r.Text
    $r = VC "run dll error" @("run", "-", "--pid", $id) "wait 10`nmenu ""Nope>Nope""`nwait 10`n"
    Check "run" "an error from the target is reported with its step and reason" ($r.Code -ne 0 -and $r.Text -match "^step 1 wait 10: ok" -and $r.Text -match "err step 2 menu ""Nope>Nope"": ") $r.Text
    $r = VC "run target in step" @("run", "-", "--pid", $id) "status --pid 1`n"
    Check "run" "a step may not name its own target" ($r.Code -ne 0 -and $r.Text -match "err step 1 .*target") $r.Text
    $r = VC "wait" @("wait", "300"); Check "run" "wait <ms> sleeps" ($r.Code -eq 0 -and $r.Ms -ge 280 -and $r.Text -match "^ok waited=300ms") "$($r.Ms) ms"
    $r = VC "wait-idle quiet" @("wait-idle", "--pid", $id, "--timeout", "5000"); Check "run" "wait-idle on a quiet window returns ok after the quiet time" ($r.Code -eq 0 -and $r.Text -match "^ok idle after=\d+ms" -and $r.Ms -ge 250 -and $r.Ms -lt 4000) "$($r.Ms) ms: $($r.Text)"
    VC "busy" @("menu", "--pid", $id, "File>Busy 700 ms") | Out-Null
    $r = VC "wait-idle busy" @("wait-idle", "--pid", $id, "--timeout", "8000")
    Check "run" "wait-idle waits for a UI thread that is stuck in a 700 ms handler (>= 450 ms in total)" ($r.Code -eq 0 -and $r.Ms -ge 450) "$($r.Ms) ms: $($r.Text)"
    $r = VC "busy short timeout" @("wait-idle", "--pid", $id, "--timeout", "100") ; Info "run" "wait-idle --timeout 100 on a quiet window: exit $($r.Code) ($($r.Text))"
    VC "busy2" @("menu", "--pid", $id, "File>Busy 700 ms") | Out-Null
    $r = VC "wait-idle busy timeout" @("wait-idle", "--pid", $id, "--timeout", "300", "--quiet", "100")
    Check "run" "wait-idle that times out says the UI thread is busy" ($r.Code -eq 1 -and $r.Text -match "wait-idle: timeout after 300 ms: the UI thread is busy") $r.Text
    Start-Sleep -Milliseconds 800
    VC "animate" @("menu", "--pid", $id, "File>Animate toggle") | Out-Null
    Start-Sleep -Milliseconds 200
    $r = VC "wait-idle changing" @("wait-idle", "--pid", $id, "--timeout", "1500")
    Check "run" "wait-idle on a window that keeps changing times out saying so (exit 1)" ($r.Code -eq 1 -and $r.Text -match "still changing") $r.Text
    VC "animate off" @("menu", "--pid", $id, "File>Animate toggle") | Out-Null
    $r = VC "wait-idle after animation" @("wait-idle", "--pid", $id, "--timeout", "5000")
    Check "run" "once the animation stops wait-idle settles" ($r.Code -eq 0) $r.Text
    Detach $t; KillT $t
}

# ---- region: shot --region
if (Want "region") {
    $t = NewTarget @() "z"; $id = "$($t.Pid)"; MoveTo $t $TPX $TPY; Start-Sleep -Milliseconds 500
    $a = VC "shot full" @("shot", "--pid", $id, "--out", "$Out\z-full.png", "--no-cursor")
    $sz = [regex]::Match($a.Text, "size=(\d+)x(\d+)")
    Check "region" "shot prints one line with origin= and size=" ($a.Code -eq 0 -and $a.Lines.Count -eq 1 -and $a.Text -match "origin=-?\d+,-?\d+ size=\d+x\d+|size=\d+x\d+ origin=-?\d+,-?\d+") $a.Text
    $h = VC "shot half" @("shot", "--pid", $id, "--out", "$Out\z-half.png", "--scale", "0.5", "--no-cursor")
    Check "region" "--scale 0.5 halves the picture (the coordinates stay those of the full one)" ($h.Code -eq 0 -and ([TS]::Size("$Out\z-half.png")) -eq "$([int][Math]::Round([int]$sz.Groups[1].Value * 0.5))x$([int][Math]::Round([int]$sz.Groups[2].Value * 0.5))") "$([TS]::Size("$Out\z-half.png")) from $($sz.Value)"
    $r = VC "shot region" @("shot", "--pid", $id, "--out", "$Out\z-region.png", "--region", "10", "20", "300", "100", "--no-cursor")
    Check "region" "--region x y w h crops exactly (300x100) and reports it" ($r.Code -eq 0 -and ([TS]::Size("$Out\z-region.png")) -eq "300x100" -and $r.Text -match "region=10,20,300,100") $r.Text
    $r = VC "shot region zoom" @("shot", "--pid", $id, "--out", "$Out\z-zoom.png", "--region", "10", "20", "50", "40", "--scale", "3", "--no-cursor")
    Check "region" "--region with --scale 3 zooms (150x120)" ($r.Code -eq 0 -and ([TS]::Size("$Out\z-zoom.png")) -eq "150x120") $r.Text
    $r = VC "shot region comma" @("shot", "--pid", $id, "--out", "$Out\z-comma.png", "--region", "10,20,60,30", "--no-cursor")
    Check "region" "--region also takes x,y,w,h" ($r.Code -eq 0 -and ([TS]::Size("$Out\z-comma.png")) -eq "60x30") $r.Text
    $r = VC "shot huge" @("shot", "--pid", $id, "--out", "$Out\z-huge.png", "--scale", "100", "--no-cursor")
    Check "region" "a scale that would make the picture absurdly large is refused with a reason" ($r.Code -ne 0 -and $r.Text -match "limit") $r.Text
    $w = VC "windows" @("windows", "--pid", $id)
    Check "region" "windows lists the target's windows with the MAIN one marked" ($w.Code -eq 0 -and $w.Text -match "MAIN visible class=VCTestMain")
    KillT $t
}

# ---- clipboard: clipboard isolation
if (Want "clipboard") {
    $seq0 = [TS]::GetClipboardSequenceNumber(); $txt0 = Get-Clipboard -Raw
    $hasReal = ($null -ne $txt0 -and $txt0.Length -gt 0)
    Info "clipboard" "the user's real clipboard before: sequence $seq0, text $(if ($hasReal) { "$($txt0.Length) chars" } else { 'none' }) (only read, never written by this test)"
    $t = NewTarget @() "k"; $id = "$($t.Pid)"; MoveTo $t $TPX $TPY
    VC "attach" @("attach", "--pid", $id, "--no-overlay") | Out-Null
    $g = VC "get empty" @("clipboard", "get", "--pid", $id)
    Check "clipboard" "the target's clipboard starts empty (not a copy of the owner's)" ($g.Code -eq 1 -and $g.Text -match "no text" -and $g.Text -match "formats: none") $g.Text
    VC "app copy" @("menu", "--pid", $id, "File>Clipboard copy") | Out-Null
    $g = VC "get after copy" @("clipboard", "get", "--pid", $id)
    Check "clipboard" "what the app copies (SetClipboardData) is what clipboard get returns" ($g.Code -eq 0 -and $g.Text -eq ("TT-COPY " + $ccn.Substring(0, 2))) $g.Text
    VC "agent set" @("clipboard", "set", "from the agent", "--pid", $id) | Out-Null
    VC "app paste" @("menu", "--pid", $id, "File>Clipboard paste") | Out-Null
    Check "clipboard" "clipboard set is what the app pastes (GetClipboardData)" (@(TLog $t | ? { $_ -match "clip paste .* text=\[from the agent\]" }).Count -eq 1)
    VC "ole copy" @("menu", "--pid", $id, "File>OLE clipboard copy") | Out-Null
    VC "ole paste" @("menu", "--pid", $id, "File>OLE clipboard paste") | Out-Null
    Check "clipboard" "OLE clipboard (OleSetClipboard / OleGetClipboard) works inside the private clipboard" (@(TLog $t | ? { $_ -match "ole copy hr=0x00000000" }).Count -eq 1 -and @(TLog $t | ? { $_ -match "ole paste hr=0x00000000 text=\[TT-COPY " }).Count -eq 1) ((TLog $t | ? { $_ -match "ole " }) -join " | ")
    $g = VC "get after ole" @("clipboard", "get", "--pid", $id)
    Check "clipboard" "clipboard get sees what OleSetClipboard put there (rendered through the data object)" ($g.Code -eq 0 -and $g.Text -match "^TT-COPY ") $g.Text
    # the system Edit control copies and pastes inside user32
    VC "click edit" @("click", "--pid", $id, "100", "23", "--client") | Out-Null
    VC "type" @("type", "--pid", $id, "xyz") | Out-Null
    VC "select" @("key", "--pid", $id, "shift+home") | Out-Null
    VC "ctrl+c" @("key", "--pid", $id, "ctrl+c") | Out-Null
    $g = VC "get after edit copy" @("clipboard", "get", "--pid", $id)
    Check "clipboard" "the Edit control's own Ctrl+C (inside user32) lands in the private clipboard" ($g.Code -eq 0 -and $g.Text -eq "xyz") $g.Text
    VC "agent set 2" @("clipboard", "set", "PASTED", "--pid", $id) | Out-Null
    VC "ctrl+a" @("key", "--pid", $id, "ctrl+a") | Out-Null
    VC "end" @("key", "--pid", $id, "end") | Out-Null
    VC "ctrl+v" @("key", "--pid", $id, "ctrl+v") | Out-Null
    VC "log edit" @("menu", "--pid", $id, "File>Log edit text") | Out-Null
    Check "clipboard" "the Edit control's Ctrl+V pastes the private clipboard" (@(TLog $t | ? { $_ -match "edit text \[.*PASTED\]" }).Count -ge 1) ((TLog $t | ? { $_ -match "edit text \[" } | Select-Object -Last 1))
    $seqA = [TS]::GetClipboardSequenceNumber()
    Check "clipboard" "while attached, after all of that, the user's real clipboard sequence number did not move ($seq0 -> $seqA)" ($seqA -eq $seq0)
    Detach $t
    $seq1 = [TS]::GetClipboardSequenceNumber(); $txt1 = Get-Clipboard -Raw
    Check "clipboard" "after detach the user's real clipboard is exactly as before: same sequence number ($seq0 -> $seq1)" ($seq1 -eq $seq0)
    Check "clipboard" "and the same text" ($txt1 -eq $txt0)
    # Pass-through after detach. The trigger is the menu item's own WM_COMMAND, posted by THIS script: `vcursor menu` attaches by itself, which
    # made an older version of this check read the private clipboard (virtual sequence number 1013) and pass whatever the owner's clipboard held. Only the owner's sequence number and
    # format count are read here (CountClipboardFormats needs no open clipboard); nothing is written to it.
    $paste = [TS]::MenuId([IntPtr][int64]$t.Hwnd, "File", "Clipboard paste")
    Check "clipboard" "the script can post the menu item's command itself (id $paste)" ($paste -gt 0)
    VC "attach for the control" @("attach", "--pid", $id, "--no-overlay") | Out-Null
    VC "private text" @("clipboard", "set", "private control text", "--pid", $id) | Out-Null
    $n0 = @(TLog $t | ? { $_ -match "clip paste" }).Count
    [void][TS]::PostCmd([IntPtr][int64]$t.Hwnd, $paste); Start-Sleep -Milliseconds 600
    $ctl = @(TLog $t | ? { $_ -match "clip paste" })
    Check "clipboard" "control: while attached the same posted command reads the PRIVATE clipboard ($($ctl.Count) paste lines)" ($ctl.Count -eq $n0 + 1 -and $ctl[-1] -match "text=\[private control text\]") $ctl[-1]
    Detach $t
    $st = (VC "status after detach" @("status", "--pid", $id)).Text
    Check "clipboard" "the session is detached before the pass-through read (status does not attach)" ($st -match "state=detached") $st
    $seqA = [TS]::GetClipboardSequenceNumber(); $fmtA = [TS]::CountClipboardFormats()
    [void][TS]::PostCmd([IntPtr][int64]$t.Hwnd, $paste); Start-Sleep -Milliseconds 800
    $seqB = [TS]::GetClipboardSequenceNumber(); $fmtB = [TS]::CountClipboardFormats()
    $pl = @(TLog $t | ? { $_ -match "clip paste" })
    $last = if ($pl.Count) { $pl[-1] } else { "" }
    $mm = [regex]::Match($last, "open=(\d) available=(\d) got=(\d) formats=(-?\d+) seq=(\d+) text=\[(.*)\]")
    $seenSeq = if ($mm.Success) { [uint64]$mm.Groups[5].Value } else { 0 }; $seenFmt = if ($mm.Success) { [int]$mm.Groups[4].Value } else { -99 }
    $redacted = $last -replace "text=\[.*\]", "text=[<$(if ($mm.Success) { $mm.Groups[6].Value.Length } else { 0 }) chars, not logged here>]"
    Check "clipboard" "after detach the app's paste is a REAL read: it saw the owner's real sequence number ($seqA..$seqB), not the private counter" ($pl.Count -eq $n0 + 2 -and $mm.Success -and $seenSeq -ge $seqA -and $seenSeq -le $seqB) "$redacted | seen seq $seenSeq"
    Check "clipboard" "...and the owner's real format count ($fmtA / $fmtB)" ($mm.Success -and ($seenFmt -eq $fmtA -or $seenFmt -eq $fmtB)) "seen $seenFmt"
    Check "clipboard" "...and not what was private ('private control text', 'from the agent', 'PASTED', 'xyz', 'TT-COPY')" ($last -notmatch "private control text|from the agent|PASTED|xyz|TT-COPY") $redacted
    $st = (VC "status after the paste" @("status", "--pid", $id)).Text
    Check "clipboard" "the posted command did not attach anything (state still detached)" ($st -match "state=detached") $st
    $seq2 = [TS]::GetClipboardSequenceNumber()
    Check "clipboard" "reading it changed nothing ($seqB -> $seq2; before the attach $seq0)" ($seq2 -eq $seqB -and $seq2 -eq $seq0)
    VC "attach again" @("attach", "--pid", $id, "--no-overlay") | Out-Null
    $g = VC "get after re-attach" @("clipboard", "get", "--pid", $id)
    Check "clipboard" "a new attach starts with an empty private clipboard again" ($g.Code -eq 1 -and $g.Text -match "formats: none") $g.Text
    Detach $t; KillT $t
    $kl = Join-Path $Out "target-k.log"   # keep the owner's clipboard text out of the evidence: only the private test strings stay in the target's log
    if (Test-Path $kl) { (Get-Content $kl) | % { if ($_ -match "clip paste" -and $_ -notmatch "private control text|from the agent|PASTED|TT-COPY") { $_ -replace "text=\[.*\]", "text=[<redacted>]" } else { $_ } } | Set-Content $kl }
}

# ---- maximise: IsZoomed
if (Want "maximise") {
    $t = NewTarget @() "m"; $id = "$($t.Pid)"; MoveTo $t $TPX $TPY; Start-Sleep -Milliseconds 400
    VC "attach" @("attach", "--pid", $id, "--no-overlay") | Out-Null
    $w0 = VC "windows before" @("windows", "--pid", $id)
    Check "maximise" "before: windows shows the main window zoomed=0 show=1" ($w0.Text -match "MAIN visible .*zoomed=0 show=1") $w0.Text
    VC "maximize" @("menu", "--pid", $id, "File>Maximize (ShowWindow)") | Out-Null
    Start-Sleep -Milliseconds 700
    $w1 = VC "windows maximised" @("windows", "--pid", $id)
    $rect = [regex]::Match($w1.Text, "MAIN visible .*rect=(-?\d+),(-?\d+),(-?\d+),(-?\d+)")
    $fills = $rect.Success -and ([int]$rect.Groups[3].Value - [int]$rect.Groups[1].Value) -gt 900
    Check "maximise" "maximised: the window fills the work area (rect $($rect.Groups[1..4].Value -join ','))" $fills
    Check "maximise" "maximised: IsZoomed answers 1 and GetWindowPlacement's showCmd 3 (SW_SHOWMAXIMIZED), asked inside the process" ($w1.Text -match "MAIN visible .*zoomed=1 show=3") $w1.Text
    VC "state" @("menu", "--pid", $id, "File>Log state") | Out-Null
    Check "maximise" "the app's own IsZoomed call says 1 as well (target log)" (@(TLog $t | ? { $_ -match "ShowWindow\(SW_MAXIMIZE\) zoomed=1" }).Count -eq 1 -and @(TLog $t | ? { $_ -match "state fg=.* zoomed=1" }).Count -eq 1) ((TLog $t | ? { $_ -match "zoomed=" }) -join " | ")
    VC "restore" @("menu", "--pid", $id, "File>Restore (ShowWindow)") | Out-Null
    Start-Sleep -Milliseconds 500
    $w2 = VC "windows restored" @("windows", "--pid", $id)
    Check "maximise" "restored: zoomed=0 show=1" ($w2.Text -match "MAIN visible .*zoomed=0 show=1") $w2.Text
    VC "maximize again" @("menu", "--pid", $id, "File>Maximize (SetWindowPlacement)") | Out-Null
    Start-Sleep -Milliseconds 500
    $w3 = VC "windows maximised again" @("windows", "--pid", $id)
    Check "maximise" "maximised through SetWindowPlacement: zoomed=1 show=3" ($w3.Text -match "MAIN visible .*zoomed=1 show=3") $w3.Text
    Detach $t
    Start-Sleep -Milliseconds 700
    $w4 = VC "windows after detach" @("windows", "--pid", $id)
    Check "maximise" "after detach: zoomed=0 show=1 and the window is back at its normal size" ($w4.Text -match "MAIN visible .*zoomed=0 show=1" -and $w4.Text -match "rect=$TPX,$TPY,$($TPX + 700),$($TPY + 420)") $w4.Text
    KillT $t
}

# ---- unicode: Chinese
if (Want "unicode") {
    $t = NewTarget @() "i"; $id = "$($t.Pid)"; MoveTo $t $TPX $TPY; Start-Sleep -Milliseconds 400
    VC "click edit" @("click", "--pid", $id, "100", "23", "--client", "--no-overlay") | Out-Null
    $emoji = [char]::ConvertFromUtf32(0x1F600)
    $r = VC "type cn" @("type", "--pid", $id, "$ccn ABC $emoji")
    VC "log" @("menu", "--pid", $id, "File>Log edit text") | Out-Null
    $line = (TLog $t | ? { $_ -match "edit text \[" } | Select-Object -Last 1)
    Check "unicode" "Chinese text, ASCII and a surrogate pair typed into an Edit arrive intact (WM_CHAR per UTF-16 unit)" ($r.Code -eq 0 -and $line -match [regex]::Escape("[<U+4E2D><U+6587><U+6D4B><U+8BD5> ABC <U+D83D><U+DE00>]")) $line
    Detach $t; KillT $t
}

# ---- TG: `type` is refused (nothing typed) unless the virtual focus is a text field; `--any-focus` (the MCP `type-raw` step) is the override ----------------
# src/common/typeguard.h decides, src/exe/main.cpp typeGuard() gathers the facts. The list box (class LISTBOX, id 290) is a focus that is not a text field and
# triggers no action; a typed "i" there is a type-ahead search that moves the selection to the next "item", so the selection (LB_GETCURSEL, read from
# here: no input) shows whether a key arrived.
if (Want "typeguard") {
    $u = VC "typeguard table" @("_selftest", "typeguard")
    Check "typeguard" "the type decision as a pure function: Edit / EDIT / RichEdit20W / RICHEDIT50W / a caret owner are text fields; a caret-less custom class, no focus, a focus under another root, an open popup and a sync timeout are refused with a reason" ($u.Code -eq 0 -and $u.Text -match "^typeguard (\d+)/(\d+)$" -and $Matches[1] -eq $Matches[2]) $u.Text
    $t = NewTarget @() "tg"; $id = "$($t.Pid)"; MoveTo $t $TPX $TPY; Start-Sleep -Milliseconds 400
    VC "attach" @("attach", "--pid", $id, "--no-overlay") | Out-Null
    $nl = { @(TLog $t).Count }
    $lbSel = { [int][TS]::SendMessageW([IntPtr][int64]$lb, 0x188, [IntPtr]::Zero, [IntPtr]::Zero) }   # LB_GETCURSEL of the list box (-1: nothing selected)
    # The focus changes in the same batch: click the Edit, then type
    $r = VC "run click edit + type" @("run", "--pid", $id, "-") "click 100 23 --client`ntype guard ok`nmenu ""File>Log edit text"""
    Start-Sleep -Milliseconds 300
    $txt = [regex]::Match("$(TLog $t | ? { $_ -match 'edit text now' } | Select-Object -Last 1)", 'edit text now "([^"]*)"').Groups[1].Value
    Check "typeguard" "click <Edit> then type in one batch: the check runs when the type step runs, the text arrives" ($r.Code -eq 0 -and $txt -eq "guard ok") "exit=$($r.Code) text=$txt"
    # Focus moved to the list box: refused, nothing arrives, the step after it does not run, held keys are released
    $n0 = & $nl
    $r = VC "run list box + type" @("run", "--pid", $id, "-") "click 500 290 --client`nkeydown shift`ntype i`nmenu ""File>Log edit text"""
    Start-Sleep -Milliseconds 400
    $new = @(TLog $t | Select-Object -Skip $n0)
    $lb = [regex]::Match($r.Text, "step 1 click .*?hwnd=0x([0-9A-F]+) class=ListBox").Groups[1].Value
    $lb = if ($lb) { [Convert]::ToInt64($lb, 16) } else { 0 }
    $got = if ($lb) { & $lbSel } else { -2 }
    $sel3 = $got
    $ran = @($new | ? { $_ -match "edit text \[" }).Count
    $chars = @($new | ? { $_ -match " WM_CHAR " }).Count
    Check "typeguard" "focus on a list box: type is refused with the reason (exit 1, step 3), nothing arrives, the step after it does not run, the held key is released" ($r.Code -eq 1 -and $r.Text -match "err step 3 type i: type refused \(nothing typed\): the focus 0x[0-9A-F]+ class=ListBox" -and $r.Text -match "is not a text field" -and $r.Text -match "type-raw" -and $r.Text -match "released what the batch had pressed: shift" -and $chars -eq 0 -and $ran -eq 0) "exit=$($r.Code) selection=$got (the click selected it; a typed i would move it on) chars=$chars step4ran=$ran :: $($r.Text)"
    # The same state, the override: the keys go to the focus (type-ahead selects an item)
    $r = VC "run type --any-focus" @("run", "--pid", $id, "-") "type --any-focus --text ""i"""
    Start-Sleep -Milliseconds 400
    $got = & $lbSel
    Check "typeguard" "same focus, type --any-focus (the type-raw step): the keys arrive at the list box (type-ahead moves the selection on by one)" ($r.Code -eq 0 -and $got -eq $sel3 + 1) "exit=$($r.Code) selection=$got (was $sel3) :: $($r.Text)"
    # The direct CLI command, same refusal and the same override
    $r = VC "type direct" @("type", "--pid", $id, "--text", "i")
    Start-Sleep -Milliseconds 300
    Check "typeguard" "direct vcursor type: refused (exit 1, one line starting 'type refused (nothing typed):'), nothing arrives" ($r.Code -eq 1 -and $r.Lines.Count -eq 1 -and $r.Text.StartsWith("type refused (nothing typed): ") -and (& $lbSel) -eq $sel3 + 1) "selection=$(& $lbSel) (stays $($sel3 + 1)) :: $($r.Text)"
    $r = VC "type direct --any-focus" @("type", "--pid", $id, "--text", "i", "--any-focus")
    Start-Sleep -Milliseconds 300
    Check "typeguard" "direct vcursor type --any-focus: sent, arrives (moves the selection on again)" ($r.Code -eq 0 -and (& $lbSel) -eq $sel3 + 2) "selection=$(& $lbSel) (want $($sel3 + 2)) :: $($r.Text)"
    # Back into the Edit: allowed again, also after the refusals
    $r = VC "run edit again" @("run", "--pid", $id, "-") "click 100 23 --client`nkey shift+home`ntype again`nmenu ""File>Log edit text"""
    Start-Sleep -Milliseconds 300
    $line = (TLog $t | ? { $_ -match "edit text \[" } | Select-Object -Last 1)
    Check "typeguard" "click the Edit again, type: allowed after the refusals" ($r.Code -eq 0 -and $line -match "\[again\]") "$line"
    # A native popup menu is open: refused (the keys would go to the menu); the menu is closed afterwards
    $r = VC "run rclick + type" @("run", "--pid", $id, "-") "click 100 23 --client`nrclick 90 90 --client`nwait 300`ntype nope"
    Check "typeguard" "popup menu open: type is refused (a popup menu is open), step 4" ($r.Code -eq 1 -and $r.Text -match "err step 4 type nope: type refused \(nothing typed\): a popup menu is open") $r.Text
    VC "esc" @("key", "--pid", $id, "esc") | Out-Null
    Start-Sleep -Milliseconds 300
    $r = VC "run edit after menu" @("run", "--pid", $id, "-") "click 100 23 --client`nkey shift+home`ntype closed`nmenu ""File>Log edit text"""
    Start-Sleep -Milliseconds 300
    $line = (TLog $t | ? { $_ -match "edit text \[" } | Select-Object -Last 1)
    Check "typeguard" "after the menu is closed (key esc) type works again" ($r.Code -eq 0 -and $line -match "\[closed\]") "$line"
    # The focus leaves the Edit in the middle of one string (the test target's Edit hands the focus to the list box when '~' arrives): the check before
    # every character stops it after the marker; the rest does not arrive and the next step does not run
    $n8 = & $nl
    $r = VC "run marker" @("run", "--pid", $id, "-") "click 100 23 --client`nkey shift+home`ntype ab~cd`nmenu ""File>Log edit text"""
    Start-Sleep -Milliseconds 400
    $new = @(TLog $t | Select-Object -Skip $n8)
    $now = [regex]::Match("$($new | ? { $_ -match 'edit text now' } | Select-Object -Last 1)", 'edit text now "([^"]*)"').Groups[1].Value
    $late = @($new | ? { $_ -match "WM_CHAR wp=0x(63|64)$" }).Count   # c, d
    Check "typeguard" "focus leaves the Edit after '~' (3 of 5): stopped with 'type stopped (3 of 5 characters typed)', c and d never sent, the next step did not run, nothing held" ($r.Code -eq 1 -and $r.Text -match "err step 3 type ab~cd: type stopped \(3 of 5 characters typed\): the focus 0x[0-9A-F]+ class=ListBox" -and $r.Text -match "retry with the rest" -and $now -eq "ab~" -and $late -eq 0 -and @($new | ? { $_ -match "edit text \[" }).Count -eq 0) "exit=$($r.Code) edit=$now late=$late :: $($r.Text)"
    # Counts are code points: 4 CJK + 1 emoji (a surrogate pair) + '~' typed, then a and b are not (6 of 8)
    VC "click edit" @("click", "--pid", $id, "100", "23", "--client", "--no-overlay") | Out-Null
    $n9 = & $nl
    $emoji = [char]::ConvertFromUtf32(0x1F600)
    $r = VC "type cp" @("type", "--pid", $id, "$ccn$emoji~ab")
    Start-Sleep -Milliseconds 400
    $new = @(TLog $t | Select-Object -Skip $n9)
    Check "typeguard" "Unicode: stopped after '6 of 8 characters typed' (code points, the emoji counts once), a and b never sent" ($r.Code -eq 1 -and $r.Lines.Count -eq 1 -and $r.Text -match "^type stopped \(6 of 8 characters typed\): " -and @($new | ? { $_ -match "WM_CHAR wp=0x(61|62)$" }).Count -eq 0 -and @($new | ? { $_ -match "WM_CHAR wp=0x7E$" }).Count -eq 1) "$($r.Text)"
    Detach $t; KillT $t
}

# ---- dragdrop: in-process
if (Want "dragdrop") {
    $t = NewTarget @() "d"; $id = "$($t.Pid)"; MoveTo $t $TPX $TPY; Start-Sleep -Milliseconds 400
    $r = VC "drag" @("drag", "--pid", $id, "60", "325", "375", "325", "--steps", "20", "--client", "--no-overlay")
    Start-Sleep -Milliseconds 600
    $log = TLog $t
    Check "dragdrop" "DoDragDrop started from the source box (the app's own OLE drag loop)" (@($log | ? { $_ -match "DoDragDrop begins" }).Count -eq 1)
    Check "dragdrop" "the in-process drop target saw DragEnter and a Drop with the dragged text" (@($log | ? { $_ -match "drop DragEnter" }).Count -ge 1 -and @($log | ? { $_ -match "drop Drop .* text=\[DRAGGED-TEXT\]" }).Count -eq 1) (($log | ? { $_ -match "drop |dragsrc" }) -join " | ")
    Check "dragdrop" "DoDragDrop returned DRAGDROP_S_DROP with the copy effect" (@($log | ? { $_ -match "DoDragDrop returned hr=0x00040100 effect=1" }).Count -eq 1)
    Detach $t; KillT $t
}
# ---- mainwin: which window
if (Want "mainwin") {
    $t = NewTarget @() "w"; $id = "$($t.Pid)"; MoveTo $t $TPX $TPY; Start-Sleep -Milliseconds 400
    $main = "0x" + ([Convert]::ToInt64($t.Hwnd, 16)).ToString("X")
    VC "big window" @("menu", "--pid", $id, "File>Big editor window", "--no-overlay") | Out-Null
    Start-Sleep -Milliseconds 700
    $wins = @(TLog $t | ? { $_ -match "big window" })
    $w = VC "windows" @("windows", "--pid", $id)
    $mainLine = @($w.Lines | ? { $_ -cmatch "^\S+ MAIN " })   # case-sensitive: a title can say "main"
    Check "mainwin" "two unowned captioned windows with a menu bar, the second one later and bigger: the CLI's MAIN mark stays on the first (old rule: the bigger one)" ($wins.Count -eq 1 -and $mainLine.Count -eq 1 -and $mainLine[0] -match "^$main MAIN ") "main=$main; $($mainLine -join ' / ')"
    $a = VC "attach by CLI" @("attach", "--pid", $id, "--no-overlay")
    Check "mainwin" "attach (the CLI names the window) anchors on the first one" ($a.Text -match "main=$main ") ($a.Text -replace 'hooks=".*"', '')
    Detach $t
    $a = VC "attach by DLL" @("raw", "--pid", $id, "attach")
    Check "mainwin" "attach with no main= (the DLL picks the window itself) anchors on the first one too" ($a.Text -match "main=$main ") ($a.Text -replace 'hooks=".*"', '')
    # --hwnd names the window of ONE command; the anchor goes back afterwards
    $a = VC "attach again" @("attach", "--pid", $id, "--no-overlay")
    $ed = ($w.Lines | ? { $_ -cmatch "class=VCTestKeep" -and $_ -cmatch 'title="editor window' } | % { ($_ -split " ")[0] } | Select-Object -First 1)
    $s0 = (VC "status before" @("status", "--pid", $id)).Text
    $m0 = [regex]::Match($s0, " main=(0x[0-9A-Fa-f]+)").Groups[1].Value
    $r = VC "click with --hwnd" @("click", "--pid", $id, "40", "40", "--hwnd", $ed)
    $s1 = (VC "status after" @("status", "--pid", $id)).Text
    $m1 = [regex]::Match($s1, " main=(0x[0-9A-Fa-f]+)").Groups[1].Value
    Check "mainwin" "a click with --hwnd (the editor window $ed) ran, and the anchor is the main window again afterwards (before $m0, after $m1)" ($r.Code -eq 0 -and $ed -and $m0 -and $m0 -eq $m1 -and [Convert]::ToInt64($m1, 16) -eq [Convert]::ToInt64($main, 16)) "$($r.Text) | $s1"
    $r = VC "click without --hwnd" @("click", "--pid", $id, "40", "40")
    $s2 = (VC "status last" @("status", "--pid", $id)).Text
    Check "mainwin" "the next command without --hwnd goes to the main window (anchor still $m0)" ($r.Code -eq 0 -and $s2 -match " main=$m0 ") $s2
    Detach $t; KillT $t
}

# ---- policy: which programs may be targeted (the policy engine, the overlay process, --pid is decimal) -----------
if (Want "policy") {
    $u = VC "policy engine" @("_selftest", "policy")
    Check "policy" "the policy engine as pure functions: JSON errors and unknown keys refused, wildcard and re: patterns, exe + path rules, first match wins, the default, target names, an unreadable image is refused" ($u.Code -eq 0 -and $u.Text -match "^policy (\d+)/(\d+)$" -and $Matches[1] -eq $Matches[2]) $u.Text
    $fd = Join-Path $Out "fake-policy"; New-Item -ItemType Directory -Force $fd | Out-Null
    $pf = Join-Path $fd "protected-folder X"; New-Item -ItemType Directory -Force $pf | Out-Null
    foreach ($n in "vctest-helper.exe", "vctestB C.exe", "vctest protected.exe", "vctest Z.exe") { Copy-Item $tt (Join-Path $fd $n) -Force }
    Copy-Item $tt (Join-Path $pf "app.exe") -Force
    $f14 = NewTarget @("--title", "vcursor tb sb14") "p-14" (Join-Path $fd "vctest-helper.exe")
    $fn = NewTarget @("--title", "vcursor tb sbother") "p-other" (Join-Path $pf "app.exe")
    $fh = NewTarget @("--title", "vcursor tb sbhelper") "p-helper" (Join-Path $fd "vctestB C.exe")
    $fa = NewTarget @("--title", "vcursor tb sbowner") "p-owner" (Join-Path $fd "vctest protected.exe")
    $fz = NewTarget @("--title", "vcursor tb sbpool") "p-pool" (Join-Path $fd "vctest Z.exe")
    foreach ($x in @(@($f14, "vctest-helper.exe", "does not allow"), @($fn, "protected-folder X\app.exe", "protected folder"), @($fh, "vctestB C.exe", "does not allow"))) {
        $r = VC "pid of $($x[1])" @("attach", "--pid", "$($x[0].Pid)", "--no-overlay")
        $mods = @((Get-Process -Id $x[0].Pid).Modules | ? { $_.ModuleName -match "vcursor" })
        Check "policy" "--pid of $($x[1]) (refused by a rule) is refused (exit 2) with the rule's reason, nothing injected" ($r.Code -eq 2 -and $r.Text -match $x[2] -and $mods.Count -eq 0) "$($r.Text) | vcursor modules: $($mods.Count)"
    }
    $r = VC "title of helper" @("status", "--title", "tb sb14"); Check "policy" "--title that only a refused program's window matches is refused" ($r.Code -eq 2 -and $r.Text -match "does not drive" -and $r.Text -match "does not allow") $r.Text
    $r = VC "title of folder app" @("click", "--title", "tb sbother", "5", "5"); Check "policy" "a command by --title on a window of a program under a protected folder is refused before anything attaches" ($r.Code -eq 2 -and $r.Text -match "protected folder") $r.Text
    $r = VC "pid of protected" @("attach", "--pid", "$($fa.Pid)", "--no-overlay"); Check "policy" "'vctest protected.exe' is still protected" ($r.Code -eq 2 -and $r.Text -match "is protected") $r.Text
    $r = VC "pid of named exe" @("attach", "--pid", "$($fz.Pid)", "--no-overlay"); Check "policy" "'vctest Z.exe' (allowed by a rule) is allowed" ($r.Code -eq 0 -and $r.Text -match "pid=$($fz.Pid) ") $r.Text
    $pz = "$($fz.Pid)"
    $r = VC "pid hex" @("status", "--pid", ("0x{0:X}" -f [int]$pz)); Check "policy" "--pid 0x.. is not a process id (decimal only): exit 2, bad --pid" ($r.Code -eq 2 -and $r.Text -match "bad --pid") $r.Text
    $r = VC "pid junk" @("status", "--pid", "${pz}x"); Check "policy" "--pid with trailing junk: exit 2, bad --pid" ($r.Code -eq 2 -and $r.Text -match "bad --pid") $r.Text
    $r = VC "pid leading zero" @("status", "--pid", "0$pz"); Check "policy" "--pid 0<pid> is the decimal pid (the old base-0 parse read it as octal)" ($r.Code -eq 0 -and $r.Text -match "state=attached") $r.Text
    $ov = Start-Process $v -ArgumentList "_overlay", "--pid", "$($fa.Pid)" -PassThru -WindowStyle Hidden
    $done = $ov.WaitForExit(5000)
    if (-not $done) { Stop-Process -Id $ov.Id -Force -ErrorAction SilentlyContinue }
    Check "policy" "_overlay --pid of a protected program exits at once with 2 (it bypassed the target policy before)" ($done -and $ov.ExitCode -eq 2) "exited=$done code=$(if ($done) { $ov.ExitCode } else { '-' })"
    $ov = Start-Process $v -ArgumentList "_overlay", "--pid", "0x$pz" -PassThru -WindowStyle Hidden
    $done = $ov.WaitForExit(5000)
    if (-not $done) { Stop-Process -Id $ov.Id -Force -ErrorAction SilentlyContinue }
    Check "policy" "_overlay --pid 0x.. (not decimal) exits with 2 too" ($done -and $ov.ExitCode -eq 2) "exited=$done"
    Detach $fz
    foreach ($x in $f14, $fn, $fh, $fa, $fz) { KillT $x }
}

# ---- clip-edges: the clipboard layer at its edges (what detach leaves behind, delayed rendering set up before the attach, per-thread rendering) ----
if (Want "clip-edges") {
    $seq0 = [TS]::GetClipboardSequenceNumber()
    $t = NewTarget @() "g"; $id = "$($t.Pid)"; MoveTo $t $TPX $TPY; Start-Sleep -Milliseconds 400
    VC "attach" @("attach", "--pid", $id, "--no-overlay") | Out-Null
    $u = VC "unit-clip" @("raw", "--pid", $id, "_unit-clip")
    Check "clip-edges" "unit (at least 10 cases): nothing open / not rendering is refused, never real; attached SetClipboardData with nothing open returns NULL / 1418 and does not reach the real function; rendering is per owner thread" ($u.Code -eq 0 -and $u.Text -match "unit-clip (\d+)/(\d+)$" -and $Matches[1] -eq $Matches[2] -and [int]$Matches[2] -ge 10) $u.Text
    $u1 = VC "unit-clip l2 attached" @("raw", "--pid", $id, "_unit-clip", "only=l2")
    Detach $t
    $u2 = VC "unit-clip l2 detached" @("raw", "--pid", $id, "_unit-clip", "only=l2")
    Check "clip-edges" "RemoveClipboardFormatListener looks in the private list first in any state: a listener still there is removed there (TRUE), attached and also detached (the window between the drain's CAS and its final pass; d6795cc / c987501 sent it to the real function, which fails for it, and the pass then registered it for real)" ($u1.Code -eq 0 -and $u1.Text -match "unit-clip 1/1$" -and $u2.Code -eq 0 -and $u2.Text -match "unit-clip 1/1$") "$($u1.Text) | $($u2.Text)"
    VC "attach again" @("attach", "--pid", $id, "--no-overlay") | Out-Null
    VC "set without open" @("menu", "--pid", $id, "File>SetClipboardData without open") | Out-Null
    Start-Sleep -Milliseconds 300
    $sl = @(TLog $t | ? { $_ -match "set without open" })
    $dll = Join-Path $env:TEMP "vcursor-dll-$id.log"
    $passed = (Test-Path $dll) -and @(Get-Content $dll | ? { $_ -match "SetClipboardData\(\d+\) with no virtual clipboard open|passed to the real function" }).Count -ge 1
    Check "clip-edges" "attached: SetClipboardData with no clipboard open is refused by the private clipboard (set=0, error 1418) and never handed to the real function (no 'passed to the real function' in the DLL log; d6795cc logged it)" ($sl.Count -eq 1 -and $sl[0] -match "set=0 err=1418" -and -not $passed) "$($sl -join ' | ') passedThrough=$passed"
    Check "clip-edges" "the user's real clipboard sequence number did not move ($seq0 -> $([TS]::GetClipboardSequenceNumber()))" ([TS]::GetClipboardSequenceNumber() -eq $seq0)
    # (plain Win32 owner): the virtual owner is told its data is gone at the drain, the listener goes real
    $lis = [TS]::MenuId([IntPtr][int64]$t.Hwnd, "File", "Clipboard listener add")
    VC "listener add" @("menu", "--pid", $id, "File>Clipboard listener add") | Out-Null
    $la = @(TLog $t | ? { $_ -match "listener add" })
    VC "app copy" @("menu", "--pid", $id, "File>Clipboard copy") | Out-Null   # the virtual owner is now the target's main window (a plain Win32 owner)
    $d0 = @(TLog $t | ? { $_ -match "WM_DESTROYCLIPBOARD" }).Count
    Detach $t
    Start-Sleep -Milliseconds 900
    $d1 = @(TLog $t | ? { $_ -match "WM_DESTROYCLIPBOARD" }).Count
    $dl = (Test-Path $dll) -and @(Get-Content $dll | ? { $_ -match "WM_DESTROYCLIPBOARD sent to the virtual owner .* at the drain: delivered" }).Count -ge 1
    Check "clip-edges" "the detach tells the virtual clipboard owner its data is gone: its window gets WM_DESTROYCLIPBOARD at the drain ($d0 -> $d1; DLL log: delivered)" ($d1 -eq $d0 + 1 -and $dl) "target log lines $d0 -> $d1, dll log=$dl"
    $rem = [TS]::MenuId([IntPtr][int64]$t.Hwnd, "File", "Clipboard listener remove")
    [void][TS]::PostCmd([IntPtr][int64]$t.Hwnd, $rem); Start-Sleep -Milliseconds 400
    $lr = @(TLog $t | ? { $_ -match "listener remove" })
    $reg = (Test-Path $dll) -and @(Get-Content $dll | ? { $_ -match "format listener .* registered for real at the drain: ok" }).Count -ge 1
    Check "clip-edges" "the format listener the app added while attached is in the REAL list after the detach (RemoveClipboardFormatListener says TRUE; DLL log: registered for real at the drain)" ($la.Count -eq 1 -and $la[0] -match "ok=1" -and $lr.Count -eq 1 -and $lr[0] -match "ok=1" -and $reg) "$($la -join ' | ') | $($lr -join ' | ') | dll log registered=$reg"
    Check "clip-edges" "the user's real clipboard sequence number did not move through all of that ($seq0 -> $([TS]::GetClipboardSequenceNumber()))" ([TS]::GetClipboardSequenceNumber() -eq $seq0)
    KillT $t
}

# ---- clip-release: detach releases an OLE data object; the drain's final clipboard pass -------------------------------
if (Want "clip-release") {
    $dllOf = { param($p) Join-Path $env:TEMP "vcursor-dll-$p.log" }
    $seq0 = [TS]::GetClipboardSequenceNumber()
    # An OLE copy, then the detach straight away (no virtual Empty in between that would send WM_DESTROYCLIPBOARD by itself): the drain must make OLE let go
    $t = NewTarget @() "ole-release"; $id = "$($t.Pid)"; MoveTo $t $TPX $TPY; Start-Sleep -Milliseconds 400
    VC "attach" @("attach", "--pid", $id, "--no-overlay") | Out-Null
    $cur = [TS]::MenuId([IntPtr][int64]$t.Hwnd, "File", "OLE is current clipboard?")
    VC "ole copy" @("menu", "--pid", $id, "File>OLE clipboard copy") | Out-Null
    VC "ole current" @("menu", "--pid", $id, "File>OLE is current clipboard?") | Out-Null
    $c1 = @(TLog $t | ? { $_ -match "ole current" })
    Check "clip-release" "attached, after an OLE copy: OleIsCurrentClipboard says S_OK (the virtual owner)" ($c1.Count -eq 1 -and $c1[0] -match "hr=0x00000000") ($c1 -join " | ")
    $rel0 = @(TLog $t | ? { $_ -match "ole data object release" }).Count
    Detach $t
    Start-Sleep -Milliseconds 900
    $rel1 = @(TLog $t | ? { $_ -match "ole data object release" }).Count
    Check "clip-release" "OLE copy, then detach and nothing else: OLE let go of its reference to the data object at the drain (Release calls on it: $rel0 -> $rel1)" ($rel1 -gt $rel0) "target log"
    [void][TS]::PostCmd([IntPtr][int64]$t.Hwnd, $cur); Start-Sleep -Milliseconds 500
    $c2 = @(TLog $t | ? { $_ -match "ole current" })
    Check "clip-release" "after that detach OleIsCurrentClipboard no longer says S_OK (read-only question)" ($c2.Count -eq 2 -and $c2[1] -notmatch "hr=0x00000000") ($c2 -join " | ")
    $dll = & $dllOf $id
    $dl = (Test-Path $dll) -and @(Get-Content $dll | ? { $_ -match "WM_DESTROYCLIPBOARD sent to the virtual owner .* at the drain: delivered" }).Count -ge 1
    Check "clip-release" "the DLL log says the virtual owner (OLE's clipboard window) got WM_DESTROYCLIPBOARD at the drain" $dl
    Check "clip-release" "the user's real clipboard sequence number did not move ($seq0 -> $([TS]::GetClipboardSequenceNumber()))" ([TS]::GetClipboardSequenceNumber() -eq $seq0)
    KillT $t

    # The app uses the private clipboard while the drain is still Draining (virt() true) AFTER the first clipboard reset: the final pass must handle it.
    # Nothing here posts a clipboard command to the app. The DRAIN sends them itself (`_sim clipgapcmd=`, a test seam of the DLL) in its gap between the
    # first reset and the CAS, on the drain's own thread, holding the command lock: the state is Draining and cannot change until the send has been handled, so
    # what the app does with the clipboard is private by construction (no status read, no timing).
    $t = NewTarget @() "drain-pass"; $id = "$($t.Pid)"; MoveTo $t $TPX $TPY; Start-Sleep -Milliseconds 400
    VC "attach" @("attach", "--pid", $id, "--no-overlay") | Out-Null
    $add = [TS]::MenuId([IntPtr][int64]$t.Hwnd, "File", "Clipboard listener add"); $cp = [TS]::MenuId([IntPtr][int64]$t.Hwnd, "File", "Clipboard copy")
    Check "clip-release" "the menu ids of 'Clipboard listener add' ($add) and 'Clipboard copy' ($cp) were read from the target's menu (nothing is posted with them)" ($add -gt 0 -and $cp -gt 0)
    $dll = & $dllOf $id
    $lines0 = if (Test-Path $dll) { @(Get-Content $dll).Count } else { 0 }
    $arm = VC "gap commands" @("raw", "--pid", $id, "_sim", "clipgapcmd=$($t.Hwnd):$add+$($t.Hwnd):$cp")
    Check "clip-release" "the seam is armed (the drain will send the two commands itself)" ($arm.Code -eq 0) $arm.Text
    $d0 = @(TLog $t | ? { $_ -match "WM_DESTROYCLIPBOARD" }).Count
    $det = VC "detach" @("detach", "--pid", $id)
    $st = VC "status after" @("status", "--pid", $id)
    Check "clip-release" "the detach finished (state=detached)" ($det.Code -eq 0 -and $st.Text -match "state=detached") "$($det.Text) | $($st.Text)"
    $dl = if (Test-Path $dll) { @(Get-Content $dll | Select-Object -Skip $lines0) } else { @() }
    $iSend = @(0..($dl.Count - 1) | ? { $dl[$_] -match "test seam: command $cp sent to window .* in the drain gap, session still Draining: handled" })
    $iCas = @(0..($dl.Count - 1) | ? { $dl[$_] -match "session draining\(.*\) -> detached" })
    Check "clip-release" "the DLL log: the copy command was sent and handled inside the drain, before the session left Draining (log lines $($iSend -join ',') / $($iCas -join ','))" ($iSend.Count -eq 1 -and $iCas.Count -ge 1 -and $iSend[0] -lt $iCas[-1]) "dll log"
    $cc = @(TLog $t | ? { $_ -match "clip copy " }); $la = @(TLog $t | ? { $_ -match "listener add" })
    Check "clip-release" "the app really copied and added the listener in the gap (private clipboard accepted it: set=1)" ($cc.Count -eq 1 -and $cc[0] -match "open=1 empty=1 set=1" -and $la.Count -eq 1 -and $la[0] -match "ok=1") "$($cc -join ' | ') | $($la -join ' | ')"
    $d1 = @(TLog $t | ? { $_ -match "WM_DESTROYCLIPBOARD" }).Count
    Check "clip-release" "the copy made in the gap: its owner window got WM_DESTROYCLIPBOARD from the final pass (not left for the next attach) ($d0 -> $d1)" ($d1 -eq $d0 + 1) "target log"
    $rem = [TS]::MenuId([IntPtr][int64]$t.Hwnd, "File", "Clipboard listener remove")   # not a clipboard write: it asks the REAL listener list
    [void][TS]::PostCmd([IntPtr][int64]$t.Hwnd, $rem); Start-Sleep -Milliseconds 400
    $lr = @(TLog $t | ? { $_ -match "listener remove" })
    Check "clip-release" "the listener the app added in the gap is in the REAL list after the detach (RemoveClipboardFormatListener says TRUE)" ($lr.Count -eq 1 -and $lr[0] -match "ok=1") "$($la -join ' | ') | $($lr -join ' | ')"
    Check "clip-release" "the user's real clipboard sequence number did not move ($seq0 -> $([TS]::GetClipboardSequenceNumber()))" ([TS]::GetClipboardSequenceNumber() -eq $seq0)
    KillT $t
}

# ---- inject-check: injection re-checks the process, the DLL checks itself (no clipboard involved; can run against an older build) ----
if (Want "inject-check") {
    $dllOf = { param($p) Join-Path $env:TEMP "vcursor-dll-$p.log" }
    $seq0 = [TS]::GetClipboardSequenceNumber()
    # InjectDll re-checks the process it opened (creation time, image); the DLL refuses a program the policy does not allow
    if (-not ("HandInject" -as [type])) {
        Add-Type -ReferencedAssemblies System.Core -TypeDefinition @"
using System; using System.Runtime.InteropServices;
public static class HandInject {
    [DllImport("kernel32.dll", SetLastError = true)] static extern IntPtr OpenProcess(uint a, bool i, uint pid);
    [DllImport("kernel32.dll", SetLastError = true)] static extern IntPtr VirtualAllocEx(IntPtr p, IntPtr a, UIntPtr n, uint t, uint pr);
    [DllImport("kernel32.dll", SetLastError = true)] static extern bool WriteProcessMemory(IntPtr p, IntPtr a, byte[] b, UIntPtr n, out UIntPtr w);
    [DllImport("kernel32.dll", SetLastError = true)] static extern IntPtr CreateRemoteThread(IntPtr p, IntPtr sa, UIntPtr ss, IntPtr start, IntPtr arg, uint f, out uint id);
    [DllImport("kernel32.dll")] static extern uint WaitForSingleObject(IntPtr h, uint ms);
    [DllImport("kernel32.dll")] static extern bool GetExitCodeThread(IntPtr h, out uint code);
    [DllImport("kernel32.dll")] static extern bool CloseHandle(IntPtr h);
    [DllImport("kernel32.dll", CharSet = CharSet.Ansi)] static extern IntPtr GetProcAddress(IntPtr m, string n);
    [DllImport("kernel32.dll", CharSet = CharSet.Unicode)] static extern IntPtr GetModuleHandle(string n);
    // a hand-made injection (LoadLibraryW in a remote thread), like the exe's but without any of its checks; returns the thread's exit code (the low 32 bits of the HMODULE, 0 = failed).
    // handover: the layers to hand over the way vcursor.exe does (a named mapping Local\vcursor-policy-<pid>, "vcursor-policy 2\n" + the layers at
    // offset 16; Layers() below makes them), null = no mapping at all
    public static uint Load(uint pid, string dll, string handover) {
        System.IO.MemoryMappedFiles.MemoryMappedFile map = null;
        if (!string.IsNullOrEmpty(handover)) {   // PowerShell passes $null as ""
            map = System.IO.MemoryMappedFiles.MemoryMappedFile.CreateNew("Local\\vcursor-policy-" + pid, 512 * 1024);
            using (var v = map.CreateViewAccessor()) { byte[] t = System.Text.Encoding.UTF8.GetBytes("vcursor-policy 2\n" + handover); v.WriteArray(16, t, 0, t.Length); }
        }
        try { return LoadNow(pid, dll); } finally { if (map != null) { System.Threading.Thread.Sleep(1500); map.Dispose(); } }
    }
    // the hand-over's layers, top first: "<source>\n<byte count>\n<policy text>" each (vcursor.exe's sources are "<full path> (<via>)")
    public static string Layers(string[] sources, string[] texts) {
        var sb = new System.Text.StringBuilder();
        for (int i = 0; i < texts.Length; ++i) sb.Append(sources[i] + "\n" + System.Text.Encoding.UTF8.GetByteCount(texts[i]) + "\n" + texts[i]);
        return sb.ToString();
    }
    static uint LoadNow(uint pid, string dll) {
        IntPtr p = OpenProcess(0x1F0FFF, false, pid);
        if (p == IntPtr.Zero) return 0;
        byte[] b = System.Text.Encoding.Unicode.GetBytes(dll + "\0");
        IntPtr mem = VirtualAllocEx(p, IntPtr.Zero, (UIntPtr)b.Length, 0x3000, 4);
        UIntPtr w; WriteProcessMemory(p, mem, b, (UIntPtr)b.Length, out w);
        uint tid; IntPtr t = CreateRemoteThread(p, IntPtr.Zero, UIntPtr.Zero, GetProcAddress(GetModuleHandle("kernel32.dll"), "LoadLibraryW"), mem, 0, out tid);
        uint code = 0;
        if (t != IntPtr.Zero) { WaitForSingleObject(t, 15000); GetExitCodeThread(t, out code); CloseHandle(t); }
        CloseHandle(p);
        return code;
    }
}
"@
    }
    $fd = Join-Path $Out "fake-inj"; New-Item -ItemType Directory -Force $fd | Out-Null
    foreach ($n in "vctest-helper.exe", "vctest protected.exe", "vctest Z.exe") { Copy-Item $tt (Join-Path $fd $n) -Force }
    $ok1 = NewTarget @("--title", "vcursor tb injok") "inj-ok" (Join-Path $fd "vctest Z.exe")
    $ok2 = NewTarget @("--title", "vcursor tb injok2") "inj-ok2" (Join-Path $fd "vctest Z.exe")
    $ok3 = NewTarget @("--title", "vcursor tb injok3") "inj-ok3" (Join-Path $fd "vctest Z.exe")
    $ok4 = NewTarget @("--title", "vcursor tb injok4") "inj-ok4" (Join-Path $fd "vctest Z.exe")
    $ok5 = NewTarget @("--title", "vcursor tb injok5") "inj-ok5" (Join-Path $fd "vctest Z.exe")
    $f14 = NewTarget @("--title", "vcursor tb injsb") "inj-14" (Join-Path $fd "vctest-helper.exe")
    $fow = NewTarget @("--title", "vcursor tb injown") "inj-owner" (Join-Path $fd "vctest protected.exe")
    $mods = { param($t) @((Get-Process -Id $t.Pid).Modules | ? { $_.ModuleName -match "vcursor" }).Count }
    $pipe = { param($t) [System.IO.Directory]::GetFiles("\\.\pipe\") -contains "\\.\pipe\vcursor-$($t.Pid)" }
    # a pid reused since the selection: the creation time the controller recorded is not the process's
    $r = VC "inject stale stamp" @("_selftest", "inject", "--pid", "$($ok1.Pid)", "--stale", "1")
    Check "inject-check" "injectDll refuses a process whose creation time is not the one recorded at the selection (the allowed program, a reused pid): exit 1, nothing injected" ($r.Code -eq 1 -and $r.Text -match "not the process that was selected" -and (& $mods $ok1) -eq 0 -and -not (& $pipe $ok1)) "$($r.Text) | vcursor modules: $(& $mods $ok1)"
    # the pid now belongs to a program the policy refuses, with a matching stamp: the image decides on the very handle
    $r = VC "inject refused program" @("_selftest", "inject", "--pid", "$($f14.Pid)")
    Check "inject-check" "injectDll re-checks the image: 'vctest-helper.exe' (refused by a rule) is refused even with a matching creation time (exit 1, nothing injected)" ($r.Code -eq 1 -and $r.Text -match "does not allow" -and $r.Text -match "nothing injected" -and (& $mods $f14) -eq 0) "$($r.Text) | vcursor modules: $(& $mods $f14)"
    $r = VC "inject protected" @("_selftest", "inject", "--pid", "$($fow.Pid)")
    Check "inject-check" "injectDll re-checks the image: 'vctest protected.exe' is refused (exit 1, nothing injected)" ($r.Code -eq 1 -and $r.Text -match "is protected" -and (& $mods $fow) -eq 0) "$($r.Text) | vcursor modules: $(& $mods $fow)"
    $r = VC "inject allowed" @("_selftest", "inject", "--pid", "$($ok1.Pid)")
    Start-Sleep -Milliseconds 600
    Check "inject-check" "control: the same call with the true creation time on the allowed program injects (exit 0) and the DLL opens its pipe" ($r.Code -eq 0 -and (& $mods $ok1) -ge 1 -and (& $pipe $ok1)) $r.Text
    # the DLL's own check: a hand-made injection (no exe before it) into a refused program, with the policy handed over like vcursor.exe does
    # (the test policy, and the per-user policy under it when it exists: its full path and its exact text); into an allowed program without
    # any hand-over (it was not loaded by vcursor.exe: it refuses itself as well); and, while the per-user file exists, with a hand-over that
    # leaves it out or carries another text under its name (the DLL refuses both: the per-user policy applies whenever it exists)
    $testText = [System.IO.File]::ReadAllText($testPolicy)
    $userFile = Get-UserPolicyFile; $hasUser = Test-Path -LiteralPath $userFile
    $userSrc = @(); $userTxt = @()
    if ($hasUser) { $userSrc = @("$userFile (per-user)"); $userTxt = @([System.Text.Encoding]::UTF8.GetString([System.IO.File]::ReadAllBytes($userFile))) }
    $polText = [HandInject]::Layers(@("$testPolicy (VCURSOR_POLICY)") + $userSrc, @($testText) + $userTxt)
    $allow = '{ "vcursor_policy": 1, "default": "allow" }'
    $permissive = [HandInject]::Layers(@("permissive.json (--policy)", "$testPolicy (VCURSOR_POLICY)") + $userSrc, @($allow, $testText) + $userTxt)   # a permissive top layer
    $noUser = [HandInject]::Layers(@("$testPolicy (VCURSOR_POLICY)"), @($testText))
    $forged = [HandInject]::Layers(@("$testPolicy (VCURSOR_POLICY)", "$userFile (per-user)"), @($testText, $allow))
    $inj = Join-Path $Out "inj"; New-Item -ItemType Directory -Force $inj | Out-Null
    $stamp = (Get-Date).ToString("HHmmssfff")
    $dllSrc = Join-Path $root "build\vcursor.dll"
    $k = 0
    $cases = @(@($f14, "vctest-helper", $polText, ""), @($fow, "vctest protected", $polText, ""), @($fow, "vctest protected", $permissive, " (a permissive policy on top of the one that protects it)"),
               @($ok3, "vctest Z (no hand-over)", $null, ""))
    if ($hasUser) { $cases += , @($ok4, "vctest Z", $noUser, " (a hand-over without the per-user policy, which exists)"); $cases += , @($ok5, "vctest Z", $forged, " (a permissive text under the per-user policy's name)") }
    else { Info "inject-check" "no per-user policy on this account: the hand-overs that leave it out are not tried" }
    $cases += , @($ok2, "vctest Z", $polText, "control")
    foreach ($x in $cases) {
        $copy = Join-Path $inj ("vcursor-selfcheck-$stamp-$((++$k))-" + ($x[1] -replace " ", "") + ".dll")
        Copy-Item $dllSrc $copy -Force
        $old = & $dllOf $x[0].Pid; if (Test-Path $old) { Remove-Item -Force $old }   # a log of an earlier process with this pid would answer for it
        $code = [HandInject]::Load([uint32]$x[0].Pid, $copy, $x[2])
        L "hand injection of $copy into pid $($x[0].Pid) ($($x[1])): LoadLibraryW exit code $code"
        Start-Sleep -Milliseconds 600
        $log = & $dllOf $x[0].Pid
        $refused = (Test-Path $log) -and @(Get-Content $log | ? { $_ -match "refused by the target policy" }).Count -ge 1
        $pp = & $pipe $x[0]
        if ($x[3] -eq "control") {
            Check "inject-check" "control: the DLL loaded by hand into an allowed program ('vctest Z.exe') with the policy handed over starts normally: pipe present, no refusal" ($code -ne 0 -and $pp -and -not $refused) "loaded=$code pipe=$pp refused=$refused"
        } else {
            Check "inject-check" "the DLL loaded by hand into '$($x[1]).exe'$($x[3]) refuses itself: no pipe, the log says refused by the target policy" ($code -ne 0 -and -not $pp -and $refused) "loaded=$code pipe=$pp refused=$refused"
            Check "inject-check" "...and it unloads itself (no vcursor module is left in '$($x[1]).exe': a refused DLL is not pinned)" ((& $mods $x[0]) -eq 0) "vcursor modules: $(& $mods $x[0])"
        }
    }
    Check "inject-check" "the user's real clipboard sequence number did not move ($seq0 -> $([TS]::GetClipboardSequenceNumber()))" ([TS]::GetClipboardSequenceNumber() -eq $seq0)
    Detach $ok1
    foreach ($x in $ok1, $ok2, $ok3, $ok4, $ok5, $f14, $fow) { KillT $x }
}

if (Want "drain-gap") {
    # The drain-gap test seam sends only to windows of its own process. A window of another process (here: a second testtarget that has no vcursor
    # DLL, never attached; it stands for any app of the owner's, whose clipboard is the real one) is refused when the seam is armed. The command used is "Busy 700 ms":
    # it writes nothing to any clipboard, so a build WITHOUT the check cannot hurt either (it would only make the foreign target log a busy handler). Nothing here posts
    # to the foreign window; the real clipboard is only read.
    $seq0 = [TS]::GetClipboardSequenceNumber()
    $t = NewTarget @("--title", "vcursor tb gap own") "drain-gap"; $id = "$($t.Pid)"; MoveTo $t $TPX $TPY
    $f = NewTarget @("--title", "vcursor tb gap foreign") "drain-gap-foreign"; Start-Sleep -Milliseconds 400
    VC "attach" @("attach", "--pid", $id, "--no-overlay") | Out-Null
    $busyOwn = [TS]::MenuId([IntPtr][int64]$t.Hwnd, "File", "Busy 700 ms"); $busyFor = [TS]::MenuId([IntPtr][int64]$f.Hwnd, "File", "Busy 700 ms")
    Check "drain-gap" "setup: the foreign window ($($f.Hwnd), pid $($f.Pid)) belongs to a second testtarget without a vcursor DLL; both 'Busy 700 ms' ids were read from the menus (nothing is posted)" ($busyOwn -gt 0 -and $busyFor -gt 0 -and $f.Pid -ne $t.Pid -and $f.Hwnd -and (@((Get-Process -Id $f.Pid).Modules | ? { $_.ModuleName -match "^vcursor.*\.dll$" }).Count -eq 0)) "own $($t.Hwnd):$busyOwn foreign $($f.Hwnd):$busyFor"
    $dll = Join-Path $env:TEMP "vcursor-dll-$id.log"
    $lines0 = if (Test-Path $dll) { @(Get-Content $dll).Count } else { 0 }
    $arm = VC "gap commands, foreign first" @("raw", "--pid", $id, "_sim", "clipgapcmd=$($f.Hwnd):$busyFor+$($t.Hwnd):$busyOwn")
    Check "drain-gap" "the seam is armed with a foreign window and, as a control, the target's own" ($arm.Code -eq 0) $arm.Text
    $det = VC "detach" @("detach", "--pid", $id)
    $st = VC "status after" @("status", "--pid", $id)
    Check "drain-gap" "the detach finished (state=detached)" ($det.Code -eq 0 -and $st.Text -match "state=detached") "$($det.Text) | $($st.Text)"
    $dl = if (Test-Path $dll) { @(Get-Content $dll | Select-Object -Skip $lines0) } else { @() }
    $fh = ($f.Hwnd -replace "^0x", "")
    $refused = @($dl | ? { $_ -match "(?i)window 0*$fh is not a window of this process.*not armed" })
    $oh = ($t.Hwnd -replace "^0x", "")
    $sentOwn = @($dl | ? { $_ -match "(?i)test seam: command $busyOwn sent to window 0*$oh in the drain gap, session still Draining: handled" })
    $sentFor = @($dl | ? { $_ -match "(?i)sent to window 0*$fh\b" })
    Check "drain-gap" "the DLL log: the foreign window was refused when the seam was armed ('not a window of this process'), and nothing was ever sent to it" ($refused.Count -eq 1 -and $sentFor.Count -eq 0) "refused=$($refused.Count) sentToForeign=$($sentFor.Count)"
    Check "drain-gap" "control: the command for the target's own window was sent in the drain gap and handled (the seam still works for its own process)" ($sentOwn.Count -eq 1) "dll log: $($sentOwn -join ' | ')"
    Start-Sleep -Milliseconds 900
    $bOwn = @(TLog $t | ? { $_ -match "busy 700 ms begins" }); $bFor = @(TLog $f | ? { $_ -match "busy 700 ms begins" })
    Check "drain-gap" "the target logs agree: the own window ran its busy handler once, the foreign window never did" ($bOwn.Count -eq 1 -and $bFor.Count -eq 0) "own=$($bOwn.Count) foreign=$($bFor.Count)"
    Check "drain-gap" "the user's real clipboard sequence number did not move ($seq0 -> $([TS]::GetClipboardSequenceNumber()))" ([TS]::GetClipboardSequenceNumber() -eq $seq0)
    KillT $t; KillT $f
}

if (Want "run-identity") {
    # Every step of a `run` re-checks that the pid is still the selected process, also the steps that inject nothing (windows: WM_GETTEXT, shot:
    # PrintWindow, wait-idle: WM_NULL). `_pidreuse` (VCURSOR_TEST=1) moves the recorded creation time, which is what a reused pid looks like to the next step.
    $t = NewTarget @() "run-identity"; $id = "$($t.Pid)"; MoveTo $t $TPX $TPY; Start-Sleep -Milliseconds 400
    $never = Join-Path $Out "run-identity-never.png"; if (Test-Path $never) { Remove-Item $never }
    $r = VC "run control" @("run", "--pid", $id, "-") "windows`nwait 50`nwindows`n"
    Check "run-identity" "control: a run whose target stays the same runs every step (exit 0)" ($r.Code -eq 0 -and $r.Text -match "step 3 windows") $r.Text
    $r = VC "run pid reused" @("run", "--pid", $id, "-") "windows`n_pidreuse`nwindows`nshot --out `"$never`"`n"
    Check "run-identity" "a step after the pid looks reused is refused, nothing is sent to it (exit 1, 'not the process that was selected')" ($r.Code -eq 1 -and $r.Text -match "step 1 windows" -and $r.Text -match "err step 3 windows: .*not the process that was selected") $r.Text
    Check "run-identity" "...and the steps after that one never ran (no shot file)" (-not (Test-Path $never))
    $steps = Join-Path $Out "run-identity-steps.txt"; Set-Content $steps "wait 2500`nwindows`nwait-idle --timeout 1000" -Encoding ascii
    $so = Join-Path $Out "run-identity.out"; $se = Join-Path $Out "run-identity.err"
    $rp = Start-Process $v -ArgumentList "run", "--pid", $id, "`"$steps`"" -PassThru -WindowStyle Hidden -RedirectStandardOutput $so -RedirectStandardError $se
    $null = $rp.Handle   # keeps the exit code readable after the process ends
    Start-Sleep -Milliseconds 700; KillT $t
    [void]$rp.WaitForExit(15000)
    $txt = (@(Get-Content $so -ErrorAction SilentlyContinue) + @(Get-Content $se -ErrorAction SilentlyContinue)) -join " | "
    L "[run, target killed during the wait] exit $($rp.ExitCode): $txt"
    Check "run-identity" "the target exits during a wait step: the next step is refused (exit 1, 'has exited'), not sent to the pid" ($rp.ExitCode -eq 1 -and $txt -match "err step 2 windows: pid $id has exited") $txt
}

# ---- busy: busy UI thread (attach does not wait for the app's UI thread to answer WM_GETTEXT), a minimised main window, windows ----
if (Want "busy") {
    $t = NewTarget @() "b"; $id = "$($t.Pid)"; MoveTo $t $TPX $TPY; Start-Sleep -Milliseconds 400
    VC "attach once" @("attach", "--pid", $id, "--no-overlay") | Out-Null
    Detach $t
    $busy = [TS]::MenuId([IntPtr][int64]$t.Hwnd, "File", "Busy 700 ms")
    [void][TS]::PostCmd([IntPtr][int64]$t.Hwnd, $busy); Start-Sleep -Milliseconds 80
    $r = VC "attach while busy (the DLL picks the window)" @("raw", "--pid", $id, "attach")
    Check "busy" "attach with no main= (the DLL's own window pick) while the UI thread is stuck in a 700 ms handler returns without waiting for it (< 450 ms: no WM_GETTEXT to the busy thread)" ($r.Code -eq 0 -and $r.Ms -lt 450) "$($r.Ms) ms: $($r.Text -replace 'hooks=".*"', '')"
    Start-Sleep -Milliseconds 800
    [void][TS]::PostCmd([IntPtr][int64]$t.Hwnd, $busy); Start-Sleep -Milliseconds 80
    $w0 = VC "windows while busy" @("windows", "--pid", $id)
    Check "busy" "windows (titles from the system, no WM_GETTEXT) answers while the UI thread is busy, in well under the old 300 ms per window" ($w0.Code -eq 0 -and $w0.Ms -lt 450 -and $w0.Text -match "MAIN") "$($w0.Ms) ms"
    Start-Sleep -Milliseconds 800
    Detach $t
    # The only top-level window is minimised: it is still the MAIN one (the old rule said there was no window), and shot says why
    [void][TS]::ShowWindow([IntPtr][int64]$t.Hwnd, 7); Start-Sleep -Milliseconds 500   # SW_SHOWMINNOACTIVE
    $w1 = VC "windows minimised" @("windows", "--pid", $id)
    Check "busy" "a minimised main window is listed as MAIN (iconic), not as 'no window'" ($w1.Code -eq 0 -and $w1.Text -match "MAIN visible iconic") $w1.Text
    $s1 = VC "shot minimised" @("shot", "--pid", $id, "--out", "$Out\b-minimised.png")
    Check "busy" "shot of a minimised window says it is minimised (not 'no visible top-level window')" ($s1.Code -ne 0 -and $s1.Text -match "minimised") $s1.Text
    $a = VC "attach minimised" @("raw", "--pid", $id, "attach")
    Check "busy" "the DLL's own pick finds the minimised window too (attach has an anchor)" ($a.Code -eq 0 -and $a.Text -match "main=0x[0-9A-Fa-f]+ " -and $a.Text -notmatch "main=0x0 ") ($a.Text -replace 'hooks=".*"', '')
    Detach $t; KillT $t
}

# ---- hook-order: where the hooks sit
if (Want "hook-order") {
    $ntOf = { param($s) $m = [regex]::Match($s, 'hooks="(\d+) at win32u/impl \[([^\]]*)\]'); if ($m.Success) { [pscustomobject]@{ N = [int]$m.Groups[1].Value; List = @($m.Groups[2].Value -split ' ') } } else { [pscustomobject]@{ N = -1; List = @() } } }
    $hooksOf = { param($s) [regex]::Match($s, 'hooks="[^"]*"').Value }
    $want = @("ShowWindow", "SetWindowPos", "SetWindowPlacement", "DefWindowProcW@impl")
    $p = NewTarget @() "h-plain"
    $a = VC "attach plain" @("attach", "--pid", "$($p.Pid)", "--no-overlay")
    $pn = & $ntOf $a.Text
    Check "hook-order" "plain target: ShowWindow, SetWindowPos, SetWindowPlacement at win32u, DefWindowProcW at its implementation, nothing read past another hook" ($a.Code -eq 0 -and @($want | ? { $pn.List -notcontains $_ }).Count -eq 0 -and $a.Text -notmatch "past another hook") (& $hooksOf $a.Text)
    Detach $p; KillT $p
    $t = NewTarget @("--prehook") "h-pre"; $id = "$($t.Pid)"
    $pre = @(TLog $t | ? { $_ -match "prehook: 4 of 4 installed" }).Count -eq 1
    $a = VC "attach prehook" @("attach", "--pid", $id, "--no-overlay")
    $tn = & $ntOf $a.Text
    Check "hook-order" "--prehook target (inline hooks on user32 ShowWindow, SetWindowPos, SetWindowPlacement, DefWindowProcW first): the same hooks at win32u / impl as the plain target, those four read past another hook" ($pre -and $a.Code -eq 0 -and $tn.N -eq $pn.N -and @($want | ? { $tn.List -notcontains $_ }).Count -eq 0 -and $a.Text -match "past another hook \[ShowWindow SetWindowPos SetWindowPlacement DefWindowProcW\]") "prehook-log=$pre plain=$($pn.N) prehook=$($tn.N) $(& $hooksOf $a.Text)"
    VC "modal dialog" @("menu", "--pid", $id, "File>Modal dialog") | Out-Null; Start-Sleep -Milliseconds 1200
    $c = VC "calls" @("calls", "--pid", $id)
    VC "enter" @("key", "--pid", $id, "enter") | Out-Null; Start-Sleep -Milliseconds 600
    $closed = @(TLog $t | ? { $_ -match "modal result=1" }).Count -eq 1
    Check "hook-order" "--prehook target: the MessageBox's show (user32's dialog manager calls win32u directly) reaches the ShowWindow hook from user32, the app takes no real foreground (fg-restored=0), Enter closes it" ($c.Text -match " ShowWindow=\d+\{[^}]*user32\.dll:" -and $c.Text -match "fg-restored=0 " -and $closed) "closed=$closed $($c.Text -replace 'hooks="[^"]*" ', '')"
    Detach $t; KillT $t
}
# ---- title-bar: the title bar and the borders (a click on a title-bar button must not hang the UI thread in the system's tracking loop) ----
# The buttons' rectangles come from the target's log (WM_GETTITLEBARINFOEX, physical screen pixels) and are clicked with --screen. "Pumps" posts a
# command through the menu (WM_COMMAND, posted): only a thread that runs its own message loop handles it; a modal tracking loop answers
# sent messages, so a WM_NULL would not tell.
function TitleBar($t) {
    $l = @(TLog $t | ? { $_ -match " titlebar window=" } | Select-Object -Last 1)
    if (-not $l.Count) { return $null }
    $o = @{}
    foreach ($k in "window", "caption", "min", "max", "close") {
        $m = [regex]::Match($l[0], " $k=(-?\d+),(-?\d+),(-?\d+),(-?\d+)")
        $o[$k] = [pscustomobject]@{ L = [int]$m.Groups[1].Value; T = [int]$m.Groups[2].Value; R = [int]$m.Groups[3].Value; B = [int]$m.Groups[4].Value
                                    X = [int](([int]$m.Groups[1].Value + [int]$m.Groups[3].Value) / 2); Y = [int](([int]$m.Groups[2].Value + [int]$m.Groups[4].Value) / 2) }
    }
    return [pscustomobject]$o
}
# The buttons themselves are found by hit-testing along the caption (the WM_GETTITLEBARINFOEX rectangles of a themed window did not match
# the buttons DWM draws: measured 30-55 px off at 120 DPI), from the right edge inwards: the middle of each run of HTMINBUTTON / HTMAXBUTTON / HTCLOSE.
function WithButtons($t, $tb) {
    $xs = @{ 8 = @(); 9 = @(); 20 = @() }
    for ($x = $tb.window.R - 2; $x -gt $tb.window.R - 320; $x -= 3) {
        $h = VC "hit caption" @("hit", "--pid", "$($t.Pid)", "--screen", "$x", "$($tb.caption.Y)")
        $c = [regex]::Match($h.Text, " code=(\d+) ").Groups[1].Value
        if ($c -and $xs.ContainsKey([int]$c)) { $xs[[int]$c] += $x }
        if ($c -eq "2" -and $xs[8].Count) { break }   # past the minimise button: the caption
    }
    foreach ($k in @(@("min", 8), @("max", 9), @("close", 20))) {
        $v = @($xs[$k[1]])
        if ($v.Count) { $tb.($k[0]).X = [int](($v | Measure-Object -Minimum -Maximum | % { ($_.Minimum + $_.Maximum) / 2 })); $tb.($k[0]).Y = $tb.caption.Y }
        else { $tb.($k[0]).X = -99999 }
    }
    return $tb
}
function Pumps($t) {
    if ($t.Proc.HasExited) { return $false }
    $n0 = @(TLog $t | ? { $_ -match " state fg=" }).Count
    VC "pumps?" @("menu", "--pid", "$($t.Pid)", "File>Log state") | Out-Null
    for ($i = 0; $i -lt 15; $i++) { Start-Sleep -Milliseconds 100; if (@(TLog $t | ? { $_ -match " state fg=" }).Count -gt $n0) { return $true } }
    return $false
}
function StatusOf($t) { return (VC "status" @("status", "--pid", "$($t.Pid)")).Text }
function NcTarget([string]$tag) {
    $t = NewTarget @() $tag
    $a = VC "attach" @("attach", "--pid", "$($t.Pid)", "--no-overlay")
    return $t
}
if (Want "title-bar") {
    # Close button: the window closes (the app gets SC_CLOSE, then WM_CLOSE) and the process ends
    $t = NcTarget "nc-close"; $tb = WithButtons $t (TitleBar $t)
    $r = VC "click close" @("click", "--pid", "$($t.Pid)", "--screen", "$($tb.close.X)", "$($tb.close.Y)")
    $gone = $t.Proc.WaitForExit(3000)
    $r.Code = if ($r.Code -ne 0 -and $r.Text -match "pipe closed") { 0 } else { $r.Code }   # the process may end before the click's reply is written
    $sc = @(TLog $t | ? { $_ -match "main WM_SYSCOMMAND wp=0xF060" }).Count -ge 1 -and @(TLog $t | ? { $_ -match "main WM_CLOSE" }).Count -ge 1
    Check "title-bar" "a click on the title bar's close button closes the window like a real click (SC_CLOSE, WM_CLOSE, the process ends within 3 s)" ($r.Code -eq 0 -and $sc -and $gone) "exit=$($r.Code) syscommand+close=$sc ended=$gone"
    KillT $t
    # Minimise button: SC_MINIMIZE, the window is minimised, the UI thread keeps pumping, no real foreground
    $t = NcTarget "nc-min"; $tb = WithButtons $t (TitleBar $t)
    $r = VC "click min" @("click", "--pid", "$($t.Pid)", "--screen", "$($tb.min.X)", "$($tb.min.Y)")
    Start-Sleep -Milliseconds 500
    $pump = Pumps $t; $st = StatusOf $t
    $min = @(TLog $t | ? { $_ -match "main WM_SYSCOMMAND wp=0xF020" }).Count -ge 1 -and @(TLog $t | ? { $_ -match " state fg=.* iconic=1" }).Count -ge 1
    Check "title-bar" "a click on the minimise button minimises (SC_MINIMIZE, IsIconic), the UI thread keeps pumping, fg-restored=0" ($r.Code -eq 0 -and $min -and $pump -and $st -match "fg-restored=0 ") "minimised=$min pumps=$pump $(Field $st 'fg-restored')"
    KillT $t
    # Maximise button: virtual maximise (the work area of the window's own monitor), a second click on it restores
    $t = NcTarget "nc-max"; $tb = WithButtons $t (TitleBar $t)
    Assert-WindowOffAvoided ([IntPtr][int64]$t.Hwnd) "nc-max target before the maximise" $t.Pid
    $r = VC "click max" @("click", "--pid", "$($t.Pid)", "--screen", "$($tb.max.X)", "$($tb.max.Y)")
    Start-Sleep -Milliseconds 600
    Assert-WindowOffAvoided ([IntPtr][int64]$t.Hwnd) "nc-max target maximised" $t.Pid
    $pump = Pumps $t; $w1 = VC "windows" @("windows", "--pid", "$($t.Pid)")
    $max = @(TLog $t | ? { $_ -match "main WM_SYSCOMMAND wp=0xF030" }).Count -ge 1 -and $w1.Text -match "MAIN visible .*zoomed=1"
    Check "title-bar" "a click on the maximise button maximises (SC_MAXIMIZE, virtual: zoomed=1 on its own monitor), the UI thread keeps pumping" ($r.Code -eq 0 -and $max -and $pump) "maximised=$max pumps=$pump"
    $tb2 = TitleBar $t   # Pumps logged the title bar again: the maximised window's buttons
    if ($tb2) { $tb2 = WithButtons $t $tb2 }
    if ($max -and $tb2) {
        $r = VC "click restore" @("click", "--pid", "$($t.Pid)", "--screen", "$($tb2.max.X)", "$($tb2.max.Y)")
        Start-Sleep -Milliseconds 600
        $w2 = VC "windows" @("windows", "--pid", "$($t.Pid)")
        Check "title-bar" "a second click on that button restores (SC_RESTORE, zoomed=0, the old rectangle)" (@(TLog $t | ? { $_ -match "main WM_SYSCOMMAND wp=0xF120" }).Count -ge 1 -and $w2.Text -match "MAIN visible .*zoomed=0" -and $w2.Text -match "rect=$($tb.window.L),$($tb.window.T),$($tb.window.R),$($tb.window.B)") $w2.Text
    }
    KillT $t
    # Press on the close button, release elsewhere: nothing (a real click works the same), and the thread is not stuck
    $t = NcTarget "nc-off"; $tb = WithButtons $t (TitleBar $t)
    VC "down on close" @("down", "--pid", "$($t.Pid)", "--screen", "$($tb.close.X)", "$($tb.close.Y)") | Out-Null
    VC "move away" @("move", "--pid", "$($t.Pid)", "--screen", "$($tb.caption.L + 80)", "$($tb.caption.Y)") | Out-Null
    VC "up" @("up", "--pid", "$($t.Pid)") | Out-Null
    Start-Sleep -Milliseconds 300
    $pump = Pumps $t
    Check "title-bar" "press on the close button, release on the caption: no SC_CLOSE, the window stays, the UI thread keeps pumping" ($pump -and -not $t.Proc.HasExited -and @(TLog $t | ? { $_ -match "wp=0xF060" }).Count -eq 0) "pumps=$pump"
    # A click on the title bar: the app gets SC_MOVE, the window does not move, no real foreground (DefWindowProc activated it for real).
    # Not run against a build without the title-bar handling (no keys= in status): there the click makes the target the REAL foreground for a moment.
    $ncClick = (StatusOf $t) -match " keys="
    if (-not $ncClick) { Info "title-bar" "skipped: this build would take the real foreground on a title-bar click (the old behaviour, fg-restored=1)" }
    $r = if ($ncClick) { VC "click caption" @("click", "--pid", "$($t.Pid)", "--screen", "$($tb.caption.L + 80)", "$($tb.caption.Y)") } else { [pscustomobject]@{ Code = -1; Text = "skipped" } }
    Start-Sleep -Milliseconds 300
    $pump = Pumps $t; $st = StatusOf $t
    $tb3 = TitleBar $t
    if ($ncClick) { Check "title-bar" "a click on the title bar: SC_MOVE reaches the app, no move loop, the window stays, the UI thread pumps, fg-restored=0" ($r.Code -eq 0 -and $pump -and $st -match "fg-restored=0 " -and @(TLog $t | ? { $_ -match "main WM_SYSCOMMAND wp=0xF012" }).Count -ge 1 -and $tb3.window.L -eq $tb.window.L -and $tb3.window.T -eq $tb.window.T) "pumps=$pump $(Field $st 'fg-restored') rect=$($tb3.window.L),$($tb3.window.T)" }
    # A drag from the title bar or a border is refused before anything is sent (not run against an old build: there the press starts
    # the system's move / size loop, which takes the real foreground and reads the real mouse)
    if (-not $ncClick) { Info "title-bar" "skipped: this build would run the system's move / size loop" } else {
    $r = VC "drag caption" @("drag", "--pid", "$($t.Pid)", "--screen", "$($tb.caption.L + 80)", "$($tb.caption.Y)", "$($tb.caption.L + 140)", "$($tb.caption.Y + 30)", "--steps", "6")
    Check "title-bar" "drag from the title bar: refused with a reason (exit 1), nothing sent" ($r.Code -eq 1 -and $r.Text -match "title bar" -and $r.Text -match "nothing was sent") $r.Text
    $bx = $null
    foreach ($dx in 1..10) { $h = VC "hit border" @("hit", "--pid", "$($t.Pid)", "--screen", "$($tb.window.R - $dx)", "$([int](($tb.window.T + $tb.window.B) / 2))"); if ($h.Text -match " code=11 ") { $bx = $tb.window.R - $dx; break } }
    if ($bx) {
        $y = [int](($tb.window.T + $tb.window.B) / 2)
        $r = VC "drag border" @("drag", "--pid", "$($t.Pid)", "--screen", "$bx", "$y", "$($bx - 60)", "$y", "--steps", "6")
        Start-Sleep -Milliseconds 300
        $tb4 = TitleBar $t; [void](Pumps $t); $tb4 = TitleBar $t
        Check "title-bar" "drag from the right border: refused (exit 1), the window keeps its size" ($r.Code -eq 1 -and $r.Text -match "border" -and $tb4.window.R -eq $tb.window.R) "$($r.Text) right=$($tb4.window.R)"
    } else { Info "title-bar" "no HTRIGHT found next to the right edge (no border drag case)" }
    }
    # The list box's non-client scroll bar (the system's scroll loop reads posted messages): one line down, no hang
    $lb = [regex]::Match("$(TLog $t | ? { $_ -match " state fg=" } | Select-Object -Last 1)", "lbtop=(\d+)").Groups[1].Value
    $hs = VC "hit scroll arrow" @("hit", "--pid", "$($t.Pid)", "--client", "542", "326")
    $r = VC "click scroll arrow" @("click", "--pid", "$($t.Pid)", "--client", "542", "326")
    Start-Sleep -Milliseconds 300
    $pump = Pumps $t
    $lb2 = [regex]::Match("$(TLog $t | ? { $_ -match " state fg=" } | Select-Object -Last 1)", "lbtop=(\d+)").Groups[1].Value
    Check "title-bar" "a click on a list box's scroll-bar arrow (non-client) scrolls it and the UI thread keeps pumping" ($r.Code -eq 0 -and $hs.Text -match "code=7 " -and $pump -and [int]$lb2 -gt [int]$lb) "top $lb -> $lb2 pumps=$pump $($hs.Text)"
    Detach $t; KillT $t
}

# ---- held-drag: drags held open across commands: keydown / keyup, move --steps, a key or the right button in the middle ----
# The track's events: event 0 under client 90,90, event 1 under 250,90 (main window client coordinates). The target logs the Alt state at the press,
# on every drag move and at the release; Alt at the release duplicates the event; Esc (polled like a drag loop does) or the right button cancels.
function HdTarget([string]$tag) { $t = NewTarget @() $tag; VC "attach" @("attach", "--pid", "$($t.Pid)", "--no-overlay") | Out-Null; return $t }
function Hd($t, [string[]]$a) { return (VC $a[0] (@($a[0], "--pid", "$($t.Pid)") + @($a | Select-Object -Skip 1))) }
if (Want "held-drag") {
    # Drag --hold alt: Alt is down at the press, on every move and at the release (a modifier held from the start)
    $t = HdTarget "hd-hold"
    $r = Hd $t @("drag", "--client", "90", "90", "240", "130", "--steps", "8", "--hold", "alt")
    Start-Sleep -Milliseconds 300
    $tl = TLog $t
    $press = @($tl | ? { $_ -match "track WM_LBUTTONDOWN .*GetKeyState\[L=1 R=0 Alt=1 .*Async\[L=1 Alt=1\]" }).Count -eq 1
    $moves = @($tl | ? { $_ -match "track drag lp=.* alt=(\d)" } | % { [regex]::Match($_, "alt=(\d)").Groups[1].Value })
    Check "held-drag" "drag --hold alt: the app sees Alt down at the press (GetKeyState and GetAsyncKeyState), on every move and at the release (it duplicates)" ($r.Code -eq 0 -and $press -and $moves.Count -ge 6 -and @($moves | ? { $_ -ne "1" }).Count -eq 0 -and @($tl | ? { $_ -match "track WM_LBUTTONUP .*alt=1" }).Count -eq 1 -and @($tl | ? { $_ -match "DUPLICATED" }).Count -eq 1) "press=$press moves=$($moves -join '')"
    KillT $t
    # The same drag built from steps: keydown alt, down, move --steps, up, keyup alt (one `run` batch, as the MCP act tool sends it)
    $t = HdTarget "hd-steps"
    $r = VC "run held drag" @("run", "--pid", "$($t.Pid)", "-") "keydown alt`nstatus`ndown 90 90 --client`nmove 240 130 --steps 8 --client`nup`nkeyup alt`nstatus"
    Start-Sleep -Milliseconds 300
    $tl = TLog $t
    $press = @($tl | ? { $_ -match "track WM_LBUTTONDOWN .*Alt=1 .*Async\[L=1 Alt=1\]" }).Count -eq 1
    $moves = @($tl | ? { $_ -match "track drag lp=.* alt=(\d)" } | % { [regex]::Match($_, "alt=(\d)").Groups[1].Value })
    $held = $r.Lines | ? { $_ -match "^step 2 status: .* keys=alt " }; $freed = $r.Lines | ? { $_ -match "^step 7 status: .* keys=- " }
    Check "held-drag" "keydown alt + down + move --steps 8 + up + keyup alt: Alt at the press and on all 8 moves, the release duplicates; status keys=alt while held, keys=- after" ($r.Code -eq 0 -and $press -and $moves.Count -eq 8 -and @($moves | ? { $_ -ne "1" }).Count -eq 0 -and @($tl | ? { $_ -match "DUPLICATED" }).Count -eq 1 -and $held -and $freed) "exit=$($r.Code) press=$press moves=$($moves -join '') held=$([bool]$held) freed=$([bool]$freed) $($r.Text -replace '\s+', ' ')"
    KillT $t
    # Alt released in the middle of the drag: the moves after the keyup see Alt up, the release does not duplicate
    $t = HdTarget "hd-altup"
    $r = VC "run altup" @("run", "--pid", "$($t.Pid)", "-") "keydown alt`ndown 90 90 --client`nmove 160 110 --steps 4 --client`nkeyup alt`nmove 240 130 --steps 4 --client`nup"
    Start-Sleep -Milliseconds 300
    $tl = TLog $t
    $moves = (@($tl | ? { $_ -match "track drag lp=.* alt=(\d)" } | % { [regex]::Match($_, "alt=(\d)").Groups[1].Value }) -join "")
    Check "held-drag" "Alt released mid-drag (keyup alt between two move steps): moves 1111 then 0000, the release sees Alt up, no duplicate" ($r.Code -eq 0 -and $moves -eq "11110000" -and @($tl | ? { $_ -match "track WM_LBUTTONUP .*alt=0" }).Count -eq 1 -and @($tl | ? { $_ -match "DUPLICATED" }).Count -eq 0) "exit=$($r.Code) moves=$moves"
    KillT $t
    # Esc in the middle of an Alt drag cancels it: the event goes back, nothing is duplicated; Alt+Esc does not switch windows for real
    $t = HdTarget "hd-esc"
    $r = VC "run esc" @("run", "--pid", "$($t.Pid)", "-") "keydown alt`ndown 90 90 --client`nmove 200 120 --steps 6 --client`nkey esc`nmove 240 130 --steps 2 --client`nup`nkeyup alt"
    Start-Sleep -Milliseconds 300
    $tl = TLog $t; $st = StatusOf $t
    $cancel = @($tl | ? { $_ -match "track drag CANCELLED by=esc.* rect=30,20 .*Alt=1" }).Count -eq 1
    Check "held-drag" "Esc sent in the middle of a drag with Alt held from the start cancels it (event back at 30,20, Alt still down at that moment), no duplicate, fg-restored=0" ($r.Code -eq 0 -and $cancel -and @($tl | ? { $_ -match "DUPLICATED" }).Count -eq 0 -and $st -match "fg-restored=0 ") "exit=$($r.Code) cancel=$cancel $(Field $st 'fg-restored') $(($tl | ? { $_ -match 'CANCELLED|SYSCOMMAND' }) -join ' | ')"
    KillT $t
    # The right button in the middle of a drag cancels it; its release opens no context menu
    $t = HdTarget "hd-rbtn"
    $r = VC "run rbutton" @("run", "--pid", "$($t.Pid)", "-") "down 250 90 --client`nmove 330 100 --steps 5 --client`ndown --btn r`nup --btn r`nup"
    Start-Sleep -Milliseconds 300
    $tl = TLog $t
    Check "held-drag" "down --btn r / up --btn r in the middle of a drag: cancelled by the right button (event 1 back at 200,20), no context menu" ($r.Code -eq 0 -and @($tl | ? { $_ -match "track drag CANCELLED by=rbutton rect=200,20" }).Count -eq 1 -and @($tl | ? { $_ -match "TrackPopupMenu at" }).Count -eq 0) "exit=$($r.Code) $(($tl | ? { $_ -match 'CANCELLED|TrackPopup' }) -join ' | ')"
    # A key held by keydown is released by the drain at detach (the session never leaves a key down)
    VC "keydown shift" @("keydown", "--pid", "$($t.Pid)", "shift") | Out-Null
    Detach $t
    Start-Sleep -Milliseconds 300
    $tl = TLog $t
    Check "held-drag" "keydown shift, then detach: the drain releases Shift (WM_KEYUP VK_SHIFT reaches the app)" (@($tl | ? { $_ -match "main WM_KEYUP wp=0x10 " }).Count -ge 1) (($tl | ? { $_ -match "wp=0x10 " }) -join " | ")
    KillT $t
    # Errors: an unknown key, keyup of a key that is not down (no message), move --steps out of range
    $t = HdTarget "hd-err"
    $e1 = Hd $t @("keydown", "nosuchkey"); $e2 = Hd $t @("keyup", "ctrl"); $e3 = Hd $t @("move", "--client", "90", "90", "--steps", "0")
    Check "held-drag" "keydown nosuchkey: exit 1 unknown key; keyup of a key that is not down: ok, nothing sent; move --steps 0: refused" ($e1.Code -eq 1 -and $e1.Text -match "unknown key" -and $e2.Code -eq 0 -and $e2.Text -match "keys=-" -and @(TLog $t | ? { $_ -match "wp=0x11 " }).Count -eq 0 -and $e3.Code -eq 1) "$($e1.Text) | $($e2.Text) | $($e3.Text)"
    Detach $t; KillT $t
}
# ---- title-bar-more: maximised windows, held presses, late releases, busy threads, greyed buttons, held keys ----
# The restore button / a caption double click on a REALLY maximised window (a DAW's project window) and a press on a border: the real foreground
#    must not change (read here with GetForegroundWindow, recorded by tools\fgwatch.ps1, and the guard's fg-restored). Not run against a build
#    without these fixes: there the kernel activates the window (the real foreground changes for a moment).
# A press on a title-bar button that is still held at detach / idle: the drain's release must not click it. A release handled late (the
#    target sleeps in its WM_NCLBUTTONUP handler while the next command already runs) still completes the click. DefWindowProc called by
#    another thread for a press on the title bar does not wait for the window's busy thread. A greyed close button sends nothing.
# Keys held by keydown stay down through type / drag --hold / --press-mid. A run that stops at an error releases what the batch pressed.
Add-Type -TypeDefinition @"
using System; using System.Runtime.InteropServices;
public static class TB {
    [DllImport("user32.dll")] public static extern IntPtr GetForegroundWindow();
    [DllImport("user32.dll")] public static extern uint GetWindowThreadProcessId(IntPtr h, out uint pid);
    public static string Fg() { IntPtr h = GetForegroundWindow(); uint p = 0; GetWindowThreadProcessId(h, out p); return "0x" + h.ToInt64().ToString("X") + "/" + p; }
}
"@
function MaxWin($t) {
    $l = @(TLog $t | ? { $_ -match "maxwin state hwnd=" } | Select-Object -Last 1)
    if (-not $l.Count) { return $null }
    $m = [regex]::Match($l[0], "hwnd=(\w+) wsmax=(\d) zoomed=(\d) showcmd=(\d+) rect=(-?\d+),(-?\d+),(-?\d+),(-?\d+)")
    return [pscustomobject]@{ Hwnd = "0x" + $m.Groups[1].Value; WsMax = $m.Groups[2].Value; Zoomed = $m.Groups[3].Value; ShowCmd = $m.Groups[4].Value
                              L = [int]$m.Groups[5].Value; T = [int]$m.Groups[6].Value; R = [int]$m.Groups[7].Value; B = [int]$m.Groups[8].Value }
}
function MaxWinState($t) { $n0 = @(TLog $t | ? { $_ -match "maxwin state" }).Count; VC "log state" @("menu", "--pid", "$($t.Pid)", "--hwnd", $t.Hwnd, "File>Log state") | Out-Null; for ($i = 0; $i -lt 10 -and @(TLog $t | ? { $_ -match "maxwin state" }).Count -le $n0; $i++) { Start-Sleep -Milliseconds 100 }; return (MaxWin $t) }
function HitCode($t, [int]$x, [int]$y) { return [regex]::Match((VC "hit" @("hit", "--pid", "$($t.Pid)", "--screen", "$x", "$y")).Text, " code=(-?\d+) ").Groups[1].Value }
# the caption row and the maximise button of a window rectangle, found by hit-testing (HTCAPTION 2, HTMAXBUTTON 9)
function CaptionOf($t, $w) {
    $cx = $w.L + [int](($w.R - $w.L) / 3); $y1 = $null; $y2 = $null
    for ($y = $w.T + 1; $y -lt $w.T + 90 -and -not $y2; $y += 2) { $c = HitCode $t $cx $y; if ($c -eq "2" -and -not $y1) { $y1 = $y }; if ($c -ne "2" -and $y1) { $y2 = $y } }
    if (-not $y1 -or -not $y2) { return $null }
    $cy = [int](($y1 + $y2) / 2)   # the middle of the caption row
    $xs = @()
    for ($x = $w.R - 2; $x -gt $w.R - 320; $x -= 3) { $c = HitCode $t $x $cy; if ($c -eq "9") { $xs += $x }; if ($c -eq "8") { break } }
    return [pscustomobject]@{ Y = $cy; CapX = $cx; MaxX = $(if ($xs.Count) { [int](($xs | Measure-Object -Minimum -Maximum | % { ($_.Minimum + $_.Maximum) / 2 })) } else { $null }) }
}
function StartFgWatch([string]$tag) {
    $log = Join-Path $Out "fgwatch-$tag.log"; $stop = Join-Path $Out "fgwatch-$tag.stop"
    foreach ($f in $log, $stop) { if (Test-Path $f) { Remove-Item $f } }
    $p = Start-Process powershell -ArgumentList "-NoProfile", "-File", (Join-Path $PSScriptRoot "fgwatch.ps1"), "-Out", $log, "-StopFile", $stop, "-Seconds", 120 -PassThru -WindowStyle Hidden
    for ($i = 0; $i -lt 100 -and -not ((Test-Path $log) -and ((Get-Content $log -Raw) -match "READY")); $i++) { Start-Sleep -Milliseconds 100 }
    return [pscustomobject]@{ Log = $log; Stop = $stop; Proc = $p }
}
function StopFgWatch($w, [int]$targetPid) {
    Start-Sleep -Milliseconds 300
    New-Item -ItemType File $w.Stop -Force | Out-Null
    [void]$w.Proc.WaitForExit(3000)
    return @(Get-Content $w.Log | ? { $_ -match " FG .* pid=$targetPid " })
}
if (Want "title-bar-more") {
    $t = NcTarget "tbm-probe"
    $ncFixed = (Hd $t @("keyup", "vk7E")).Code -eq 0   # a key name only a build with these fixes parses (nothing is down: nothing is sent)
    KillT $t
    if (-not $ncFixed) { Info "title-bar-more" "this build cannot press on a maximised window's buttons and borders without activating it: those cases are skipped (the kernel would activate the window, the real foreground would change)" }

    # The max / restore button of a really maximised window: restored (SC_RESTORE, WS_MAXIMIZE gone), the real foreground unchanged
    foreach ($how in "button", "dblclick") {
        if (-not $ncFixed) { break }
        $t = NcTarget "tbm-max-$how"
        $mr = [PG]::WindowInfo([IntPtr][int64]$t.Hwnd).Split(",")
        Assert-NewWindowOffAvoided ([int]$mr[0] + 20) ([int]$mr[1] + 20) 500 300 "maximised window"   # it is maximised on the monitor of that rectangle
        VC "menu maximised window" @("menu", "--pid", "$($t.Pid)", "File>Maximized window") | Out-Null
        $w = $null; for ($i = 0; $i -lt 30 -and -not $w; $i++) { Start-Sleep -Milliseconds 100; $w = MaxWin $t }
        if (-not $w) { Check "title-bar-more" "$how : the maximised window was created" $false "no maxwin line"; KillT $t; continue }
        Assert-WindowOffAvoided ([IntPtr][int64]$w.Hwnd) "maximised window" $t.Pid
        $st0 = StatusOf $t   # its creation (WS_MAXIMIZE, SW_SHOWNA) took no real foreground
        # the maximised window becomes the anchor (MAIN), as a DAW's project window is: hit tests and clicks look at the anchor and what it owns
        VC "re-attach on the maximised window" @("attach", "--pid", "$($t.Pid)", "--no-overlay", "--hwnd", $w.Hwnd) | Out-Null
        $cap = CaptionOf $t $w
        if (-not $cap -or ($how -eq "button" -and -not $cap.MaxX)) { Check "title-bar-more" "$how : caption / maximise button found by hit-testing" $false "caption=$($cap.Y) max=$($cap.MaxX)"; KillT $t; continue }
        $fw = StartFgWatch "max-$how"
        $act0 = @(TLog $t | ? { $_ -match "maxwin WM_ACTIVATE [12]" }).Count
        $fg0 = [TB]::Fg()
        $r = if ($how -eq "button") { VC "click restore (really maximised)" @("click", "--pid", "$($t.Pid)", "--screen", "$($cap.MaxX)", "$($cap.Y)") }
             else { VC "dblclick caption (really maximised)" @("dblclick", "--pid", "$($t.Pid)", "--screen", "$($cap.CapX)", "$($cap.Y)") }
        Start-Sleep -Milliseconds 500
        $fg1 = [TB]::Fg()
        $evs = StopFgWatch $fw $t.Pid
        $w2 = MaxWinState $t; $st = StatusOf $t
        $tl = TLog $t
        $sc = @($tl | ? { $_ -match "maxwin WM_SYSCOMMAND wp=0xF12" }).Count -ge 1
        $act = @($tl | ? { $_ -match "maxwin WM_ACTIVATE [12]" }).Count - $act0
        Check "title-bar-more" "really maximised window (WS_MAXIMIZE from creation, fg-restored=0 before), $how : restored (SC_RESTORE, wsmax=0), the real foreground unchanged ($fg0 -> $fg1), no foreground event for the target, fg-restored=0, no WM_ACTIVATE" ($st0 -match "fg-restored=0 " -and $w.WsMax -eq "1" -and $r.Code -eq 0 -and $sc -and $w2.WsMax -eq "0" -and $fg0 -eq $fg1 -and $evs.Count -eq 0 -and $st -match "fg-restored=0 " -and $act -eq 0) "before wsmax=$($w.WsMax) after wsmax=$($w2.WsMax) rect=$($w2.L),$($w2.T),$($w2.R),$($w2.B) sc=$sc fg $fg0 -> $fg1 events=$($evs.Count) $(Field $st 'fg-restored') activate=$act"
        KillT $t
    }

    # Down on a border (and up): the app gets SC_SIZE, the window keeps its size, the real foreground is unchanged
    if ($ncFixed) {
        $t = NcTarget "tbm-border"; $tb = TitleBar $t
        $bx = $null; $y = [int](($tb.window.T + $tb.window.B) / 2)
        foreach ($dx in 1..10) { if ((HitCode $t ($tb.window.R - $dx) $y) -eq "11") { $bx = $tb.window.R - $dx; break } }
        if ($bx) {
            $fw = StartFgWatch "border"
            $fg0 = [TB]::Fg()
            $d = VC "down on border" @("down", "--pid", "$($t.Pid)", "--screen", "$bx", "$y")
            Start-Sleep -Milliseconds 300
            $u = VC "up" @("up", "--pid", "$($t.Pid)")
            Start-Sleep -Milliseconds 300
            $fg1 = [TB]::Fg()
            $evs = StopFgWatch $fw $t.Pid
            [void](Pumps $t); $tb2 = TitleBar $t; $st = StatusOf $t
            $sz = @(TLog $t | ? { $_ -match "main WM_SYSCOMMAND wp=0xF002" }).Count -ge 1
            Check "title-bar-more" "down on the right border: a note (no move / size), the app gets SC_SIZE+WMSZ_RIGHT, the window keeps its size, the real foreground unchanged ($fg0 -> $fg1), no foreground event, fg-restored=0" ($d.Code -eq 0 -and $d.Text -match "border" -and $sz -and $tb2.window.R -eq $tb.window.R -and $fg0 -eq $fg1 -and $evs.Count -eq 0 -and $st -match "fg-restored=0 ") "sc_size=$sz right $($tb.window.R) -> $($tb2.window.R) fg $fg0 -> $fg1 events=$($evs.Count) $(Field $st 'fg-restored') | $($d.Text)"
        } else { Info "title-bar-more" "no HTRIGHT found next to the right edge" }
        KillT $t
    }

    # A press on the close button still held when the session ends: the drain's release does not close the window (detach, then idle)
    foreach ($how in "detach", "idle") {
        $t = NcTarget "tbm-held-$how"; $tb = WithButtons $t (TitleBar $t)
        if ($how -eq "idle") { VC "re-attach --idle 2" @("attach", "--pid", "$($t.Pid)", "--no-overlay", "--idle", "2") | Out-Null }   # after the hit tests (they do not count as activity)
        $d = VC "down on close" @("down", "--pid", "$($t.Pid)", "--screen", "$($tb.close.X)", "$($tb.close.Y)")
        Start-Sleep -Milliseconds 200
        if ($how -eq "detach") { Detach $t } else { Start-Sleep -Milliseconds 3500 }
        Start-Sleep -Milliseconds 700
        $st = StatusOf $t
        $closed = $t.Proc.HasExited -or @(TLog $t | ? { $_ -match "main WM_SYSCOMMAND wp=0xF060|main WM_CLOSE" }).Count -gt 0
        $up = @(TLog $t | ? { $_ -match "main nc msg=0xa2 hit=20 " }).Count -ge 1
        Check "title-bar-more" "down on the close button, then $how : the drain releases the button over it (WM_NCLBUTTONUP hit=20) and nothing closes (no SC_CLOSE, no WM_CLOSE, the process runs)" ($d.Code -eq 0 -and $up -and -not $closed -and $st -match "state=detached") "released=$up closed=$closed $(Field $st 'state') $(Field $st 'reason')"
        KillT $t
    }

    # A release handled late: the target sleeps 1500 ms in its WM_NCLBUTTONUP handler, the next command (a click in the client area) runs
    # meanwhile; the maximise (virtual) still happens. The app sees the plain hit-test code (the pairing mark never reaches it).
    # (The maximise button, not the minimise one: SC_MINIMIZE is the kernel's and activated an own window once when the real foreground was
    # NULL; the maximise is virtual.)
    $t = NewTarget @("--ncupslow", "1500") "tbm-late"
    VC "attach" @("attach", "--pid", "$($t.Pid)", "--no-overlay") | Out-Null
    $tb = WithButtons $t (TitleBar $t)
    $r = VC "run max + click" @("run", "--pid", "$($t.Pid)", "-") "click $($tb.max.X) $($tb.max.Y) --screen`nclick 600 25 --client"
    Start-Sleep -Milliseconds 2200
    Assert-WindowOffAvoided ([IntPtr][int64]$t.Hwnd) "late-release target maximised" $t.Pid
    $tl = TLog $t
    $max = @($tl | ? { $_ -match "main WM_SYSCOMMAND wp=0xF030" }).Count -ge 1
    $clean = @($tl | ? { $_ -match "main nc msg=0xa2 hit=9 " }).Count -eq 1 -and @($tl | ? { $_ -match "main nc msg=0xa2 hit=(\d+)" -and [int]$Matches[1] -gt 100 }).Count -eq 0
    $st = StatusOf $t
    Check "title-bar-more" "click on the maximise button whose release is handled 1500 ms late, the next click already sent: still maximised (SC_MAXIMIZE); the app's WM_NCLBUTTONUP says hit=9 (no mark); fg-restored=0" ($r.Code -eq 0 -and $max -and $clean -and $st -match "fg-restored=0 ") "exit=$($r.Code) maximised=$max clean=$clean $(Field $st 'fg-restored')"
    KillT $t

    # DefWindowProc for the main window called by another thread (a press on the title bar) while the window's thread is busy 700 ms:
    # it returns at once (the system command is posted, not sent across threads)
    $t = NcTarget "tbm-busy"
    VC "menu xthread" @("menu", "--pid", "$($t.Pid)", "File>Cross-thread DefWindowProc") | Out-Null
    $ms = $null; for ($i = 0; $i -lt 30 -and $null -eq $ms; $i++) { Start-Sleep -Milliseconds 100; $l = @(TLog $t | ? { $_ -match "xthread DefWindowProc returned after (\d+) ms" }); if ($l.Count) { $ms = [int][regex]::Match($l[0], "after (\d+) ms").Groups[1].Value } }
    for ($i = 0; $i -lt 30 -and -not @(TLog $t | ? { $_ -match "xthread busy 700 ms done" }).Count; $i++) { Start-Sleep -Milliseconds 100 }
    Start-Sleep -Milliseconds 300
    $mv = @(TLog $t | ? { $_ -match "main WM_SYSCOMMAND wp=0xF012" }).Count -ge 1
    Check "title-bar-more" "DefWindowProc(WM_NCLBUTTONDOWN HTCAPTION) on another thread while the window's thread is busy: returns within 200 ms (no cross-thread send), SC_MOVE still reaches the app" ($null -ne $ms -and $ms -lt 200 -and $mv) "returned after $ms ms sc_move=$mv"
    KillT $t

    # The close button greyed through the system menu: a click on it sends nothing
    $t = NcTarget "tbm-grey"; $tb = WithButtons $t (TitleBar $t)
    VC "menu close disable" @("menu", "--pid", "$($t.Pid)", "File>Close button disable") | Out-Null
    Start-Sleep -Milliseconds 200
    $r = VC "click greyed close" @("click", "--pid", "$($t.Pid)", "--screen", "$($tb.close.X)", "$($tb.close.Y)")
    Start-Sleep -Milliseconds 500
    $dis = @(TLog $t | ? { $_ -match "close disabled: 1" }).Count -eq 1
    Check "title-bar-more" "close button greyed (SC_CLOSE disabled in the system menu): a click on it sends no SC_CLOSE, the window stays" ($dis -and $r.Code -eq 0 -and -not $t.Proc.HasExited -and @(TLog $t | ? { $_ -match "main WM_SYSCOMMAND wp=0xF060" }).Count -eq 0) "disabled=$dis exit=$($r.Code)"
    KillT $t

    # Keydown shift, type AB, type cd: Shift stays down through the first type (status keys=shift), so cd arrives as CD
    $t = HdTarget "tbm-keys-type"
    $r = VC "run keydown + type" @("run", "--pid", "$($t.Pid)", "-") "click 100 23 --client`nkeydown shift`ntype AB`nstatus`ntype cd`nkeyup shift`nstatus"
    Start-Sleep -Milliseconds 300
    $txt = [regex]::Match("$(TLog $t | ? { $_ -match 'edit text now' } | Select-Object -Last 1)", 'edit text now "([^"]*)"').Groups[1].Value
    $held = $r.Lines | ? { $_ -match "^step 4 status: .* keys=shift " }; $freed = $r.Lines | ? { $_ -match "^step 7 status: .* keys=- " }
    Check "title-bar-more" "keydown shift + type AB + type cd: Shift held through the type (keys=shift after it), the edit reads ABCD; keyup shift frees it" ($r.Code -eq 0 -and $txt -eq "ABCD" -and $held -and $freed) "exit=$($r.Code) text=$txt held=$([bool]$held) freed=$([bool]$freed)"
    KillT $t
    # Keydown alt, drag --hold alt and drag --press-mid alt: Alt stays down after each drag (keys=alt), every move and release see Alt
    $t = HdTarget "tbm-keys-drag"
    $r = VC "run keydown + drags" @("run", "--pid", "$($t.Pid)", "-") "keydown alt`ndrag 90 90 240 130 --client --steps 6 --hold alt`nstatus`ndrag 250 90 330 130 --client --steps 6 --press-mid alt`nstatus`nkeyup alt"
    Start-Sleep -Milliseconds 300
    $tl = TLog $t
    $moves = (@($tl | ? { $_ -match "track drag lp=.* alt=(\d)" } | % { [regex]::Match($_, "alt=(\d)").Groups[1].Value }) -join "")
    $h1 = $r.Lines | ? { $_ -match "^step 3 status: .* keys=alt " }; $h2 = $r.Lines | ? { $_ -match "^step 5 status: .* keys=alt " }
    $altUps = @($tl | ? { $_ -match "main WM_(SYS)?KEYUP wp=0x12 " }).Count
    Check "title-bar-more" "keydown alt + drag --hold alt + drag --press-mid alt: keys=alt after each drag, Alt on every move, both releases duplicate, Alt released once (by keyup)" ($r.Code -eq 0 -and $h1 -and $h2 -and $moves -notmatch "0" -and $moves.Length -ge 10 -and @($tl | ? { $_ -match "DUPLICATED" }).Count -eq 2 -and $altUps -eq 1) "exit=$($r.Code) after1=$([bool]$h1) after2=$([bool]$h2) moves=$moves altKeyups=$altUps"
    KillT $t

    # A run that stops at an error releases what it pressed (button and key) and says so; a key held before the batch stays held and is named
    $t = HdTarget "tbm-runerr"
    $r = VC "run error with held input" @("run", "--pid", "$($t.Pid)", "-") "keydown alt`ndown 90 90 --client`nmove 160 110 --client --steps 3`nkey nosuch+combo`nstatus"
    Start-Sleep -Milliseconds 300
    $st = StatusOf $t; $tl = TLog $t
    $relUp = @($tl | ? { $_ -match "track WM_LBUTTONUP" }).Count -eq 1; $relAlt = @($tl | ? { $_ -match "main WM_(SYS)?KEYUP wp=0x12 " }).Count -ge 1
    Check "title-bar-more" "run: keydown alt, down, move, then an unknown key: exit 1, the error names step 4 and says what it released (button l, alt); afterwards keys=- btn=0, the app got the button-up and the Alt-up" ($r.Code -eq 1 -and $r.Text -match "err step 4 .*unknown key.*released what the batch had pressed: button l,alt" -and $st -match " btn=0 keys=- " -and $relUp -and $relAlt) "$($r.Text -replace '\s+', ' ') | $(Field $st 'btn') $(Field $st 'keys') up=$relUp altup=$relAlt"
    Hd $t @("keydown", "shift") | Out-Null
    $r = VC "run error, shift held before" @("run", "--pid", "$($t.Pid)", "-") "keydown ctrl`nkey nosuch+combo"
    $st = StatusOf $t
    Check "title-bar-more" "run with shift held before it: keydown ctrl, then an error: ctrl released, shift stays held and is named; afterwards keys=shift" ($r.Code -eq 1 -and $r.Text -match "released what the batch had pressed: ctrl" -and $r.Text -match "still held \(held before the batch\): shift" -and $st -match " keys=shift ") "$($r.Text -replace '\s+', ' ') | $(Field $st 'keys')"
    Detach $t; KillT $t
}

$env:VCURSOR_POLICY = $callerPolicy; $env:VCURSOR_REQUIRE_POLICY = $callerRequire   # the caller's, as they were
"done: $results"
