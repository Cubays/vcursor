// SPDX-License-Identifier: GPL-3.0-only
// see LICENSE (additional term on the name)
// Off-screen parking (`attach --park`): the app's top-level windows live right of the virtual desktop, so the
// human never sees them and nothing of the app can be clicked or covered by him. Everything is window-relative, `shot`
// captures windows (WGC / PrintWindow), not the screen.
//
//   parked.left = left + DX,   DX = vdesk.right + 64 - vdesk.left      (sizes and offsets between windows are kept)
//
// * Scope: park only visible, non-minimised, non-cloaked own top-levels; detach restores exactly those plus the
//   windows born off-screen while parked (a dialog positioned from the parked owner or from the virtual cursor needs no move),
//   and nothing else. A window the system put on a monitor (a popup menu is clamped onto one) is moved by the worker within one
//   tick: native menus to the virtual cursor (a submenu beside its parent, not on top of it), the others by DX.
// * What was moved is remembered per window (table): its DX and where we put it. "Still where we put it" is what tells a parked
//   window from one that merely overlaps the desktop (a window more than DX-64 px past the left edge is still on the desktop
//   after one shift and must not be shifted again), and a window the app moved on its own is not shifted back blindly.
// * Locks (no wait for an app thread under a lock; a hook never blocks): pMtx guards the table and g_park. It is held only across calls that never wait for an app thread:
//   enumeration, GetWindowRect, GetClassName and SWP_ASYNCWINDOWPOS moves (the request is queued to the window's thread). It is
//   NEVER held across a synchronous SetWindowPos (that runs the app's window procedure on the calling thread) or across the
//   waits for the moves to land. The hook that runs on an app thread (unparkWindow, a window about to close) takes it for the table
//   lookup only, then moves the window after letting go. The worker, the connection threads and the drain move windows of other
//   threads asynchronously and only look (settle) afterwards, bounded: a busy app thread stalls nobody.
#include <algorithm>
#include <unordered_map>
#include "state.h"

namespace vc {

std::atomic<bool> g_park{false};
static std::mutex& pMtx() { static std::mutex& m = *new std::mutex; return m; }
static std::atomic<unsigned> g_parkMoves{0};

struct Parked { int dx; int x, y; };   // the shift applied, and the top-left we moved the window to
static std::unordered_map<HWND, Parked>& table() { static auto& t = *new std::unordered_map<HWND, Parked>; return t; }
static std::vector<HWND>& menuOrder() { static auto& v = *new std::vector<HWND>; return v; }   // native menus parked so far, oldest first

struct Move { HWND h; int x, y; };

static bool vdesk(RECT* r) { return absRect(true, r); }
static int dx(const RECT& v) { return v.right + 64 - v.left; }

static bool onAMonitor(const RECT& w)
{
    RECT v;
    if (!vdesk(&v)) return false;
    RECT i;
    return IntersectRect(&i, &w, &v) != 0;
}

// visible, not minimised (its rectangle is -32000 and it comes back on its own), not cloaked (another virtual desktop), no tooltips
// or drag ghosts (they follow the cursor, which is already parked)
static bool parkable(HWND h)
{
    if (!IsWindowVisible(h) || (GetWindowLongPtrW(h, GWL_STYLE) & WS_CHILD)) return false;
    if (GetWindowLongPtrW(h, GWL_EXSTYLE) & WS_EX_TRANSPARENT) return false;
    return !IsIconic(h);
}
// cloaked windows (another virtual desktop) are not ours to move either: asked only after the cheap tests, the tick runs every 16 ms
static bool cloakedWin(HWND h) { return describe(h).cloaked; }

struct EnumCtx { std::vector<HWND> v; bool all; };
static BOOL CALLBACK enumOwn(HWND h, LPARAM l)
{
    DWORD pid = 0;
    GetWindowThreadProcessId(h, &pid);
    auto* c = (EnumCtx*)l;
    if (pid == g_pid && (c->all || parkable(h))) c->v.push_back(h);
    return TRUE;
}

static const UINT kMoveFlags = SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOOWNERZORDER;

// the request is queued to the window's thread: returns at once, whatever that thread is doing
static void moveAsync(HWND h, int x, int y) { SetWindowPos(h, nullptr, x, y, 0, 0, kMoveFlags | SWP_ASYNCWINDOWPOS); }

// a window's own thread may move it synchronously (that is what its caller expects); any other thread must not wait for it
static void moveTo(HWND h, int x, int y)
{
    if (GetWindowThreadProcessId(h, nullptr) == GetCurrentThreadId()) SetWindowPos(h, nullptr, x, y, 0, 0, kMoveFlags);
    else moveAsync(h, x, y);
}

// Wait (no lock held) until the queued moves have landed, at most `ms` in total; a window whose thread is busy is left to land later.
// Returns how many had not.
static int settle(const std::vector<Move>& mv, int ms)
{
    PerMonitorScope pm;
    ULONGLONG t0 = GetTickCount64();
    int pending = 0;
    for (;;) {
        pending = 0;
        for (auto& m : mv) {
            RECT r;
            if (IsWindow(m.h) && GetWindowRect(m.h, &r) && (r.left != m.x || r.top != m.y)) ++pending;
        }
        if (!pending || (int)(GetTickCount64() - t0) >= ms || g_shutdown) break;
        Sleep(5);
    }
    return pending;
}

static std::string className(HWND h)
{
    wchar_t c[64] = L"";
    GetClassNameW(h, c, 64);
    return c[0] == L'#' && !wcscmp(c, L"#32768") ? "menu" : "";
}

// caller holds pMtx; every move is asynchronous
static std::vector<Move> parkWindows()
{
    std::vector<Move> out;
    RECT v;
    if (!vdesk(&v)) return out;
    PerMonitorScope pm;
    for (auto it = table().begin(); it != table().end();) { if (!IsWindow(it->first)) it = table().erase(it); else ++it; }
    menuOrder().erase(std::remove_if(menuOrder().begin(), menuOrder().end(), [](HWND h) { return !IsWindow(h) || !IsWindowVisible(h); }), menuOrder().end());
    EnumCtx c{ {}, false };
    EnumWindows(enumOwn, (LPARAM)&c);
    int d = dx(v);
    for (HWND h : c.v) {
        RECT r;
        if (!GetWindowRect(h, &r) || !onAMonitor(r)) continue;
        auto it = table().find(h);
        if (it != table().end() && r.left == it->second.x && r.top == it->second.y) continue;   // still where we put it (it may still overlap the desktop)
        if (cloakedWin(h)) continue;
        int nx = r.left + d, ny = r.top;
        if (className(h) == "menu") {   // where the app asked for it: at the (parked) virtual cursor, not clamped onto a monitor
            POINT p = getPos();
            if (p.x >= v.right) {
                HWND parent = nullptr;   // a submenu opens beside its parent, not on top of it
                for (auto m = menuOrder().rbegin(); m != menuOrder().rend(); ++m) if (*m != h) { parent = *m; break; }
                RECT pr;
                if (parent && GetWindowRect(parent, &pr)) { nx = pr.right - 4; ny = std::max<LONG>(pr.top, p.y - 8); }
                else { nx = p.x; ny = p.y; }
                menuOrder().push_back(h);
            }
        }
        table()[h] = Parked{ d, nx, ny };
        moveAsync(h, nx, ny);
        out.push_back(Move{ h, nx, ny });
        ++g_parkMoves;
    }
    return out;
}

int parkAll()
{
    std::vector<Move> mv;
    {
        std::lock_guard<std::mutex> l(pMtx());
        if (!g_park) return 0;
        mv = parkWindows();
    }
    settle(mv, 400);   // the reply to `attach --park` says "parked": it is, unless an app thread is busy (then it lands later)
    return (int)mv.size();
}

void parkTick()
{
    if (!g_park || !virt()) return;
    std::lock_guard<std::mutex> l(pMtx());
    if (g_park) parkWindows();
}

// How far a window is currently shifted by parking (0: not parked / not parking): its own monitor is where it WOULD be.
int parkOffsetFor(HWND h)
{
    if (!g_park) return 0;
    std::lock_guard<std::mutex> l(pMtx());
    RECT v, r;
    if (!vdesk(&v)) return 0;
    PerMonitorScope pm;
    if (!GetWindowRect(h, &r)) return 0;
    auto it = table().find(h);
    if (it != table().end() && (r.left >= v.right || (r.left == it->second.x && r.top == it->second.y))) return it->second.dx;
    return r.left >= v.right ? dx(v) : 0;
}

// one window about to close (WM_CLOSE reached DefWindowProc: the app did not cancel it): an app that saves its window position when
// it is destroyed should not save the parked one. Runs on an app thread: table lookup under the lock, the move after letting go.
void unparkWindow(HWND h)
{
    if (!g_park) return;
    PerMonitorScope pm;
    RECT v, r;
    int shift = 0;
    {
        std::lock_guard<std::mutex> l(pMtx());
        if (!g_park || !vdesk(&v) || !GetWindowRect(h, &r)) return;
        auto it = table().find(h);
        if (it != table().end()) { if (r.left >= v.right || (r.left == it->second.x && r.top == it->second.y)) shift = it->second.dx; table().erase(it); }
        else if (r.left >= v.right) shift = dx(v);
    }
    if (shift) moveTo(h, r.left - shift, r.top);
}

void unparkAll()
{
    std::vector<Move> mv;
    {
        std::lock_guard<std::mutex> l(pMtx());
        if (!g_park.exchange(false)) return;   // from here the worker's tick does nothing
        RECT v;
        if (!vdesk(&v)) { table().clear(); menuOrder().clear(); return; }
        PerMonitorScope pm;
        EnumCtx c{ {}, true };   // hidden windows too: a dialog hidden while parked comes back where it would have been
        EnumWindows(enumOwn, (LPARAM)&c);
        int d = dx(v);
        for (HWND h : c.v) {
            RECT r;
            if (!GetWindowRect(h, &r) || (GetWindowLongPtrW(h, GWL_STYLE) & WS_CHILD)) continue;
            int shift = 0;
            auto it = table().find(h);
            if (it != table().end()) { if (r.left >= v.right || (r.left == it->second.x && r.top == it->second.y)) shift = it->second.dx; }
            else if (r.left >= v.right) shift = d;   // born off-screen while parked
            if (!shift) continue;
            moveAsync(h, r.left - shift, r.top);
            mv.push_back(Move{ h, (int)r.left - shift, (int)r.top });
        }
        table().clear();
        menuOrder().clear();
    }
    int late = settle(mv, 500);
    if (late) logf("unpark: %d window(s) of a busy thread have not moved back yet (the request is queued to them)", late);
    // safety net, only for what we moved: a window that is still visible outside every monitor (the app moved a parked window itself, or
    // a dialog was placed far right of its parked owner) goes to the primary monitor; windows we did not move are not touched
    RECT prim;
    if (!absRect(false, &prim)) return;
    PerMonitorScope pm;
    int k = 0;
    for (auto& m : mv) {
        RECT r;
        if (!IsWindow(m.h) || !GetWindowRect(m.h, &r) || onAMonitor(r) || !parkable(m.h) || cloakedWin(m.h)) continue;
        if (r.left != m.x || r.top != m.y) continue;   // not landed yet: the busy thread will place it, do not fight the queued request
        moveAsync(m.h, prim.left + 60 + 30 * k, prim.top + 60 + 30 * k);
        logf("unpark: %p was still outside every monitor (%ld,%ld): moved to the primary monitor", m.h, r.left, r.top);
        ++k;
    }
}

unsigned parkMoves() { return g_parkMoves.load(); }

} // namespace vc
