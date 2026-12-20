// SPDX-License-Identifier: GPL-3.0-only
// see LICENSE (additional term on the name)
// The real foreground, the human and the test seam. Everything here observes the REAL desktop; nothing
// here posts input to the app except the drain's sentinel.
//
//  * history      the fg thread keeps the foreign foreground windows since DLL load, in every state
//  * give-back    chooseGiveBack() (pure) orders the candidates, giveBack() tries them and VERIFIES with a fresh read of the
//                 real foreground (SetForegroundWindow returning TRUE is not success)
//  * human        (a) real button down over an own window at the foreground event, (b) the input filter retrieves a real
//                 (hardware) button-down for an own window, (c) evidence tied to a taskbar / task-switcher switch (see classifyHuman:
//                 the switch keys, a real click on the taskbar / thumbnail, the previous foreground being the taskbar / switcher;
//                 never "some input happened recently"). Any of them while virt -> Draining(human) -> AutoDetached, no give-back.
//  * input filter WH_GETMESSAGE thread hooks on every own GUI thread (top-level or child windows): real (hardware) mouse / key
//                 messages are discarded while virt; the drain sentinel is seen here. Real vs posted is told by
//                 GetCurrentInputMessageSource. Fail closed: attach is refused while an own GUI thread has none, gpost never posts to a
//                 thread without one, and a thread that gets none while attached ends the session (filterMissing, below).
#include <algorithm>
#include <ctime>
#include "state.h"

namespace vc {

// ---- test seam (env VCURSOR_TEST=1 only) ------------------------------------------------------------------
// `_sim` feeds the guard and the classifier with a fake real desktop, so the tests never touch the real foreground:
// fg= btn= over= alt= lastinput= fail= (give-backs to these windows fail) fire=1 (run the foreground event for fg) clear=1
struct Sim {
    bool fgSet = false; HWND fg = nullptr;
    int btn = 0;                       // a real button is down
    int over = 0;                      // where the real cursor is: 0 none, 1 own window, 2 foreign, 3 taskbar
    int alt = 0;                       // the switch keys (Alt+Tab, Win) really down
    long long lastInputAgoMs = -1;     // real input on an own window this long ago (-1: use the real record)
    std::string cls;                   // class name the history records for foreign foreground windows ("" : the real one)
    long long inputAgoMs = -1;         // real input of any kind this long ago (-1: none); the classifier does not use it, kept for the tests
    long long clickAgoMs = -1;         // a real button press landed on the taskbar / switcher / thumbnail this long ago (-1: none)
    long long swKeyAgoMs = -1;         // the switch keys were down this long ago (-1: none)
    HWND lateFg = nullptr;             // becomes the real foreground right after the next attach changed the state (the attach / foreground race)
    bool failAll = false;              // every give-back fails (the attach re-check ends in Contested)
    int fgNullReads = 0;               // transient NULL reads returned by realFgNow() after a simulated give-back before settling
    int fgNullMs = 0;                  // real-clock NULL duration (ms) after simulated give-back (>0: settles after ms, <0: stays NULL)
    ULONGLONG fgSettleTick = 0;        // GetTickCount64() deadline when fgPending settles (when fgNullMs > 0)
    bool fgRealWait = false;           // run the real GetTickCount64() + Sleep() loop inside giveBackNow even in _sim mode
    HWND fgPending = nullptr;          // target window waiting to settle after fgNullReads / fgNullMs
    int fgLateNullAfter = 0;           // countdown of own realFgNow() reads before a late NULL transition begins (test seam)
    HWND fgLateNullTarget = nullptr;   // target window that late NULL settles to
    std::vector<HWND> failFor;         // SetForegroundWindow to these leaves fg unchanged
    std::vector<HWND> calls;           // give-backs attempted
};
static std::mutex& simMtx() { static std::mutex& m = *new std::mutex; return m; }
static Sim& sim() { static Sim& s = *new Sim; return s; }
bool testSeamOn() { static int on = -1; if (on < 0) { wchar_t b[8]; on = GetEnvironmentVariableW(L"VCURSOR_TEST", b, 8) && b[0] == L'1'; } return on == 1; }
static Sim simCopy() { std::lock_guard<std::mutex> l(simMtx()); return sim(); }
HWND simFg(bool* set)
{
    std::lock_guard<std::mutex> l(simMtx());
    *set = sim().fgSet;
    if (sim().fgSet && sim().fgPending) {
        if (sim().fgNullMs < 0) return nullptr;
        if (sim().fgNullMs > 0) {
            if (GetTickCount64() < sim().fgSettleTick) return nullptr;
            sim().fg = sim().fgPending;
            sim().fgPending = nullptr;
            return sim().fg;
        }
        if (sim().fgNullReads > 0) { --sim().fgNullReads; return nullptr; }
        sim().fg = sim().fgPending;
        sim().fgPending = nullptr;
    }
    if (sim().fgSet && !sim().fgPending && sim().fgLateNullAfter > 0 && sim().fgLateNullTarget) {
        if (--sim().fgLateNullAfter == 0) {
            sim().fg = nullptr;
            sim().fgPending = sim().fgLateNullTarget;
            sim().fgLateNullTarget = nullptr;
            sim().fgNullReads = 1;
            return nullptr;
        }
    }
    return sim().fg;
}
static HWND realFgNow() { bool set; HWND f = simFg(&set); return set ? f : realForeground(); }
static BOOL doSetForeground(HWND h)
{
    bool simmed;
    { std::lock_guard<std::mutex> l(simMtx()); simmed = sim().fgSet; }
    if (!simmed) return realSetForeground(h);
    std::lock_guard<std::mutex> l(simMtx());
    sim().calls.push_back(h);
    if (!sim().failAll && std::find(sim().failFor.begin(), sim().failFor.end(), h) == sim().failFor.end()) {
        if (sim().fgNullMs < 0) { sim().fg = nullptr; sim().fgPending = h; sim().fgSettleTick = 0; }
        else if (sim().fgNullMs > 0) { sim().fg = nullptr; sim().fgPending = h; sim().fgSettleTick = GetTickCount64() + (ULONGLONG)sim().fgNullMs; }
        else if (sim().fgNullReads > 0) { sim().fg = nullptr; sim().fgPending = h; }
        else { sim().fg = h; sim().fgPending = nullptr; }
    }
    return TRUE;
}

std::string simCommand(const std::vector<std::pair<std::string, std::string>>& kv)
{
    bool fire = false; HWND fireFg = nullptr; int rep = 1;
    {
        std::lock_guard<std::mutex> l(simMtx());
        Sim& s = sim();
        for (auto& e : kv) if (e.first == "clear") s = Sim();   // first, whatever the key order of the map
        for (auto& e : kv) {
            const std::string& k = e.first; const std::string& v = e.second;
            if (k == "clear") continue;
            else if (k == "fg") { s.fgSet = true; s.fg = (v == "none") ? nullptr : (HWND)(uintptr_t)strtoull(v.c_str(), nullptr, 16); s.fgPending = nullptr; }
            else if (k == "fgdelay") s.fgNullReads = std::max(0, atoi(v.c_str()));
            else if (k == "fgdelayms") { s.fgNullMs = atoi(v.c_str()); if (s.fgNullMs != 0) s.fgRealWait = true; }
            else if (k == "fgrealwait") s.fgRealWait = (v == "1");
            else if (k == "fglatenull") s.fgLateNullAfter = std::max(0, atoi(v.c_str()));
            else if (k == "fglatenullto") s.fgLateNullTarget = (HWND)(uintptr_t)strtoull(v.c_str(), nullptr, 16);
            else if (k == "btn") s.btn = (v == "L" || v == "R" || v == "1") ? 1 : 0;
            else if (k == "over") s.over = v == "own" ? 1 : v == "foreign" ? 2 : v == "taskbar" ? 3 : 0;
            else if (k == "alt") s.alt = v == "1";
            else if (k == "lastinput") s.lastInputAgoMs = atoll(v.c_str());
            else if (k == "inputago") s.inputAgoMs = atoll(v.c_str());
            else if (k == "clickago") s.clickAgoMs = atoll(v.c_str());
            else if (k == "swago") s.swKeyAgoMs = atoll(v.c_str());
            else if (k == "cls") s.cls = v == "none" ? "" : v;
            else if (k == "latefg") s.lateFg = (HWND)(uintptr_t)strtoull(v.c_str(), nullptr, 16);
            else if (k == "failall") s.failAll = v == "1";
            else if (k == "fail") s.failFor.push_back((HWND)(uintptr_t)strtoull(v.c_str(), nullptr, 16));
            else if (k == "fire") fire = v == "1";
            else if (k == "repeat") rep = std::max(1, atoi(v.c_str()));
            else if (k == "clipgapcmd") testSetClipGapSends(v);
            else if (k == "filterfail") testSetFilterFail(v == "1");
            else if (k == "filterhold") testSetFilterHold(v == "1");
        }
        fireFg = s.fg;
    }
    if (fire)
        for (int i = 0; i < rep; ++i) {   // repeat: the window takes the foreground again each time (a give-back put sim.fg elsewhere)
            { std::lock_guard<std::mutex> l(simMtx()); sim().fg = fireFg; }
            guardOnForeground(fireFg);
        }
    Sim s = simCopy();
    char b[160];
    snprintf(b, sizeof b, "fg=%p giveback-calls=%zu last=%p", s.fg, s.calls.size(), s.calls.empty() ? nullptr : s.calls.back());
    return b;
}

// ---- real input state (sim-aware) -------------------------------------------------------------------------
static std::atomic<ULONGLONG> g_lastRealOwnInput{0};   // GetTickCount64 of the last hardware input retrieved by an own thread

// where the REAL cursor is (0 unknown, 1 over an own window, 2 over a foreign one, 3 over the taskbar), and whether a real button is down
static bool realButtonDownOverOwn(int* where)
{
    Sim s = simCopy();
    if (s.fgSet) { *where = s.over; return s.btn != 0; }   // a fake desktop: the real input state is not consulted at all
    bool down = realKeyDown(VK_LBUTTON) || realKeyDown(VK_RBUTTON) || realKeyDown(VK_MBUTTON);
    *where = 0;
    POINT p{};
    if (!realCursorPos(&p)) return down;
    HWND w = realWindowFromPoint(p);
    if (!w) return down;
    HWND r = GetAncestor(w, GA_ROOT);
    wchar_t cls[64] = L"";
    GetClassNameW(r, cls, 64);
    if (isOwnWindow(r)) *where = 1;
    else if (!wcscmp(cls, L"Shell_TrayWnd") || !wcscmp(cls, L"Shell_SecondaryTrayWnd")) *where = 3;
    else *where = 2;
    return down;
}

static long long inputAgoMs()   // real input of any kind (GetLastInputInfo), -1: unknown. For the log only.
{
    Sim s = simCopy();
    if (s.fgSet) return s.inputAgoMs;
    return realLastInputAgoMs();
}

// the taskbar acts on button UP and Alt+Tab on Alt UP, and the foreground event is asynchronous: when it arrives the button or
// key is usually up again. The worker looks at the real state every tick (reads only) and remembers the last time the switch keys
// were down and the last time a real button was down over the taskbar / task switcher / a taskbar thumbnail.
static std::atomic<ULONGLONG> g_swKeyTick{0}, g_shellClickTick{0};
static bool shellRootClass(const wchar_t* c);

void guardPollRealInput()
{
    if (!virt() || simCopy().fgSet) return;
    ULONGLONG now = GetTickCount64();
    bool win = realKeyDown(VK_LWIN) || realKeyDown(VK_RWIN);
    if (win || (realKeyDown(VK_MENU) && realKeyDown(VK_TAB))) g_swKeyTick = now;
    if (!(realKeyDown(VK_LBUTTON) || realKeyDown(VK_RBUTTON) || realKeyDown(VK_MBUTTON))) return;
    POINT p{};
    if (!realCursorPos(&p)) return;
    HWND w = realWindowFromPoint(p);
    if (!w) return;
    wchar_t cls[96] = L"";
    GetClassNameW(GetAncestor(w, GA_ROOT), cls, 96);
    if (shellRootClass(cls)) g_shellClickTick = now;
}

static long long agoMs(const std::atomic<ULONGLONG>& t) { ULONGLONG v = t.load(); return v ? (long long)(GetTickCount64() - v) : -1; }

static std::string classOf(HWND h)
{
    Sim s = simCopy();
    if (s.fgSet && !s.cls.empty()) return s.cls;
    wchar_t c[96] = L"";
    if (h) GetClassNameW(h, c, 96);
    char b[200];
    WideCharToMultiByte(CP_UTF8, 0, c, -1, b, sizeof b, nullptr, nullptr);
    return b;
}

// Windows the shell / task switcher puts in the foreground on the way to the app the human picked
static bool isShellSwitchClass(const std::string& c)
{
    static const char* k[] = { "Shell_TrayWnd", "Shell_SecondaryTrayWnd", "MultitaskingViewFrame", "XamlExplorerHostIslandWindow", "TaskSwitcherWnd",
                               "TopLevelWindowForOverflowXamlIsland", "ForegroundStaging", "TaskListThumbnailWnd", "TaskListOverlayWnd" };
    for (auto n : k) if (c == n) return true;
    return false;
}
static bool shellRootClass(const wchar_t* c)
{
    char b[200];
    WideCharToMultiByte(CP_UTF8, 0, c, -1, b, sizeof b, nullptr, nullptr);
    return isShellSwitchClass(b);
}

// The human, pure. 0: nothing, 1: signal a (a real button is down over the app), 3: signal c (a taskbar / task-switcher switch).
// The taskbar acts on button UP and Alt+Tab on Alt UP, and the foreground event is asynchronous: by the time it arrives the key or
// button is usually up again. Signal c therefore needs evidence tied to a SWITCH, never "some input happened recently"
// (a cursor resting over the taskbar while he types elsewhere, and the app activating itself, is not him):
//   * the switch keys (Alt+Tab, Win) are down now or were <= 600 ms ago (a fast Alt+Tab shows no switcher UI; Win+digit),
//   * a real button is down on the taskbar now, or a real button press landed on the taskbar / switcher / a thumbnail <= 800 ms ago,
//   * the window that had the foreground just before was the taskbar / task switcher (<= 1.5 s ago).
// -1 = no such evidence.
struct HumanIn { bool down; int where; bool altWinTab; long long clickAgoMs; long long swKeyAgoMs; std::string prevCls; long long prevAgoMs; };
static int classifyHuman(const HumanIn& i)
{
    if (i.down && i.where == 1) return 1;
    if (i.altWinTab) return 3;
    if (i.down && i.where == 3) return 3;
    if (i.clickAgoMs >= 0 && i.clickAgoMs <= 800) return 3;
    if (i.swKeyAgoMs >= 0 && i.swKeyAgoMs <= 600) return 3;
    if (isShellSwitchClass(i.prevCls) && i.prevAgoMs >= 0 && i.prevAgoMs <= 1500) return 3;
    return 0;
}

// message origin (GetCurrentInputMessageSource): only IMO_UNAVAILABLE is something we posted ourselves; hardware, injected (another
// process's SendInput, a key remapper, remote control) and system input are all the real desktop's
static bool isRealOrigin(int originId) { return originId != IMO_UNAVAILABLE; }

static bool altWinTabDown()
{
    Sim s = simCopy();
    if (s.fgSet) return s.alt != 0;
    if (s.alt) return true;
    return realKeyDown(VK_LWIN) || realKeyDown(VK_RWIN) || (realKeyDown(VK_MENU) && realKeyDown(VK_TAB));
}

// ---- give-back candidates (pure, unit tested) -------------------------------------------------------------
bool eligible(const WinInfo& w)
{
    return w.exists && w.visible && !w.iconic && !w.cloaked && !w.own && !w.noactivate && (!w.tool || w.appwindow);
}

// history: foreign foreground windows, oldest first, the last one is the window that had the foreground just before this
// activation. zlist: top-level windows in Z order, topmost first. Returns up to three distinct candidates in order:
//   1. newest history (if eligible) — the exact window the owner was just using,
//   2. topmost eligible in Z order — already visually on top, so giving it foreground never raises a buried window,
//   3. shell — tried before older history so a failed newest/Z-top never raises a buried older window above the owner's layout,
//   4. older eligible history (newest-first, only if < 3 candidates yet, e.g. when no shell or shell failed).
std::vector<uintptr_t> chooseGiveBack(const std::vector<WinInfo>& history, const std::vector<WinInfo>& zlist, uintptr_t shell)
{
    std::vector<uintptr_t> out;
    auto has = [&](uintptr_t h) { return std::find(out.begin(), out.end(), h) != out.end(); };
    auto add = [&](uintptr_t h) { if (h && !has(h) && out.size() < 3) out.push_back(h); };
    if (!history.empty() && eligible(history.back())) add(history.back().h);
    for (auto& w : zlist) if (eligible(w)) { add(w.h); break; }
    if (shell) add(shell);
    if (out.size() < 3 && history.size() > 1) {
        for (size_t i = history.size() - 1; i-- > 0;)
            if (eligible(history[i]) && !has(history[i].h)) { add(history[i].h); break; }
    }
    return out;
}

static std::string unitTests()
{
    int ok = 0, n = 0; std::string fails;
    auto W = [](uintptr_t h, bool ex = true, bool vis = true, bool ico = false, bool clk = false, bool own = false, bool na = false, bool tool = false, bool app = false) {
        return WinInfo{ h, ex, vis, ico, clk, own, na, tool, app };
    };
    auto check = [&](const char* name, std::vector<uintptr_t> got, std::vector<uintptr_t> want) {
        ++n; if (got == want) ++ok; else { fails += std::string(" FAIL:") + name; }
    };
    check("previous is eligible", chooseGiveBack({ W(1) }, { W(2), W(3) }, 9), { 1, 2, 9 });
    check("previous destroyed -> topmost", chooseGiveBack({ W(1, false) }, { W(2), W(3) }, 9), { 2, 9 });
    check("previous hidden", chooseGiveBack({ W(1, true, false) }, { W(2) }, 9), { 2, 9 });
    check("previous iconic", chooseGiveBack({ W(1, true, true, true) }, { W(2) }, 9), { 2, 9 });
    check("previous cloaked (other desktop)", chooseGiveBack({ W(1, true, true, false, true) }, { W(2) }, 9), { 2, 9 });
    check("previous is ours", chooseGiveBack({ W(1, true, true, false, false, true) }, { W(2) }, 9), { 2, 9 });
    check("previous no-activate", chooseGiveBack({ W(1, true, true, false, false, false, true) }, { W(2) }, 9), { 2, 9 });
    check("previous tool window", chooseGiveBack({ W(1, true, true, false, false, false, false, true) }, { W(2) }, 9), { 2, 9 });
    check("previous tool window with APPWINDOW", chooseGiveBack({ W(1, true, true, false, false, false, false, true, true) }, { W(2) }, 9), { 1, 2, 9 });
    check("z list skips own/hidden/iconic", chooseGiveBack({}, { W(4, true, true, false, false, true), W(5, true, false), W(6, true, true, true), W(7) }, 9), { 7, 9 });
    check("nothing eligible -> shell", chooseGiveBack({ W(1, false) }, { W(4, true, true, false, false, true) }, 9), { 9 });
    check("previous equals topmost: no duplicate", chooseGiveBack({ W(2) }, { W(2), W(3) }, 9), { 2, 9 });
    check("newest history == z-top -> shell before older history", chooseGiveBack({ W(10), W(2) }, { W(2), W(3) }, 9), { 2, 9, 10 });
    check("newest history closed -> z-top, then shell before older history", chooseGiveBack({ W(10), W(11, false) }, { W(2) }, 9), { 2, 9, 10 });
    check("newest history hidden -> z-top, then shell before older history", chooseGiveBack({ W(10), W(11, true, false) }, { W(2) }, 9), { 2, 9, 10 });
    check("newest history closed, z-top equals middle history -> dedupes, shell before older history", chooseGiveBack({ W(10), W(2), W(11, false) }, { W(2) }, 9), { 2, 9, 10 });
    check("newest history closed, no eligible z-top -> shell before older history", chooseGiveBack({ W(10), W(11, false) }, { W(4, true, true, false, false, true) }, 9), { 9, 10 });
    check("newest history closed, no eligible z-top, no shell -> older history", chooseGiveBack({ W(10), W(11, false) }, { W(4, true, true, false, false, true) }, 0), { 10 });
    auto cls = [&](const char* name, int got, int want) { ++n; if (got == want) ++ok; else fails += std::string(" FAIL:") + name; };
    cls("a: button down over the app", classifyHuman({ true, 1, false, -1, -1, "", -1 }), 1);
    cls("c: alt/win/tab down", classifyHuman({ false, 0, true, -1, -1, "", -1 }), 3);
    cls("c: taskbar button down", classifyHuman({ true, 3, false, -1, -1, "", -1 }), 3);
    cls("c: a real click landed on the taskbar 200 ms ago, button already up", classifyHuman({ false, 3, false, 200, -1, "", -1 }), 3);
    cls("c: a real click landed on a taskbar thumbnail 500 ms ago", classifyHuman({ false, 2, false, 500, -1, "", -1 }), 3);
    cls("not c: the click on the taskbar was 5 s ago", classifyHuman({ false, 3, false, 5000, -1, "", -1 }), 0);
    cls("c: fast Alt+Tab (no switcher UI), keys up 150 ms ago", classifyHuman({ false, 2, false, -1, 150, "Chrome_WidgetWin_1", 90 }), 3);
    cls("c: Win+digit, Win up 300 ms ago", classifyHuman({ false, 0, false, -1, 300, "", -1 }), 3);
    cls("not c: the switch keys were up 3 s ago", classifyHuman({ false, 0, false, -1, 3000, "", -1 }), 0);
    cls("c: previous foreground was the task switcher", classifyHuman({ false, 2, false, -1, -1, "XamlExplorerHostIslandWindow", 400 }), 3);
    cls("c: previous foreground was the taskbar", classifyHuman({ false, 0, false, -1, -1, "Shell_TrayWnd", 200 }), 3);
    cls("not c: previous was the taskbar 5 s ago", classifyHuman({ false, 0, false, -1, -1, "Shell_TrayWnd", 5000 }), 0);
    cls("not human: previous was an ordinary window", classifyHuman({ false, 0, false, -1, -1, "Chrome_WidgetWin_1", 100 }), 0);
    cls("false positive: cursor rests on the taskbar, typing elsewhere (no click, no switch keys), app activates itself", classifyHuman({ false, 3, false, -1, -1, "Chrome_WidgetWin_1", 100 }), 0);
    cls("false positive: same, previous foreground unknown", classifyHuman({ false, 3, false, -1, -1, "", -1 }), 0);
    cls("a: button down over the app wins over the switch evidence", classifyHuman({ true, 1, false, 100, 100, "Shell_TrayWnd", 100 }), 1);
    cls("origin: our own post is not real", isRealOrigin(IMO_UNAVAILABLE) ? 1 : 0, 0);
    cls("origin: hardware is real", isRealOrigin(IMO_HARDWARE) ? 1 : 0, 1);
    cls("origin: injected is real", isRealOrigin(IMO_INJECTED) ? 1 : 0, 1);
    cls("origin: system is real", isRealOrigin(IMO_SYSTEM) ? 1 : 0, 1);
    return "unit " + std::to_string(ok) + "/" + std::to_string(n) + fails;
}
std::string runUnitTests() { return unitTests(); }

// ---- window description (real) ---------------------------------------------------------------------------
static HMODULE dwmapi() { static HMODULE m = LoadLibraryW(L"dwmapi.dll"); return m; }
static bool cloaked(HWND h)
{
    typedef HRESULT(WINAPI * Fn)(HWND, DWORD, PVOID, DWORD);
    static Fn f = dwmapi() ? (Fn)GetProcAddress(dwmapi(), "DwmGetWindowAttribute") : nullptr;
    DWORD c = 0;
    return f && SUCCEEDED(f(h, 14 /*DWMWA_CLOAKED*/, &c, sizeof c)) && c != 0;
}

WinInfo describe(HWND h)
{
    WinInfo w{ (uintptr_t)h, false, false, false, false, false, false, false, false };
    if (!h || !IsWindow(h)) return w;
    LONG_PTR ex = GetWindowLongPtrW(h, GWL_EXSTYLE);
    w.exists = true; w.visible = IsWindowVisible(h) != 0; w.iconic = IsIconic(h) != 0; w.cloaked = cloaked(h);
    w.own = isOwnWindow(h);
    w.noactivate = (ex & WS_EX_NOACTIVATE) != 0; w.tool = (ex & WS_EX_TOOLWINDOW) != 0; w.appwindow = (ex & WS_EX_APPWINDOW) != 0;
    return w;
}

static BOOL CALLBACK enumZ(HWND h, LPARAM l) { ((std::vector<WinInfo>*)l)->push_back(describe(h)); return TRUE; }

// ---- history + give-back ----------------------------------------------------------------------------------
static std::mutex& gMtx() { static std::mutex& m = *new std::mutex; return m; }
struct HEnt { HWND h; ULONGLONG tick; std::string cls; };
static std::vector<HEnt>& history() { static std::vector<HEnt>& h = *new std::vector<HEnt>; return h; }
static ULONGLONG g_floodStart = 0; static int g_floodCount = 0;    // per generation: reset by guardNewGen()
static uint64_t g_floodGen = 0;

void guardNewGen(uint64_t gen)
{
    std::lock_guard<std::mutex> l(gMtx());
    g_floodGen = gen; g_floodStart = 0; g_floodCount = 0;
    g_fgRestored = 0; g_fgRestoreFailed = 0; g_fgUnresolved = 0;
}

enum class GiveBackOutcome { Restored, Unresolved, Failed };

static GiveBackOutcome giveBackNow(uint64_t gen, const std::vector<HEnt>& hist)
{
    std::vector<WinInfo> hi, z;
    hi.reserve(hist.size());
    for (auto& e : hist) hi.push_back(describe(e.h));
    EnumWindows(enumZ, (LPARAM)&z);
    auto cands = chooseGiveBack(hi, z, (uintptr_t)GetShellWindow());
    Sim sm = simCopy();
    const bool fastSim = sm.fgSet && !sm.fgRealWait;
    for (uintptr_t c : cands) {
        HWND cur = realFgNow();
        if (cur && !isOwnWindow(cur)) {
            DWORD pid = 0; GetWindowThreadProcessId(cur, &pid);
            logf("give-back gen=%llu: realFg already foreign %p pid=%lu -> ok", (unsigned long long)gen, cur, pid);
            return GiveBackOutcome::Restored;
        }
        if (!cur) {
            // realFg is NULL (a previous candidate's activation may have started late).
            // Re-read briefly without calling SetForegroundWindow on another candidate so we do not displace it.
            ULONGLONG nt0 = GetTickCount64();
            if (fastSim) {
                for (int i = 0; i < 20 && !cur; ++i) cur = realFgNow();
            } else {
                ULONGLONG graceEnd = nt0 + 400;
                while (!cur && GetTickCount64() < graceEnd) {
                    Sleep(10);
                    cur = realFgNow();
                }
            }
            if (cur && !isOwnWindow(cur)) {
                DWORD pid = 0; GetWindowThreadProcessId(cur, &pid);
                logf("give-back gen=%llu: realFg settled foreign %p pid=%lu before next candidate -> ok", (unsigned long long)gen, cur, pid);
                return GiveBackOutcome::Restored;
            }
            if (!cur) {
                logf("give-back gen=%llu: realFg still NULL before next candidate after %llums (not own) -> unresolved",
                     (unsigned long long)gen, (unsigned long long)(GetTickCount64() - nt0));
                return GiveBackOutcome::Unresolved;
            }
        }
        HWND h = (HWND)c;
        ULONGLONG t0 = GetTickCount64();
        BOOL r = doSetForeground(h);
        HWND after = realFgNow();
        // Cross-process SetForegroundWindow transiently clears GetForegroundWindow() to NULL while the target thread
        // processes activation (8-11 ms on normal apps, ~100 ms on a large DAW). Use a GetTickCount64() time deadline
        // rather than a Sleep loop count (which varies with system timer resolution).
        if (fastSim) {
            for (int i = 0; i < 20 && (!after || isOwnWindow(after)); ++i) after = realFgNow();
        } else {
            const ULONGLONG primaryBudgetMs = (r || !after) ? 400 : 40;
            const ULONGLONG graceBudgetMs = 400;
            ULONGLONG primaryEnd = t0 + primaryBudgetMs;
            while (!after || isOwnWindow(after)) {
                if (GetTickCount64() >= primaryEnd) break;
                Sleep(10);
                after = realFgNow();
            }
            if (!after) {
                // Activation is still in flight (realFg == NULL): do not call SetForegroundWindow on further candidates
                // (which could displace the owner's activating window or focus the desktop); keep re-reading briefly.
                ULONGLONG graceEnd = GetTickCount64() + graceBudgetMs;
                while (!after) {
                    if (GetTickCount64() >= graceEnd) break;
                    Sleep(10);
                    after = realFgNow();
                }
            }
        }
        ULONGLONG dt = GetTickCount64() - t0;
        if (after && !isOwnWindow(after)) {
            DWORD pid = 0; GetWindowThreadProcessId(after, &pid);
            logf("give-back gen=%llu to %p: SetForegroundWindow=%d, realFg now %p pid=%lu (%llums) -> ok",
                 (unsigned long long)gen, h, (int)r, after, pid, (unsigned long long)dt);
            return GiveBackOutcome::Restored;
        }
        if (!after) {
            // Foreground is NULL (not our window): do not try further candidates or enter contested,
            // but report unresolved rather than ok / fg-restored.
            logf("give-back gen=%llu to %p: SetForegroundWindow=%d, realFg still NULL after %llums (not own) -> unresolved",
                 (unsigned long long)gen, h, (int)r, (unsigned long long)dt);
            return GiveBackOutcome::Unresolved;
        }
        DWORD pid = 0; GetWindowThreadProcessId(after, &pid);
        logf("give-back gen=%llu to %p: SetForegroundWindow=%d, realFg now %p pid=%lu (%llums) -> FAILED",
             (unsigned long long)gen, h, (int)r, after, pid, (unsigned long long)dt);
    }
    return GiveBackOutcome::Failed;
}

// The fg thread (WinEvent EVENT_SYSTEM_FOREGROUND): history in every state, give-back only while attached.
static std::atomic<bool> g_restoring{false};   // a give-back is running (the fg thread and the attach re-check on a connection thread can both get here)
static std::atomic<bool> g_fgMissed{false};    // an own window took the foreground while one was running: looked at again when it is done

void guardOnForeground(HWND h)
{
    if (!h) return;
    bool own = isOwnWindow(h);
    std::vector<HEnt> hist;
    std::string cls = own ? "" : classOf(h);
    {
        std::lock_guard<std::mutex> l(gMtx());
        auto& H = history();
        hist = H;                                           // "just before this activation" = the state BEFORE this event
        if (!own && (H.empty() || H.back().h != h)) { H.push_back(HEnt{ h, GetTickCount64(), cls }); if (H.size() > 16) H.erase(H.begin()); }
    }
    if (!own) return;
    if (g_restoring.load()) { g_fgMissed = true; return; }
    uint64_t w = g_sess.load();
    St st = sessSt(w); Rs rs = sessRs(w);
    bool give = st == ST_ATTACHED || st == ST_CONTESTED || (st == ST_DRAINING && rs != RS_HUMAN);
    if (!give) return;                                      // never in Detached / AutoDetached / Shutdown / human drain
    {   // classify before touching anything, also while Contested (the human must be able to end a fight)
        int where = 0;
        bool down = realButtonDownOverOwn(&where);
        Sim sm = simCopy();
        HumanIn in{ down, where, altWinTabDown(), sm.fgSet ? sm.clickAgoMs : agoMs(g_shellClickTick), sm.fgSet ? sm.swKeyAgoMs : agoMs(g_swKeyTick),
                    hist.empty() ? "" : hist.back().cls, hist.empty() ? -1 : (long long)(GetTickCount64() - hist.back().tick) };
        int sig = classifyHuman(in);
        if (sig == 1) { requestDrain(RS_HUMAN, "auto-detach signal=a (a real button is down over an own window)"); return; }
        if (sig == 3) {
            logf("auto-detach signal=c details: down=%d where=%d alt=%d clickAgo=%lld swKeyAgo=%lld prev='%s' prevAgo=%lld", (int)in.down, in.where, (int)in.altWinTab, in.clickAgoMs, in.swKeyAgoMs, in.prevCls.c_str(), in.prevAgoMs);
            requestDrain(RS_HUMAN, "auto-detach signal=c (Alt/Win/Tab, the taskbar or the task switcher)");
            return;
        }
    }
    uint64_t gen = sessGen(w);
    {   // flood -> Contested (still virtual, commands refused, give-backs continue)
        std::lock_guard<std::mutex> l(gMtx());
        ULONGLONG now = GetTickCount64();
        if (gen != g_floodGen) { g_floodGen = gen; g_floodStart = 0; g_floodCount = 0; }
        if (now - g_floodStart > 3000) { g_floodStart = now; g_floodCount = 0; }
        if (++g_floodCount > 25 && st == ST_ATTACHED) {
            uint64_t exp = w;
            if (casSess(exp, packSess(ST_CONTESTED, RS_FLOOD, gen))) logf("contested: more than 25 give-backs in 3 s (gen %llu)", (unsigned long long)gen);
        }
    }
    if (g_restoring.exchange(true)) return;   // the other caller is already giving it back
    HWND curFg = realFgNow();
    if (curFg && !isOwnWindow(curFg)) {
        g_restoring = false;
        logf("guard: own window %p foreground event arrived after realFg already moved to foreign %p (gen %llu)", h, curFg, (unsigned long long)gen);
        if (g_fgMissed.exchange(false)) {
            HWND f = realFgNow();
            if (f && isOwnWindow(f)) guardOnForeground(f);
        }
        return;
    }
    GiveBackOutcome res = giveBackNow(gen, hist);
    g_restoring = false;
    if (res == GiveBackOutcome::Restored) {
        ++g_fgRestored;
    } else if (res == GiveBackOutcome::Unresolved) {
        ++g_fgUnresolved;
    } else {
        ++g_fgRestoreFailed;
        uint64_t exp = g_sess.load();
        if (sessSt(exp) == ST_ATTACHED && casSess(exp, packSess(ST_CONTESTED, RS_FLOOD, gen))) logf("contested: give-back failed (gen %llu)", (unsigned long long)gen);
    }
    if (g_fgMissed.exchange(false)) {   // the app took the foreground again meanwhile (the event was not handled): handle what is true now
        HWND f = realFgNow();
        if (f && isOwnWindow(f)) guardOnForeground(f);
    }
}

// the state just became Attached; hooks answered virtually while the window may already own the real foreground with no new
// event coming (the event arrived while we were still Detached and was ignored). Look again and treat it like the event.
void guardRecheckAfterAttach()
{
    HWND late = nullptr;
    { std::lock_guard<std::mutex> l(simMtx()); late = sim().lateFg; sim().lateFg = nullptr; if (late) { sim().fgSet = true; sim().fg = late; } }
    HWND fg = realFgNow();
    if (fg && isOwnWindow(fg)) { logf("attach: the app already owns the real foreground (%p): handling it as a foreground event", fg); guardOnForeground(fg); }
}

// ---- attach gate ---------------------------------------------------------------------------------
// "" = may attach. handback: give the foreground back first (not when the human used the app a moment ago).
std::string attachGate(bool handback)
{
    uint64_t w = g_sess.load();
    St st = sessSt(w);
    HWND fg = realFgNow();
    bool fgOwn = fg && isOwnWindow(fg);
    Sim s = simCopy();
    ULONGLONG now = GetTickCount64();
    long long agoMs = s.lastInputAgoMs >= 0 ? s.lastInputAgoMs : (g_lastRealOwnInput.load() ? (long long)(now - g_lastRealOwnInput.load()) : -1);
    bool humanRecent = agoMs >= 0 && agoMs <= 30000;
    if (st == ST_AUTO && (fgOwn || humanRecent))   // the human used the app: only an explicit attach resumes
        return std::string("auto-detached: the human used the app and it ") + (fgOwn ? "still has the real foreground" : "had real input less than 30 s ago") + " (attach refused)";
    if (fgOwn) {                                     // the app has the real foreground
        if (!handback || humanRecent) return "target has the real foreground" + std::string(handback ? " (real input on it < 30 s ago: not handing back)" : " (attach with handback=1 to give it back first)");
        std::vector<HEnt> hist; { std::lock_guard<std::mutex> l(gMtx()); hist = history(); }
        if (giveBackNow(sessGen(w), hist) == GiveBackOutcome::Failed) return "target has the real foreground and handing it back failed";
        HWND f2 = realFgNow();
        if (f2 && isOwnWindow(f2)) return "target has the real foreground and handing it back failed";
    }
    return "";
}

// ---- input filter + drain sentinel -------------------------------------------------------------------
UINT g_drainMsg = 0;
static UINT g_syncMsg = 0;
static std::mutex& hkMtx() { static std::mutex& m = *new std::mutex; return m; }
// One entry per thread that has the filter (hkMtx). th: a SYNCHRONIZE handle to that very thread, opened while a window tied it to the
// thread id: an entry whose handle is signalled is a dead thread, whatever thread carries the same id now (ids are reused; while we hold
// the handle the id cannot be). hk nullptr: being installed right now (by the worker, or by the thread itself).
struct FilterEnt { DWORD tid; HANDLE th; HHOOK hk; HHOOK hkRet; };
static std::vector<FilterEnt>& hooksByThread() { static auto& v = *new std::vector<FilterEnt>; return v; }
static bool ended(HANDLE th) { return !th || WaitForSingleObject(th, 0) == WAIT_OBJECT_0; }
std::atomic<unsigned> g_srcHw{0}, g_srcInj{0}, g_srcPosted{0}, g_srcFail{0}, g_discarded{0}, g_srcSys{0};

static bool isMouseOrKey(UINT m) { return (m >= WM_MOUSEFIRST && m <= WM_MOUSELAST) || (m >= WM_NCMOUSEMOVE && m <= 0xAD) || (m >= WM_KEYFIRST && m <= WM_UNICHAR); }
// a button going down, as a first click or the second click of a double click, client or non-client, every button
static bool isButtonDown(UINT m)
{
    switch (m) {
    case WM_LBUTTONDOWN: case WM_RBUTTONDOWN: case WM_MBUTTONDOWN: case WM_XBUTTONDOWN:
    case WM_LBUTTONDBLCLK: case WM_RBUTTONDBLCLK: case WM_MBUTTONDBLCLK: case WM_XBUTTONDBLCLK:
    case WM_NCLBUTTONDOWN: case WM_NCRBUTTONDOWN: case WM_NCMBUTTONDOWN: case WM_NCXBUTTONDOWN:
    case WM_NCLBUTTONDBLCLK: case WM_NCRBUTTONDBLCLK: case WM_NCMBUTTONDBLCLK: case WM_NCXBUTTONDBLCLK:
        return true;
    }
    return false;
}

static LRESULT CALLBACK getMsgProc(int code, WPARAM w, LPARAM l)
{
    if (code == HC_ACTION && w == PM_REMOVE && l) {
        MSG* m = (MSG*)l;
        if (m->message == WM_NCLBUTTONUP) ncReleaseRetrieved(m);   // a title-bar button release: its mark off, in queue order (hooks.cpp)
        if (g_drainMsg && m->message == g_drainMsg) {
            drainSentinelSeen(GetCurrentThreadId(), (uint64_t)m->wParam);
            m->message = WM_NULL;                       // the app never sees it
        } else if (g_syncMsg && m->message == g_syncMsg) {
            syncSeen(GetCurrentThreadId(), (uint64_t)m->wParam);
            m->message = WM_NULL;
        } else if ((m->message == WM_CHAR || m->message == WM_SYSCHAR) && (m->lParam & kKeyMark)) {
            // a character we made from a marked key message (translateMarked): handled while virtual, dropped if the drain got there first
            if (virt()) m->lParam &= ~kKeyMark; else m->message = WM_NULL;
        } else if (isMouseOrKey(m->message)) {
            INPUT_MESSAGE_SOURCE src{};
            bool known = GetCurrentInputMessageSource(&src) != 0;
            bool hardware = known && isRealOrigin(src.originId);   // hardware, injected or system: the real desktop
            if (!known) ++g_srcFail;
            else if (src.originId == IMO_HARDWARE) ++g_srcHw;
            else if (src.originId == IMO_INJECTED) ++g_srcInj;
            else if (src.originId == IMO_SYSTEM) ++g_srcSys;
            else ++g_srcPosted;
            if (hardware) {
                g_lastRealOwnInput = GetTickCount64();
                if (isButtonDown(m->message) && virt()) requestDrain(RS_HUMAN, "auto-detach signal=b (a real button-down was retrieved for an own window)");
                if (virt()) { m->message = WM_NULL; ++g_discarded; }   // real input never reaches the app while virt
            }
        }
    }
    return CallNextHookEx(nullptr, code, w, l);
}

// React to a real OS-sent WM_ACTIVATEAPP(FALSE) AFTER the window procedure has processed it, so our posted
// virtual WM_ACTIVATEAPP(TRUE) always lands after the system's deactivation rather than racing ahead of it.
static LRESULT CALLBACK callWndRetProc(int code, WPARAM w, LPARAM l)
{
    if (code == HC_ACTION && l) {
        const CWPRETSTRUCT* cw = (const CWPRETSTRUCT*)l;
        if (cw->message == WM_ACTIVATEAPP && cw->wParam == FALSE &&
            sessSt(g_sess.load(std::memory_order_relaxed)) == ST_ATTACHED)
            onRealAppDeactivate(GetCurrentThreadId());
    }
    return CallNextHookEx(nullptr, code, w, l);
}

struct TidCtx { std::vector<std::pair<DWORD, HWND>> v; };
static BOOL CALLBACK addTid(HWND h, LPARAM l)
{
    DWORD pid = 0, tid = GetWindowThreadProcessId(h, &pid);
    if (pid != g_pid || !tid) return TRUE;
    auto& v = ((TidCtx*)l)->v;
    for (auto& e : v) if (e.first == tid) return TRUE;
    v.push_back({ tid, h });
    return TRUE;
}
static BOOL CALLBACK enumTids(HWND h, LPARAM l)
{
    DWORD pid = 0;
    GetWindowThreadProcessId(h, &pid);
    if (pid != g_pid) return TRUE;
    addTid(h, l);
    EnumChildWindows(h, addTid, l);   // a thread can own only child windows of another thread's top-level (a plug-in editor's thread)
    return TRUE;
}

// one window per GUI thread of this process: the threads that own a top-level window or a child window of one (both get real input)
std::vector<std::pair<DWORD, HWND>> ownGuiThreads()
{
    TidCtx c;
    EnumWindows(enumTids, (LPARAM)&c);
    return c.v;
}

// The threads whose filter could not be installed, with the error and a handle to the thread as above (hkMtx); a thread that ends or
// gets its filter leaves the list.
struct FailEnt { DWORD tid; HANDLE th; DWORD err; };
static std::vector<FailEnt>& hookFailures() { static auto& v = *new std::vector<FailEnt>; return v; }
static bool threadDead(DWORD tid)
{
    HANDLE th = OpenThread(SYNCHRONIZE, FALSE, tid);
    bool dead = !th || WaitForSingleObject(th, 0) == WAIT_OBJECT_0;
    if (th) CloseHandle(th);
    return dead;
}

// Test seam (VCURSOR_TEST=1 only): every install that is still to come fails with the error the real failure gave
// (`_sim filterfail=1`, or VCURSOR_TEST_FILTERFAIL=1 in the target's environment for the first attach). `_sim filterhold=1`: the
// installs still to come are held back, neither made nor failed (a worker that has not got to them yet).
static std::atomic<int> g_testFilterFail{-1};
static std::atomic<bool> g_testFilterHold{false};
void testSetFilterFail(bool on) { g_testFilterFail = on ? 1 : 0; logf("test seam: input filter installs %s", on ? "fail from now on" : "work again"); }
void testSetFilterHold(bool on) { g_testFilterHold = on; logf("test seam: input filter installs %s", on ? "held back from now on" : "no longer held back"); }
static bool testFilterFail()
{
    if (!testSeamOn()) return false;
    if (g_testFilterFail.load() < 0) { wchar_t b[8]; g_testFilterFail = GetEnvironmentVariableW(L"VCURSOR_TEST_FILTERFAIL", b, 8) && b[0] == L'1' ? 1 : 0; }
    return g_testFilterFail.load() == 1;
}
static bool testFilterHold() { return testSeamOn() && g_testFilterHold.load(); }

static thread_local bool t_worker = false;
static std::atomic<unsigned> g_hkReq{0}, g_hkDone{0};
static void askWorker() { ++g_hkReq; wakeWorker(); }

// hkMtx held: the entries of threads that have ended go (their hooks died with them). One being installed stays: its installer owns it.
static void pruneEnded()
{
    auto& hv = hooksByThread();
    for (size_t i = 0; i < hv.size();) { if (hv[i].hk && ended(hv[i].th)) { CloseHandle(hv[i].th); hv.erase(hv.begin() + i); } else ++i; }
    auto& fv = hookFailures();
    for (size_t i = 0; i < fv.size();) { if (ended(fv[i].th)) { CloseHandle(fv[i].th); fv.erase(fv.begin() + i); } else ++i; }
}

// Installs the filter on thread tid and records it; false when the thread does not have it afterwards (failed, held back, or another
// thread is installing it this moment). w: a window of that thread, nullptr when tid is the calling thread: the handle opened here is
// that thread's only while the window still belongs to tid. hkMtx guards the tables only: OpenThread and SetWindowsHookEx run outside it.
// hMod is NULL: the hook is a thread hook on a thread of this process and its procedure is in this process (SetWindowsHookEx docs), so
// no module is registered with the system. With the DLL's handle every hash-named build used a slot of the session's small table of
// hook libraries; when that table was full the install failed with ERROR_MOD_NOT_FOUND for any new path (the DLL never unloads, so a
// procedure without a module reference is safe).
// A hook belongs to the thread that installed it and dies with it (measured: hooks installed from a connection thread were gone when the
// CLI call ended). So the worker, which lives as long as the process, installs them on other threads, and a thread may install its own
// (it ends with it anyway); every other thread asks the worker.
static bool installFilter(DWORD tid, HWND w)
{
    HANDLE th = OpenThread(SYNCHRONIZE, FALSE, tid);
    if (!th) return false;
    if (w && GetWindowThreadProcessId(w, nullptr) != tid) { CloseHandle(th); return false; }   // the window is gone: the id may be another thread's by now
    {
        std::lock_guard<std::mutex> l(hkMtx());
        pruneEnded();
        for (auto& e : hooksByThread()) if (e.tid == tid) { CloseHandle(th); return e.hk != nullptr; }
        hooksByThread().push_back({ tid, th, nullptr, nullptr });
    }
    bool seam = testFilterFail(), hold = !seam && testFilterHold();
    HHOOK hk = seam || hold ? nullptr : SetWindowsHookExW(WH_GETMESSAGE, getMsgProc, nullptr, tid);
    DWORD e = hk ? 0 : seam ? ERROR_MOD_NOT_FOUND : GetLastError();
    HHOOK hkRet = hk ? SetWindowsHookExW(WH_CALLWNDPROCRET, callWndRetProc, nullptr, tid) : nullptr;
    if (hk && !hkRet) logf("app-activate watcher: WH_CALLWNDPROCRET on thread %lu failed (error %lu)", tid, GetLastError());
    bool first = true;
    {
        std::lock_guard<std::mutex> l(hkMtx());
        auto& hv = hooksByThread();
        auto& fv = hookFailures();
        auto it = std::find_if(hv.begin(), hv.end(), [&](const FilterEnt& f) { return f.th == th; });   // ours: nobody else removes it
        if (hk) {
            it->hk = hk;
            it->hkRet = hkRet;
            for (size_t i = 0; i < fv.size();) { if (fv[i].tid == tid) { CloseHandle(fv[i].th); fv.erase(fv.begin() + i); } else ++i; }
        } else {
            hv.erase(it);
            static auto& heldLogged = *new std::vector<DWORD>;
            if (hold) { first = std::find(heldLogged.begin(), heldLogged.end(), tid) == heldLogged.end(); if (first) heldLogged.push_back(tid); CloseHandle(th); }
            else {
                for (auto& f : fv) if (f.tid == tid) { first = false; f.err = e; }
                if (first) fv.push_back({ tid, th, e }); else CloseHandle(th);
            }
        }
    }
    if (hk || first)   // a failure is logged once per thread (the worker retries every 100 ms while attached)
        logf("input filter: WH_GETMESSAGE on thread %lu: %s (error %lu)%s%s", tid, hk ? "installed" : hold ? "held back" : "FAILED", e,
             w ? "" : " by the thread itself", seam || hold ? " [test seam]" : "");
    return hk != nullptr;
}

// The worker's pass: every own GUI thread (see ownGuiThreads) without the filter gets it.
void refreshThreadHooks()
{
    auto threads = ownGuiThreads();
    { std::lock_guard<std::mutex> l(hkMtx()); pruneEnded(); }
    for (auto& t : threads) if (!hasThreadHook(t.first)) installFilter(t.first, t.second);
}

bool hasThreadHook(DWORD tid)
{
    std::lock_guard<std::mutex> l(hkMtx());
    for (auto& e : hooksByThread()) if (e.tid == tid && e.hk && !ended(e.th)) return true;
    return false;
}

static bool failedOn(DWORD tid, DWORD* err)
{
    std::lock_guard<std::mutex> l(hkMtx());
    for (auto& f : hookFailures()) if (f.tid == tid && !ended(f.th)) { if (err) *err = f.err; return true; }
    return false;
}
bool filterFailed(DWORD tid) { return failedOn(tid, nullptr); }

static std::string missingText(DWORD tid)
{
    DWORD e = 0;
    bool tried = failedOn(tid, &e);
    char b[80];
    if (tried) snprintf(b, sizeof b, "thread %lu (error %lu)", tid, e);
    else snprintf(b, sizeof b, "thread %lu (not installed yet)", tid);
    return b;
}

// The own GUI threads (see ownGuiThreads) that have no input filter, "" when every one has it. Any of them can get our posts and real
// input, and the drain can only tell that a thread retrieved what we posted through its filter: so every one must have it, not only
// the main window's thread. A thread that has ended does not count. failedOnly: only the threads whose install was tried and failed
// (the worker: a window that appeared since its pass is not a failure yet).
std::string filterMissing(bool failedOnly)
{
    std::string s;
    for (auto& t : ownGuiThreads()) {
        if (hasThreadHook(t.first) || threadDead(t.first)) continue;
        if (failedOnly && !failedOn(t.first, nullptr)) continue;
        s += (s.empty() ? "" : ", ") + missingText(t.first);
    }
    return s;
}

// status: filter=ok, or filter=failed:<tid>/<error>,... for the threads whose install failed and that are still GUI threads of the app
// without the filter: the ones attach refuses for. It enumerates only when there is a failure (cheap for the overlay's status polling).
std::string filterField()
{
    std::vector<std::pair<DWORD, DWORD>> f;
    { std::lock_guard<std::mutex> l(hkMtx()); for (auto& e : hookFailures()) if (!ended(e.th)) f.push_back({ e.tid, e.err }); }
    std::string s;
    if (!f.empty()) {
        auto threads = ownGuiThreads();
        for (auto& e : f)
            if (std::any_of(threads.begin(), threads.end(), [&](const std::pair<DWORD, HWND>& t) { return t.first == e.first; }) && !hasThreadHook(e.first))
                s += (s.empty() ? "" : ",") + std::to_string(e.first) + "/" + std::to_string(e.second);
    }
    return s.empty() ? "filter=ok" : "filter=failed:" + s;
}

void markWorkerThread() { t_worker = true; }
void refreshHooksSync()
{
    if (t_worker) { refreshThreadHooks(); return; }
    unsigned r = ++g_hkReq;
    wakeWorker();
    for (int i = 0; i < 200 && g_hkDone.load() < r; ++i) Sleep(2);
}
// The calling thread made a window while attached: it installs its own filter at once, so its windows never get real input unfiltered
// and nothing waits for the worker. A failed or held-back install goes to the worker, whose pass ends the session for a failure.
void hookThisThread()
{
    if (hasThreadHook(GetCurrentThreadId())) return;
    if (!installFilter(GetCurrentThreadId(), nullptr)) askWorker();
}

// Before something is posted to h: its thread gets the filter if it has none. The worker installs it itself, a thread that posts to its
// own window installs its own, a caller that may wait (mayWait: a command or drain thread that holds no vcursor lock but the command
// lock: no wait for an app thread under a lock) has the worker do it and waits; anyone else (under the post lock, or an app thread inside a hook: a hook never blocks) asks the worker and
// does not wait. True when the thread has it, or when h is gone (nothing can be posted to it).
bool ensureFilter(HWND h, bool mayWait)
{
    DWORD tid = GetWindowThreadProcessId(h, nullptr);
    if (!tid) return true;
    if (hasThreadHook(tid)) return true;
    if (t_worker) installFilter(tid, h);
    else if (tid == GetCurrentThreadId()) { if (!installFilter(tid, nullptr)) askWorker(); }
    else if (mayWait) refreshHooksSync();
    else askWorker();
    return hasThreadHook(tid);
}

void hooksServiceWorker()
{
    static ULONGLONG last = 0;
    unsigned r = g_hkReq.load();
    ULONGLONG now = GetTickCount64();
    if (g_hkDone.load() == r && !(virt() && now - last > 100)) return;
    last = now;
    refreshThreadHooks();
    g_hkDone = r;
    // fail closed: a thread that got no filter while attached (a window on a new thread) has real input and our drain unguarded there
    St s = sessSt(g_sess.load());
    if (s == ST_ATTACHED || s == ST_CONTESTED) {
        std::string m = filterMissing(true);
        if (!m.empty()) requestDrain(RS_ABORT, ("the input filter could not be installed on " + m).c_str());
    }
}

void guardInit()
{
    g_drainMsg = RegisterWindowMessageW(L"vcursor.drain");
    g_syncMsg = RegisterWindowMessageW(L"vcursor.sync");
}

// ---- sync (wait-idle): "has every GUI thread worked through what is queued for it" ---------------------------------
// A marker is posted to one window per GUI thread; posted messages are retrieved in order, so when the thread's message hook sees the
// marker everything posted before it (our clicks and keys included) has been retrieved, and how long that took says whether the thread
// is busy. Input messages, paint and timers are not ordered against it: the CLI adds the pixel-stability half of wait-idle.
static std::mutex& syncMtx() { static std::mutex& m = *new std::mutex; return m; }
static std::vector<DWORD>& syncWaiting() { static auto& v = *new std::vector<DWORD>; return v; }
static std::atomic<uint64_t> g_syncToken{0};

void syncSeen(DWORD tid, uint64_t token)
{
    if (token != g_syncToken.load()) return;
    std::lock_guard<std::mutex> l(syncMtx());
    auto& w = syncWaiting();
    w.erase(std::remove(w.begin(), w.end(), tid), w.end());
}

std::string doSync(int timeoutMs)
{
    auto threads = ownGuiThreads();
    threads.erase(std::remove_if(threads.begin(), threads.end(), [](const std::pair<DWORD, HWND>& t) { return !hasThreadHook(t.first); }), threads.end());
    uint64_t tok = ++g_syncToken;
    {
        std::lock_guard<std::mutex> l(syncMtx());
        syncWaiting().clear();
        for (auto& t : threads) syncWaiting().push_back(t.first);
    }
    ULONGLONG t0 = GetTickCount64();
    for (auto& t : threads) PostMessageW(t.second, g_syncMsg, (WPARAM)tok, 0);
    for (;;) {
        abortPoint();
        {
            std::lock_guard<std::mutex> l(syncMtx());
            auto& w = syncWaiting();
            for (size_t i = 0; i < w.size();) {   // a gone thread has nothing queued
                HANDLE th = OpenThread(SYNCHRONIZE, FALSE, w[i]);
                bool dead = !th || WaitForSingleObject(th, 0) == WAIT_OBJECT_0;
                if (th) CloseHandle(th);
                if (dead) w.erase(w.begin() + i); else ++i;
            }
            if (w.empty()) break;
        }
        if (GetTickCount64() - t0 > (ULONGLONG)std::max(1, timeoutMs)) {
            std::string late;
            { std::lock_guard<std::mutex> l(syncMtx()); for (DWORD t : syncWaiting()) late += (late.empty() ? "" : ",") + std::to_string(t); syncWaiting().clear(); }
            return "err timeout: GUI thread(s) " + late + " did not retrieve the marker within " + std::to_string(timeoutMs) + " ms (busy or not pumping)";
        }
        Sleep(1);
    }
    return "ok ms=" + std::to_string((unsigned long long)(GetTickCount64() - t0)) + " threads=" + std::to_string(threads.size());
}

std::string inputFilterStats()
{
    return " src-system=" + std::to_string(g_srcSys.load()) + " src-hw=" + std::to_string(g_srcHw.load()) + " src-posted=" + std::to_string(g_srcPosted.load()) + " src-injected=" + std::to_string(g_srcInj.load()) +
           " src-unknown=" + std::to_string(g_srcFail.load()) + " real-discarded=" + std::to_string(g_discarded.load());
}

} // namespace vc
