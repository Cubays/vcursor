// SPDX-License-Identifier: GPL-3.0-only
// see LICENSE (additional term on the name)
// The overlay daemon (`vcursor.exe _overlay --pid N`): one per attached process, started by `attach`, lives until the
// target exits or detaches. It polls the DLL's `status` over one persistent pipe connection and draws the virtual cursor
// into a small layered window: transparent to the mouse (WS_EX_TRANSPARENT + HTTRANSPARENT), never activated, not owned by
// the target's window (hidden by the overlay itself while the target is minimised or hidden), and kept directly above the
// target's topmost window so it follows the window's place in the Z order (covered when the target is covered, above a menu
// when a menu is open).
#include <objidl.h>
#include <atomic>
#include <mutex>
#include <thread>
#include "ctl.h"
#include "sprite.h"

namespace vcursor {

struct Snap {
    bool valid = false, active = false;
    int x = 0, y = 0, btn = 0, cx = 0, cy = 0, cb = 0;
    unsigned seq = 0, color = 0x2E86DE;
    HWND main = nullptr;
    std::string name;
};

static std::mutex g_mtx;
static Snap g_snap;
static std::atomic<bool> g_dead{false};
static DWORD g_pid = 0;
static HWND g_wnd = nullptr;

static void pollMain()
{
    Pipe pipe;
    if (!pipe.open(g_pid, 10000)) { g_dead = true; return; }
    int failures = 0;
    ULONGLONG inactiveSince = 0;
    while (!g_dead) {
        std::string reply;
        if (!pipe.call("status", reply, 2000)) {
            if (++failures >= 3) break;
            Sleep(100);
            continue;
        }
        failures = 0;
        auto kv = parseKv(reply);
        Snap s;
        s.valid = kv.count("x") != 0;
        if (s.valid) {
            s.active = kv["active"] == "1";
            s.x = atoi(kv["x"].c_str()); s.y = atoi(kv["y"].c_str());
            s.btn = atoi(kv["btn"].c_str());
            s.seq = (unsigned)strtoul(kv["seq"].c_str(), nullptr, 10);
            s.cx = atoi(kv["cx"].c_str()); s.cy = atoi(kv["cy"].c_str()); s.cb = atoi(kv["cb"].c_str());
            s.color = (unsigned)strtoul(kv["color"].c_str(), nullptr, 16);
            s.main = (HWND)(uintptr_t)strtoull(kv["main"].c_str(), nullptr, 16);
            s.name = unesc(kv["name"]);
        }
        { std::lock_guard<std::mutex> l(g_mtx); g_snap = s; }
        // detached or idle-released: nothing left to show, the overlay goes away (a new attach starts a new one)
        if (s.valid && !s.active) { if (!inactiveSince) inactiveSince = GetTickCount64(); else if (GetTickCount64() - inactiveSince > 1500) break; }
        else inactiveSince = 0;
        Sleep(15);
    }
    g_dead = true;
}

// topmost visible window of the target process (Z order), not counting our own overlay
struct TopCtx { DWORD pid; HWND self; HWND top; };
static BOOL CALLBACK enumTop(HWND h, LPARAM l)
{
    auto* c = (TopCtx*)l;
    DWORD pid = 0;
    GetWindowThreadProcessId(h, &pid);
    if (pid != c->pid || h == c->self || !IsWindowVisible(h) || IsIconic(h)) return TRUE;
    if (GetWindowLongPtrW(h, GWL_EXSTYLE) & WS_EX_TRANSPARENT) return TRUE;   // its tooltips and drag ghosts
    c->top = h;
    return FALSE;
}

static LRESULT CALLBACK wndProc(HWND h, UINT m, WPARAM w, LPARAM l)
{
    switch (m) {
    case WM_NCHITTEST: return HTTRANSPARENT;
    case WM_MOUSEACTIVATE: return MA_NOACTIVATE;
    case WM_DESTROY: PostQuitMessage(0); return 0;
    }
    return DefWindowProcW(h, m, w, l);
}

struct Frame { int x = INT_MIN, y = 0, btn = -1; unsigned seq = 0, color = 0; std::string name; int ripplePhase = -2; bool shown = false; };

static void render(const Snap& s, const Sprite& sp, SIZE sz, POINT at)
{
    HDC screen = GetDC(nullptr);
    HDC mem = CreateCompatibleDC(screen);
    BITMAPINFO bi{};
    bi.bmiHeader = { sizeof(BITMAPINFOHEADER), sz.cx, -sz.cy, 1, 32, BI_RGB };
    void* bits = nullptr;
    HBITMAP bmp = CreateDIBSection(screen, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
    HGDIOBJ old = SelectObject(mem, bmp);
    {
        Gdiplus::Bitmap gb(sz.cx, sz.cy, sz.cx * 4, PixelFormat32bppPARGB, (BYTE*)bits);
        Gdiplus::Graphics g(&gb);
        g.Clear(Gdiplus::Color(0, 0, 0, 0));
        drawSprite(g, (float)kSpritePad, (float)kSpritePad, sp);
    }
    POINT src{ 0, 0 };
    SIZE size = sz;
    BLENDFUNCTION bf{ AC_SRC_OVER, 0, 255, AC_SRC_ALPHA };
    UpdateLayeredWindow(g_wnd, screen, &at, &size, mem, &src, 0, &bf, ULW_ALPHA);
    SelectObject(mem, old);
    DeleteObject(bmp);
    DeleteDC(mem);
    ReleaseDC(nullptr, screen);
}

static void tick(Frame& f, ULONGLONG& rippleStart, unsigned& lastSeq)
{
    Snap s;
    { std::lock_guard<std::mutex> l(g_mtx); s = g_snap; }
    bool show = s.valid && s.active && s.main && IsWindow(s.main) && IsWindowVisible(s.main) && !IsIconic(s.main);
    if (!show) { if (f.shown) { ShowWindow(g_wnd, SW_HIDE); f.shown = false; } return; }

    if (s.seq != lastSeq) {
        if (s.cb & 0x10) rippleStart = GetTickCount64();   // a button went down
        lastSeq = s.seq;
    }
    double rp = -1;
    if (rippleStart) {
        double t = (double)(GetTickCount64() - rippleStart) / 500.0;
        if (t <= 1.0) rp = t; else rippleStart = 0;
    }
    int phase = rp < 0 ? -1 : (int)(rp * 30);

    Sprite sp;
    sp.name = widen(s.name);
    sp.rgb = s.color;
    sp.pressed = (s.btn & (MK_LBUTTON | MK_RBUTTON | MK_MBUTTON)) != 0;
    sp.ripple = rp;

    bool changed = !f.shown || f.x != s.x || f.y != s.y || f.btn != s.btn || f.color != s.color || f.name != s.name || f.ripplePhase != phase;
    TopCtx c{ g_pid, g_wnd, nullptr };
    EnumWindows(enumTop, (LPARAM)&c);
    if (changed) {
        SIZE sz = spriteSize(sp.name);
        POINT at{ s.x - kSpritePad, s.y - kSpritePad };
        render(s, sp, sz, at);
        f.x = s.x; f.y = s.y; f.btn = s.btn; f.color = s.color; f.name = s.name; f.ripplePhase = phase;
    }
    // directly above the target's topmost window
    UINT flags = SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW;
    if (c.top && GetWindow(g_wnd, GW_HWNDNEXT) != c.top) {
        HWND prev = GetWindow(c.top, GW_HWNDPREV);
        HWND after = prev ? prev : ((GetWindowLongPtrW(c.top, GWL_EXSTYLE) & WS_EX_TOPMOST) ? HWND_TOPMOST : HWND_TOP);
        if (prev != g_wnd) SetWindowPos(g_wnd, after, 0, 0, 0, 0, flags);
    } else if (!f.shown) {
        SetWindowPos(g_wnd, nullptr, 0, 0, 0, 0, flags | SWP_NOZORDER);
    }
    f.shown = true;
}

int runOverlay(DWORD pid)
{
    g_pid = pid;
    HANDLE once = CreateMutexW(nullptr, TRUE, (L"Local\\vcursor-overlay-" + std::to_wstring(pid)).c_str());
    if (!once || GetLastError() == ERROR_ALREADY_EXISTS) return 0;   // one overlay per target

    Gdiplus::GdiplusStartupInput gin;
    ULONG_PTR token = 0;
    Gdiplus::GdiplusStartup(&token, &gin, nullptr);

    std::thread poller(pollMain);
    // wait for the first status: we need to know the target has a window
    HWND main = nullptr;
    for (int i = 0; i < 400 && !g_dead; ++i) {
        { std::lock_guard<std::mutex> l(g_mtx); if (g_snap.valid && g_snap.main) main = g_snap.main; }
        if (main) break;
        Sleep(25);
    }
    if (!main) { g_dead = true; poller.join(); return 1; }

    WNDCLASSEXW wc{ sizeof wc };
    wc.lpfnWndProc = wndProc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = L"VCursorOverlay";
    RegisterClassExW(&wc);
    DWORD ex = WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW;
    // Not owned by the target's window: an owner in another process links the two windows' activation and input state.
    // Z order (tick: directly above the target's topmost window) and hiding while it is minimised do not need it.
    g_wnd = CreateWindowExW(ex, wc.lpszClassName, L"vcursor", WS_POPUP, 0, 0, 1, 1, nullptr, nullptr, wc.hInstance, nullptr);
    if (!g_wnd) { g_dead = true; poller.join(); return 1; }

    Frame f;
    ULONGLONG rippleStart = 0;
    unsigned lastSeq = 0;
    { std::lock_guard<std::mutex> l(g_mtx); lastSeq = g_snap.seq; }
    HANDLE proc = OpenProcess(SYNCHRONIZE, FALSE, pid);
    MSG msg;
    while (!g_dead) {
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) { TranslateMessage(&msg); DispatchMessageW(&msg); }
        if (proc && WaitForSingleObject(proc, 0) == WAIT_OBJECT_0) break;   // target exited
        tick(f, rippleStart, lastSeq);
        Sleep(16);
    }
    g_dead = true;
    DestroyWindow(g_wnd);
    poller.join();
    if (proc) CloseHandle(proc);
    Gdiplus::GdiplusShutdown(token);
    return 0;
}

bool spawnOverlay(DWORD pid, const std::wstring& exePath, const std::wstring& extraArgs)
{
    HANDLE probe = OpenMutexW(SYNCHRONIZE, FALSE, (L"Local\\vcursor-overlay-" + std::to_wstring(pid)).c_str());
    if (probe) { CloseHandle(probe); return true; }   // already running
    std::wstring cmd = L"\"" + exePath + L"\" _overlay --pid " + std::to_wstring(pid) + extraArgs;
    STARTUPINFOW si{ sizeof si };
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, FALSE, DETACHED_PROCESS | CREATE_NO_WINDOW | CREATE_NEW_PROCESS_GROUP, nullptr, nullptr, &si, &pi))
        return false;
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return true;
}

} // namespace vcursor
