# SPDX-License-Identifier: GPL-3.0-only
# see LICENSE (additional term on the name)
# Dot-sourced by the test scripts: the monitors as the system reports them now (physical pixels, read at run time) and the guard that
# keeps every test window off the monitors the target policy lists in monitors.keep_off ("primary" or a device name such as \\.\DISPLAY2).
#   . (Join-Path $PSScriptRoot "monitor-guard.ps1")
# The policies are the ones vcursor.exe applies (Get-PolicyLayers: the given one, VCURSOR_POLICY else vcursor-policy.json beside the build's
# vcursor.exe, and the per-user %USERPROFILE%\.vcursor\policy.json whenever it exists); keep_off is the union of theirs. Without a policy, or
# without keep_off, nothing is avoided and every check passes. A window that would touch an avoided monitor stops the script (a "STOP:" line through
# the script's Res / Write-Host, exit 4) before it is shown or moved. Read-only: nothing here moves, shows or activates a window.
Add-Type -TypeDefinition @"
using System; using System.Collections.Generic; using System.Runtime.InteropServices;
public static class PG {
    [StructLayout(LayoutKind.Sequential)] public struct RECT { public int L, T, R, B; }
    delegate bool MonProc(IntPtr m, IntPtr dc, ref RECT r, IntPtr d);
    [DllImport("user32.dll")] static extern bool EnumDisplayMonitors(IntPtr dc, IntPtr clip, MonProc p, IntPtr d);
    [DllImport("shcore.dll")] static extern int GetDpiForMonitor(IntPtr m, int type, out uint x, out uint y);
    [DllImport("user32.dll")] static extern IntPtr SetThreadDpiAwarenessContext(IntPtr c);
    [DllImport("user32.dll")] static extern bool GetWindowRect(IntPtr h, out RECT r);
    [DllImport("user32.dll")] static extern uint GetDpiForWindow(IntPtr h);
    [StructLayout(LayoutKind.Sequential, CharSet = CharSet.Unicode)] public struct MONITORINFOEX { public int cb; public RECT mon, work; public int flags; [MarshalAs(UnmanagedType.ByValTStr, SizeConst = 32)] public string dev; }
    [DllImport("user32.dll", CharSet = CharSet.Unicode)] static extern bool GetMonitorInfoW(IntPtr m, ref MONITORINFOEX mi);
    // "L,T,R,B,dpi,primary,device,wL,wT,wR,wB" per monitor, physical pixels (read as a per-monitor v2 thread whatever the script's own awareness is)
    public static string[] Monitors() {
        var l = new List<string>();
        IntPtr old = SetThreadDpiAwarenessContext((IntPtr)(-4));
        EnumDisplayMonitors(IntPtr.Zero, IntPtr.Zero, (IntPtr m, IntPtr dc, ref RECT r, IntPtr d) => {
            uint x = 96, y = 96; GetDpiForMonitor(m, 0, out x, out y);
            var mi = new MONITORINFOEX(); mi.cb = Marshal.SizeOf(typeof(MONITORINFOEX)); GetMonitorInfoW(m, ref mi);
            l.Add(r.L + "," + r.T + "," + r.R + "," + r.B + "," + x + "," + ((mi.flags & 1) != 0 ? 1 : 0) + "," + mi.dev + "," + mi.work.L + "," + mi.work.T + "," + mi.work.R + "," + mi.work.B);
            return true; }, IntPtr.Zero);
        if (old != IntPtr.Zero) SetThreadDpiAwarenessContext(old);
        return l.ToArray();
    }
    // "L,T,R,B,dpi" of a window, physical pixels; "" when the window is gone
    public static string WindowInfo(IntPtr h) {
        IntPtr old = SetThreadDpiAwarenessContext((IntPtr)(-4));
        RECT r; bool ok = GetWindowRect(h, out r); uint dpi = ok ? GetDpiForWindow(h) : 96;
        if (old != IntPtr.Zero) SetThreadDpiAwarenessContext(old);
        return ok ? r.L + "," + r.T + "," + r.R + "," + r.B + "," + dpi : "";
    }
    [DllImport("shell32.dll")] static extern int SHGetKnownFolderPath([MarshalAs(UnmanagedType.LPStruct)] Guid id, uint flags, IntPtr token, out IntPtr path);
    // The account's profile folder as vcursor.exe finds it (FOLDERID_Profile, KF_FLAG_DONT_VERIFY; not USERPROFILE); null when it cannot be found
    public static string ProfileFolder() {
        IntPtr p; int hr = SHGetKnownFolderPath(new Guid("5E6C858F-0E22-4760-9AFE-EA3317B67173"), 0x4000, IntPtr.Zero, out p);
        string s = (hr == 0 && p != IntPtr.Zero) ? Marshal.PtrToStringUni(p) : null;
        if (p != IntPtr.Zero) Marshal.FreeCoTaskMem(p);
        return String.IsNullOrEmpty(s) ? null : s;
    }
}
"@
# The per-user policy file's path, resolved as vcursor.exe resolves it (src/common/targetpolicy.h, policyUserFile: the account's profile
# folder, whatever USERPROFILE says). A profile folder that cannot be found stops the script, as it stops vcursor.exe.
function Get-UserPolicyFile {
    $p = [PG]::ProfileFolder()
    if (-not $p) { Stop-MonitorGuard "cannot find this account's profile folder, so the per-user policy (%USERPROFILE%\.vcursor\policy.json) cannot be checked" }
    return (Join-Path $p ".vcursor\policy.json")
}
# The policy files vcursor.exe applies, top first (src/common/targetpolicy.h, policyLoad): the given one (VCURSOR_POLICY, else
# vcursor-policy.json beside the build's vcursor.exe: VCURSOR_BUILD_DIR, else ..\build), then the per-user %USERPROFILE%\.vcursor\policy.json
# whenever it exists (the same file given is one layer, the per-user one). -> @([pscustomobject]@{ Path; Via }), @() without any.
function Get-PolicyLayers {
    $l = @()
    if ($env:VCURSOR_POLICY) { $l += [pscustomobject]@{ Path = [IO.Path]::GetFullPath($env:VCURSOR_POLICY); Via = "VCURSOR_POLICY" } }
    else {
        $dir = if ($env:VCURSOR_BUILD_DIR) { $env:VCURSOR_BUILD_DIR } else { Join-Path $PSScriptRoot "..\build" }
        $b = Join-Path $dir "vcursor-policy.json"
        if (Test-Path -LiteralPath $b) { $l += [pscustomobject]@{ Path = [IO.Path]::GetFullPath($b); Via = "beside-exe" } }
    }
    $u = Get-UserPolicyFile
    if (Test-Path -LiteralPath $u) {
        if ($l.Count -and $l[0].Path -eq $u) { $l[0].Via = "per-user" } else { $l += [pscustomobject]@{ Path = $u; Via = "per-user" } }
    }
    return @($l)
}
# The top policy file in effect ("" without one).
function Get-PolicyPath { $l = @(Get-PolicyLayers); if ($l.Count) { return $l[0].Path } else { return "" } }
# One policy file, parsed. A policy that is found but cannot be read stops the script: a broken file must not switch the rule off.
function Read-PolicyFile([string]$p) {
    try { return ([System.IO.File]::ReadAllText($p) | ConvertFrom-Json) } catch { Stop-MonitorGuard "the target policy $p cannot be read ($($_.Exception.Message))" }
}
# monitors.keep_off of every policy in effect (the union); @() without one.
function Get-KeepOff {
    $k = @()
    foreach ($l in @(Get-PolicyLayers)) { $j = Read-PolicyFile $l.Path; if ($j.monitors -and $j.monitors.keep_off) { $k += @($j.monitors.keep_off) } }
    return @($k | Select-Object -Unique)
}
# The deny rules of a given policy (not the per-user file, which applies under any test policy anyway): a test that writes its own policy
# replaces the given one, so it puts these first. @() without one.
function Get-DenyRules {
    $r = @()
    foreach ($l in @(Get-PolicyLayers | ? { $_.Via -ne "per-user" })) { $j = Read-PolicyFile $l.Path; if ($j.rules) { $r += @($j.rules | ? { $_.action -eq "deny" }) } }
    return @($r)
}
# Avoid: the policy's keep_off names this monitor ("primary", or its device name)
function Get-Monitors {
    $k = @(Get-KeepOff)
    return @([PG]::Monitors() | % { $f = $_.Split(","); $prim = ($f[5] -eq "1")
        [pscustomobject]@{ L = [int]$f[0]; T = [int]$f[1]; R = [int]$f[2]; B = [int]$f[3]; Dpi = [int]$f[4]; Primary = $prim; Device = $f[6]
            WL = [int]$f[7]; WT = [int]$f[8]; Avoid = (($prim -and $k -contains "primary") -or ($k -contains $f[6])) } })
}
# Where a test target's main window goes when the script is not told: the leftmost monitor that is not avoided, a secondary one before the
# primary, at its work area + 180,84. -> @(x, y)
function Get-TestPos {
    $m = @(Get-Monitors | ? { -not $_.Avoid } | Sort-Object @{ e = { $_.Primary } }, L)
    if (-not $m.Count) { Stop-MonitorGuard "every monitor is avoided by monitors.keep_off: there is nowhere to put a test window" }
    return @(($m[0].WL + 180), ($m[0].WT + 84))
}
function Get-PrimaryDpi { $p = @(Get-Monitors | ? { $_.Primary }); if ($p.Count) { return $p[0].Dpi } else { return 96 } }
function Stop-MonitorGuard([string]$msg, [int]$KillPid = 0) {
    if ($KillPid) { Stop-Process -Id $KillPid -Force -ErrorAction SilentlyContinue }
    $line = "STOP: $msg"
    if (Get-Command Res -CommandType Function -ErrorAction SilentlyContinue) { Res $line } else { Write-Host $line }
    exit 4
}
# True when the rectangle touches an avoided monitor (a prediction, to skip a case that would end up there).
function Test-RectOnAvoided([int]$L, [int]$T, [int]$R, [int]$B) {
    foreach ($m in @(Get-Monitors | ? { $_.Avoid })) { if ($L -lt $m.R -and $R -gt $m.L -and $T -lt $m.B -and $B -gt $m.T) { return $true } }
    return $false
}
# Stops the script when the rectangle touches an avoided monitor. $KillPid: a process to kill first (a window that is already up).
function Assert-RectOffAvoided([int]$L, [int]$T, [int]$R, [int]$B, [string]$what, [int]$KillPid = 0) {
    foreach ($m in @(Get-Monitors | ? { $_.Avoid })) {
        if ($L -lt $m.R -and $R -gt $m.L -and $T -lt $m.B -and $B -gt $m.T) {
            Stop-MonitorGuard "$what at $L,$T,$R,$B touches an avoided monitor ($($m.Device) $($m.L),$($m.T),$($m.R),$($m.B), $([int]($m.Dpi * 100 / 96)) %): test windows stay off it (policy monitors.keep_off)" $KillPid
        }
    }
}
# A window about to be created at x,y with a size given in its own units: the rectangle is taken at the largest scale any monitor has
# (a window of another DPI awareness or one that changes monitor grows), so the guard errs towards refusing.
# With a rule, the top-left corner must also lie on a monitor that is not avoided: with no monitor there (a screen switched off or
# unplugged) the target puts its windows on the nearest monitor itself, and a maximise or a centred dialog can land on an avoided one.
function Assert-NewWindowOffAvoided([int]$x, [int]$y, [int]$w, [int]$h, [string]$what) {
    $all = @(Get-Monitors)
    if (-not @($all | ? { $_.Avoid }).Count) { return }
    if (-not @($all | ? { -not $_.Avoid -and $x -ge $_.L -and $x -lt $_.R -and $y -ge $_.T -and $y -lt $_.B }).Count) {
        Stop-MonitorGuard "$what at $x,$y is on no monitor that test windows may use (monitors now: $(($all | % { "$($_.Device) $($_.L),$($_.T),$($_.R),$($_.B)$(if ($_.Avoid) { ' avoided' })" }) -join '; ')): its windows could end up on an avoided one"
    }
    $k = [math]::Max(1.0, ((Get-Monitors | % { $_.Dpi } | Measure-Object -Maximum).Maximum) / 96.0)
    Assert-RectOffAvoided $x $y ([int]($x + $w * $k)) ([int]($y + $h * $k)) $what
}
# A window that is up, about to be moved (size kept) to x,y: its size is taken at the DPI of the monitor it lands on, never smaller than now.
function Assert-MoveOffAvoided([IntPtr]$hwnd, [int]$x, [int]$y, [string]$what) {
    $i = [PG]::WindowInfo($hwnd)
    if (-not $i) { return }
    $f = $i.Split(","); $w = [int]$f[2] - [int]$f[0]; $h = [int]$f[3] - [int]$f[1]; $src = [math]::Max(1, [int]$f[4])
    $dst = $null
    foreach ($m in Get-Monitors) { if ($x -ge $m.L -and $x -lt $m.R -and $y -ge $m.T -and $y -lt $m.B) { $dst = $m.Dpi } }
    if (-not $dst) { $dst = (Get-Monitors | % { $_.Dpi } | Measure-Object -Maximum).Maximum }   # the point is on no monitor: assume the largest scale
    $k = [math]::Max(1.0, $dst / $src)
    Assert-RectOffAvoided $x $y ([int]($x + $w * $k)) ([int]($y + $h * $k)) $what
}
# A window that is already up (a target's main window right after it started): it must not be on an avoided monitor.
function Assert-WindowOffAvoided([IntPtr]$hwnd, [string]$what, [int]$KillPid = 0) {
    $i = [PG]::WindowInfo($hwnd)
    if (-not $i) { return }
    $f = $i.Split(",")
    Assert-RectOffAvoided ([int]$f[0]) ([int]$f[1]) ([int]$f[2]) ([int]$f[3]) $what $KillPid
}
# The position a target is started at: the last --pos x y of its argument list, else the given default (the target's own default is 200,200).
function Get-TargetPos([string[]]$argv, [int[]]$default) {
    $pos = $default
    for ($i = 0; $i -lt $argv.Count - 2; $i++) { if ($argv[$i] -eq "--pos") { $pos = @([int]$argv[$i + 1], [int]$argv[$i + 2]) } }
    return $pos
}
