// SPDX-License-Identifier: GPL-3.0-only
// see LICENSE (additional term on the name)
// vcursor.dll internals: the virtual input state of this process and the entry points the pieces share.
// The DLL is never unloaded from the host once injected (detach = pass-through); everything with a destructor is
// heap-allocated and leaked on purpose so that a hook running during process shutdown never touches destroyed statics.
#pragma once
#include <windows.h>
#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>
#include <vector>

namespace vc {

// Marker bit in the lParam of key messages we post (bit 25: reserved, unused by the system). Our TranslateMessage hook
// recognises marked messages and posts their WM_CHAR itself, computed from the modifiers recorded when the message was
// posted (a pending-key table, see input.cpp) instead of the system's real keyboard state. A key the app never translates
// (a native menu loop consumed it) produces no WM_CHAR, exactly like a real key.
constexpr LPARAM kKeyMark = 0x02000000;
void translateMarked(const MSG* m);
// Marker bit in the wParam (the hit-test code) of a WM_NCLBUTTONUP over a title-bar button that completes the press on that button
// (input.cpp decides, in the order the input is made; hooks.cpp sends the system command). The input filter takes it off when the
// message is retrieved, so the app never sees it.
constexpr WPARAM kNcPairMark = 0x01000000;

// ---- virtual input state (one cursor / one keyboard per process) -----------------------------------------
extern std::atomic<bool> g_shutdown;
extern std::atomic<int>  g_buttons;       // MK_LBUTTON | MK_RBUTTON | MK_MBUTTON currently down
extern std::atomic<uint8_t> g_key[256];   // 0x80 while the virtual key is down (generic and left/right entries)
extern std::atomic<uint8_t> g_keyEdge[256]; // pressed since the last GetAsyncKeyState (the "& 1" bit)
extern std::atomic<HWND> g_main;          // anchor window: the cursor follows it, GetForegroundWindow falls back to it
extern std::atomic<HWND> g_fgRoot;        // top-level the cursor last clicked in: what GetForegroundWindow reports
extern std::atomic<HWND> g_focus;         // virtual keyboard focus (SetFocus hook); cleared by SetFocus(NULL)
extern std::atomic<unsigned> g_clickSeq;  // bumped on every button transition (overlay ripple)
extern std::atomic<int> g_clickX, g_clickY, g_clickBtn;
extern std::atomic<ULONGLONG> g_lastCmdTick;
extern std::atomic<int> g_idleSec;
extern std::atomic<uint64_t> g_fgRestored, g_fgRestoreFailed, g_fgUnresolved;   // guard counters of the CURRENT session generation
extern DWORD g_pid;
extern HMODULE g_self;
extern HANDLE g_wake;                     // wakes the worker thread (app warps, TrackMouseEvent): the work is never done inside a hook

// ---- session (session.cpp): one atomic word, every transition a CAS on the whole word ---------------------------
// virt() derives from it and from nothing else.
enum St : uint8_t { ST_INERT, ST_DETACHED, ST_AUTO, ST_ATTACHED, ST_CONTESTED, ST_DRAINING, ST_SHUTDOWN };
enum Rs : uint8_t { RS_NONE, RS_CMD, RS_IDLE, RS_HUMAN, RS_FLOOD, RS_ABORT };
extern std::atomic<uint64_t> g_sess;          // {state:8, reason:8, gen:48}
constexpr uint64_t packSess(St s, Rs r, uint64_t gen) { return ((uint64_t)s << 56) | ((uint64_t)r << 48) | (gen & 0xFFFFFFFFFFFFull); }
constexpr St sessSt(uint64_t w) { return (St)(w >> 56); }
constexpr Rs sessRs(uint64_t w) { return (Rs)((w >> 48) & 0xFF); }
constexpr uint64_t sessGen(uint64_t w) { return w & 0xFFFFFFFFFFFFull; }
extern BOOLEAN(NTAPI* g_rtlShutdown)(void);   // ntdll!RtlDllShutdownInProgress
inline bool virtSt(St s) { return s == ST_ATTACHED || s == ST_CONTESTED || s == ST_DRAINING; }
// hooks answer from the virtual state while attached (also while draining / contested), never while the host shuts down
inline bool virt() { return virtSt(sessSt(g_sess.load(std::memory_order_relaxed))) && !(g_rtlShutdown && g_rtlShutdown()); }
const char* stName(St s);
const char* rsName(Rs r);
std::string refusal(uint64_t w);              // the "err ..." text for a command that needs Attached
std::string statusFields();                   // state= gen= reason= since= fg-restored= fg-failed= ...
std::mutex& cmdMtx();
std::recursive_mutex& postLock();
bool casSess(uint64_t expected, uint64_t to);  // the only way to change the word (logs, stamps `since`)
bool gpost(HWND h, UINT m, WPARAM w, LPARAM l);   // the only way to post input to the app; throws Aborted on a command thread whose session is gone
void prepareFilter(HWND h);                   // before taking the post lock for a post to h: a command thread gets the filter of h's thread now (no wait under the post lock)
extern thread_local int t_postHeld;           // > 0 while this thread holds the post lock through PostHold: it never waits for the worker
struct PostHold {                             // the post lock, held for a state change and its posts (input.cpp)
    std::lock_guard<std::recursive_mutex> l;
    PostHold() : l(postLock()) { ++t_postHeld; }
    ~PostHold() { --t_postHeld; }
};
void abortPoint();                            // throws Aborted when this command thread's session is gone
void drainSentinelSeen(DWORD tid, uint64_t gen);
extern thread_local uint64_t t_gen;           // the generation a command thread runs in (0: not a command thread)
extern thread_local bool t_force;             // set by the drain: its release posts bypass the Attached gate
struct Aborted { Rs reason; };                // thrown by a gate / pause when the session left Attached under a running command
bool requestDrain(Rs reason, const char* why);   // any thread: Attached/Contested(g) -> Draining(g, reason); false if not attached
void drainNow(const char* who);               // under cmdMtx: the one place that releases input; Draining -> Detached / AutoDetached
bool toAttached(uint64_t* genOut);            // under cmdMtx: Detached / AutoDetached -> Attached(gen+1) (after the attach gate)
void sessionTick();                           // worker: idle timeout, drain of non-command detaches
std::string drainResult();                    // "all" / "timeout" of the last drain
extern std::atomic<uint64_t> g_humanAtTick;   // GetTickCount64 of the last human signal (0: none)
extern std::atomic<unsigned> g_nDown, g_nUp;  // button transitions posted (the _race test compares them)

POINT getPos();
void setPos(POINT p);
std::string getName();
void setName(const std::string& n);
std::atomic<uint32_t>& colorRef();

// ---- hooks.cpp --------------------------------------------------------------------------------------------
enum Api : int {
#define VC_API(name) A_##name,
#include "apis.inc"
#undef VC_API
    A_COUNT
};
extern const char* kApiNames[A_COUNT];
bool installHooks(std::string& report);   // report: how many hooks, where (win32u / user32), which failed
std::string callsReport(bool callers);
HWND realForeground();                      // the real GetForegroundWindow (not the virtual answer)
BOOL realSetForeground(HWND h);             // the real SetForegroundWindow
extern std::atomic<uint64_t> g_blocked[A_COUNT];
void countApi(int api, void* ret);          // the call counter, for hooks defined in other files
std::string zoomedReport();                 // " 0xHWND=<IsZoomed>,<showCmd>" per visible own window, asked through the hooked exports
void ncReleaseRetrieved(MSG* m);            // input filter, WM_NCLBUTTONUP retrieved: takes kNcPairMark off, remembers it for this thread's DefWindowProc

// ---- clip.cpp: a private clipboard while attached -------------------------------------------------------------
struct ApiHook { Api id; const char* nt; void* detour; void** orig; };   // same fields as hooks.cpp's table
extern const ApiHook kClipHooks[];
extern const int kClipHookCount;
void clipReset();                           // attach and drain (twice: before leaving Draining and after): the private clipboard starts and ends empty
void testSetClipGapSends(const std::string& spec);   // test seam, set by `_sim clipgapcmd=` (guard.cpp): commands the drain itself sends to app windows in its clipboard gap (session.cpp)
std::string clipCommand(const std::string& sub, const std::string& arg);   // `clipboard get|set`: "ok ..." / "err ..."
std::string clipUnitTests(bool onlyL2);     // `_unit-clip [only=l2]` (test seam): "unit-clip N/M" + the failing cases; only=l2: the state-independent case (also while detached)

// ---- input.cpp --------------------------------------------------------------------------------------------
enum Btn { BTN_L, BTN_R, BTN_M };

struct Hit {
    HWND hwnd = nullptr;       // window that gets the message (nullptr: nothing to hit, or a disabled window)
    HWND top = nullptr;        // its top-level window
    LRESULT code = HTCLIENT;   // WM_NCHITTEST result
    bool disabled = false;
    bool captured = false;     // routed to a window holding mouse capture
};
Hit hitTest(POINT screenPt);                 // routing exactly like the system does, restricted to this process
HWND findCapture();                          // capture window of any GUI thread of this process
bool isOwnWindow(HWND h);

HWND virtualFgRoot();                        // the top-level the app believes is foreground / active (modal dialogs included)
void noteActivated(HWND h);                  // an own top-level is being shown / activated: it becomes the virtual foreground
void setAppActThread(HWND m);                // record the main GUI thread id at attach for virtual WM_ACTIVATEAPP delivery
void notifyAppActivate(bool active);         // tell the recorded main GUI thread's top-level windows (incl. hidden app windows) WM_ACTIVATEAPP
void requestAppReactivate();                 // worker re-posts WM_ACTIVATEAPP(TRUE) after a real WM_ACTIVATEAPP(FALSE) while attached
void onRealAppDeactivate(DWORD tid);         // WH_CALLWNDPROCRET hook: real WM_ACTIVATEAPP(FALSE) returned on tid while attached
HWND windowFromPointNoSend(POINT physical);  // own window under a point without sending anything into the app
void wakeWorker();
void resetKeyboard();                        // forget keys, buttons, pending chars (re-attach)
void mouseMove(POINT p);                     // absolute
void mouseMoveBy(int dx, int dy);            // relative (drags: survives the app warping the cursor)
void mouseButton(Btn b, bool down, bool dbl = false);
void ncPressReset();                         // forget a title-bar button press (attach, drain start): the next release completes nothing
void mouseWheel(POINT p, int delta, bool horizontal);
void keyEvent(int vk, bool down);            // one virtual key transition, posts WM_(SYS)KEYDOWN/UP
void postVirtualChar(wchar_t c);             // a character typed by the app's own SendInput(KEYEVENTF_UNICODE)
bool parseModifiers(const std::string& list, std::vector<int>& vks);   // "alt,ctrl" -> VK_MENU, VK_CONTROL
bool parseCombo(const std::string& combo, std::vector<int>& mods, int& vk);
void onAppSetCursorPos(POINT p);             // the app warped the cursor: move the virtual one, post the move
void trackRequest(HWND h, DWORD flags, DWORD hoverMs, bool cancel);   // TrackMouseEvent emulation
bool trackQuery(LPTRACKMOUSEEVENT t);
void workerTick();                           // follow-the-window, posted warps, hover/leave
// ---- dpi.cpp: views ----------------------------------------------------------------------------------------
enum DpiKind { DK_IDENT, DK_SYSTEM, DK_UNAWARE };
void refreshMonitors();                      // worker, every 500 ms: the monitor rect / DPI caches the hooks read
DpiKind callerKind(UINT* dV);                // the calling thread's view
DpiKind contextKind(DPI_AWARENESS_CONTEXT c, UINT* dV);
DpiKind windowKind(HWND h, UINT* dV);
POINT physToView(POINT p, DpiKind k, UINT dV = 0);
POINT viewToPhys(POINT q, DpiKind k, UINT dV = 0);
POINT callerDpi(POINT physical);             // physical -> the calling thread's view (identity for per-monitor aware threads)
POINT fromCaller(POINT callerView);          // and back: coordinates an app passes in -> physical
POINT viewOfWindow(HWND h, POINT physical);  // physical -> the view of the thread that owns h (posted lParams, WM_NCHITTEST)
bool absRect(bool virtualDesk, RECT* r);     // what SendInput absolute 0..65535 spans, physical
bool workAreaOf(HWND h, RECT* r);            // physical work area of the monitor h is on
struct PerMonitorScope {                     // the calling thread works in physical pixels for a while
    DPI_AWARENESS_CONTEXT old;
    PerMonitorScope() : old(SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2)) {}
    ~PerMonitorScope() { if (old) SetThreadDpiAwarenessContext(old); }
};
struct WindowDpiScope {                      // the calling thread takes the awareness of a window (ScreenToClient in its view)
    DPI_AWARENESS_CONTEXT old;
    explicit WindowDpiScope(HWND h) : old(SetThreadDpiAwarenessContext(GetWindowDpiAwarenessContext(h))) {}
    ~WindowDpiScope() { if (old) SetThreadDpiAwarenessContext(old); }
};
// ---- park.cpp: off-screen parking (attach --park) -------------------------------------------------------------
extern std::atomic<bool> g_park;
int parkAll();                               // move the app's visible top-levels right of the virtual desktop; returns how many
void parkTick();                             // worker: windows that appeared on a monitor meanwhile
void unparkAll();                            // drain: back to where they were
unsigned parkMoves();
int parkOffsetFor(HWND h);                   // how far parking shifted that window right now (0: not parked)
void unparkWindow(HWND h);                   // one window about to close
void rememberFocus(HWND h);                  // per-root focus memory
HWND pickMainWindow();
void clearFocusIfOurs();

// composite actions used by the server
std::string doClick(POINT p, Btn b, int count, const std::vector<int>& hold, int delayMs);
std::string doDrag(POINT a, POINT b, int steps, Btn btn, const std::vector<int>& hold, const std::vector<int>& mid, int delayMs);
std::string doWheel(POINT p, int delta, int count, bool horizontal, const std::vector<int>& hold);
std::string doKey(const std::string& combo);
std::string doKeyHold(const std::string& combo, bool down);   // keydown / keyup: hold keys across commands; "" = unknown combo
std::string doMove(POINT p, int steps, int delayMs);          // move in steps (deltas, like a drag), e.g. with a button held by `down`
std::string ncRefusal(POINT p, bool drag);   // "" or why a press there is refused (title bar / border drag, help button: system loops on the real mouse)
std::string ncNote(POINT p);                 // "" or a note for a press on the title bar / a border (the window does not follow)
std::string heldKeys();                      // the keys held through keyEvent, press order ("alt,shift"; "-" when none)
std::string doMenu(const std::string& path);   // "File>Save": WM_COMMAND for a native menu-bar item; "err ..." text on failure
std::string doType(const std::wstring& text);
std::string hitInfo(POINT p);

// ---- server.cpp -------------------------------------------------------------------------------------------
bool startServer();
void virtMaximizeResetAll();                 // hooks.cpp: virtually maximised windows go back to their normal rectangle (drain)
void releaseForDrain();                      // input.cpp: drain steps 1-4 (buttons, keys, tracks, focus, capture), forced posts
void noteCapture(HWND h);                    // SetCapture/ReleaseCapture ledger (h == nullptr: released)
void noteFocusNotified(HWND h);              // we sent WM_SETFOCUS to h (nullptr: KILLFOCUS sent)
void idleCheck();                            // the worker's idle-timeout test (-> requestDrain(RS_IDLE))

// ---- guard.cpp: real foreground, human, input filter, test seam ----------------------------------------------
struct WinInfo { uintptr_t h; bool exists, visible, iconic, cloaked, own, noactivate, tool, appwindow; };
std::vector<uintptr_t> chooseGiveBack(const std::vector<WinInfo>& history, const std::vector<WinInfo>& zlist, uintptr_t shell);   // pure
std::string runUnitTests();
WinInfo describe(HWND h);
void guardInit();
void guardNewGen(uint64_t gen);
void guardOnForeground(HWND h);              // WinEvent thread: history always, give-back / human classification while attached
std::string attachGate(bool handback);       // "" = the attach may proceed
void refreshThreadHooks();                   // WH_GETMESSAGE on every own GUI thread (input filter, drain sentinel): worker thread only
void refreshHooksSync();                     // a thread that may wait (no vcursor lock but the command lock): have the worker do it and wait for it
void hooksServiceWorker();                   // worker tick
void markWorkerThread();
std::vector<std::pair<DWORD, HWND>> ownGuiThreads();
std::string inputFilterStats();
bool hasThreadHook(DWORD tid);               // the input filter is installed on that (living) thread
bool filterFailed(DWORD tid);                // an install on that thread was tried and failed
bool ensureFilter(HWND h, bool mayWait);     // before a post to h: its thread gets the filter; waits for the worker only if mayWait
std::string filterMissing(bool failedOnly);  // own GUI threads without the filter ("" = none); failedOnly: only failed installs
std::string filterField();                   // status: filter=ok | filter=failed:<tid>/<error>,...
void hookThisThread();                       // the calling thread made a window while attached: it installs its own filter now
void testSetFilterFail(bool on);             // test seam: installs fail from now on (`_sim filterfail=1`)
void testSetFilterHold(bool on);             // test seam: installs are held back from now on (`_sim filterhold=1`)
std::string doSync(int timeoutMs);           // `sync`: a marker posted to every GUI thread, returns when each one retrieved it ("ok ms=N" / "err timeout ...")
void syncSeen(DWORD tid, uint64_t token);    // the message hook saw the marker
void guardPollRealInput();                   // worker, every tick: remembers the last real switch keys / real click on the taskbar (reads only)
void guardRecheckAfterAttach();              // the app may own the real foreground right after the state became Attached
bool testSeamOn();                           // env VCURSOR_TEST=1
std::string simCommand(const std::vector<std::pair<std::string, std::string>>& kv);
HWND simFg(bool* set);
extern UINT g_drainMsg;
bool realKeyDown(int vk);                    // hooks.cpp: the REAL key / button state
bool realCursorPos(POINT* p);
HWND realWindowFromPoint(POINT p);
long long realLastInputAgoMs();              // GetLastInputInfo: ms since the last real input of any kind, -1 unknown

// ---- small helpers ----------------------------------------------------------------------------------------
inline LPARAM packPt(int x, int y) { return (LPARAM)(((DWORD)(WORD)(short)y << 16) | (WORD)(short)x); }
void logf(const char* fmt, ...);

} // namespace vc
