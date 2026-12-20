// SPDX-License-Identifier: GPL-3.0-only
// see LICENSE (additional term on the name)
// The hooks: every API that reads (or writes) the system input state is answered from the virtual state while attached
// and passes through otherwise. An attached process is the agent's; the human detaches to use the app himself.
//
// Where the hook goes matters. On this Windows most user32 input exports are bare `jmp [IAT -> win32u!NtUser*]` thunks, and
// user32's own controls and dialog manager call the win32u slot directly (SetFocus from an Edit/Button click, GetCursorPos
// ...), so a hook on the user32 export never sees them. installHooks() therefore checks that the export really is such a
// thunk into win32u's own export and hooks the win32u function (which both paths reach); where the export is a real function
// (GetKeyState, GetAsyncKeyState, GetForegroundWindow, GetFocus, GetActiveWindow, TranslateMessage, CreateWindowEx*) or the
// thunk does not check out, the user32 export is hooked as before. When another inline hook already covers the export (a host
// app's own placement hooks), the thunk is read from a clean image view of user32.dll instead of the live bytes; both
// hooks stay and chain (theirs at user32, ours at win32u). DefWindowProc* is different again: the user32 export forwards
// to a stub in ntdll that jumps to the real implementation inside user32, which user32's own callers (dialog manager, controls)
// call directly; installHooks follows that jump and hooks the implementation, which every path reaches. Inline hooks (MinHook) also catch callers inside ole32 /
// comctl32. Kernel-side loops (native menus, window move/size) do not call user32 and cannot be reached here.
#include <intrin.h>
#include <MinHook.h>
#include "state.h"

namespace vc {

std::atomic<uint64_t> g_blocked[A_COUNT];

const char* kApiNames[A_COUNT] = {
#define VC_API(name) #name,
#include "apis.inc"
#undef VC_API
};

// ---- call counters (+ which module called, sampled) -------------------------------------------------------
static std::atomic<uint64_t> g_n[A_COUNT];
struct CallerSlot { std::atomic<uintptr_t> base{0}; std::atomic<uint64_t> n{0}; };
static CallerSlot g_callers[A_COUNT][8];
typedef PVOID(NTAPI* RtlPcToFileHeader_t)(PVOID, PVOID*);
static RtlPcToFileHeader_t pRtlPcToFileHeader;

// Counting is one atomic increment; the caller's module is looked up for the first 8 calls and then every 128th only
// (GetAsyncKeyState alone is called ~30000 times in a DAW session, from audio threads too): `calls` shows sampled shares.
static void countCall(int api, void* ret)
{
    uint64_t n = ++g_n[api];
    if (n > 8 && (n & 127)) return;
    if (!pRtlPcToFileHeader) return;
    PVOID base = nullptr;
    pRtlPcToFileHeader(ret, &base);   // lock-free module lookup (GetModuleHandleEx would take the loader lock)
    uintptr_t b = (uintptr_t)base;
    for (auto& s : g_callers[api]) {
        uintptr_t cur = s.base.load();
        if (cur == 0 && s.base.compare_exchange_strong(cur, b)) { ++s.n; return; }
        if (cur == b) { ++s.n; return; }
    }
}
#define GUARD(api) countCall(A_##api, _ReturnAddress())
void countApi(int api, void* ret) { countCall(api, ret); }   // for the hooks that live in other files (clip.cpp)

// ---- originals -----------------------------------------------------------------------------------------
#define ORIG(ret, name, params) static ret(WINAPI* O_##name) params = nullptr
ORIG(BOOL, GetCursorPos, (LPPOINT));
ORIG(BOOL, NtGetCursorPos, (LPPOINT, DWORD));       // win32u's version takes a second argument (user32 passes 1)
ORIG(BOOL, GetPhysicalCursorPos, (LPPOINT));
ORIG(BOOL, GetCursorInfo, (PCURSORINFO));
ORIG(DWORD, GetMessagePos, (void));
ORIG(SHORT, GetAsyncKeyState, (int));
ORIG(SHORT, GetKeyState, (int));
ORIG(BOOL, GetKeyboardState, (PBYTE));
ORIG(HWND, GetForegroundWindow, (void));
ORIG(HWND, GetFocus, (void));
ORIG(HWND, GetActiveWindow, (void));
ORIG(BOOL, SetCursorPos, (int, int));
ORIG(BOOL, SetPhysicalCursorPos, (int, int));
ORIG(HWND, WindowFromPoint, (POINT));
ORIG(BOOL, TrackMouseEvent, (LPTRACKMOUSEEVENT));
ORIG(BOOL, ClipCursor, (const RECT*));
ORIG(HWND, SetFocus, (HWND));
ORIG(HWND, SetActiveWindow, (HWND));
ORIG(BOOL, SetForegroundWindow, (HWND));
ORIG(BOOL, ShowWindow, (HWND, int));
ORIG(BOOL, SetWindowPos, (HWND, HWND, int, int, int, int, UINT));
ORIG(BOOL, ShowWindowAsync, (HWND, int));
ORIG(BOOL, SetWindowPlacement, (HWND, const WINDOWPLACEMENT*));
ORIG(BOOL, GetWindowPlacement, (HWND, WINDOWPLACEMENT*));
ORIG(BOOL, IsZoomed, (HWND));
ORIG(void, SwitchToThisWindow, (HWND, BOOL));
ORIG(HDWP, DeferWindowPos, (HDWP, HWND, HWND, int, int, int, int, UINT));
ORIG(HWND, CreateWindowExW, (DWORD, LPCWSTR, LPCWSTR, DWORD, int, int, int, int, HWND, HMENU, HINSTANCE, LPVOID));
ORIG(HWND, CreateWindowExA, (DWORD, LPCSTR, LPCSTR, DWORD, int, int, int, int, HWND, HMENU, HINSTANCE, LPVOID));
ORIG(LRESULT, DefWindowProcW, (HWND, UINT, WPARAM, LPARAM));
ORIG(LRESULT, DefWindowProcA, (HWND, UINT, WPARAM, LPARAM));
ORIG(BOOL, TrackPopupMenuEx, (HMENU, UINT, int, int, HWND, LPTPMPARAMS));
ORIG(BOOL, TranslateMessage, (const MSG*));
ORIG(UINT, SendInput, (UINT, LPINPUT, int));
ORIG(void, mouse_event, (DWORD, DWORD, DWORD, DWORD, ULONG_PTR));
ORIG(void, keybd_event, (BYTE, BYTE, DWORD, ULONG_PTR));
ORIG(UINT, GetRawInputData, (HRAWINPUT, UINT, LPVOID, PUINT, UINT));
ORIG(UINT, GetRawInputBuffer, (PRAWINPUT, PUINT, UINT));
ORIG(BOOL, RegisterRawInputDevices, (PCRAWINPUTDEVICE, UINT, UINT));
ORIG(int, GetMouseMovePointsEx, (UINT, LPMOUSEMOVEPOINT, LPMOUSEMOVEPOINT, int, DWORD));
ORIG(BOOL, GetLastInputInfo, (PLASTINPUTINFO));
ORIG(BOOL, GetInputState, (void));
ORIG(int, ShowCursor, (BOOL));
ORIG(HCURSOR, SetCursor, (HCURSOR));
ORIG(HWND, SetCapture, (HWND));
ORIG(HWND, GetCapture, (void));
ORIG(BOOL, ReleaseCapture, (void));
ORIG(HWND, ChildWindowFromPoint, (HWND, POINT));
ORIG(HWND, ChildWindowFromPointEx, (HWND, POINT, UINT));
ORIG(HWND, RealChildWindowFromPoint, (HWND, POINT));

HWND realForeground() { return O_GetForegroundWindow ? O_GetForegroundWindow() : GetForegroundWindow(); }
BOOL realSetForeground(HWND h) { return O_SetForegroundWindow ? O_SetForegroundWindow(h) : SetForegroundWindow(h); }
// The REAL mouse and keyboard (never the virtual ones), for the human classification in guard.cpp. The real cursor is read
// in PMv2 (physical) space: the calling thread is per-monitor aware.
bool realKeyDown(int vk) { return ((O_GetAsyncKeyState ? O_GetAsyncKeyState(vk) : GetAsyncKeyState(vk)) & 0x8000) != 0; }
bool realCursorPos(POINT* p)
{
    BOOL ok = O_NtGetCursorPos ? O_NtGetCursorPos(p, 1) : O_GetCursorPos ? O_GetCursorPos(p) : GetCursorPos(p);
    return ok != 0;
}
HWND realWindowFromPoint(POINT p) { return O_WindowFromPoint ? O_WindowFromPoint(p) : WindowFromPoint(p); }
long long realLastInputAgoMs()
{
    LASTINPUTINFO li{ sizeof li };
    BOOL ok = O_GetLastInputInfo ? O_GetLastInputInfo(&li) : GetLastInputInfo(&li);
    return ok ? (long long)(DWORD)(GetTickCount() - li.dwTime) : -1;
}

// ---- detours: virtual answers ----------------------------------------------------------------------------
// NtUserGetCursorPos's second argument: user32 passes 1 from GetCursorPos AND GetPhysicalCursorPos (the two exports are one
// function here), so 1 is the normal "give it in the caller's DPI view" call; the kernel-side meaning of other values cannot be
// read from user32. For those we answer with the physical position (still virtual: never the real cursor).
static BOOL fillCursor(LPPOINT p, DWORD flags = 1) { *p = flags == 1 ? callerDpi(getPos()) : getPos(); return TRUE; }

static BOOL WINAPI H_GetCursorPos(LPPOINT p)
{
    GUARD(GetCursorPos);
    if (virt() && p) return fillCursor(p);
    return O_GetCursorPos(p);
}

static BOOL WINAPI H_NtGetCursorPos(LPPOINT p, DWORD f)
{
    GUARD(GetCursorPos);
    if (virt() && p) return fillCursor(p, f);
    return O_NtGetCursorPos(p, f);
}

static BOOL WINAPI H_GetPhysicalCursorPos(LPPOINT p)
{
    GUARD(GetPhysicalCursorPos);
    if (virt() && p) { *p = getPos(); return TRUE; }
    return O_GetPhysicalCursorPos(p);
}

static BOOL WINAPI H_GetCursorInfo(PCURSORINFO ci)
{
    GUARD(GetCursorInfo);
    BOOL r = O_GetCursorInfo(ci);
    if (r && virt() && ci) ci->ptScreenPos = callerDpi(getPos());
    return r;
}

static DWORD WINAPI H_GetMessagePos(void)
{
    GUARD(GetMessagePos);
    if (virt()) { POINT p = callerDpi(getPos()); return (DWORD)packPt(p.x, p.y); }
    return O_GetMessagePos();
}

static SHORT WINAPI H_GetAsyncKeyState(int vk)
{
    GUARD(GetAsyncKeyState);
    if (virt() && vk >= 0 && vk < 256) {
        SHORT r = (g_key[vk].load() & 0x80) ? (SHORT)0x8000 : 0;
        if (g_keyEdge[vk].exchange(0)) r |= 1;
        return r;
    }
    return O_GetAsyncKeyState(vk);
}

static SHORT WINAPI H_GetKeyState(int vk)
{
    GUARD(GetKeyState);
    if (virt() && vk >= 0 && vk < 256) {
        SHORT toggle = O_GetKeyState(vk) & 1;   // CapsLock etc: the real toggle state is harmless to read
        return ((g_key[vk].load() & 0x80) ? (SHORT)0x8000 : 0) | toggle;
    }
    return O_GetKeyState(vk);
}

static BOOL WINAPI H_GetKeyboardState(PBYTE s)
{
    GUARD(GetKeyboardState);
    BOOL r = O_GetKeyboardState(s);
    if (r && virt() && s)
        for (int i = 0; i < 256; ++i) s[i] = (BYTE)((s[i] & 1) | (g_key[i].load() & 0x80));
    return r;
}

static HWND WINAPI H_GetForegroundWindow(void)
{
    GUARD(GetForegroundWindow);
    if (virt()) { if (HWND h = virtualFgRoot()) return h; }
    return O_GetForegroundWindow();
}

// A queue's focus/active window belongs to the thread that owns it: answer only for the owning thread.
static HWND mineIfOwner(HWND h)
{
    return (h && IsWindow(h) && GetWindowThreadProcessId(h, nullptr) == GetCurrentThreadId()) ? h : nullptr;
}

// While attached the focus is virtual and only virtual: the real queue focus of a background process is stale (or empty).
static HWND WINAPI H_GetFocus(void)
{
    GUARD(GetFocus);
    if (!virt()) return O_GetFocus();
    if (HWND f = mineIfOwner(g_focus)) return f;
    return nullptr;
}

static HWND WINAPI H_GetActiveWindow(void)
{
    GUARD(GetActiveWindow);
    if (!virt()) return O_GetActiveWindow();
    return mineIfOwner(virtualFgRoot());
}

static BOOL WINAPI H_SetCursorPos(int x, int y)
{
    GUARD(SetCursorPos);
    if (virt()) { onAppSetCursorPos(fromCaller(POINT{ x, y })); return TRUE; }   // the real cursor never moves
    return O_SetCursorPos(x, y);
}

static BOOL WINAPI H_SetPhysicalCursorPos(int x, int y)
{
    GUARD(SetPhysicalCursorPos);
    if (virt()) { onAppSetCursorPos(POINT{ x, y }); return TRUE; }   // physical coordinates already
    return O_SetPhysicalCursorPos(x, y);
}

static HWND WINAPI H_WindowFromPoint(POINT pt)
{
    GUARD(WindowFromPoint);
    HWND r = O_WindowFromPoint(pt);
    if (!virt()) return r;
    if (r && isOwnWindow(r)) return r;
    // the real topmost window there belongs to someone else (it covers us): answer with our own window instead, found from
    // window geometry alone (WM_NCHITTEST is never sent into the app from inside its own call)
    HWND h = windowFromPointNoSend(fromCaller(pt));
    return h ? h : r;
}

static BOOL WINAPI H_TrackMouseEvent(LPTRACKMOUSEEVENT t)
{
    GUARD(TrackMouseEvent);
    if (!virt() || !t || t->cbSize != sizeof(TRACKMOUSEEVENT)) return O_TrackMouseEvent(t);
    // The system would judge "left the window" by the real cursor and post WM_MOUSELEAVE at once: track it ourselves.
    if (t->dwFlags & TME_QUERY) return trackQuery(t);
    trackRequest(t->hwndTrack, t->dwFlags, t->dwHoverTime, (t->dwFlags & TME_CANCEL) != 0);
    return TRUE;
}

static BOOL WINAPI H_ClipCursor(const RECT* r)
{
    GUARD(ClipCursor);
    if (virt()) { ++g_blocked[A_ClipCursor]; return TRUE; }   // a clip would confine the human's real cursor
    return O_ClipCursor(r);
}

// The real SetFocus on a window of a background process activates its top-level window, and the process may be allowed to
// take the real foreground with it: the human's window would lose it. While attached the focus is virtual: remember it
// (GetFocus answers from it), make its top-level the virtual foreground (like the real call would activate it) and send the
// notifications the move would have caused. Windows that are not visible yet are accepted: a dialog's default control gets
// the focus in WM_INITDIALOG, before the dialog is shown. Hooked at win32u so the controls' own SetFocus calls are caught too.
static HWND WINAPI H_SetFocus(HWND h)
{
    GUARD(SetFocus);
    if (!virt()) return O_SetFocus(h);
    DWORD tid = GetCurrentThreadId();
    auto mine = [&](HWND w) { return w && IsWindow(w) && GetWindowThreadProcessId(w, nullptr) == tid; };   // only the owning thread sends
    if (!h) {   // SetFocus(NULL): the focus is cleared
        HWND old = g_focus.exchange(nullptr);
        if (mine(old)) { SendMessageW(old, WM_KILLFOCUS, 0, 0); noteFocusNotified(nullptr); }
        return old;
    }
    if (!IsWindow(h) || !isOwnWindow(h)) return O_SetFocus(h);
    if (!IsWindowEnabled(h)) return nullptr;   // the real call fails for a disabled window
    HWND old = g_focus.exchange(h);
    rememberFocus(h);
    noteActivated(h);
    if (old == h) return old;
    if (mine(h)) {
        if (mine(old)) SendMessageW(old, WM_KILLFOCUS, (WPARAM)h, 0);
        if (g_focus.load() != h) { ++g_blocked[A_SetFocus]; return old; }   // the KILLFOCUS handler moved the focus itself
        SendMessageW(h, WM_SETFOCUS, (WPARAM)old, 0);
        noteFocusNotified(h);
    }
    ++g_blocked[A_SetFocus];
    return old;
}

static HWND WINAPI H_SetActiveWindow(HWND h)
{
    GUARD(SetActiveWindow);
    if (virt() && h && IsWindow(h) && isOwnWindow(h)) {   // same reason: no real activation while attached
        HWND old = virtualFgRoot();
        noteActivated(h);
        ++g_blocked[A_SetActiveWindow];
        return old;
    }
    return O_SetActiveWindow(h);
}

static BOOL WINAPI H_SetForegroundWindow(HWND h)
{
    GUARD(SetForegroundWindow);
    if (virt()) {   // never steal the human's foreground
        ++g_blocked[A_SetForegroundWindow];
        noteActivated(h);
        return TRUE;
    }
    return O_SetForegroundWindow(h);
}

static bool ownTopLevel(HWND h)
{
    return h && IsWindow(h) && isOwnWindow(h) && !(GetWindowLongPtrW(h, GWL_STYLE) & WS_CHILD);
}

// Kernel activation paths: showing a top-level window normally activates it. While attached we show it without, and the
// window that was shown becomes the virtual foreground (so the keys of a modal dialog go to the dialog).
static bool showsAndActivates(int cmd)
{
    return cmd == SW_SHOWNORMAL || cmd == SW_SHOW || cmd == SW_SHOWMAXIMIZED || cmd == SW_RESTORE || cmd == SW_SHOWDEFAULT;
}

static int noActivateCmd(int cmd)
{
    switch (cmd) {
    case SW_SHOWNORMAL: case SW_SHOWDEFAULT: case SW_RESTORE: return SW_SHOWNOACTIVATE;
    case SW_SHOW: return SW_SHOWNA;
    case SW_SHOWMINIMIZED: return SW_SHOWMINNOACTIVE;
    }
    // SW_SHOWMAXIMIZED has no no-activate form. Measured on the test target: also setting WS_EX_NOACTIVATE around the call does
    // not stop the kernel activating a window it maximises, so it passes through and the foreground guard hands the foreground
    // back (one foreground event, tools\test-activation.ps1).
    return cmd;
}

// ---- virtual maximise -----------------------------------------------------------------------------
// A real maximise activates the window in the kernel (one real foreground event). While attached a maximise request on an
// own top-level becomes: size it to the work area of its monitor without activation, remember its normal rectangle, and let
// IsZoomed / GetWindowPlacement say "maximised". Restore moves it back. Not handled: the caption max/min/close buttons
// (their tracking loop reads the real mouse in the kernel; only the human can be in it, see H).
static std::mutex& vmMtx() { static std::mutex& m = *new std::mutex; return m; }
static std::vector<std::pair<HWND, RECT>>& vmList() { static auto& v = *new std::vector<std::pair<HWND, RECT>>; return v; }
static bool vmGet(HWND h, RECT* normal)
{
    std::lock_guard<std::mutex> l(vmMtx());
    for (auto& e : vmList()) if (e.first == h) { if (normal) *normal = e.second; return true; }
    return false;
}
static bool isVMax(HWND h) { return vmGet(h, nullptr) && IsWindow(h); }

static BOOL virtMaximize(HWND h)
{
    RECT work;
    if (!workAreaOf(h, &work)) return FALSE;
    PerMonitorScope pm;
    RECT cur{};
    GetWindowRect(h, &cur);
    if (!(GetWindowLongPtrW(h, GWL_STYLE) & WS_MAXIMIZE) && !vmGet(h, nullptr)) {   // a really maximised window has nothing to restore from
        std::lock_guard<std::mutex> l(vmMtx());
        vmList().push_back({ h, cur });
    }
    if (!IsWindowVisible(h) || IsIconic(h)) O_ShowWindow(h, SW_SHOWNOACTIVATE);
    UINT f = SWP_NOACTIVATE | SWP_NOOWNERZORDER | SWP_NOZORDER | (GetWindowThreadProcessId(h, nullptr) == GetCurrentThreadId() ? 0 : SWP_ASYNCWINDOWPOS);
    O_SetWindowPos(h, nullptr, work.left, work.top, work.right - work.left, work.bottom - work.top, f);
    return TRUE;
}

static BOOL virtRestore(HWND h)
{
    RECT n;
    if (!vmGet(h, &n)) return FALSE;
    { std::lock_guard<std::mutex> l(vmMtx()); auto& v = vmList(); for (size_t i = 0; i < v.size(); ++i) if (v[i].first == h) { v.erase(v.begin() + i); break; } }
    PerMonitorScope pm;
    if (IsIconic(h)) O_ShowWindow(h, SW_SHOWNOACTIVATE);
    UINT f = SWP_NOACTIVATE | SWP_NOOWNERZORDER | SWP_NOZORDER | (GetWindowThreadProcessId(h, nullptr) == GetCurrentThreadId() ? 0 : SWP_ASYNCWINDOWPOS);
    O_SetWindowPos(h, nullptr, n.left, n.top, n.right - n.left, n.bottom - n.top, f);
    return TRUE;
}

// The drain ends virtual maximise: the windows are normal-state windows of the work-area size, IsZoomed says no after detach, and a
// stale entry must not make the next attach report "maximised". They go back to the rectangle they had before the maximise.
void virtMaximizeResetAll()
{
    std::vector<std::pair<HWND, RECT>> list;
    { std::lock_guard<std::mutex> l(vmMtx()); list.swap(vmList()); }
    PerMonitorScope pm;
    for (auto& e : list) {
        if (!IsWindow(e.first) || !O_SetWindowPos) continue;
        // never wait for an app thread: queued to the window's thread, then looked at for a moment (nothing is held here)
        UINT f = SWP_NOACTIVATE | SWP_NOOWNERZORDER | SWP_NOZORDER | (GetWindowThreadProcessId(e.first, nullptr) == GetCurrentThreadId() ? 0 : SWP_ASYNCWINDOWPOS);
        O_SetWindowPos(e.first, nullptr, e.second.left, e.second.top, e.second.right - e.second.left, e.second.bottom - e.second.top, f);
    }
    for (ULONGLONG t0 = GetTickCount64(); GetTickCount64() - t0 < 400;) {   // the unpark that follows reads these rectangles
        bool pending = false;
        for (auto& e : list) {
            RECT r;
            if (IsWindow(e.first) && GetWindowRect(e.first, &r) && (r.left != e.second.left || r.top != e.second.top || r.right != e.second.right || r.bottom != e.second.bottom)) pending = true;
        }
        if (!pending) break;
        Sleep(5);
    }
}

static bool restoreCmd(int cmd) { return cmd == SW_RESTORE || cmd == SW_SHOWNORMAL || cmd == SW_SHOWNOACTIVATE || cmd == SW_SHOWDEFAULT; }

// true: handled (the result is in *r)
static bool virtShow(HWND h, int cmd, BOOL* r)
{
    if (cmd == SW_SHOWMAXIMIZED) { BOOL was = IsWindowVisible(h); *r = virtMaximize(h) ? was : FALSE; noteActivated(h); return true; }
    if (restoreCmd(cmd) && isVMax(h)) { BOOL was = IsWindowVisible(h); virtRestore(h); if (cmd != SW_SHOWNOACTIVATE) noteActivated(h); *r = was; return true; }
    return false;
}

static BOOL WINAPI H_ShowWindow(HWND h, int cmd)
{
    GUARD(ShowWindow);
    if (!virt() || !ownTopLevel(h)) return O_ShowWindow(h, cmd);
    BOOL vr;
    if (virtShow(h, cmd, &vr)) return vr;
    BOOL r = O_ShowWindow(h, noActivateCmd(cmd));
    if (showsAndActivates(cmd)) noteActivated(h);
    return r;
}

static BOOL WINAPI H_ShowWindowAsync(HWND h, int cmd)
{
    GUARD(ShowWindowAsync);
    if (!virt() || !ownTopLevel(h)) return O_ShowWindowAsync(h, cmd);
    BOOL vr;
    if (virtShow(h, cmd, &vr)) return TRUE;
    BOOL r = O_ShowWindowAsync(h, noActivateCmd(cmd));
    if (showsAndActivates(cmd)) noteActivated(h);
    return r;
}

static BOOL WINAPI H_SetWindowPlacement(HWND h, const WINDOWPLACEMENT* wp)
{
    GUARD(SetWindowPlacement);
    if (!virt() || !wp || !ownTopLevel(h)) return O_SetWindowPlacement(h, wp);
    if ((int)wp->showCmd == SW_SHOWMAXIMIZED) { virtMaximize(h); noteActivated(h); return TRUE; }
    if (restoreCmd((int)wp->showCmd) && isVMax(h)) {   // back to the placement the app gives, not to the remembered one
        std::lock_guard<std::mutex> l(vmMtx());
        auto& v = vmList();
        for (size_t i = 0; i < v.size(); ++i) if (v[i].first == h) { v.erase(v.begin() + i); break; }
    }
    WINDOWPLACEMENT w = *wp;
    w.showCmd = noActivateCmd((int)w.showCmd);
    BOOL r = O_SetWindowPlacement(h, &w);
    if (showsAndActivates((int)wp->showCmd)) noteActivated(h);
    return r;
}

static BOOL WINAPI H_GetWindowPlacement(HWND h, WINDOWPLACEMENT* wp)
{
    GUARD(GetWindowPlacement);
    BOOL r = O_GetWindowPlacement(h, wp);
    RECT n;
    if (r && wp && virt() && vmGet(h, &n)) {
        wp->showCmd = SW_SHOWMAXIMIZED;
        // rcNormalPosition is in workspace coordinates (screen minus the taskbar offset of the monitor; tool windows: screen) and in the
        // caller's DPI view
        POINT tl = callerDpi(POINT{ n.left, n.top }), br = callerDpi(POINT{ n.right, n.bottom }), org{ 0, 0 };
        if (!(GetWindowLongPtrW(h, GWL_EXSTYLE) & WS_EX_TOOLWINDOW)) {
            PerMonitorScope pm;
            HMONITOR hm = MonitorFromRect(&n, MONITOR_DEFAULTTONEAREST);
            MONITORINFO mi{ sizeof mi };
            if (hm && GetMonitorInfoW(hm, &mi)) {
                POINT w = callerDpi(POINT{ mi.rcWork.left, mi.rcWork.top }), m = callerDpi(POINT{ mi.rcMonitor.left, mi.rcMonitor.top });
                org = POINT{ w.x - m.x, w.y - m.y };
            }
        }
        wp->rcNormalPosition = RECT{ tl.x - org.x, tl.y - org.y, br.x - org.x, br.y - org.y };
    }
    return r;
}

static BOOL WINAPI H_IsZoomed(HWND h)
{
    GUARD(IsZoomed);
    if (virt() && h && isVMax(h)) return TRUE;
    return O_IsZoomed(h);
}

// `zoomed` (the CLI's `windows`): what the app itself is told for every window of the process, asked through the real exports (so through
// these hooks): IsZoomed and GetWindowPlacement's showCmd, "0x<hwnd>=<IsZoomed>,<showCmd>". A virtually maximised window says 1,3 while
// attached and 0,1 after the drain; the real window style never has WS_MAXIMIZE (only the app, through these calls, is told).
static BOOL CALLBACK enumZoomed(HWND h, LPARAM l)
{
    DWORD p = 0;
    GetWindowThreadProcessId(h, &p);
    if (p != g_pid || !IsWindowVisible(h)) return TRUE;
    WINDOWPLACEMENT wp{ sizeof wp };
    GetWindowPlacement(h, &wp);
    char b[64];
    snprintf(b, sizeof b, " 0x%llX=%d,%u", (unsigned long long)(uintptr_t)h, IsZoomed(h) ? 1 : 0, wp.showCmd);
    *(std::string*)l += b;
    return TRUE;
}

std::string zoomedReport()
{
    std::string s;
    EnumWindows(enumZoomed, (LPARAM)&s);
    return s;
}

// SwitchToThisWindow activates in the kernel without SetForegroundWindow's rules (Alt+Tab uses it): blocked like it
static void WINAPI H_SwitchToThisWindow(HWND h, BOOL alt)
{
    GUARD(SwitchToThisWindow);
    if (virt() && h && IsWindow(h) && isOwnWindow(h)) { ++g_blocked[A_SwitchToThisWindow]; noteActivated(h); return; }
    O_SwitchToThisWindow(h, alt);
}

static BOOL WINAPI H_SetWindowPos(HWND h, HWND after, int x, int y, int cx, int cy, UINT flags)
{
    GUARD(SetWindowPos);
    if (virt() && !(flags & SWP_NOACTIVATE) && ownTopLevel(h)) {
        BOOL r = O_SetWindowPos(h, after, x, y, cx, cy, flags | SWP_NOACTIVATE);
        if (flags & SWP_SHOWWINDOW) noteActivated(h);
        return r;
    }
    return O_SetWindowPos(h, after, x, y, cx, cy, flags);
}

static HDWP WINAPI H_DeferWindowPos(HDWP d, HWND h, HWND after, int x, int y, int cx, int cy, UINT flags)
{
    GUARD(DeferWindowPos);
    if (virt() && ownTopLevel(h)) flags |= SWP_NOACTIVATE;
    return O_DeferWindowPos(d, h, after, x, y, cx, cy, flags);
}

// A visible top-level created with WS_VISIBLE is activated by the kernel as part of CreateWindowEx (tool windows too): create it
// hidden and show it without activation right after (a dialog's own creation inside user32 does not come through here: its show
// goes through ShowWindow, above). SW_SHOWNA keeps the window's own state: SW_SHOWNOACTIVATE would turn a WS_MAXIMIZE or
// CW_USEDEFAULT window into a normal-size one.
static bool creatableVisibleTopLevel(DWORD ex, DWORD style)
{
    return virt() && (style & WS_VISIBLE) && !(style & WS_CHILD) && !(ex & (WS_EX_NOACTIVATE | WS_EX_TRANSPARENT));
}

static HWND WINAPI H_CreateWindowExW(DWORD ex, LPCWSTR cls, LPCWSTR name, DWORD style, int x, int y, int w, int h, HWND parent, HMENU menu, HINSTANCE inst, LPVOID param)
{
    GUARD(CreateWindowExW);
    if (!creatableVisibleTopLevel(ex, style)) {
        HWND r = O_CreateWindowExW(ex, cls, name, style, x, y, w, h, parent, menu, inst, param);
        // a new GUI thread installs its input filter itself, at once: top-level or child (of another thread's window), not message-only
        if (r && virt() && parent != HWND_MESSAGE) hookThisThread();
        return r;
    }
    HWND r = O_CreateWindowExW(ex, cls, name, style & ~WS_VISIBLE, x, y, w, h, parent, menu, inst, param);
    if (r) { hookThisThread(); ShowWindow(r, SW_SHOWNA); noteActivated(r); }
    return r;
}

static HWND WINAPI H_CreateWindowExA(DWORD ex, LPCSTR cls, LPCSTR name, DWORD style, int x, int y, int w, int h, HWND parent, HMENU menu, HINSTANCE inst, LPVOID param)
{
    GUARD(CreateWindowExA);
    if (!creatableVisibleTopLevel(ex, style)) {
        HWND r = O_CreateWindowExA(ex, cls, name, style, x, y, w, h, parent, menu, inst, param);
        if (r && virt() && parent != HWND_MESSAGE) hookThisThread();
        return r;
    }
    HWND r = O_CreateWindowExA(ex, cls, name, style & ~WS_VISIBLE, x, y, w, h, parent, menu, inst, param);
    if (r) { hookThisThread(); ShowWindow(r, SW_SHOWNA); noteActivated(r); }
    return r;
}

// The title-bar buttons (minimise, maximise, close, help). DefWindowProc runs a tracking loop for a press on one of them (UxTheme's
// or the kernel's) that waits for the REAL mouse: it sleeps until hardware mouse input arrives and never sees our posted button-up,
// so the UI thread stayed in it for good (measured on the test target and on a DAW: posted commands no longer handled, up /
// click / Esc did not free it). While virtual the press is not handed to that loop, and the release over the same button of the same
// window gives the system command the loop would have sent (released elsewhere: nothing, like a real click).
// Which release completes a press is decided where the input is made, in the order it is made (input.cpp, mouseButton: the command
// thread knows which press came last): such a release is posted with kNcPairMark in wParam. The input filter takes the mark off when the
// app retrieves the message (ncReleaseRetrieved, on that thread, in queue order) and this thread's DefWindowProc then sends the command.
// An unmarked release sends nothing: one after a press elsewhere, or the drain letting go of a press still held at detach / idle /
// takeover. No state is shared between the command thread and the app threads, so a press and a release cannot be split.
static thread_local HWND t_ncPairWnd = nullptr;
static thread_local int t_ncPairCode = 0;
void ncReleaseRetrieved(MSG* m)
{
    bool marked = (m->wParam & kNcPairMark) != 0;
    m->wParam &= ~(WPARAM)kNcPairMark;
    t_ncPairWnd = marked ? m->hwnd : nullptr;
    t_ncPairCode = marked ? (int)m->wParam : 0;
}

static bool isCaptionButton(WPARAM code) { return code == HTMINBUTTON || code == HTMAXBUTTON || code == HTCLOSE || code == HTHELP; }

// the command a release over that button sends, 0 when the button is disabled (the loop would not send one either)
static UINT captionCommand(HWND h, int code)
{
    LONG_PTR st = GetWindowLongPtrW(h, GWL_STYLE);
    switch (code) {
    case HTMINBUTTON: return (st & WS_MINIMIZEBOX) ? SC_MINIMIZE : 0;
    case HTMAXBUTTON: return !(st & WS_MAXIMIZEBOX) ? 0 : ((st & WS_MAXIMIZE) || isVMax(h)) ? SC_RESTORE : SC_MAXIMIZE;
    case HTCLOSE: {
        if (GetClassLongPtrW(h, GCL_STYLE) & CS_NOCLOSE) return 0;
        // the close button follows SC_CLOSE of the system menu; read through GetTitleBarInfo: GetSystemMenu(h, FALSE) would give the
        // window its own copy of the system menu, and WM_GETTITLEBARINFOEX would be a message into the app
        TITLEBARINFO ti{ sizeof ti };
        if (GetTitleBarInfo(h, &ti) && (ti.rgstate[5] & (STATE_SYSTEM_UNAVAILABLE | STATE_SYSTEM_INVISIBLE))) return 0;
        return SC_CLOSE;
    }
    }
    return 0;   // HTHELP: SC_CONTEXTHELP starts the help-mode loop on the real mouse (swallowed below); the CLI refuses that click
}

// A system command from a hook: a direct call on the window's own thread, as DefWindowProc does it; a window of another thread (an app
// calling DefWindowProc for it) gets it posted, never sent (hooks never SendMessage across threads).
static void sysCommand(HWND h, WPARAM sc, LPARAM l)
{
    if (GetWindowThreadProcessId(h, nullptr) == GetCurrentThreadId()) { SendMessageW(h, WM_SYSCOMMAND, sc, l); return; }
    logf("system command 0x%llX for %p from DefWindowProc on another thread: posted", (unsigned long long)sc, h);
    PostMessageW(h, WM_SYSCOMMAND, sc, l);
}

static bool isBorder(WPARAM code) { return code >= HTLEFT && code <= HTBOTTOMRIGHT; }

// true: handled here, DefWindowProc returns 0
static bool captionButtonMessage(HWND h, UINT m, WPARAM w, LPARAM l)
{
    if (!virt()) return false;
    if ((m == WM_NCLBUTTONDOWN || m == WM_NCLBUTTONDBLCLK) && isCaptionButton(w)) {   // a double click on a button is a press too
        logf("caption button %d pressed on %p: no tracking loop (it waits for the real mouse)", (int)w, h);
        return true;
    }
    if (m == WM_NCLBUTTONDOWN && (w == HTCAPTION || isBorder(w))) {
        // DefWindowProc makes the window the REAL foreground here, inside the kernel where no hook sees it (measured: fg-restored=1
        // after one click on the title bar), and then sends SC_MOVE / SC_SIZE: the activation is virtual instead, the system command
        // still reaches the app (it is swallowed when it comes back to DefWindowProc). A border is handled like the title bar.
        noteActivated(GetAncestor(h, GA_ROOT));
        sysCommand(h, w == HTCAPTION ? (SC_MOVE | HTCAPTION) : (SC_SIZE + (w - HTLEFT + WMSZ_LEFT)), l);
        return true;
    }
    if (m == WM_NCLBUTTONUP && isCaptionButton(w)) {
        bool paired = t_ncPairWnd == h && t_ncPairCode == (int)w;
        t_ncPairWnd = nullptr; t_ncPairCode = 0;
        UINT sc = paired ? captionCommand(h, (int)w) : 0;
        logf("caption button %d released on %p: %s", (int)w, h, !paired ? "not after a press on it, nothing" : sc ? "system command" : "button disabled, nothing");
        if (sc) sysCommand(h, sc, l);
        return true;
    }
    return false;
}

// A window that was really maximised before the attach (a DAW's project window): SC_RESTORE in the kernel activates it. It is
// restored with SW_SHOWNOACTIVATE instead (the normal placement, no activation; measured: tools\test-batch2.ps1, section title-bar-more), asynchronously
// for a window of another thread (no wait for an app thread in a hook).
static void restoreNoActivate(HWND h)
{
    if (GetWindowThreadProcessId(h, nullptr) == GetCurrentThreadId()) O_ShowWindow(h, SW_SHOWNOACTIVATE);
    else O_ShowWindowAsync(h, SW_SHOWNOACTIVATE);
    logf("really maximised window %p restored without activation", h);
}

// Keyboard-initiated move/size (Alt+Space, M / S) puts the REAL cursor on the title bar and clips it inside the kernel:
// swallow those two system commands while attached. Mouse-initiated ones (a hit-test code in the low bits: a press on the title bar
// or a border, or an app that sends WM_NCLBUTTONDOWN HTCAPTION itself) run the kernel's move/size loop on the real mouse, which also
// made the app the real foreground (measured: fg-restored=1 after one click on the caption): swallowed too, the window stays where it
// is. Alt+Esc (SC_NEXTWINDOW / SC_PREVWINDOW) activates another window for real, and the help button's SC_CONTEXTHELP is a loop on
// the real mouse: swallowed as well.
static bool swallowSysCommand(HWND h, UINT m, WPARAM w)
{
    if (!virt()) return false;
    if (m == WM_SYSCOMMAND) {
        UINT c = (UINT)(w & 0xFFF0);
        if (c == SC_MOVE || c == SC_SIZE || c == SC_NEXTWINDOW || c == SC_PREVWINDOW || c == SC_CONTEXTHELP) {
            if ((w & 0xF) || (c != SC_MOVE && c != SC_SIZE)) logf("system command 0x%llX on %p swallowed (a loop on the real mouse, or a real activation)", (unsigned long long)w, h);
            return true;
        }
        // maximise / restore from the system menu, Alt+Up, a button, double click: all of them end here; so does the restore of a window
        // that was really maximised before the attach
        if (ownTopLevel(h)) {
            if (c == SC_MAXIMIZE && !(GetWindowLongPtrW(h, GWL_STYLE) & WS_MAXIMIZE)) { virtMaximize(h); noteActivated(h); return true; }
            if (c == SC_RESTORE && isVMax(h) && !IsIconic(h)) { virtRestore(h); noteActivated(h); return true; }
            if (c == SC_RESTORE && (GetWindowLongPtrW(h, GWL_STYLE) & WS_MAXIMIZE) && !IsIconic(h)) { restoreNoActivate(h); noteActivated(h); return true; }
        }
    }
    if (m == WM_NCLBUTTONDBLCLK && w == HTCAPTION && ownTopLevel(h) && (GetWindowLongPtrW(h, GWL_STYLE) & WS_MAXIMIZEBOX)) {
        if (GetWindowLongPtrW(h, GWL_STYLE) & WS_MAXIMIZE) sysCommand(h, SC_RESTORE, 0);   // the app sees it; back here it restores without activation
        else if (isVMax(h)) virtRestore(h); else virtMaximize(h);
        noteActivated(h);
        return true;
    }
    return false;
}
// Native menu loops (win32kfull!xxxTrackPopupMenuEx, xxxMNStartMenu) read the thread queue's kernel afKeyState via
// win32kbase!GetKeyState(VK_LBUTTON / VK_RBUTTON) directly in kernel mode, bypassing user-mode H_GetKeyState. When the owner
// clicks on another window, PostUpdateKeyStateEvent mirrors gafAsyncKeyState into background thread queues; if a mouse button
// bit happens to be set when a menu opens, pMenuState->fButtonDown starts as 1 and xxxHandleMenuMessages swallows every
// WM_KEYDOWN (including arrows, Enter and Esc) until a mouse-up clears it. Clear kernel mouse-button down bits for this thread
// right before entering the kernel menu loop (SetKeyboardState only touches this thread's own queue, never the real desktop).
static void clearKernelMouseButtons(const char* where)
{
    BYTE ks[256];
    BOOL ok = O_GetKeyboardState ? O_GetKeyboardState(ks) : GetKeyboardState(ks);
    if (!ok) return;
    static const int btns[] = { VK_LBUTTON, VK_RBUTTON, VK_MBUTTON, VK_XBUTTON1, VK_XBUTTON2 };
    unsigned mask = 0;
    for (int i = 0; i < 5; ++i) {
        if (ks[btns[i]] & 0x80) { ks[btns[i]] &= ~0x80; mask |= (1u << i); }
    }
    if (mask) {
        BOOL r = SetKeyboardState(ks);
        logf("%s: cleared stale kernel mouse button state mask=0x%x SetKeyboardState=%d", where, mask, (int)r);
    }
}

static BOOL WINAPI H_TrackPopupMenuEx(HMENU hMenu, UINT uFlags, int x, int y, HWND hwnd, LPTPMPARAMS lptpm)
{
    GUARD(TrackPopupMenuEx);
    if (virt()) clearKernelMouseButtons("TrackPopupMenuEx");
    return O_TrackPopupMenuEx(hMenu, uFlags, x, y, hwnd, lptpm);
}

static LRESULT WINAPI H_DefWindowProcW(HWND h, UINT m, WPARAM w, LPARAM l)
{
    GUARD(DefWindowProcW);
    // WM_CLOSE only: it reaches DefWindowProc when the app did not cancel the close (SC_CLOSE comes first and the app may still say no)
    if (g_park && virt() && m == WM_CLOSE && ownTopLevel(h)) unparkWindow(h);
    if (swallowSysCommand(h, m, w) || captionButtonMessage(h, m, w, l)) { ++g_blocked[A_DefWindowProcW]; return 0; }
    if (virt() && m == WM_SYSCOMMAND && (w & 0xFFF0) == SC_KEYMENU) clearKernelMouseButtons("SC_KEYMENU");
    return O_DefWindowProcW(h, m, w, l);
}
static LRESULT WINAPI H_DefWindowProcA(HWND h, UINT m, WPARAM w, LPARAM l)
{
    GUARD(DefWindowProcA);
    if (g_park && virt() && m == WM_CLOSE && ownTopLevel(h)) unparkWindow(h);
    if (swallowSysCommand(h, m, w) || captionButtonMessage(h, m, w, l)) { ++g_blocked[A_DefWindowProcA]; return 0; }
    if (virt() && m == WM_SYSCOMMAND && (w & 0xFFF0) == SC_KEYMENU) clearKernelMouseButtons("SC_KEYMENU");
    return O_DefWindowProcA(h, m, w, l);
}

static BOOL WINAPI H_TranslateMessage(const MSG* m)
{
    GUARD(TranslateMessage);
    if (m && (m->message == WM_KEYDOWN || m->message == WM_SYSKEYDOWN || m->message == WM_KEYUP || m->message == WM_SYSKEYUP)
        && (m->lParam & kKeyMark)) {
        translateMarked(m);   // WM_CHAR from the virtual modifiers; the system's translation would use the human's real keyboard
        return TRUE;
    }
    return O_TranslateMessage(m);
}

// Mouse input the app tries to generate itself (warping the cursor): apply the motion to the virtual cursor, drop it.
static void applyMouseInput(DWORD flags, LONG dx, LONG dy)
{
    if (!(flags & MOUSEEVENTF_MOVE)) return;
    POINT p = getPos();
    if (flags & MOUSEEVENTF_ABSOLUTE) {
        RECT r;
        if (!absRect((flags & MOUSEEVENTF_VIRTUALDESK) != 0, &r)) return;   // 0..65535 spans the primary monitor / virtual desktop, physical
        p.x = r.left + (LONG)((int64_t)dx * (r.right - r.left) / 65536);
        p.y = r.top + (LONG)((int64_t)dy * (r.bottom - r.top) / 65536);
    } else { p.x += dx; p.y += dy; }
    onAppSetCursorPos(p);
}

// Keyboard events the app generates itself (and keybd_event, which ends in the same win32u call) would type into whatever is
// really focused: while attached they become virtual key events (KEYEVENTF_UNICODE -> WM_CHAR) in the app's own queue.
static void appKeyInput(WORD vk, WORD scan, DWORD flags)
{
    bool up = (flags & KEYEVENTF_KEYUP) != 0;
    if (flags & KEYEVENTF_UNICODE) { if (!up) postVirtualChar((wchar_t)scan); return; }
    int v = vk;
    if (flags & KEYEVENTF_SCANCODE) v = (int)MapVirtualKeyW(scan, (flags & KEYEVENTF_EXTENDEDKEY) ? MAPVK_VSC_TO_VK_EX : MAPVK_VSC_TO_VK);
    if (v > 0 && v < 256) keyEvent(v, !up);
}

static UINT WINAPI H_SendInput(UINT n, LPINPUT in, int cb)
{
    GUARD(SendInput);
    if (!virt() || !in || cb != sizeof(INPUT)) return O_SendInput(n, in, cb);
    for (UINT i = 0; i < n; ++i) {
        ++g_blocked[A_SendInput];   // nothing reaches the real desktop
        if (in[i].type == INPUT_MOUSE) applyMouseInput(in[i].mi.dwFlags, in[i].mi.dx, in[i].mi.dy);
        else if (in[i].type == INPUT_KEYBOARD) appKeyInput(in[i].ki.wVk, in[i].ki.wScan, in[i].ki.dwFlags);
    }
    return n;
}

static void WINAPI H_mouse_event(DWORD f, DWORD dx, DWORD dy, DWORD d, ULONG_PTR e)
{
    GUARD(mouse_event);
    if (virt()) { ++g_blocked[A_mouse_event]; applyMouseInput(f, (LONG)dx, (LONG)dy); return; }
    O_mouse_event(f, dx, dy, d, e);
}

// ---- detours: count only ---------------------------------------------------------------------------------
#define COUNT_ONLY(ret, name, params, args) \
    static ret WINAPI H_##name params { GUARD(name); return O_##name args; }
COUNT_ONLY(void, keybd_event, (BYTE a, BYTE b, DWORD c, ULONG_PTR d), (a, b, c, d))   // ends in NtUserSendInput: converted there
COUNT_ONLY(UINT, GetRawInputData, (HRAWINPUT a, UINT b, LPVOID c, PUINT d, UINT e), (a, b, c, d, e))
COUNT_ONLY(UINT, GetRawInputBuffer, (PRAWINPUT a, PUINT b, UINT c), (a, b, c))
COUNT_ONLY(BOOL, RegisterRawInputDevices, (PCRAWINPUTDEVICE a, UINT b, UINT c), (a, b, c))
COUNT_ONLY(int, GetMouseMovePointsEx, (UINT a, LPMOUSEMOVEPOINT b, LPMOUSEMOVEPOINT c, int d, DWORD e), (a, b, c, d, e))
COUNT_ONLY(BOOL, GetLastInputInfo, (PLASTINPUTINFO a), (a))
COUNT_ONLY(BOOL, GetInputState, (void), ())
COUNT_ONLY(int, ShowCursor, (BOOL a), (a))
COUNT_ONLY(HCURSOR, SetCursor, (HCURSOR a), (a))
COUNT_ONLY(HWND, GetCapture, (void), ())
// the capture ledger: the drain cancels a capture that is still held when the session ends (WM_CANCELMODE)
static HWND WINAPI H_SetCapture(HWND h) { GUARD(SetCapture); HWND r = O_SetCapture(h); if (virt()) noteCapture(h); return r; }
static BOOL WINAPI H_ReleaseCapture(void) { GUARD(ReleaseCapture); BOOL r = O_ReleaseCapture(); if (virt()) noteCapture(nullptr); return r; }
COUNT_ONLY(HWND, ChildWindowFromPoint, (HWND a, POINT b), (a, b))
COUNT_ONLY(HWND, ChildWindowFromPointEx, (HWND a, POINT b, UINT c), (a, b, c))
COUNT_ONLY(HWND, RealChildWindowFromPoint, (HWND a, POINT b), (a, b))

// ---- install -----------------------------------------------------------------------------------------------
// Another inline hook may sit on an export before we come (a host's own placement hooks put a jmp on user32 ShowWindow,
// SetWindowPos, SetWindowPlacement ... at its start): the live first bytes then say nothing about what the export is. The same RVA
// in a clean image view of the module's file does, when that file is the loaded one (same timestamp, image size and checksum). An
// image view lays the sections out at their RVAs, so a rip-relative operand read there names the same RVA as in the loaded module;
// the IAT slot it names is read in the loaded module (the view's imports are not bound). Views stay mapped (vcursor never unloads;
// user32 and ntdll at most). Returns the view's copy of live code and sets *delta (view address + delta = loaded address); nullptr
// when there is no usable view.
static const uint8_t* shippedCode(const uint8_t* live, intptr_t* delta)
{
    HMODULE m = nullptr;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCWSTR)live, &m)) return nullptr;
    static struct { HMODULE mod; const uint8_t* view; } views[4];   // installHooks runs once, on one thread
    const uint8_t* v = nullptr;
    for (auto& e : views) if (e.mod == m) { v = e.view; break; }
    if (!v) {
        wchar_t path[MAX_PATH];
        if (!GetModuleFileNameW(m, path, MAX_PATH)) return nullptr;
        HANDLE f = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr);
        if (f == INVALID_HANDLE_VALUE) return nullptr;
        HANDLE s = CreateFileMappingW(f, nullptr, PAGE_READONLY | SEC_IMAGE_NO_EXECUTE, 0, 0, nullptr);
        CloseHandle(f);
        if (!s) return nullptr;
        v = (const uint8_t*)MapViewOfFile(s, FILE_MAP_READ, 0, 0, 0);
        CloseHandle(s);
        if (!v) return nullptr;
        auto nth = [](const uint8_t* b) { return (const IMAGE_NT_HEADERS64*)(b + ((const IMAGE_DOS_HEADER*)b)->e_lfanew); };
        const IMAGE_NT_HEADERS64 *a = nth((const uint8_t*)m), *b = nth(v);
        if (a->FileHeader.TimeDateStamp != b->FileHeader.TimeDateStamp || a->OptionalHeader.SizeOfImage != b->OptionalHeader.SizeOfImage ||
            a->OptionalHeader.CheckSum != b->OptionalHeader.CheckSum) { UnmapViewOfFile(v); return nullptr; }   // the file was replaced since load
        for (auto& e : views) if (!e.mod) { e.mod = m; e.view = v; break; }
    }
    *delta = (intptr_t)m - (intptr_t)v;
    return live - *delta;
}

// What `[prefix] [rex.w] jmp [rip+disp32]` at p jumps to: the pointer in its slot (the slot's address read in p's copy, moved by delta
// to the loaded module). nullptr when p is not such a thunk. The prefixes: mov edx, imm32 / xor edx, edx (the win32u function takes
// one argument more: user32 fills it in, *fillsEdx) and mov dword [rsp+n], 'USER' (the clipboard thunks: no argument changes).
static void* thunkTarget(const uint8_t* p, intptr_t delta, bool* fillsEdx)
{
    size_t i = 0;
    *fillsEdx = false;
    if (p[0] == 0xBA) { i = 5; *fillsEdx = true; }                        // mov edx, imm32
    else if (p[0] == 0x33 && p[1] == 0xD2) { i = 2; *fillsEdx = true; }   // xor edx, edx
    else if (p[0] == 0xC7 && p[1] == 0x44 && p[2] == 0x24 && !memcmp(p + 4, "RESU", 4)) i = 8;   // mov dword [rsp+n], 'USER'
    if (p[i] == 0x48) ++i;                          // rex.w
    if (p[i] != 0xFF || p[i + 1] != 0x25) return nullptr;   // jmp qword [rip+disp32]
    int32_t disp;
    memcpy(&disp, p + i + 2, 4);
    void* const* slot = (void* const*)(p + i + 6 + disp + delta);
    if (IsBadReadPtr(slot, sizeof(void*))) return nullptr;
    return *slot;
}

// The win32u function behind a user32 export, when the export is such a thunk and the IAT slot it jumps through holds win32u's own
// export of that name; nullptr otherwise. The export's bytes are read as shipped when the live ones do not check out (*pastHook: that
// was needed: another inline hook covers the export). Resolving the win32u export by name alone would not do: only the thunk says
// that the two functions take the same arguments (the edx prefixes) and that user32 adds nothing in front. extraArg: the hook has a
// detour for the win32u function's own signature (detourNt); a thunk that fills edx is taken only then, and then only such a thunk
// (else the detour would not match the function it sits on: the user32 export is hooked instead).
static void* win32uBehind(const char* userName, const char* ntName, bool extraArg, bool* pastHook)
{
    HMODULE u = GetModuleHandleW(L"user32.dll"), w = GetModuleHandleW(L"win32u.dll");
    if (!u || !w) return nullptr;
    const uint8_t* p = (const uint8_t*)GetProcAddress(u, userName);
    void* nt = (void*)GetProcAddress(w, ntName);
    if (!p || !nt) return nullptr;
    bool edx = false;
    if (thunkTarget(p, 0, &edx) == nt) return edx == extraArg ? nt : nullptr;
    intptr_t delta;
    const uint8_t* q = shippedCode(p, &delta);
    if (!q || memcmp(q, p, 16) == 0 || thunkTarget(q, delta, &edx) != nt || edx != extraArg) return nullptr;   // the same bytes: a real function, nothing covers it
    *pastHook = true;
    return nt;
}

// The implementation behind an export that only forwards (DefWindowProcW -> ntdll stub -> `jmp [slot]` -> user32's own code):
// the jump target when it lies inside user32 and is real code, nullptr otherwise. The stub is read as shipped when another inline
// hook covers it (*pastHook), as above.
static void* userImplBehind(const char* userName, bool* pastHook)
{
    HMODULE u = GetModuleHandleW(L"user32.dll");
    const uint8_t* p = u ? (const uint8_t*)GetProcAddress(u, userName) : nullptr;
    if (!p) return nullptr;
    intptr_t delta = 0;
    if (p[0] != 0xFF || p[1] != 0x25) {
        const uint8_t* q = shippedCode(p, &delta);
        if (!q || q[0] != 0xFF || q[1] != 0x25) return nullptr;
        p = q;
        *pastHook = true;
    }
    int32_t disp;
    memcpy(&disp, p + 2, 4);
    void* const* slot = (void* const*)(p + 6 + disp + delta);
    if (IsBadReadPtr(slot, sizeof(void*))) { *pastHook = false; return nullptr; }
    const uint8_t* t = (const uint8_t*)*slot;
    HMODULE m = nullptr;
    if (!t || !GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCWSTR)t, &m) || m != u ||
        t[0] == 0xFF) { *pastHook = false; return nullptr; }   // not inside user32, or another thunk
    return (void*)t;
}

struct HookDef {
    Api id;
    const char* nt;        // win32u export to prefer (nullptr: user32 only)
    void* detour; void** orig;
    void* detourNt; void** origNt;   // when the win32u function's signature differs from the user32 one
};

static std::string& hookReport() { static std::string& s = *new std::string; return s; }
static bool g_mhInit = false;

bool installHooks(std::string& report)
{
    if (!pRtlPcToFileHeader)
        pRtlPcToFileHeader = (RtlPcToFileHeader_t)GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "RtlPcToFileHeader");
    if (MH_Initialize() != MH_OK) { report = "MH_Initialize failed"; return false; }
    g_mhInit = true;
#define HK(name, nt) { A_##name, nt, (void*)H_##name, (void**)&O_##name, nullptr, nullptr },
    static const HookDef core[] = {
        { A_GetCursorPos, "NtUserGetCursorPos", (void*)H_GetCursorPos, (void**)&O_GetCursorPos, (void*)H_NtGetCursorPos, (void**)&O_NtGetCursorPos },
        HK(GetPhysicalCursorPos, nullptr)
        HK(GetCursorInfo, "NtUserGetCursorInfo") HK(GetMessagePos, "NtUserGetMessagePos")
        HK(GetAsyncKeyState, nullptr) HK(GetKeyState, nullptr) HK(GetKeyboardState, "NtUserGetKeyboardState")
        HK(GetForegroundWindow, nullptr) HK(GetFocus, nullptr) HK(GetActiveWindow, nullptr)
        HK(SetCursorPos, "NtUserSetCursorPos") HK(SetPhysicalCursorPos, nullptr)
        HK(WindowFromPoint, "NtUserWindowFromPoint") HK(TrackMouseEvent, "NtUserTrackMouseEvent") HK(ClipCursor, "NtUserClipCursor")
        HK(SetFocus, "NtUserSetFocus") HK(SetActiveWindow, "NtUserSetActiveWindow") HK(SetForegroundWindow, "NtUserSetForegroundWindow")
        HK(ShowWindow, "NtUserShowWindow") HK(SetWindowPos, "NtUserSetWindowPos")
        HK(ShowWindowAsync, "NtUserShowWindowAsync") HK(SetWindowPlacement, "NtUserSetWindowPlacement") HK(DeferWindowPos, "NtUserDeferWindowPos")
        HK(CreateWindowExW, nullptr) HK(CreateWindowExA, nullptr)
        HK(DefWindowProcW, "@impl") HK(DefWindowProcA, "@impl")
        HK(TrackPopupMenuEx, "!NtUserTrackPopupMenuEx")
        HK(SwitchToThisWindow, "NtUserSwitchToThisWindow") HK(IsZoomed, nullptr) HK(GetWindowPlacement, "NtUserGetWindowPlacement")
        HK(TranslateMessage, nullptr) HK(SendInput, "NtUserSendInput") HK(mouse_event, nullptr)
        HK(keybd_event, nullptr) HK(GetRawInputData, nullptr) HK(GetRawInputBuffer, nullptr) HK(RegisterRawInputDevices, nullptr)
        HK(GetMouseMovePointsEx, nullptr) HK(GetLastInputInfo, nullptr) HK(GetInputState, nullptr) HK(ShowCursor, nullptr)
        HK(SetCursor, nullptr) HK(SetCapture, "NtUserSetCapture") HK(GetCapture, nullptr) HK(ReleaseCapture, "NtUserReleaseCapture")
        HK(ChildWindowFromPoint, nullptr) HK(ChildWindowFromPointEx, nullptr) HK(RealChildWindowFromPoint, nullptr)
    };
#undef HK
    std::vector<HookDef> defs(std::begin(core), std::end(core));
    for (int i = 0; i < kClipHookCount; ++i) defs.push_back({ kClipHooks[i].id, kClipHooks[i].nt, kClipHooks[i].detour, kClipHooks[i].orig, nullptr, nullptr });
    int viaNt = 0, viaUser = 0, shared = 0;
    std::string failed, soft, ntList, pastList;
    for (auto& d : defs) {
        // user32 exports two names for one function (GetPhysicalCursorPos/GetCursorPos, SetPhysical...): hooking the second at
        // the user32 address would sit in front of the first's win32u hook and answer without the caller's DPI view
        const char* twin = d.id == A_GetPhysicalCursorPos ? "GetCursorPos" : d.id == A_SetPhysicalCursorPos ? "SetCursorPos" : nullptr;
        if (twin && GetProcAddress(GetModuleHandleW(L"user32.dll"), twin) == GetProcAddress(GetModuleHandleW(L"user32.dll"), kApiNames[d.id])) { ++shared; *d.orig = nullptr; continue; }
        bool impl = d.nt && d.nt[0] == '@', directNt = d.nt && d.nt[0] == '!', past = false;
        void* t = !d.nt ? nullptr
                : directNt ? (void*)GetProcAddress(GetModuleHandleW(L"win32u.dll"), d.nt + 1)
                : impl ? userImplBehind(kApiNames[d.id], &past)
                : win32uBehind(kApiNames[d.id], d.nt, d.detourNt != nullptr, &past);
        MH_STATUS s;
        if (t) s = MH_CreateHook(t, d.detourNt ? d.detourNt : d.detour, d.origNt ? d.origNt : d.orig);
        else s = MH_CreateHookApi(L"user32", kApiNames[d.id], d.detour, d.orig);
        if (s == MH_OK) {
            if (t) { ++viaNt; ntList += std::string(" ") + kApiNames[d.id] + (impl ? "@impl" : ""); if (past) pastList += std::string(" ") + kApiNames[d.id]; }
            else ++viaUser;
        }
        else if (s == MH_ERROR_ALREADY_CREATED) ++shared;   // e.g. GetPhysicalCursorPos is the same function as GetCursorPos
        else {
            // a missing one costs a feature, not the session (the clipboard ones the app rarely uses: the core set is required, or the
            // isolation would silently be missing)
            bool optional = d.id == A_IsZoomed || d.id == A_SwitchToThisWindow || d.id == A_GetWindowPlacement || d.id == A_TrackPopupMenuEx ||
                            d.id == A_GetClipboardViewer || d.id == A_SetClipboardViewer || d.id == A_ChangeClipboardChain || d.id == A_GetUpdatedClipboardFormats ||
                            d.id == A_GetPriorityClipboardFormat || d.id == A_AddClipboardFormatListener || d.id == A_RemoveClipboardFormatListener;
            (optional ? soft : failed) += std::string(" ") + kApiNames[d.id] + "=" + MH_StatusToString(s);
            *d.orig = nullptr; if (d.origNt) *d.origNt = nullptr;
        }
    }
    MH_STATUS s = MH_EnableHook(MH_ALL_HOOKS);
    if (s != MH_OK) { report = std::string("MH_EnableHook: ") + MH_StatusToString(s); return false; }
    report = std::to_string(viaNt) + " at win32u/impl [" + ntList.substr(ntList.empty() ? 0 : 1) + "], " + std::to_string(viaUser) + " at user32, " +
             std::to_string(shared) + " shared" + (pastList.empty() ? "" : ", read as shipped past another hook [" + pastList.substr(1) + "]") +
             (failed.empty() ? "" : ", FAILED:" + failed) + (soft.empty() ? "" : ", optional-missing:" + soft);
    hookReport() = report;
    return failed.empty();
}

std::string callsReport(bool callers)
{
    std::string s;
    for (int i = 0; i < A_COUNT; ++i) {
        uint64_t n = g_n[i].load();
        uint64_t b = g_blocked[i].load();
        if (!n && !b) continue;
        s += std::string(" ") + kApiNames[i] + "=" + std::to_string(n);
        if (b) s += "(blocked=" + std::to_string(b) + ")";
        if (callers) {
            std::string c;
            for (auto& sl : g_callers[i]) {
                uintptr_t base = sl.base.load();
                if (!base) continue;
                wchar_t path[MAX_PATH] = L"?";
                GetModuleFileNameW((HMODULE)base, path, MAX_PATH);
                const wchar_t* nm = wcsrchr(path, L'\\');
                nm = nm ? nm + 1 : path;
                char nb[MAX_PATH];
                WideCharToMultiByte(CP_UTF8, 0, nm, -1, nb, sizeof nb, nullptr, nullptr);
                std::string mod = nb;
                for (char& ch : mod) if (ch == ' ') ch = '_';
                c += (c.empty() ? "" : ",") + mod + ":" + std::to_string(sl.n.load());
            }
            if (!c.empty()) s += "{" + c + "}";
        }
    }
    return s;
}

} // namespace vc
