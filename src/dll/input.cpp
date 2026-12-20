// SPDX-License-Identifier: GPL-3.0-only
// see LICENSE (additional term on the name)
// Input synthesis: the virtual cursor and keyboard of this process. Finds the window the way the system would (but only
// among this process's own windows, honouring mouse capture, WM_NCHITTEST, disabled windows), and posts the messages the
// system would have generated. The state hooks in hooks.cpp answer from the same variables.
#include <algorithm>
#include <cmath>
#include <deque>
#include <set>
#include <cstdarg>
#include <ShellScalingApi.h>
#include <cstdio>
#include "mainwin.h"
#include "state.h"

namespace vc {

HANDLE g_wake = nullptr;
BOOLEAN(NTAPI* g_rtlShutdown)(void) = nullptr;
std::atomic<bool> g_shutdown{false};
std::atomic<int> g_buttons{0};
std::atomic<uint8_t> g_key[256];
std::atomic<uint8_t> g_keyEdge[256];
std::atomic<HWND> g_main{nullptr};
std::atomic<HWND> g_fgRoot{nullptr};
std::atomic<HWND> g_focus{nullptr};
std::atomic<unsigned> g_clickSeq{0};
std::atomic<int> g_clickX{0}, g_clickY{0}, g_clickBtn{0};
std::atomic<ULONGLONG> g_lastCmdTick{0};
std::atomic<int> g_idleSec{600};
std::atomic<uint64_t> g_fgRestored{0}, g_fgRestoreFailed{0}, g_fgUnresolved{0};
DWORD g_pid = 0;
HMODULE g_self = nullptr;

static std::atomic<uint64_t> g_posPacked{0};
// Everything with a destructor is leaked on purpose: a hook may still run while the host process shuts down (the DLL is
// never unloaded), long after static destructors have run.
static std::mutex& g_nameMtx = *new std::mutex;
static std::string& g_name = *new std::string("agent");
static std::atomic<uint32_t> g_color{0x2E86DE};

POINT getPos()
{
    uint64_t v = g_posPacked.load();
    return POINT{ (int32_t)(uint32_t)v, (int32_t)(uint32_t)(v >> 32) };
}
void setPos(POINT p) { g_posPacked = (uint64_t)(uint32_t)p.x | ((uint64_t)(uint32_t)p.y << 32); }
std::string getName() { std::lock_guard<std::mutex> l(g_nameMtx); return g_name; }
void setName(const std::string& n) { std::lock_guard<std::mutex> l(g_nameMtx); g_name = n; }
std::atomic<uint32_t>& colorRef() { return g_color; }

void logf(const char* fmt, ...)
{
    char msg[512];
    va_list ap; va_start(ap, fmt); vsnprintf(msg, sizeof msg, fmt, ap); va_end(ap);
    wchar_t tmp[MAX_PATH];
    if (!GetTempPathW(MAX_PATH, tmp)) return;
    wchar_t path[MAX_PATH];
    swprintf(path, MAX_PATH, L"%svcursor-dll-%lu.log", tmp, g_pid);
    HANDLE f = CreateFileW(path, FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_ALWAYS, 0, nullptr);
    if (f == INVALID_HANDLE_VALUE) return;
    SYSTEMTIME st; GetLocalTime(&st);
    char line[600];
    int n = snprintf(line, sizeof line, "%02d:%02d:%02d.%03d %s\r\n", st.wHour, st.wMinute, st.wSecond, st.wMilliseconds, msg);
    DWORD w; WriteFile(f, line, n, &w, nullptr);
    CloseHandle(f);
}

static bool g_altUsed = false;   // see keyEvent (kb mutex)

// An abortable wait: a command whose session is gone returns within a slice.
static void pause(int ms)
{
    while (ms > 0) {
        abortPoint();
        int s = ms < 5 ? ms : 5;
        Sleep(s);
        ms -= s;
    }
    abortPoint();
}

// ---- finding windows ------------------------------------------------------------------------------------
bool isOwnWindow(HWND h)
{
    DWORD p = 0;
    return h && GetWindowThreadProcessId(h, &p) && p == g_pid;
}

struct TopCtx { std::vector<HWND> v; std::set<DWORD> tids; bool visibleOnly; };
static BOOL CALLBACK enumTop(HWND h, LPARAM l)
{
    auto* c = (TopCtx*)l;
    DWORD pid = 0, tid = GetWindowThreadProcessId(h, &pid);
    if (pid != g_pid) return TRUE;
    c->tids.insert(tid);
    if (c->visibleOnly && (!IsWindowVisible(h) || IsIconic(h))) return TRUE;
    c->v.push_back(h);
    return TRUE;
}

// top-level windows of this process, topmost first (EnumWindows runs in Z order)
static std::vector<HWND> ownTopLevels(std::set<DWORD>* tids = nullptr, bool visibleOnly = true)
{
    TopCtx c; c.visibleOnly = visibleOnly;
    EnumWindows(enumTop, (LPARAM)&c);
    if (tids) *tids = c.tids;
    return c.v;
}

HWND findCapture()
{
    std::set<DWORD> tids;
    ownTopLevels(&tids, false);
    for (DWORD t : tids) {
        GUITHREADINFO g{ sizeof g };
        if (GetGUIThreadInfo(t, &g) && g.hwndCapture) return g.hwndCapture;
    }
    return nullptr;
}

HWND pickMainWindow()
{
    return vcursor::chooseMainWindow(ownTopLevels(nullptr, false));   // the rule shared with the CLI (src/common/mainwin.h); it skips hidden windows itself and falls back to minimised ones
}

static LRESULT ncHitTest(HWND h, POINT pt)
{
    DWORD_PTR res = HTCLIENT;
    // Measured (`_nchit`): DefWindowProc of a DPI-unaware window on a 125 % monitor answers HTCLIENT for the PHYSICAL screen
    // point and HTCLOSE / HTERROR for the same point in the window's own view (see clientPoint: the system translates).
    if (!SendMessageTimeoutW(h, WM_NCHITTEST, 0, packPt(pt.x, pt.y), SMTO_ABORTIFHUNG, 150, &res)) return HTCLIENT;
    return (LRESULT)(int)res;
}

static bool inWindow(HWND h, POINT pt)
{
    RECT r;
    if (!GetWindowRect(h, &r) || !PtInRect(&r, pt)) return false;
    HRGN rg = CreateRectRgn(0, 0, 0, 0);
    bool ok = true;
    if (GetWindowRgn(h, rg) != ERROR) ok = PtInRegion(rg, pt.x - r.left, pt.y - r.top) != FALSE;
    DeleteObject(rg);
    return ok;
}

static bool inClient(HWND h, POINT pt)
{
    WINDOWINFO wi{ sizeof wi };
    if (!GetWindowInfo(h, &wi)) return true;
    return PtInRect(&wi.rcClient, pt) != FALSE;
}

// Same descent as the system's xxxWindowHitTest2: disabled windows drop input; in a non-minimised window's client
// area, visible children are hit-tested topmost first before asking the window itself, so transparent container
// children (e.g. HTTRANSPARENT wrappers like a DAW's no-mouse-handling child wrapper and
// its plug-in wrapper) let their child controls receive input while still passing through where no child hits.
// If no child claims the point, the window answers WM_NCHITTEST; HTTRANSPARENT lets the next window below take it.
static bool descend(HWND w, POINT pt, Hit& out)
{
    if (!IsWindowEnabled(w)) { out.disabled = true; out.hwnd = nullptr; return true; }   // input to a disabled window is dropped
    if (!IsIconic(w) && inClient(w, pt)) {
        for (HWND c = GetWindow(w, GW_CHILD); c; c = GetWindow(c, GW_HWNDNEXT)) {
            if (!(GetWindowLongPtrW(c, GWL_STYLE) & WS_VISIBLE)) continue;
            if (!inWindow(c, pt)) continue;
            if (descend(c, pt, out)) return true;
        }
    }
    LRESULT code = ncHitTest(w, pt);
    if ((int)code == HTTRANSPARENT) return false;
    out.hwnd = w; out.code = code; out.disabled = false;
    return true;
}

static std::string className(HWND h);
static HWND ownerRoot(HWND h)
{
    for (int i = 0; i < 16; ++i) { HWND o = GetWindow(h, GW_OWNER); if (!o) break; h = o; }
    return h;
}

Hit hitTest(POINT pt)
{
    Hit h;
    if (HWND cap = findCapture()) {   // a captured window gets everything, wherever the cursor is
        h.hwnd = cap; h.captured = true; h.code = HTCLIENT; h.top = GetAncestor(cap, GA_ROOT);
        return h;
    }
    HWND anchor = g_main;
    // a disabled anchor is blocked by a modal dialog of the app: that dialog (not owned by the anchor in every app) takes the input
    bool anchored = anchor && IsWindow(anchor) && IsWindowEnabled(anchor);
    for (HWND top : ownTopLevels()) {
        if (GetWindowLongPtrW(top, GWL_EXSTYLE) & WS_EX_TRANSPARENT) continue;   // tooltips, drag ghosts
        // Only the anchor window, its owned windows and native menus take part: a sibling top-level of the app that
        // happens to cover the anchor (a DAW's project and mixer windows share one rectangle) must not swallow
        // the input meant for the window we were told to drive.
        if (anchored && top != anchor && ownerRoot(top) != anchor && className(top) != "#32768") continue;
        if (!inWindow(top, pt)) continue;
        Hit r;
        if (descend(top, pt, r)) { r.top = top; return r; }
    }
    return h;
}

static std::string className(HWND h)
{
    wchar_t c[128] = L"";
    GetClassNameW(h, c, 128);
    char b[256];
    WideCharToMultiByte(CP_UTF8, 0, c, -1, b, sizeof b, nullptr, nullptr);
    std::string s = b;
    for (char& ch : s) if (ch == ' ') ch = '_';
    return s;
}

std::string hitInfo(POINT p)
{
    Hit h = hitTest(p);
    char b[400];
    if (!h.hwnd) { snprintf(b, sizeof b, "hwnd=none disabled=%d", h.disabled ? 1 : 0); return b; }
    RECT r; GetWindowRect(h.hwnd, &r);
    snprintf(b, sizeof b, "hwnd=0x%llX class=%s top=0x%llX code=%d captured=%d rect=%ld,%ld,%ld,%ld", (unsigned long long)(uintptr_t)h.hwnd,
             className(h.hwnd).c_str(), (unsigned long long)(uintptr_t)h.top, (int)h.code, h.captured ? 1 : 0, r.left, r.top, r.right, r.bottom);
    return b;
}

// ---- mouse ---------------------------------------------------------------------------------------------------
// A client point for a posted mouse message. Measured (`_nchit`, `_s2c`, tools\test-contract.ps1 section dpi): the posting thread is
// per-monitor aware and the system itself translates the lParam of a message posted or sent from one DPI awareness context to a
// window of another (a click posted into a DPI-unaware window on a 125 % monitor arrived scaled TWICE when the lParam was already
// in the window's view). So every lParam stays what a per-monitor aware sender would write: physical client / screen pixels.
static POINT clientPoint(HWND h, POINT physical)
{
    POINT c = physical;
    ScreenToClient(h, &c);
    return c;
}

static WPARAM mkFlags()
{
    WPARAM w = (WPARAM)g_buttons.load();
    if (g_key[VK_SHIFT].load() & 0x80) w |= MK_SHIFT;
    if (g_key[VK_CONTROL].load() & 0x80) w |= MK_CONTROL;
    return w;
}

static void noteMoved();
static void checkTracking();

// A native menu is open (its loop runs inside the kernel and takes the mouse messages we post for it).
static HWND menuOwnerWindow()
{
    std::set<DWORD> tids;
    ownTopLevels(&tids, false);
    for (DWORD t : tids) {
        GUITHREADINFO g{ sizeof g };
        if (GetGUIThreadInfo(t, &g) && (g.flags & GUI_INMENUMODE) && g.hwndMenuOwner && IsWindow(g.hwndMenuOwner) && isOwnWindow(g.hwndMenuOwner))
            return g.hwndMenuOwner;
    }
    return nullptr;
}

static bool menuLoopActive()
{
    std::set<DWORD> tids;
    std::vector<HWND> tops = ownTopLevels(&tids);
    for (DWORD t : tids) {
        GUITHREADINFO g{ sizeof g };
        if (GetGUIThreadInfo(t, &g) && (g.flags & GUI_INMENUMODE)) return true;
    }
    for (HWND h : tops)
        if (className(h) == "#32768") return true;
    return false;
}

// Post a client mouse message (or its non-client twin) to whatever is under pt. ncMark: or-ed into the hit-test code of a non-client one.
static Hit postMouse(UINT msg, POINT pt, WPARAM wp, const Hit* pre = nullptr, WPARAM ncMark = 0)
{
    Hit h = pre ? *pre : hitTest(pt);
    if (!h.hwnd) return h;
    if (menuLoopActive()) {
        // The menu loop hit-tests with the position it finds in the message, which for a posted message is not the (virtual)
        // cursor but whatever the system derives from lParam. Screen coordinates in lParam make it land on the menu item.
        gpost(h.hwnd, msg, wp, packPt(pt.x, pt.y));   // read by the menu loop in the kernel: physical
    } else if (h.captured || h.code == HTCLIENT) {
        POINT c = clientPoint(h.hwnd, pt);
        if ((msg == WM_LBUTTONDBLCLK || msg == WM_RBUTTONDBLCLK || msg == WM_MBUTTONDBLCLK) &&
            !(GetClassLongPtrW(h.hwnd, GCL_STYLE) & CS_DBLCLKS))
            msg -= 2;   // windows without CS_DBLCLKS just get a second button-down
        gpost(h.hwnd, msg, wp, packPt(c.x, c.y));
    } else {   // non-client double clicks do not depend on CS_DBLCLKS
        gpost(h.hwnd, msg - 0x160, (WPARAM)h.code | ncMark, packPt(pt.x, pt.y));   // consumed by DefWindowProc: physical   // WM_xBUTTONx -> WM_NCxBUTTONx
    }
    return h;
}

void mouseMove(POINT p)
{
    setPos(p);
    postMouse(WM_MOUSEMOVE, p, mkFlags());
    noteMoved();
    checkTracking();
}

void mouseMoveBy(int dx, int dy)
{
    POINT p = getPos();
    mouseMove(POINT{ p.x + dx, p.y + dy });
}

void wakeWorker() { if (g_wake) SetEvent(g_wake); }

// The app warped the cursor (inside its own call, often inside a mouse handler): only the position changes here. The
// WM_MOUSEMOVE the system would generate is posted by the worker (hit-testing sends WM_NCHITTEST into the app: not from inside it).
static std::atomic<bool> g_warpPending{false};
void onAppSetCursorPos(POINT p)
{
    POINT old = getPos();
    if (old.x == p.x && old.y == p.y) return;   // a warp to where we already are generates no move (and no feedback loop)
    setPos(p);
    g_warpPending = true;
    wakeWorker();
}

static bool isMenuOrTip(HWND h)
{
    std::string c = className(h);
    return c == "#32768" || c.rfind("tooltips_class", 0) == 0;
}

static bool isSystemHelperWindow(HWND h)
{
    std::string c = className(h);
    return c == "#32768" || c.rfind("tooltips_class", 0) == 0 || c == "IME" || c == "MSCTFIME UI";
}

// Virtual application activation (WM_ACTIVATEAPP): while attached, GetForegroundWindow / GetActiveWindow answer virtually,
// so apps that track active state via WM_ACTIVATEAPP on their top-level windows (including hidden main/frame windows such as
// a DAW's hidden main window) otherwise stay "inactive". When a modal OS file dialog (IFileDialog / #32770) then opens and
// closes while the app still thinks it is inactive, a DAW was seen to leave its mouse-down guard set and ignores all subsequent clicks.
// Posting WM_ACTIVATEAPP(TRUE, 0) on attach (and after any real WM_ACTIVATEAPP(FALSE) observed via WH_CALLWNDPROCRET while
// attached) and WM_ACTIVATEAPP(FALSE, 0) on drain (whenever real foreground is not ours) keeps the app's WM_ACTIVATEAPP state
// aligned with virtual foreground without touching the real desktop foreground. The thread id is fixed at attach (unaffected by
// transient `set main=` around `--hwnd` commands), matching Win32's per-thread delivery.
static std::atomic<DWORD> g_appActTid{0};
static std::atomic<bool> g_appActActive{false};
static std::atomic<bool> g_appReactivatePending{false};

static BOOL CALLBACK enumThreadTops(HWND h, LPARAM l)
{
    if (isOwnWindow(h) && !isSystemHelperWindow(h)) ((std::vector<HWND>*)l)->push_back(h);
    return TRUE;
}

void setAppActThread(HWND m)
{
    DWORD tid = (m && IsWindow(m) && isOwnWindow(m)) ? GetWindowThreadProcessId(m, nullptr) : 0;
    g_appActTid.store(tid, std::memory_order_relaxed);
}

void notifyAppActivate(bool active)
{
    DWORD tid = g_appActTid.load(std::memory_order_relaxed);
    if (!tid) return;
    std::vector<HWND> tops;
    EnumThreadWindows(tid, enumThreadTops, (LPARAM)&tops);
    if (tops.empty()) return;
    prepareFilter(tops[0]);   // before PostHold: never wait under the post lock
    int sent = 0;
    {
        PostHold pl;   // serialises with drainNow's postLock barrier so g_appActActive cannot be set stale after drain
        for (HWND h : tops)
            if (gpost(h, WM_ACTIVATEAPP, active ? TRUE : FALSE, 0)) ++sent;
        if (active && sent > 0) g_appActActive.store(true, std::memory_order_relaxed);
    }
    logf("virtual WM_ACTIVATEAPP(%d) posted to %d/%zu window(s) of main thread %lu", active ? 1 : 0, sent, tops.size(), tid);
}

void requestAppReactivate()
{
    g_appReactivatePending.store(true, std::memory_order_relaxed);
    wakeWorker();
}

void onRealAppDeactivate(DWORD tid)
{
    if (!tid || tid != g_appActTid.load(std::memory_order_relaxed)) return;
    if (sessSt(g_sess.load(std::memory_order_relaxed)) != ST_ATTACHED) return;
    if (!g_appReactivatePending.exchange(true, std::memory_order_relaxed))
        logf("real WM_ACTIVATEAPP(0) finished on main thread %lu while attached: scheduling virtual reactivation", tid);
    wakeWorker();
}

// A top-level that can be "the foreground window": not a tooltip, native menu, tool window or other no-activate window.
static bool activatable(HWND h)
{
    if (!h || !IsWindow(h) || !isOwnWindow(h)) return false;
    if (GetWindowLongPtrW(h, GWL_STYLE) & WS_CHILD) return false;
    if (GetWindowLongPtrW(h, GWL_EXSTYLE) & (WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_TRANSPARENT)) return false;
    return !isMenuOrTip(h);
}

void noteActivated(HWND h)
{
    if (!h) return;
    HWND r = GetAncestor(h, GA_ROOT);
    if (activatable(r)) g_fgRoot = r;
}

// What the app believes is the foreground / active window. Normally the top-level we last clicked in or that was
// shown / activated, else the anchor. A hidden or destroyed one hands over to its first visible owner (sticky: written back);
// a disabled one (a modal dialog sits on it) hands over to the topmost enabled top-level that is owned by it, else by its owner
// root or the anchor, else to the topmost enabled one of the process: keys and GetForegroundWindow follow the dialog like they
// do for a real user.
static bool ownerChainContains(HWND w, HWND r)
{
    for (int i = 0; i < 16 && w; ++i) { if (w == r) return true; w = GetWindow(w, GW_OWNER); }
    return false;
}

HWND virtualFgRoot()
{
    HWND m = g_main;
    HWND r = g_fgRoot;
    if (!activatable(r)) r = m;
    if (!r || !IsWindow(r)) return nullptr;
    if (!IsWindowVisible(r)) {
        HWND found = nullptr;
        for (HWND o = GetWindow(r, GW_OWNER); o && !found; o = GetWindow(o, GW_OWNER))
            if (IsWindowVisible(o) && activatable(o)) found = o;
        r = found ? found : m;
        if (!r || !IsWindow(r)) return nullptr;
        g_fgRoot = r;   // sticky: it does not come back to the hidden window by itself
    }
    if (IsWindowEnabled(r)) return r;
    std::vector<HWND> tops = ownTopLevels();   // visible, Z order, topmost first
    auto pick = [&](HWND root) -> HWND {
        for (HWND t : tops)
            if (t != root && activatable(t) && IsWindowEnabled(t) && ownerChainContains(t, root)) return t;
        return nullptr;
    };
    if (HWND t = pick(r)) return t;
    HWND ro = ownerRoot(r);
    if (ro != r) if (HWND t = pick(ro)) return t;
    if (m && m != r && m != ro) if (HWND t = pick(m)) return t;
    for (HWND t : tops)
        if (activatable(t) && IsWindowEnabled(t)) return t;
    return r;
}

// The title-bar button the last left press went to (hooks.cpp: no tracking loop while virtual). Only the threads that make input touch it,
// under the command lock (commands, the drain), in the order the presses and releases are posted: a release over the same button of the
// same window is posted with kNcPairMark and completes the click; any other release, and any release after a reset, completes nothing.
static std::atomic<HWND> g_ncPressWnd{nullptr};
static std::atomic<LRESULT> g_ncPressCode{0};
void ncPressReset() { g_ncPressWnd = nullptr; g_ncPressCode = 0; }
static bool captionButtonCode(LRESULT c) { return c == HTMINBUTTON || c == HTMAXBUTTON || c == HTCLOSE || c == HTHELP; }

void mouseButton(Btn b, bool down, bool dbl)
{
    int mk = b == BTN_L ? MK_LBUTTON : b == BTN_R ? MK_RBUTTON : MK_MBUTTON;
    int vk = b == BTN_L ? VK_LBUTTON : b == BTN_R ? VK_RBUTTON : VK_MBUTTON;
    UINT base = b == BTN_L ? WM_LBUTTONDOWN : b == BTN_R ? WM_RBUTTONDOWN : WM_MBUTTONDOWN;
    POINT p = getPos();
    // WM_NCHITTEST is sent into the app (up to 150 ms per window): not under the post lock, an app thread inside the SendInput hook
    // needs that lock. The window found here is the one that gets the message.
    Hit pre = hitTest(p);
    prepareFilter(pre.hwnd);   // nothing waits under the post lock: the filter of that window's thread, now
    WPARAM ncMark = 0;
    if (b == BTN_L) {
        bool onButton = pre.hwnd && !pre.captured && captionButtonCode(pre.code);
        if (down) { g_ncPressWnd = onButton ? pre.hwnd : nullptr; g_ncPressCode = onButton ? pre.code : 0; }
        else {
            if (onButton && g_ncPressWnd.load() == pre.hwnd && g_ncPressCode.load() == pre.code) ncMark = kNcPairMark;
            ncPressReset();
        }
    }
    PostHold pl;   // the state change and its post are one step for the drain barrier
    abortPoint();
    const bool was = (g_buttons.load() & mk) != 0;
    if (down) { g_buttons |= mk; g_key[vk] = 0x80; g_keyEdge[vk] = 1; } else { g_buttons &= ~mk; g_key[vk] = 0; }
    if (down && (g_key[VK_MENU].load() & 0x80)) g_altUsed = true;
    UINT msg = base + (down ? (dbl ? 2 : 0) : 1);
    Hit h;
    try { h = postMouse(msg, p, mkFlags(), &pre, ncMark); }
    catch (const Aborted&) {   // the message never went out: the state goes back to what the app was last told, so the drain releases exactly that
        if (was) { g_buttons |= mk; g_key[vk] = 0x80; } else { g_buttons &= ~mk; g_key[vk] = 0; }
        throw;
    }
    if (h.hwnd) { if (down) ++g_nDown; else ++g_nUp; }
    if (down && h.top) noteActivated(h.top);
    g_clickX = p.x; g_clickY = p.y; g_clickBtn = (int)b | (down ? 0x10 : 0);
    ++g_clickSeq;
}

void mouseWheel(POINT p, int delta, bool horizontal)
{
    Hit h = hitTest(p);
    if (!h.hwnd) return;
    gpost(h.hwnd, horizontal ? WM_MOUSEHWHEEL : WM_MOUSEWHEEL, MAKEWPARAM((WORD)mkFlags(), (WORD)(short)delta), packPt(p.x, p.y));
}

// ---- hover / leave tracking (TrackMouseEvent emulation) -------------------------------------------------
struct Track { HWND h; DWORD flags; DWORD hoverMs; ULONGLONG hoverStart; POINT anchor; };
static std::mutex& g_trMtx = *new std::mutex;
static std::vector<Track>& g_tracks = *new std::vector<Track>;
static std::atomic<uint64_t> g_trDrainGen{0};   // the generation whose drain has already taken the tracks (g_trMtx): nothing is added back for it

void trackRequest(HWND h, DWORD flags, DWORD hoverMs, bool cancel)
{
    if (!h || !IsWindow(h)) return;
    DWORD kinds = flags & (TME_LEAVE | TME_HOVER | TME_NONCLIENT);
    {
        std::lock_guard<std::mutex> l(g_trMtx);
        auto it = std::find_if(g_tracks.begin(), g_tracks.end(), [&](const Track& t) { return t.h == h; });
        if (cancel) {
            if (it != g_tracks.end()) {
                it->flags &= ~kinds;
                if (!(it->flags & (TME_LEAVE | TME_HOVER))) g_tracks.erase(it);
            }
            return;
        }
        if (it == g_tracks.end()) { g_tracks.push_back(Track{ h, 0, 400, 0, {} }); it = g_tracks.end() - 1; }
        it->flags |= kinds;
        if (flags & TME_HOVER) {
            it->hoverMs = hoverMs == HOVER_DEFAULT ? 400 : hoverMs;
            it->hoverStart = GetTickCount64();
            it->anchor = getPos();
        }
    }
    wakeWorker();   // asked while the cursor is already elsewhere: the worker posts WM_MOUSELEAVE at once, like the system
}

bool trackQuery(LPTRACKMOUSEEVENT t)
{
    std::lock_guard<std::mutex> l(g_trMtx);
    t->dwFlags = 0;
    for (auto& e : g_tracks)
        if (e.h == t->hwndTrack) { t->dwFlags = e.flags; t->dwHoverTime = e.hoverMs; return TRUE; }
    return TRUE;
}

static void noteMoved()
{
    POINT p = getPos();
    std::lock_guard<std::mutex> l(g_trMtx);
    int tol = 4;
    for (auto& e : g_tracks)
        if ((e.flags & TME_HOVER) && (abs(p.x - e.anchor.x) > tol || abs(p.y - e.anchor.y) > tol)) {
            e.anchor = p; e.hoverStart = GetTickCount64();
        }
}

static void checkTracking()
{
    const uint64_t gen0 = sessGen(g_sess.load());
    std::vector<Track> list;
    { std::lock_guard<std::mutex> l(g_trMtx); list = g_tracks; }
    if (list.empty()) return;
    POINT p = getPos();
    Hit h = hitTest(p);   // not under the lock: it sends messages to the UI threads
    ULONGLONG now = GetTickCount64();
    std::vector<std::pair<HWND, DWORD>> fire;   // (window, message kind)
    {
        std::lock_guard<std::mutex> l(g_trMtx);
        for (size_t i = 0; i < g_tracks.size();) {
            Track& e = g_tracks[i];
            bool gone = !IsWindow(e.h);
            bool over = !gone && h.hwnd == e.h;
            if (gone) { g_tracks.erase(g_tracks.begin() + i); continue; }
            if (!over) {
                if (e.flags & TME_LEAVE) fire.push_back({ e.h, (e.flags & TME_NONCLIENT) ? WM_NCMOUSELEAVE : WM_MOUSELEAVE });
                g_tracks.erase(g_tracks.begin() + i);   // leaving cancels hover tracking too
                continue;
            }
            if ((e.flags & TME_HOVER) && now - e.hoverStart >= e.hoverMs) {
                fire.push_back({ e.h, WM_MOUSEHOVER });
                e.flags &= ~TME_HOVER;
                if (!(e.flags & TME_LEAVE)) { g_tracks.erase(g_tracks.begin() + i); continue; }
            }
            ++i;
        }
    }
    for (auto& f : fire) {
        bool posted;
        if (f.second == WM_MOUSEHOVER) {
            POINT c = clientPoint(f.first, p);
            posted = gpost(f.first, WM_MOUSEHOVER, mkFlags(), packPt(c.x, c.y));
        } else {
            posted = gpost(f.first, f.second, 0, 0);
            if (!posted && virt()) {   // the session is leaving: keep the entry, the drain posts the WM_MOUSELEAVE
                std::lock_guard<std::mutex> l(g_trMtx);
                if (g_trDrainGen.load() == gen0) {   // the drain of this generation has already taken the tracks: the entry would survive it, so the leave goes out now
                    if (f.second != WM_MOUSEHOVER && IsWindow(f.first)) PostMessageW(f.first, f.second, 0, 0);
                } else if (std::none_of(g_tracks.begin(), g_tracks.end(), [&](const Track& t) { return t.h == f.first; }))
                    g_tracks.push_back(Track{ f.first, (DWORD)(TME_LEAVE | (f.second == WM_NCMOUSELEAVE ? TME_NONCLIENT : 0)), 400, 0, {} });
            }
        }
    }
}

void clearFocusIfOurs() { g_focus = nullptr; }

// hit test among the process's own windows from window geometry alone: nothing is sent into the app (the app's own thread
// may be the caller, e.g. WindowFromPoint inside a drag loop)
static HWND descendNoSend(HWND w, POINT pt)
{
    for (HWND c = GetWindow(w, GW_CHILD); c; c = GetWindow(c, GW_HWNDNEXT)) {
        if (!(GetWindowLongPtrW(c, GWL_STYLE) & WS_VISIBLE) || !inWindow(c, pt)) continue;
        return descendNoSend(c, pt);
    }
    return w;
}

HWND windowFromPointNoSend(POINT pt)
{
    HWND anchor = g_main;
    bool anchored = anchor && IsWindow(anchor) && IsWindowEnabled(anchor);
    for (HWND top : ownTopLevels()) {
        if (GetWindowLongPtrW(top, GWL_EXSTYLE) & WS_EX_TRANSPARENT) continue;
        if (anchored && top != anchor && ownerRoot(top) != anchor && className(top) != "#32768") continue;
        if (inWindow(top, pt) && IsWindowEnabled(top)) return descendNoSend(top, pt);
    }
    return nullptr;
}

static void postCurrentMove()
{
    POINT p = getPos();
    postMouse(WM_MOUSEMOVE, p, mkFlags());
    noteMoved();
    checkTracking();
}

void workerTick()
{
    if (!virt()) return;
    guardPollRealInput();
    parkTick();
    if (g_warpPending.exchange(false)) postCurrentMove();
    if (g_appReactivatePending.exchange(false) && sessSt(g_sess.load()) == ST_ATTACHED) notifyAppActivate(true);
    // follow the anchor window: the cursor keeps its place inside the window when the window moves
    static HWND lastMain = nullptr; static POINT lastO{};
    HWND m = g_main;
    if (m && IsWindow(m)) {
        POINT o{ 0, 0 };
        ClientToScreen(m, &o);
        if (m == lastMain && (o.x != lastO.x || o.y != lastO.y)) {
            POINT p = getPos();
            setPos(POINT{ p.x + o.x - lastO.x, p.y + o.y - lastO.y });
        }
        lastMain = m; lastO = o;
    }
    checkTracking();
}

void resetKeyboard();

// ---- keyboard ------------------------------------------------------------------------------------------------
// One lock for the keyboard state: keyEvent runs on the command thread and, for keys the app generates itself, on the app's
// own threads (SendInput hook); translateMarked runs on whichever thread pumps the target's messages.
static std::mutex& g_kbMtx = *new std::mutex;
static std::vector<int>& g_held = *new std::vector<int>;   // keys pressed through keyEvent and not yet released, in press order (kb mutex)
// What the modifiers were when a key message was posted, for the WM_CHAR made from it in TranslateMessage (kb mutex).
struct Pending { HWND h; UINT msg; int vk; bool shift, ctrl; ULONGLONG tick; uint64_t gen; };
static std::deque<Pending>& g_pending = *new std::deque<Pending>;
// Alt went down, then a key or a mouse button was used while it was held. The system then does not treat the Alt release
// as "open the menu bar"; it knows from the real input stream, which our posted messages never touch, so we say it ourselves.

static void setKey(int vk, bool down)
{
    auto put = [&](int k, bool d) { g_key[k] = d ? 0x80 : 0; if (d) g_keyEdge[k] = 1; };
    static const int groups[3][3] = { { VK_SHIFT, VK_LSHIFT, VK_RSHIFT }, { VK_CONTROL, VK_LCONTROL, VK_RCONTROL },
                                      { VK_MENU, VK_LMENU, VK_RMENU } };
    bool handled = false;
    for (auto& g : groups) {
        if (vk == g[0]) { put(g[0], down); put(g[1], down); handled = true; }   // the generic key stands for the left one
        else if (vk == g[1] || vk == g[2]) {
            put(vk, down);
            put(g[0], ((g_key[g[1]].load() | g_key[g[2]].load()) & 0x80) != 0);
            handled = true;
        }
    }
    if (!handled) put(vk, down);
    auto it = std::find(g_held.begin(), g_held.end(), vk);
    if (down) { if (it == g_held.end()) g_held.push_back(vk); }
    else if (it != g_held.end()) g_held.erase(it);
}

static int genericVk(int vk)
{
    switch (vk) {
    case VK_LSHIFT: case VK_RSHIFT: return VK_SHIFT;
    case VK_LCONTROL: case VK_RCONTROL: return VK_CONTROL;
    case VK_LMENU: case VK_RMENU: return VK_MENU;
    }
    return vk;
}

static HKL targetLayout()
{
    HWND m = g_main;
    DWORD tid = m ? GetWindowThreadProcessId(m, nullptr) : 0;
    return GetKeyboardLayout(tid);
}

// Per-root focus memory: where the focus was last in each top-level (a dialog that is shown again gets its keys back there).
static std::mutex& g_focusMtx = *new std::mutex;
static std::vector<std::pair<HWND, HWND>>& g_focusByRoot = *new std::vector<std::pair<HWND, HWND>>;
void rememberFocus(HWND h)
{
    if (!h) return;
    HWND root = GetAncestor(h, GA_ROOT);
    std::lock_guard<std::mutex> l(g_focusMtx);
    for (auto& e : g_focusByRoot) if (e.first == root) { e.second = h; return; }
    if (g_focusByRoot.size() > 64) g_focusByRoot.erase(g_focusByRoot.begin());
    g_focusByRoot.push_back({ root, h });
}

// Where a key goes: always inside the virtual foreground top-level, never under another root and never the real
// queue focus (it is stale for a background process): the virtual focus if it is under that top-level, else the focus
// remembered for that top-level, else the top-level itself. When a native menu loop is active on a DIFFERENT GUI thread
// (e.g. a secondary plug-in editor thread), redirect to the menu owner so that thread's xxxMNLoop receives the key; when
// the normal target is already on the menu thread, keep it so key-up / immediate follow-up steps after menu close land on
// the virtual focus rather than the menu owner.
static HWND keyTarget()
{
    HWND root = virtualFgRoot();
    HWND normal = nullptr;
    if (root) {
        auto under = [&](HWND w) { return w && IsWindow(w) && isOwnWindow(w) && GetAncestor(w, GA_ROOT) == root; };
        HWND f = g_focus;
        if (under(f)) normal = f;
        else {
            HWND mem = nullptr;
            { std::lock_guard<std::mutex> l(g_focusMtx); for (auto& e : g_focusByRoot) if (e.first == root) mem = e.second; }
            normal = under(mem) ? mem : root;
        }
    }
    if (HWND mo = menuOwnerWindow()) {
        DWORD moTid = GetWindowThreadProcessId(mo, nullptr);
        DWORD normTid = normal ? GetWindowThreadProcessId(normal, nullptr) : 0;
        if (!normal || normTid != moTid) return mo;
    }
    return normal;
}

static bool isExtended(int vk)
{
    switch (vk) {
    case VK_RCONTROL: case VK_RMENU: case VK_INSERT: case VK_DELETE: case VK_HOME: case VK_END: case VK_PRIOR: case VK_NEXT:
    case VK_LEFT: case VK_RIGHT: case VK_UP: case VK_DOWN: case VK_NUMLOCK: case VK_DIVIDE: case VK_SNAPSHOT: return true;
    }
    return false;
}

void keyEvent(int vk, bool down)
{
    if (vk <= 0 || vk >= 256) return;
    prepareFilter(keyTarget());   // before the locks: nothing waits under them, and an app thread in its SendInput never waits (a hook never blocks)
    PostHold pl;   // outermost: the state change and its post are one step for the drain barrier
    std::lock_guard<std::mutex> kb(g_kbMtx);
    abortPoint();
    bool wasDown = (g_key[vk].load() & 0x80) != 0;
    int mvk = genericVk(vk);
    bool isMod = mvk == VK_SHIFT || mvk == VK_CONTROL || mvk == VK_MENU || mvk == VK_LWIN || mvk == VK_RWIN;
    HWND tgt = keyTarget();
    if (down && mvk == VK_MENU && !wasDown) g_altUsed = false;
    else if (down && !isMod && (g_key[VK_MENU].load() & 0x80)) g_altUsed = true;
    if (!down && mvk == VK_MENU && g_altUsed && tgt) {
        // "Alt + something" is not "Alt alone": tell DefWindowProc with an unassigned key before the Alt release
        gpost(tgt, WM_SYSKEYDOWN, 0xE8, (LPARAM)((1 | (1 << 29)) | kKeyMark));
        gpost(tgt, WM_SYSKEYUP, 0xE8, (LPARAM)((1 | (1 << 29) | (1 << 30)) | kKeyMark) | ((LPARAM)1 << 31));
        g_altUsed = false;
    }
    setKey(vk, down);
    if (!tgt) return;
    bool alt = (g_key[VK_MENU].load() & 0x80) != 0;
    bool ctrl = (g_key[VK_CONTROL].load() & 0x80) != 0;
    bool shift = (g_key[VK_SHIFT].load() & 0x80) != 0;
    bool sys = mvk == VK_MENU || mvk == VK_F10 || (alt && !ctrl);
    UINT scanEx = MapVirtualKeyW(mvk, MAPVK_VK_TO_VSC_EX);
    bool ext = (scanEx & 0xFF00) == 0xE000 || isExtended(vk);
    LPARAM lp = 1 | ((LPARAM)(scanEx & 0xFF) << 16) | (ext ? (1 << 24) : 0) | (alt ? (1 << 29) : 0);
    if (down) { if (wasDown) lp |= (1 << 30); }
    else lp |= (1 << 30) | ((LPARAM)1 << 31);
    UINT msg = down ? (sys ? WM_SYSKEYDOWN : WM_KEYDOWN) : (sys ? WM_SYSKEYUP : WM_KEYUP);
    if (down) {
        ULONGLONG now = GetTickCount64();
        while (!g_pending.empty() && (now - g_pending.front().tick > 5000 || g_pending.size() > 256)) g_pending.pop_front();
        g_pending.push_back(Pending{ tgt, msg, mvk, shift, ctrl, now, sessGen(g_sess.load()) });
    }
    try { gpost(tgt, msg, (WPARAM)mvk, (LPARAM)((lp & 0xFFFFFFFF) | kKeyMark)); }
    catch (const Aborted&) { setKey(vk, wasDown); throw; }   // the message never went out: back to what the app was last told
}

void postVirtualChar(wchar_t c)
{
    prepareFilter(keyTarget());
    PostHold pl;   // same order as keyEvent: post lock, then kb
    std::lock_guard<std::mutex> kb(g_kbMtx);
    if (HWND t = keyTarget()) gpost(t, (g_key[VK_MENU].load() & 0x80) && !(g_key[VK_CONTROL].load() & 0x80) ? WM_SYSCHAR : WM_CHAR, (WPARAM)c, 1 | kKeyMark);
}

void translateMarked(const MSG* m)
{
    if (m->message != WM_KEYDOWN && m->message != WM_SYSKEYDOWN) return;
    int vk = (int)m->wParam;
    if (vk == VK_SHIFT || vk == VK_CONTROL || vk == VK_MENU || vk == VK_LWIN || vk == VK_RWIN) return;
    LPARAM lp = m->lParam;
    BYTE st[256] = {};
    {   // the modifiers as they were when this very message was posted
        std::lock_guard<std::mutex> kb(g_kbMtx);
        for (auto it = g_pending.begin(); it != g_pending.end(); ++it)
            if (it->h == m->hwnd && it->msg == m->message && it->vk == vk) {
                if (it->gen != sessGen(g_sess.load())) { g_pending.erase(it); return; }   // a key of an earlier generation
                if (it->shift) st[VK_SHIFT] = st[VK_LSHIFT] = 0x80;
                if (it->ctrl) st[VK_CONTROL] = st[VK_LCONTROL] = 0x80;
                g_pending.erase(it);
                break;
            }
    }
    if (lp & (1 << 29)) st[VK_MENU] = st[VK_LMENU] = 0x80;
    wchar_t buf[8] = {};
    // flag 4: leave the real dead-key state alone
    int n = ToUnicodeEx(vk, (UINT)((lp >> 16) & 0xFF), st, buf, 8, 4, GetKeyboardLayout(0));
    LPARAM clean = lp & 0xFFFFFFFF;   // keeps the mark: the input filter drops a marked character that is retrieved after the drain, strips it otherwise
    if (!virt()) return;   // the character of a key posted before a drain: never into a pass-through app
    for (int i = 0; i < n; ++i) PostMessageW(m->hwnd, m->message == WM_SYSKEYDOWN ? WM_SYSCHAR : WM_CHAR, (WPARAM)buf[i], clean);
}

// Drain steps 1-4 (session.cpp), everything posted with the force flag: buttons up, then held keys in reverse press order,
// WM_MOUSELEAVE for emulated tracks, WM_KILLFOCUS to the window that got our WM_SETFOCUS, WM_CANCELMODE to a capture holder.
static std::atomic<HWND> g_focusNotified{nullptr};
static std::atomic<HWND> g_capWnd{nullptr};
void noteFocusNotified(HWND h) { g_focusNotified = h; }
void noteCapture(HWND h) { g_capWnd = h; }

void releaseForDrain()
{
    ncPressReset();   // a title-bar button still pressed at detach / idle / takeover: the drain's release must not click it
    if (g_buttons & MK_LBUTTON) mouseButton(BTN_L, false);
    if (g_buttons & MK_RBUTTON) mouseButton(BTN_R, false);
    if (g_buttons & MK_MBUTTON) mouseButton(BTN_M, false);
    std::vector<int> held;
    { std::lock_guard<std::mutex> kb(g_kbMtx); held = g_held; }
    for (auto it = held.rbegin(); it != held.rend(); ++it) keyEvent(*it, false);
    std::vector<Track> list;
    { std::lock_guard<std::mutex> l(g_trMtx); list = g_tracks; g_tracks.clear(); g_trDrainGen = sessGen(g_sess.load()); }
    for (auto& e : list)
        if (IsWindow(e.h) && (e.flags & TME_LEAVE)) gpost(e.h, (e.flags & TME_NONCLIENT) ? WM_NCMOUSELEAVE : WM_MOUSELEAVE, 0, 0);
    HWND f = g_focusNotified.exchange(nullptr);
    if (f && IsWindow(f) && isOwnWindow(f)) gpost(f, WM_KILLFOCUS, 0, 0);
    g_focus = nullptr;
    HWND c = g_capWnd.exchange(nullptr);
    if (c && IsWindow(c) && findCapture() == c) gpost(c, WM_CANCELMODE, 0, 0);
    g_appReactivatePending = false;
    if (g_appActActive.exchange(false) && !isOwnWindow(realForeground()))
        notifyAppActivate(false);
    g_appActTid.store(0, std::memory_order_relaxed);
}

// Re-attach: whatever an earlier session left (held keys, buttons, queued characters) is forgotten.
void resetKeyboard()
{
    std::lock_guard<std::mutex> kb(g_kbMtx);
    for (auto& k : g_key) k = 0;
    for (auto& k : g_keyEdge) k = 0;
    g_held.clear(); g_pending.clear(); g_altUsed = false;
    g_buttons = 0;
    ncPressReset();
}

static std::string keyName(int vk)
{
    switch (vk) {
    case VK_MENU: case VK_LMENU: return "alt"; case VK_RMENU: return "ralt";
    case VK_CONTROL: case VK_LCONTROL: return "ctrl"; case VK_RCONTROL: return "rctrl";
    case VK_SHIFT: case VK_LSHIFT: return "shift"; case VK_RSHIFT: return "rshift";
    case VK_ESCAPE: return "esc"; case VK_SPACE: return "space"; case VK_RETURN: return "enter"; case VK_TAB: return "tab";
    }
    if ((vk >= '0' && vk <= '9') || (vk >= 'A' && vk <= 'Z')) return std::string(1, (char)tolower(vk));
    if (vk >= VK_F1 && vk <= VK_F24) return "f" + std::to_string(vk - VK_F1 + 1);
    char b[16]; snprintf(b, sizeof b, "vk%02X", vk);
    return b;
}

std::string heldKeys()
{
    std::lock_guard<std::mutex> kb(g_kbMtx);
    std::string s;
    for (int vk : g_held) s += (s.empty() ? "" : ",") + keyName(vk);
    return s.empty() ? "-" : s;
}

bool parseModifiers(const std::string& list, std::vector<int>& vks)
{
    size_t i = 0;
    while (i <= list.size()) {
        size_t j = list.find(',', i);
        if (j == std::string::npos) j = list.size();
        std::string t = list.substr(i, j - i);
        for (char& c : t) c = (char)tolower((unsigned char)c);
        if (t == "alt" || t == "menu") vks.push_back(VK_MENU);
        else if (t == "ctrl" || t == "control") vks.push_back(VK_CONTROL);
        else if (t == "shift") vks.push_back(VK_SHIFT);
        else if (!t.empty()) return false;
        i = j + 1;
    }
    return true;
}

bool parseCombo(const std::string& combo, std::vector<int>& mods, int& vk)
{
    static const struct { const char* n; int vk; } names[] = {
        {"enter", VK_RETURN}, {"return", VK_RETURN}, {"esc", VK_ESCAPE}, {"escape", VK_ESCAPE}, {"tab", VK_TAB},
        {"space", VK_SPACE}, {"backspace", VK_BACK}, {"bksp", VK_BACK}, {"delete", VK_DELETE}, {"del", VK_DELETE},
        {"insert", VK_INSERT}, {"ins", VK_INSERT}, {"home", VK_HOME}, {"end", VK_END}, {"pageup", VK_PRIOR},
        {"pgup", VK_PRIOR}, {"pagedown", VK_NEXT}, {"pgdn", VK_NEXT}, {"left", VK_LEFT}, {"right", VK_RIGHT},
        {"up", VK_UP}, {"down", VK_DOWN}, {"capslock", VK_CAPITAL}, {"plus", VK_OEM_PLUS}, {"minus", VK_OEM_MINUS},
        {"comma", VK_OEM_COMMA}, {"period", VK_OEM_PERIOD}, {"apps", VK_APPS},
    };
    vk = 0;
    std::vector<std::string> parts;
    size_t i = 0;
    while (i <= combo.size()) {
        size_t j = combo.find('+', i);
        if (j == std::string::npos) j = combo.size();
        parts.push_back(combo.substr(i, j - i));
        i = j + 1;
    }
    // "ctrl++" style: an empty last part means the key is '+'
    if (parts.size() >= 2 && parts.back().empty()) { parts.pop_back(); parts.back() = "plus"; }
    for (size_t k = 0; k < parts.size(); ++k) {
        std::string t = parts[k];
        std::string low = t;
        for (char& c : low) c = (char)tolower((unsigned char)c);
        bool last = k + 1 == parts.size();
        if (!last) {
            if (low == "ctrl" || low == "control") mods.push_back(VK_CONTROL);
            else if (low == "shift") mods.push_back(VK_SHIFT);
            else if (low == "alt" || low == "menu") mods.push_back(VK_MENU);
            else return false;
            continue;
        }
        for (auto& n : names) if (low == n.n) { vk = n.vk; return true; }
        if (low.size() >= 2 && low[0] == 'f') {
            int f = atoi(low.c_str() + 1);
            if (f >= 1 && f <= 24) { vk = VK_F1 + f - 1; return true; }
        }
        if (low.size() == 4 && low.rfind("num", 0) == 0 && isdigit((unsigned char)low[3])) { vk = VK_NUMPAD0 + (low[3] - '0'); return true; }
        if (low == "ctrl" || low == "shift" || low == "alt") { vk = low == "ctrl" ? VK_CONTROL : low == "shift" ? VK_SHIFT : VK_MENU; return true; }
        // the names `status keys=` prints for the rest (keyName), so that every held key can be named in a keyup (the CLI's run does)
        if (low == "rctrl" || low == "rshift" || low == "ralt") { vk = low == "rctrl" ? VK_RCONTROL : low == "rshift" ? VK_RSHIFT : VK_RMENU; return true; }
        if (low.size() == 4 && low.rfind("vk", 0) == 0 && isxdigit((unsigned char)low[2]) && isxdigit((unsigned char)low[3])) { vk = (int)strtol(low.c_str() + 2, nullptr, 16); return vk > 0; }
        if (t.size() == 1) {
            SHORT s = VkKeyScanExW((wchar_t)(unsigned char)t[0], GetKeyboardLayout(0));
            if (s == -1) return false;
            vk = s & 0xFF;
            if ((s & 0x100) && std::find(mods.begin(), mods.end(), VK_SHIFT) == mods.end()) mods.push_back(VK_SHIFT);
            return true;
        }
        return false;
    }
    return false;
}

// ---- composite actions (called under the command lock) --------------------------------------------------------
// A composite presses only the keys that are not down yet and releases only those it pressed: a key held by keydown (or still held by
// the composite itself) stays down until keyup, the drain or the idle release.
static bool isDown(int vk) { return (g_key[vk].load() & 0x80) != 0; }
static std::vector<int> holdDown(const std::vector<int>& v)
{
    std::vector<int> pressed;
    for (int vk : v) if (!isDown(vk)) { keyEvent(vk, true); pressed.push_back(vk); pause(12); }
    return pressed;
}
static void holdUp(const std::vector<int>& v) { for (auto it = v.rbegin(); it != v.rend(); ++it) { keyEvent(*it, false); pause(12); } }
// one key stroke; a key that is already down gets a repeated key-down only (what a held key's auto-repeat sends) and stays down
static void tap(int vk, int downMs, int afterMs)
{
    bool held = isDown(vk);
    keyEvent(vk, true);
    pause(downMs);
    if (!held) keyEvent(vk, false);
    pause(afterMs);
}

std::string doClick(POINT p, Btn b, int count, const std::vector<int>& hold, int delayMs)
{
    if (b == BTN_L) { std::string r = ncRefusal(p, false); if (!r.empty()) return r; }
    std::vector<int> held = holdDown(hold);
    mouseMove(p);
    pause(delayMs);
    for (int i = 0; i < count; ++i) {
        mouseButton(b, true, i > 0);
        pause(35);
        mouseButton(b, false);
        pause(i + 1 < count ? 45 : 25);
    }
    holdUp(held);
    return hitInfo(p);
}

std::string doDrag(POINT a, POINT b, int steps, Btn btn, const std::vector<int>& hold, const std::vector<int>& mid, int delayMs)
{
    if (steps < 2) steps = 2;
    if (btn == BTN_L) { std::string r = ncRefusal(a, true); if (!r.empty()) return r; }
    std::vector<int> held = holdDown(hold), heldMid;
    mouseMove(a);
    pause(40);
    mouseButton(btn, true);
    pause(70);
    POINT prev = a;
    int midStep = std::max(1, steps / 2);
    for (int i = 1; i <= steps; ++i) {
        POINT q{ a.x + (int)std::lround((double)(b.x - a.x) * i / steps), a.y + (int)std::lround((double)(b.y - a.y) * i / steps) };
        if (i == midStep) { heldMid = holdDown(mid); }
        // moves are deltas, like a real mouse's: if the app warps the cursor in between (SetCursorPos during a knob
        // drag) the next step continues from where the app put it
        mouseMoveBy(q.x - prev.x, q.y - prev.y);
        prev = q;
        pause(delayMs);
    }
    pause(40);
    mouseButton(btn, false);
    pause(50);
    holdUp(heldMid);
    holdUp(held);
    POINT e = getPos();
    char s[64]; snprintf(s, sizeof s, "end=%ld,%ld", e.x, e.y);
    return s;
}

std::string doWheel(POINT p, int delta, int count, bool horizontal, const std::vector<int>& hold)
{
    std::vector<int> held = holdDown(hold);
    mouseMove(p);
    pause(20);
    for (int i = 0; i < count; ++i) { mouseWheel(p, delta, horizontal); pause(30); }
    holdUp(held);
    return hitInfo(p);
}

std::string doKey(const std::string& combo)
{
    std::vector<int> mods; int vk = 0;
    if (!parseCombo(combo, mods, vk)) return "";
    std::vector<int> held = holdDown(mods);
    tap(vk, 20, 15);
    holdUp(held);
    return "ok";
}

// keydown / keyup: the keys of a combo stay down across commands (a modifier held through a drag made of down / move / up, or
// released in the middle of it); keyup lets go of them in reverse order. A key that is not down is not released again.
std::string doKeyHold(const std::string& combo, bool down)
{
    std::vector<int> keys; int vk = 0;
    if (!parseCombo(combo, keys, vk)) return "";
    keys.push_back(vk);
    if (down) {
        for (int k : keys) if (!(g_key[k].load() & 0x80)) { keyEvent(k, true); pause(12); }
    } else {
        for (auto it = keys.rbegin(); it != keys.rend(); ++it) if (g_key[*it].load() & 0x80) { keyEvent(*it, false); pause(12); }
    }
    return "keys=" + heldKeys();
}

// move with steps: the same relative motion as a drag (the app may warp the cursor in between), so a drag can be built from
// down / move / up with other commands (a key, a modifier, a right click) in the middle
std::string doMove(POINT p, int steps, int delayMs)
{
    if (steps <= 1) { mouseMove(p); return hitInfo(p); }
    POINT a = getPos(), prev = a;
    for (int i = 1; i <= steps; ++i) {
        POINT q{ a.x + (int)std::lround((double)(p.x - a.x) * i / steps), a.y + (int)std::lround((double)(p.y - a.y) * i / steps) };
        mouseMoveBy(q.x - prev.x, q.y - prev.y);
        prev = q;
        pause(delayMs);
    }
    return hitInfo(getPos());
}

// The title bar and the borders of a window start the system's move / size loop, the help button its help-mode loop: both read the
// real mouse (hooks.cpp swallows them). A drag from there cannot work and is refused before anything is sent; a click is fine (the
// caption activates, a double click maximises), so only the help button refuses a click.
static bool moveSizePart(LRESULT c) { return c == HTCAPTION || c == HTSIZE || (c >= HTLEFT && c <= HTBOTTOMRIGHT); }
static const char* partName(LRESULT c) { return c == HTCAPTION ? "title bar" : c == HTHELP ? "help button" : "border"; }

std::string ncRefusal(POINT p, bool drag)
{
    Hit h = hitTest(p);
    if (!h.hwnd || h.captured) return "";
    if (h.code == HTHELP)
        return "err the title bar's help button starts the system's help-mode loop, which reads the real mouse: not available through vcursor (nothing was sent)";
    if (drag && moveSizePart(h.code))
        return std::string("err a drag from the window's ") + partName(h.code) + " would run the system's move / size loop, which reads the real mouse: not available "
               "through vcursor (nothing was sent; a click on the title bar and a double click to maximise work)";
    return "";
}

std::string ncNote(POINT p)
{
    Hit h = hitTest(p);
    if (!h.hwnd || h.captured || !moveSizePart(h.code)) return "";
    return std::string("note: pressed on the window's ") + partName(h.code) + ": the window does not follow the cursor (no move / size through vcursor)";
}

// The mouse cannot drive a native menu (the menu loop reads the real cursor from MSG.pt), and some apps do not open their
// bar from the keyboard either. The item itself can still be invoked: find it by its text in the window's HMENU and post
// the WM_COMMAND the menu would have sent. Path parts are matched ignoring '&', the accelerator text after a tab and case.
static std::wstring menuKey(std::wstring t)
{
    size_t tab = t.find(L'\t');
    if (tab != std::wstring::npos) t.erase(tab);
    std::wstring o;
    for (wchar_t c : t) if (c != L'&') o += (wchar_t)towlower(c);
    return o;
}

// One item's state read in a single call (the app changes its menus on its UI thread while we look).
struct MItem { UINT id = 0; UINT state = 0; HMENU sub = nullptr; std::wstring text; };
static bool menuItem(HMENU m, int pos, MItem& it)
{
    wchar_t b[256] = L"";
    MENUITEMINFOW mi{ sizeof mi };
    mi.fMask = MIIM_ID | MIIM_STATE | MIIM_SUBMENU | MIIM_FTYPE | MIIM_STRING;
    mi.dwTypeData = b; mi.cch = 255;
    if (!GetMenuItemInfoW(m, (UINT)pos, TRUE, &mi)) return false;
    it.id = mi.wID; it.state = mi.fState; it.sub = mi.hSubMenu;
    it.text = (mi.fType & MFT_SEPARATOR) ? L"" : b;
    return true;
}

std::string doMenu(const std::string& path)
{
    HWND w = g_main;
    if (!w || !IsWindow(w)) return "err no window";
    HMENU menu = GetMenu(w);
    if (!menu) return "err the window has no native menu bar (its menus are drawn by the app)";
    std::wstring wp;
    { int n = MultiByteToWideChar(CP_UTF8, 0, path.data(), (int)path.size(), nullptr, 0); wp.resize(n); MultiByteToWideChar(CP_UTF8, 0, path.data(), (int)path.size(), wp.data(), n); }
    std::vector<std::wstring> parts;
    for (size_t i = 0; i <= wp.size();) {
        size_t j = wp.find(L'>', i);
        if (j == std::wstring::npos) j = wp.size();
        parts.push_back(menuKey(wp.substr(i, j - i)));
        i = j + 1;
    }
    for (size_t k = 0; k < parts.size(); ++k) {
        int n = GetMenuItemCount(menu), found = -1;
        MItem it;
        for (int pass = 0; pass < 2 && found < 0; ++pass)   // exact text first, then prefix
            for (int i = 0; i < n && found < 0; ++i) {
                MItem c;
                if (!menuItem(menu, i, c)) continue;
                std::wstring t = menuKey(c.text);
                if (pass == 0 ? t == parts[k] : (!parts[k].empty() && t.rfind(parts[k], 0) == 0)) { found = i; it = c; }
            }
        if (found < 0) return "err no menu item '" + path + "' (part " + std::to_string(k + 1) + ")";
        if (k + 1 < parts.size()) {
            if (!it.sub) return "err '" + path + "': part " + std::to_string(k + 1) + " has no submenu";
            DWORD_PTR ignored = 0;   // apps fill/enable items here; an app that does not answer is busy or hung: say so
            if (!SendMessageTimeoutW(w, WM_INITMENUPOPUP, (WPARAM)it.sub, MAKELPARAM(found, 0), SMTO_ABORTIFHUNG, 500, &ignored))
                return "err the app did not answer WM_INITMENUPOPUP within 500 ms (busy or hung)";
            menu = it.sub;
            continue;
        }
        if (it.sub) return "err '" + path + "' is a submenu, not a command";
        // read again right before posting: the id and the enabled state must still be the ones we matched
        MItem now;
        if (!menuItem(menu, found, now) || now.id != it.id) return "err '" + path + "' changed while looking it up";
        if (now.state & (MF_GRAYED | MF_DISABLED)) return "err '" + path + "' is disabled";
        gpost(w, WM_COMMAND, MAKEWPARAM(now.id, 0), 0);
        return "id=" + std::to_string(now.id);
    }
    return "err empty path";
}

std::string doType(const std::wstring& text)
{
    HKL hkl = targetLayout();
    for (wchar_t c : text) {
        if (c == L'\r') continue;
        if (c == L'\n') { tap(VK_RETURN, 4, 6); continue; }
        if (c == L'\t') { tap(VK_TAB, 4, 6); continue; }
        SHORT s = VkKeyScanExW(c, hkl);
        if (s == -1 || ((s >> 8) & 6)) {   // not on the keyboard, or needs Ctrl/Alt (AltGr): post the character itself
            if (HWND t = keyTarget()) gpost(t, WM_CHAR, (WPARAM)c, 1 | kKeyMark);
            pause(6);
            continue;
        }
        bool sh = (s & 0x100) != 0 && !isDown(VK_SHIFT);   // Shift held by keydown stays down
        int vk = s & 0xFF;
        if (sh) keyEvent(VK_SHIFT, true);
        tap(vk, 4, 0);
        if (sh) keyEvent(VK_SHIFT, false);
        pause(6);
    }
    return "ok";
}

} // namespace vc
