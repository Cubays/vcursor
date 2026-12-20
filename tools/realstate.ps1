# SPDX-License-Identifier: GPL-3.0-only
# see LICENSE (additional term on the name)
# Logs the REAL desktop input state, from a separate process, so a vcursor test run can prove the human was not disturbed.
# Reads only (GetCursorPos, GetForegroundWindow); never generates input.
#   -Mode Snap   one line: label, real cursor position, foreground window (hwnd, pid, process, title)
#   -Mode Watch  samples every -IntervalMs for -Seconds and logs every change of cursor position or foreground window,
#                plus a line per -Mark label file touch (see below); a jump of more than -JumpPx pixels between two
#                samples is flagged JUMP (a human moves smoothly; vcursor moving the real cursor would teleport it)
# Usage: powershell -NoProfile -File realstate.ps1 -Mode Snap -Label "before click test" -Out log.txt
#        powershell -NoProfile -File realstate.ps1 -Mode Watch -Seconds 120 -Out watch.txt
param(
    [ValidateSet("Snap", "Watch")] [string]$Mode = "Snap",
    [string]$Label = "",
    [string]$Out = "",
    [int]$Seconds = 60,
    [int]$IntervalMs = 20,
    [int]$JumpPx = 150
)
Add-Type -TypeDefinition @"
using System;
using System.Runtime.InteropServices;
using System.Text;
public static class RealState {
    [StructLayout(LayoutKind.Sequential)] public struct POINT { public int X, Y; }
    [DllImport("user32.dll")] public static extern bool GetCursorPos(out POINT p);
    [DllImport("user32.dll")] public static extern IntPtr GetForegroundWindow();
    [DllImport("user32.dll")] public static extern uint GetWindowThreadProcessId(IntPtr h, out int pid);
    [DllImport("user32.dll", CharSet = CharSet.Unicode)] public static extern int GetWindowText(IntPtr h, StringBuilder sb, int max);
    public static string Fg() {
        IntPtr h = GetForegroundWindow();
        if (h == IntPtr.Zero) return "fg=none";
        int pid; GetWindowThreadProcessId(h, out pid);
        var sb = new StringBuilder(128); GetWindowText(h, sb, 128);
        string name = "?";
        try { name = System.Diagnostics.Process.GetProcessById(pid).ProcessName; } catch {}
        return string.Format("fg=0x{0:X} pid={1} proc={2} title=\"{3}\"", h.ToInt64(), pid, name, sb.ToString());
    }
    public static string Pos() { POINT p; GetCursorPos(out p); return p.X + "," + p.Y; }
    public static long FgHandle() { return GetForegroundWindow().ToInt64(); }
}
"@
function Emit([string]$line) {
    $stamp = (Get-Date).ToString("HH:mm:ss.fff")
    $text = "$stamp $line"
    if ($Out) { Add-Content -LiteralPath $Out -Value $text -Encoding UTF8 } else { Write-Output $text }
}
if ($Mode -eq "Snap") {
    Emit ("SNAP [$Label] cursor=" + [RealState]::Pos() + " " + [RealState]::Fg())
    exit 0
}
$end = (Get-Date).AddSeconds($Seconds)
$lastPos = [RealState]::Pos(); $lastFg = [RealState]::FgHandle()
Emit ("WATCH start cursor=$lastPos " + [RealState]::Fg())
$moves = 0; $jumps = 0
while ((Get-Date) -lt $end) {
    Start-Sleep -Milliseconds $IntervalMs
    $pos = [RealState]::Pos(); $fg = [RealState]::FgHandle()
    if ($pos -ne $lastPos) {
        $a = $lastPos.Split(","); $b = $pos.Split(",")
        $d = [Math]::Max([Math]::Abs([int]$a[0] - [int]$b[0]), [Math]::Abs([int]$a[1] - [int]$b[1]))
        $moves++
        if ($d -gt $JumpPx) { $jumps++; Emit "JUMP cursor $lastPos -> $pos (${d}px in one sample)" } else { Emit "cursor $lastPos -> $pos" }
        $lastPos = $pos
    }
    if ($fg -ne $lastFg) { Emit ("FOREGROUND changed -> " + [RealState]::Fg()); $lastFg = $fg }
}
Emit ("WATCH end cursor=$lastPos " + [RealState]::Fg() + " moveSamples=$moves jumps=$jumps")
