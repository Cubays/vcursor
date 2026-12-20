// SPDX-License-Identifier: GPL-3.0-only
// see LICENSE (additional term on the name)
// Which top-level window of a process "is" the app: shared by vcursor.exe (the CLI's coordinates, `windows`) and vcursor.dll (what attach
// anchors on when the controller names none), so both always pick the same one.
// An app with several big windows (a DAW: the project window and every editor opened in its own window, all the same class, style and
// menu bar) must not lose its main window to an editor that happens to be larger, which is what "biggest captioned window" did. Rules:
//   * candidates: visible, not minimised, not owned, not a tool / no-activate / transparent window (when every window is minimised the
//     same rules pick among the minimised ones, so the caller can say "minimised" instead of "no window");
//   * captioned windows if there are any, among them the ones with a menu bar if any has one;
//   * of those, the ones not much smaller than the biggest (area >= 1/4 of it): a small palette or dialog never wins;
//   * of those, the ones whose title names the app: a word of the exe's file name (4+ letters: "studio" of "Studio 16.exe") is in the
//     title ("Studio Pro ... - project"), where an editor or plug-in window is called "Piano roll: Part" / "02 - Synth 2";
//   * of those, the biggest.
// Measured and dropped as signals: the window handle number (handles are recycled: the first window had the BIGGER handle) and the owner of the
// thread's "Default IME" window (it follows the window that was last activated, not the first one: after an editor was activated it owned it).
#pragma once
#include <windows.h>
#include <cctype>
#include <cstdint>
#include <string>
#include <vector>

namespace vcursor {

// words (4+ letters / digits, lower case) of the file name of the process's exe, without the extension
inline std::vector<std::wstring> exeWords(DWORD pid)
{
    std::vector<std::wstring> words;
    HANDLE p = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!p) return words;
    wchar_t path[MAX_PATH * 2];
    DWORD n = (DWORD)(sizeof path / sizeof path[0]);
    if (QueryFullProcessImageNameW(p, 0, path, &n)) {
        std::wstring s(path, n);
        size_t slash = s.find_last_of(L"\\/");
        if (slash != std::wstring::npos) s = s.substr(slash + 1);
        size_t dot = s.find_last_of(L'.');
        if (dot != std::wstring::npos) s = s.substr(0, dot);
        std::wstring w;
        for (wchar_t c : s + L" ") {
            if (iswalnum(c)) w += (wchar_t)towlower(c);
            else { if (w.size() >= 4) words.push_back(w); w.clear(); }
        }
    }
    CloseHandle(p);
    return words;
}

// The window's title without waiting for anybody: InternalGetWindowText reads the text the system keeps for the window and sends no
// message (GetWindowTextW sends WM_GETTEXT to a window of the same process, which blocks this thread while the window's UI thread is busy:
// the DLL's connection thread holds the command lock there). Falls back to a WM_GETTEXT with a short timeout when the function is missing.
inline int titleNoWait(HWND h, wchar_t* out, int cap)
{
    using Fn = int(WINAPI*)(HWND, LPWSTR, int);
    static Fn fn = (Fn)GetProcAddress(GetModuleHandleW(L"user32.dll"), "InternalGetWindowText");
    if (cap > 0) out[0] = 0;
    if (fn) return fn(h, out, cap);
    DWORD_PTR n = 0;
    if (!SendMessageTimeoutW(h, WM_GETTEXT, (WPARAM)cap, (LPARAM)out, SMTO_ABORTIFHUNG | SMTO_BLOCK, 100, &n)) { if (cap > 0) out[0] = 0; return 0; }
    return (int)n;
}

inline HWND chooseMainWindow(const std::vector<HWND>& tops, bool minimised = false)
{
    struct C { HWND h; long long area; bool menu, caption, named; };
    std::vector<std::wstring> words;
    if (!tops.empty()) { DWORD pid = 0; GetWindowThreadProcessId(tops[0], &pid); words = exeWords(pid); }
    std::vector<C> v;
    for (HWND h : tops) {
        if (!IsWindowVisible(h) || (IsIconic(h) != FALSE) != minimised || GetWindow(h, GW_OWNER)) continue;
        LONG_PTR ex = GetWindowLongPtrW(h, GWL_EXSTYLE);
        if (ex & (WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_TRANSPARENT)) continue;
        RECT r;
        if (!GetWindowRect(h, &r)) continue;
        long long area = (long long)(r.right - r.left) * (r.bottom - r.top);
        if (area <= 0) continue;
        bool named = false;
        wchar_t t[256] = L"";
        if (titleNoWait(h, t, 256) > 0) {
            std::wstring title(t);
            for (auto& c : title) c = (wchar_t)towlower(c);
            for (auto& w : words) if (title.find(w) != std::wstring::npos) named = true;
        }
        v.push_back({ h, area, GetMenu(h) != nullptr, (GetWindowLongPtrW(h, GWL_STYLE) & WS_CAPTION) != 0, named });
    }
    auto keep = [&](auto pred) {
        std::vector<C> o;
        for (auto& c : v) if (pred(c)) o.push_back(c);
        if (!o.empty()) v.swap(o);
    };
    keep([](const C& c) { return c.caption; });
    keep([](const C& c) { return c.menu; });
    long long big = 0;
    for (auto& c : v) if (c.area > big) big = c.area;
    keep([&](const C& c) { return c.area * 4 >= big; });
    keep([](const C& c) { return c.named; });
    HWND best = nullptr;
    long long bestArea = 0;
    for (auto& c : v) if (!best || c.area > bestArea) { best = c.h; bestArea = c.area; }
    if (!best && !minimised) return chooseMainWindow(tops, true);   // everything is minimised: the caller reports "minimised"
    return best;
}

} // namespace vcursor
