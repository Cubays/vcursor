# SPDX-License-Identifier: GPL-3.0-only
# see LICENSE (additional term on the name)
# Inspects the live overlay window of a vcursor-attached process from the outside (reads only, no input):
# its styles, owner, rectangle and Z position, whether the REAL WindowFromPoint at the cursor tip skips it (click-through),
# and optionally a screen grab of the overlay's rectangle (what is really on the desktop there).
#   powershell -NoProfile -File overlay-check.ps1 -TargetPid <pid> [-GrabTo file.png]
param([Parameter(Mandatory = $true)] [int]$TargetPid, [string]$GrabTo = "")
Add-Type -TypeDefinition @"
using System;
using System.Collections.Generic;
using System.Runtime.InteropServices;
using System.Text;
public static class OvChk {
    public delegate bool EnumProc(IntPtr h, IntPtr l);
    [StructLayout(LayoutKind.Sequential)] public struct RECT { public int L, T, R, B; }
    [StructLayout(LayoutKind.Sequential)] public struct POINT { public int X, Y; }
    [DllImport("user32.dll")] public static extern bool SetProcessDpiAwarenessContext(IntPtr c);
    [DllImport("user32.dll")] public static extern bool EnumWindows(EnumProc p, IntPtr l);
    [DllImport("user32.dll")] public static extern uint GetWindowThreadProcessId(IntPtr h, out int pid);
    [DllImport("user32.dll", CharSet = CharSet.Unicode)] public static extern int GetClassName(IntPtr h, StringBuilder s, int n);
    [DllImport("user32.dll")] public static extern bool GetWindowRect(IntPtr h, out RECT r);
    [DllImport("user32.dll")] public static extern bool IsWindowVisible(IntPtr h);
    [DllImport("user32.dll", EntryPoint = "GetWindowLongPtrW")] public static extern IntPtr GetWindowLongPtr(IntPtr h, int i);
    [DllImport("user32.dll")] public static extern IntPtr GetWindow(IntPtr h, uint c);
    [DllImport("user32.dll")] public static extern IntPtr WindowFromPoint(POINT p);
    [DllImport("user32.dll")] public static extern IntPtr GetAncestor(IntPtr h, uint f);
    public static List<IntPtr> Of(int pid, string cls) {
        var l = new List<IntPtr>();
        EnumWindows((h, x) => { int p; GetWindowThreadProcessId(h, out p); var sb = new StringBuilder(128); GetClassName(h, sb, 128);
            if (p == pid && (cls == null || sb.ToString() == cls)) l.Add(h); return true; }, IntPtr.Zero);
        return l;
    }
}
"@
[void][OvChk]::SetProcessDpiAwarenessContext([IntPtr](-4))   # per-monitor v2: real pixel coordinates, like the overlay and the target use
$ovProcs = Get-Process vcursor -ErrorAction SilentlyContinue | ForEach-Object { $_.Id }
$found = $false
foreach ($op in $ovProcs) {
    foreach ($h in [OvChk]::Of($op, "VCursorOverlay")) {
        $r = New-Object OvChk+RECT; [void][OvChk]::GetWindowRect($h, [ref]$r)
        $ex = [OvChk]::GetWindowLongPtr($h, -20).ToInt64()
        $owner = [OvChk]::GetWindow($h, 4)
        # does this overlay belong to the target? its owner window belongs to the target process
        $ownerPid = 0; if ($owner -ne [IntPtr]::Zero) { [void][OvChk]::GetWindowThreadProcessId($owner, [ref]$ownerPid) }
        if ($ownerPid -ne $TargetPid -and $ownerPid -ne 0) { continue }
        $found = $true
        $flags = @(); if ($ex -band 0x80000) { $flags += "LAYERED" }; if ($ex -band 0x20) { $flags += "TRANSPARENT(click-through)" }; if ($ex -band 0x8000000) { $flags += "NOACTIVATE" }; if ($ex -band 0x80) { $flags += "TOOLWINDOW" }; if ($ex -band 8) { $flags += "TOPMOST" }
        "overlay hwnd=0x{0:X} (overlay process {1}) visible={2} rect={3},{4},{5},{6} exstyle=[{7}] owner=0x{8:X} (pid {9})" -f $h.ToInt64(), $op, [OvChk]::IsWindowVisible($h), $r.L, $r.T, $r.R, $r.B, ($flags -join " "), $owner.ToInt64(), $ownerPid
        # real WindowFromPoint at the cursor tip (overlay rect + pad 44)
        $pt = New-Object OvChk+POINT; $pt.X = $r.L + 44 + 4; $pt.Y = $r.T + 44 + 4
        $w = [OvChk]::WindowFromPoint($pt)
        $wp = 0; [void][OvChk]::GetWindowThreadProcessId($w, [ref]$wp)
        "real WindowFromPoint({0},{1}) = 0x{2:X} pid {3} ({4})" -f $pt.X, $pt.Y, $w.ToInt64(), $wp, $(if ($w -eq $h) { "THE OVERLAY: not click-through" } elseif ($wp -eq $TargetPid) { "the target's window: click-through" } else { "another process's window on top there" })
        $above = [OvChk]::GetWindow($h, 3); $ap = 0; if ($above -ne [IntPtr]::Zero) { [void][OvChk]::GetWindowThreadProcessId($above, [ref]$ap) }
        "window directly above the overlay in Z order: 0x{0:X} pid {1}" -f $above.ToInt64(), $ap
        $below = [OvChk]::GetWindow($h, 2); $bp = 0; if ($below -ne [IntPtr]::Zero) { [void][OvChk]::GetWindowThreadProcessId($below, [ref]$bp) }
        "window directly below the overlay in Z order: 0x{0:X} pid {1} ({2})" -f $below.ToInt64(), $bp, $(if ($bp -eq $TargetPid) { "target window: anchored directly above target" } else { "not target" })
        if ($GrabTo) {
            Add-Type -AssemblyName System.Drawing
            $bmp = New-Object System.Drawing.Bitmap ($r.R - $r.L), ($r.B - $r.T)
            $g = [System.Drawing.Graphics]::FromImage($bmp)
            $g.CopyFromScreen($r.L, $r.T, 0, 0, $bmp.Size)
            $bmp.Save($GrabTo, [System.Drawing.Imaging.ImageFormat]::Png); $g.Dispose(); $bmp.Dispose()
            $occ = if ($wp -ne $TargetPid -and $w -ne $h) { " (occluded on desktop by 0x{0:X} pid {1}; shows covering window)" -f $w.ToInt64(), $wp } else { "" }
            "screen grab of the overlay rectangle: $GrabTo$occ"
        }
    }
}
if (-not $found) { "no overlay window found for target pid $TargetPid" }
