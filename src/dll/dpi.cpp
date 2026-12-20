// SPDX-License-Identifier: GPL-3.0-only
// see LICENSE (additional term on the name)
// DPI views. Inside the DLL every coordinate is physical (PMv2 view). A thread of the app whose awareness is
// not per-monitor expects the virtualised space the system gives its own calls; we reproduce it from numbers the system itself
// gives us for each monitor instead of calling PhysicalToLogicalPoint / LogicalToPhysicalPoint (no-ops on 8.1 and later).
//
//   monitor M = the one containing p (nearest if none), Rp / Rv = M's rect in the PMv2 view / in the caller's view,
//   dM = M's effective DPI, dV = the caller's DPI (96 for an unaware thread, the system DPI for a system-aware one)
//   view  = Rv.topleft + round((p - Rp.topleft) * dV / dM)
//   physical = Rp.topleft + round((q - Rv.topleft) * dM / dV)
//
// The rects are cached by the worker every 500 ms (GetMonitorInfo under each awareness context); hooks only read the cache.
#include <ShellScalingApi.h>
#include <algorithm>
#include <cmath>
#include <cstring>
#include "state.h"

namespace vc {

namespace {
struct Mon { RECT rp, rvU, rvS; UINT dM; };
struct MonCache { std::vector<Mon> m; UINT systemDpi = 96; };
MonCache* const g_ring = new MonCache[8];   // leaked on purpose (state.h): hooks may run during process shutdown. Published by index; a reader holds a slot for microseconds, a slot is reused after 8 changes
std::atomic<unsigned> g_idx{0};
std::mutex& refreshMtx() { static std::mutex& m = *new std::mutex; return m; }

const MonCache& cache() { return g_ring[g_idx.load() & 7]; }

struct EnumCtx { std::vector<std::pair<HMONITOR, RECT>> v; };
BOOL CALLBACK enumMon(HMONITOR hm, HDC, LPRECT, LPARAM l)
{
    MONITORINFO mi{ sizeof mi };
    if (GetMonitorInfoW(hm, &mi)) ((EnumCtx*)l)->v.push_back({ hm, mi.rcMonitor });
    return TRUE;
}

std::vector<std::pair<HMONITOR, RECT>> enumUnder(DPI_AWARENESS_CONTEXT c)
{
    DPI_AWARENESS_CONTEXT old = SetThreadDpiAwarenessContext(c);
    EnumCtx e;
    EnumDisplayMonitors(nullptr, nullptr, enumMon, (LPARAM)&e);
    if (old) SetThreadDpiAwarenessContext(old);
    return e.v;
}

bool same(const MonCache& a, const MonCache& b)
{
    if (a.systemDpi != b.systemDpi || a.m.size() != b.m.size()) return false;
    for (size_t i = 0; i < a.m.size(); ++i)
        if (memcmp(&a.m[i], &b.m[i], sizeof(Mon)) != 0) return false;
    return true;
}

long long dist2(const RECT& r, POINT p)
{
    long long dx = p.x < r.left ? r.left - p.x : p.x >= r.right ? p.x - r.right + 1 : 0;
    long long dy = p.y < r.top ? r.top - p.y : p.y >= r.bottom ? p.y - r.bottom + 1 : 0;
    return dx * dx + dy * dy;
}

LONG scale(LONG v, UINT mul, UINT div) { return (LONG)std::lround((double)v * mul / (div ? div : 96)); }
} // namespace

void refreshMonitors()
{
    std::lock_guard<std::mutex> l(refreshMtx());
    auto p = enumUnder(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    auto u = enumUnder(DPI_AWARENESS_CONTEXT_UNAWARE);
    auto s = enumUnder(DPI_AWARENESS_CONTEXT_SYSTEM_AWARE);
    MonCache c;
    c.systemDpi = GetDpiForSystem();
    for (auto& e : p) {
        Mon m{};
        m.rp = e.second; m.rvU = m.rvS = e.second; m.dM = 96;
        for (auto& x : u) if (x.first == e.first) m.rvU = x.second;
        for (auto& x : s) if (x.first == e.first) m.rvS = x.second;
        UINT dx = 96, dy = 96;
        if (GetDpiForMonitor(e.first, MDT_EFFECTIVE_DPI, &dx, &dy) == S_OK) m.dM = dx;
        c.m.push_back(m);
    }
    if (c.m.empty() || same(c, cache())) return;
    unsigned next = g_idx.load() + 1;
    g_ring[next & 7] = c;
    g_idx = next;
}

DpiKind callerKind(UINT* dV)
{
    return contextKind(GetThreadDpiAwarenessContext(), dV);
}

DpiKind contextKind(DPI_AWARENESS_CONTEXT c, UINT* dV)
{
    DPI_AWARENESS a = GetAwarenessFromDpiAwarenessContext(c);
    if (a == DPI_AWARENESS_PER_MONITOR_AWARE) { *dV = 96; return DK_IDENT; }
    if (a == DPI_AWARENESS_SYSTEM_AWARE) {
        UINT d = GetDpiFromDpiAwarenessContext(c);
        *dV = d ? d : cache().systemDpi;
        return DK_SYSTEM;
    }
    *dV = 96;   // unaware and GDI-scaled
    return DK_UNAWARE;
}

DpiKind windowKind(HWND h, UINT* dV)
{
    return contextKind(GetWindowDpiAwarenessContext(h), dV);
}

POINT physToView(POINT p, DpiKind k, UINT dV)
{
    if (k == DK_IDENT) return p;
    const MonCache& c = cache();
    if (c.m.empty()) return p;
    const Mon* M = &c.m[0];
    for (auto& m : c.m) if (dist2(m.rp, p) < dist2(M->rp, p)) M = &m;
    if (!dV) dV = k == DK_SYSTEM ? c.systemDpi : 96;
    const RECT& rv = k == DK_SYSTEM ? M->rvS : M->rvU;
    return POINT{ rv.left + scale(p.x - M->rp.left, dV, M->dM), rv.top + scale(p.y - M->rp.top, dV, M->dM) };
}

POINT viewToPhys(POINT q, DpiKind k, UINT dV)
{
    if (k == DK_IDENT) return q;
    const MonCache& c = cache();
    if (c.m.empty()) return q;
    POINT cur = getPos();   // several monitors can contain q in a virtualised space: prefer the one the virtual cursor is on
    const Mon* M = nullptr; long long best = -1;
    for (auto& m : c.m) {
        const RECT& rv = k == DK_SYSTEM ? m.rvS : m.rvU;
        long long d = dist2(rv, q) * 4 + (PtInRect(&m.rp, cur) ? 0 : 1);
        if (best < 0 || d < best) { best = d; M = &m; }
    }
    if (!dV) dV = k == DK_SYSTEM ? c.systemDpi : 96;
    const RECT& rv = k == DK_SYSTEM ? M->rvS : M->rvU;
    return POINT{ M->rp.left + scale(q.x - rv.left, M->dM, dV), M->rp.top + scale(q.y - rv.top, M->dM, dV) };
}

POINT callerDpi(POINT p) { UINT d; DpiKind k = callerKind(&d); return physToView(p, k, d); }
POINT fromCaller(POINT q) { UINT d; DpiKind k = callerKind(&d); return viewToPhys(q, k, d); }

// the point as the destination window's own thread would see it (posted lParams, WM_NCHITTEST)
POINT viewOfWindow(HWND h, POINT phys) { UINT d; DpiKind k = windowKind(h, &d); return physToView(phys, k, d); }

// absolute SendInput / mouse_event coordinates (0..65535) span the primary monitor or the virtual desktop in the PMv2 view
bool absRect(bool virtualDesk, RECT* r)
{
    const MonCache& c = cache();
    if (c.m.empty()) return false;
    RECT u = c.m[0].rp, prim = c.m[0].rp;
    for (auto& m : c.m) {
        u.left = std::min(u.left, m.rp.left); u.top = std::min(u.top, m.rp.top);
        u.right = std::max(u.right, m.rp.right); u.bottom = std::max(u.bottom, m.rp.bottom);
        if (m.rp.left == 0 && m.rp.top == 0) prim = m.rp;
    }
    *r = virtualDesk ? u : prim;
    return true;
}

// Work area of the monitor a window is on (PMv2 view; the caller must be per-monitor aware): virtual maximise (hooks.cpp)
bool workAreaOf(HWND h, RECT* r)
{
    int off = parkOffsetFor(h);   // a parked window is on no monitor: the work area it would have, shifted like the window (no flash on a real monitor)
    PerMonitorScope pm;       // the rect must be physical whatever awareness the calling app thread has
    HMONITOR hm;
    if (off) {
        RECT wr{};
        GetWindowRect(h, &wr);
        OffsetRect(&wr, -off, 0);
        hm = MonitorFromRect(&wr, MONITOR_DEFAULTTONEAREST);
    } else hm = MonitorFromWindow(h, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi{ sizeof mi };
    if (!hm || !GetMonitorInfoW(hm, &mi)) return false;
    *r = mi.rcWork;
    OffsetRect(r, off, 0);
    return true;
}

} // namespace vc
