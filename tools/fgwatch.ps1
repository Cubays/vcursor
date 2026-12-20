# SPDX-License-Identifier: GPL-3.0-only
# see LICENSE (additional term on the name)
# Foreground watcher, event-driven (SetWinEventHook EVENT_SYSTEM_FOREGROUND, out of context), from a separate process: every
# change of the real foreground window is logged with its time, pid, process and title. Unlike realstate.ps1 -Mode Watch it
# cannot miss a flicker that lasts a few milliseconds. Reads only; never generates input.
#   powershell -NoProfile -File fgwatch.ps1 -Out fg.log -StopFile fg.stop [-Seconds 600]
# Runs until the stop file exists (or -Seconds pass). Prints "READY" into the log once the hook is installed.
param([string]$Out, [string]$StopFile, [int]$Seconds = 600)
Add-Type -TypeDefinition @"
using System;
using System.IO;
using System.Runtime.InteropServices;
using System.Text;
public static class FgWatch {
    delegate void WinEventProc(IntPtr hook, uint ev, IntPtr hwnd, int idObj, int idChild, uint thread, uint time);
    [DllImport("user32.dll")] static extern IntPtr SetWinEventHook(uint min, uint max, IntPtr mod, WinEventProc cb, uint pid, uint tid, uint flags);
    [DllImport("user32.dll")] static extern bool UnhookWinEvent(IntPtr h);
    [DllImport("user32.dll")] static extern bool PeekMessage(out MSG m, IntPtr h, uint a, uint b, uint remove);
    [DllImport("user32.dll")] static extern bool TranslateMessage(ref MSG m);
    [DllImport("user32.dll")] static extern IntPtr DispatchMessage(ref MSG m);
    [DllImport("user32.dll")] static extern uint MsgWaitForMultipleObjects(uint n, IntPtr h, bool all, uint ms, uint mask);
    [DllImport("user32.dll")] static extern uint GetWindowThreadProcessId(IntPtr h, out int pid);
    [DllImport("user32.dll", CharSet = CharSet.Unicode)] static extern int GetWindowText(IntPtr h, StringBuilder sb, int max);
    [StructLayout(LayoutKind.Sequential)] struct MSG { public IntPtr h; public uint m; public IntPtr w, l; public uint t; public int x, y; }
    static string outFile;
    static WinEventProc proc;
    static void Log(string s) { File.AppendAllText(outFile, DateTime.Now.ToString("HH:mm:ss.fff") + " " + s + "\r\n"); }
    static void OnEvent(IntPtr hook, uint ev, IntPtr hwnd, int idObj, int idChild, uint thread, uint time) {
        int pid = 0; string name = "?"; var sb = new StringBuilder(128);
        if (hwnd != IntPtr.Zero) { GetWindowThreadProcessId(hwnd, out pid); GetWindowText(hwnd, sb, 128); }
        try { if (pid != 0) name = System.Diagnostics.Process.GetProcessById(pid).ProcessName; } catch {}
        Log(string.Format("FG hwnd=0x{0:X} pid={1} proc={2} title=\"{3}\"", hwnd.ToInt64(), pid, name, sb.ToString()));
    }
    public static void Run(string outPath, string stopFile, int seconds) {
        outFile = outPath; proc = OnEvent;
        IntPtr hk = SetWinEventHook(3, 3, IntPtr.Zero, proc, 0, 0, 0);   // EVENT_SYSTEM_FOREGROUND, WINEVENT_OUTOFCONTEXT
        Log(hk == IntPtr.Zero ? "ERROR SetWinEventHook failed" : "READY");
        DateTime end = DateTime.Now.AddSeconds(seconds);
        while (DateTime.Now < end && !File.Exists(stopFile)) {
            MsgWaitForMultipleObjects(0, IntPtr.Zero, false, 50, 0x4FF);
            MSG m;
            while (PeekMessage(out m, IntPtr.Zero, 0, 0, 1)) { TranslateMessage(ref m); DispatchMessage(ref m); }
        }
        if (hk != IntPtr.Zero) UnhookWinEvent(hk);
        Log("STOP");
    }
}
"@
[FgWatch]::Run($Out, $StopFile, $Seconds)
