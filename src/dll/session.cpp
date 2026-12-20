// SPDX-License-Identifier: GPL-3.0-only
// see LICENSE (additional term on the name)
// The session: one atomic word {state, reason, gen}, every change a CAS on the whole word, and the drain
// procedure, the only code that releases input.
//
// Who may do what: any thread may REQUEST Attached/Contested -> Draining (CAS only, never blocks); only the owner of the command
// lock may drain and leave Draining; only a connection thread under the command lock may enter Attached. Hooks, the WinEvent
// callback and the input filter never take the command lock and never wait for a drain.
#include <algorithm>
#include <set>
#include "state.h"

namespace vc {

std::atomic<uint64_t> g_sess{ packSess(ST_INERT, RS_NONE, 0) };
thread_local uint64_t t_gen = 0;
thread_local bool t_force = false;
std::atomic<ULONGLONG> g_humanAtTick{0};
std::atomic<unsigned> g_nDown{0}, g_nUp{0};
static std::atomic<ULONGLONG> g_since{0};
static std::atomic<uint32_t> g_humanHms{0};
static std::atomic<int> g_lastDrain{0};         // 0 none yet, 1 all seen, 2 timeout (drain-abandoned)
static std::atomic<unsigned> g_stale{0};

std::mutex& cmdMtx() { static std::mutex& m = *new std::mutex; return m; }
// leaf lock: the gate check, the state change it protects and the post are one step for the drain barrier
std::recursive_mutex& postLock() { static std::recursive_mutex& m = *new std::recursive_mutex; return m; }

const char* stName(St s)
{
    switch (s) {
    case ST_INERT: return "inert"; case ST_DETACHED: return "detached"; case ST_AUTO: return "auto-detached";
    case ST_ATTACHED: return "attached"; case ST_CONTESTED: return "contested"; case ST_DRAINING: return "draining";
    case ST_SHUTDOWN: return "shutdown";
    }
    return "?";
}
const char* rsName(Rs r)
{
    switch (r) {
    case RS_NONE: return "none"; case RS_CMD: return "cmd"; case RS_IDLE: return "idle"; case RS_HUMAN: return "human";
    case RS_FLOOD: return "flood"; case RS_ABORT: return "abort";
    }
    return "?";
}

bool casSess(uint64_t expected, uint64_t to)
{
    if (!g_sess.compare_exchange_strong(expected, to)) return false;
    g_since = GetTickCount64();
    logf("session %s(%s,%llu) -> %s(%s,%llu)", stName(sessSt(expected)), rsName(sessRs(expected)), (unsigned long long)sessGen(expected),
         stName(sessSt(to)), rsName(sessRs(to)), (unsigned long long)sessGen(to));
    return true;
}

static std::string humanText()
{
    uint32_t v = g_humanHms.load();
    char b[16]; snprintf(b, sizeof b, "%02u:%02u:%02u", (v >> 16) & 0xFF, (v >> 8) & 0xFF, v & 0xFF);
    return b;
}

std::string refusal(uint64_t w)
{
    switch (sessSt(w)) {
    case ST_INERT: return "err inert: the hooks are not installed in this process";
    case ST_DETACHED:
        if (sessRs(w) == RS_IDLE) return "err idle-released: no command for " + std::to_string(g_idleSec.load()) + " s, the app was given back; attach again";
        return "err detached: run attach";
    case ST_AUTO: return "err auto-detached: human used the app at " + humanText() + " (attach is refused while the app has the real foreground or real input is recent)";
    case ST_DRAINING: return std::string("err draining (") + rsName(sessRs(w)) + "): releasing input, retry in a moment";
    case ST_CONTESTED: return "err contested: the app keeps taking the real foreground; detach and attach again, or check the app";
    case ST_SHUTDOWN: return "err shutdown: the process is exiting";
    case ST_ATTACHED: return "";
    }
    return "err bad state";
}

std::string statusFields()
{
    uint64_t w = g_sess.load();
    char b[400];
    snprintf(b, sizeof b, "state=%s gen=%llu reason=%s since=%llu fg-restored=%llu fg-failed=%llu fg-unresolved=%llu drain=%s stale=%u human-at=%s",
             stName(sessSt(w)), (unsigned long long)sessGen(w), rsName(sessRs(w)), (unsigned long long)(g_since.load() ? GetTickCount64() - g_since.load() : 0),
             (unsigned long long)g_fgRestored.load(), (unsigned long long)g_fgRestoreFailed.load(), (unsigned long long)g_fgUnresolved.load(),
             g_lastDrain.load() == 1 ? "all" : g_lastDrain.load() == 2 ? "timeout" : "none", g_stale.load(), g_humanAtTick.load() ? humanText().c_str() : "-");
    return std::string(b) + " " + filterField();
}

std::string drainResult() { return g_lastDrain.load() == 2 ? "timeout" : "all"; }

// ---- the gate --------------------------------------------------------------------------------------
static bool gateOk()
{
    if (t_force) return true;
    if (g_rtlShutdown && g_rtlShutdown()) return false;
    uint64_t w = g_sess.load();
    if (sessSt(w) != ST_ATTACHED) return false;
    return t_gen == 0 || sessGen(w) == t_gen;
}

static Rs abortReason()
{
    uint64_t w = g_sess.load();
    switch (sessSt(w)) {
    case ST_DRAINING: return sessRs(w);
    case ST_CONTESTED: return RS_FLOOD;
    default: return RS_CMD;
    }
}

void abortPoint()
{
    if (t_force || !t_gen) return;
    if (!gateOk()) throw Aborted{ abortReason() };
}

// the threads we posted to in this generation, with the last window posted to (postLock): the drain's sentinel goes to those only,
// so a thread that never got anything from us (and may not pump messages at all) cannot make the drain time out
static std::vector<std::pair<DWORD, HWND>>& dests() { static auto& v = *new std::vector<std::pair<DWORD, HWND>>; return v; }
static void noteDest(HWND h)
{
    DWORD tid = GetWindowThreadProcessId(h, nullptr);
    if (!tid) return;
    for (auto& e : dests()) if (e.first == tid) { e.second = h; return; }
    if (dests().size() < 256) dests().push_back({ tid, h });
}

thread_local int t_postHeld = 0;
// May this thread wait for the worker here (no wait for an app thread under a vcursor lock)? A command or drain thread that holds no vcursor lock but the command lock. Never an app
// thread inside a hook (its SendInput), never under the post lock.
static bool mayWaitHere() { return (t_gen || t_force) && t_postHeld == 0; }

void prepareFilter(HWND h)
{
    if (h && gateOk()) ensureFilter(h, mayWaitHere());   // the result is checked again by gpost, under the lock
}

bool gpost(HWND h, UINT m, WPARAM wp, LPARAM lp)
{
    if (!h) return false;
    // fail closed: nothing goes to a thread without the input filter (the drain could not tell when it was retrieved, and would release
    // the session before a handler of it ran). A thread new since the worker's last pass gets its filter now; only a caller that holds
    // no lock waits for that (the callers that post under the post lock got it before they took the lock: prepareFilter).
    DWORD tid = gateOk() ? GetWindowThreadProcessId(h, nullptr) : 0;   // gate closed: refused below anyway; no thread: the post fails
    if (tid && !ensureFilter(h, mayWaitHere())) {
        bool failed = filterFailed(tid);
        ++g_stale;
        logf("gpost: no input filter on thread %lu (window %p): not posted (%s)", tid, h, failed ? "its install failed" : "not installed yet, the worker was asked");
        // A command thread, or a failed install: fail closed, the session ends. The app's own SendInput (an app thread, nothing failed yet)
        // only loses that input: it never waits and never ends the session; the worker installs the filter, or ends it when that fails.
        if (!t_force && (t_gen || failed)) requestDrain(RS_ABORT, "a command would post to a thread without the input filter");
        if (t_gen && !t_force) throw Aborted{ RS_ABORT };
        return false;
    }
    std::lock_guard<std::recursive_mutex> l(postLock());
    if (!gateOk()) {
        if (t_gen) { ++g_stale; throw Aborted{ abortReason() }; }
        ++g_stale;
        return false;
    }
    if (!PostMessageW(h, m, wp, lp)) return false;
    noteDest(h);
    return true;
}

// ---- transitions ---------------------------------------------------------------------------------------------
bool requestDrain(Rs reason, const char* why)
{
    for (;;) {
        uint64_t w = g_sess.load();
        St s = sessSt(w);
        if (s == ST_DRAINING && reason == RS_HUMAN && sessRs(w) != RS_HUMAN) {   // the human showed up while we were draining for another reason: he wins
            SYSTEMTIME t; GetLocalTime(&t);
            g_humanHms = ((uint32_t)t.wHour << 16) | ((uint32_t)t.wMinute << 8) | t.wSecond;
            g_humanAtTick = GetTickCount64();
            if (casSess(w, packSess(ST_DRAINING, RS_HUMAN, sessGen(w)))) { logf("drain escalated to human: %s", why ? why : ""); return true; }
            continue;
        }
        if (s != ST_ATTACHED && s != ST_CONTESTED) return s == ST_DRAINING;
        if (reason == RS_HUMAN) {
            SYSTEMTIME t; GetLocalTime(&t);
            g_humanHms = ((uint32_t)t.wHour << 16) | ((uint32_t)t.wMinute << 8) | t.wSecond;
            g_humanAtTick = GetTickCount64();
        }
        if (casSess(w, packSess(ST_DRAINING, reason, sessGen(w)))) {
            logf("drain requested (%s): %s", rsName(reason), why ? why : "");
            wakeWorker();
            return true;
        }
    }
}

bool toAttached(uint64_t* genOut)
{
    uint64_t w = g_sess.load();
    St s = sessSt(w);
    if (s != ST_DETACHED && s != ST_AUTO) return false;
    uint64_t ng = sessGen(w) + 1;
    guardNewGen(ng);   // per-gen counters start from zero before the first hook of the new generation can count
    { std::lock_guard<std::recursive_mutex> l(postLock()); dests().clear(); }
    if (!casSess(w, packSess(ST_ATTACHED, RS_NONE, ng))) return false;
    g_nDown = 0; g_nUp = 0;
    if (genOut) *genOut = ng;
    return true;
}

// ---- drain sentinels -------------------------------------------------------------------------------------------
static std::mutex& seMtx() { static std::mutex& m = *new std::mutex; return m; }
static std::vector<std::pair<DWORD, HWND>>& expected() { static auto& v = *new std::vector<std::pair<DWORD, HWND>>; return v; }
static std::atomic<uint64_t> g_expectGen{0};

void drainSentinelSeen(DWORD tid, uint64_t gen)
{
    if (gen != g_expectGen.load()) return;
    std::lock_guard<std::mutex> l(seMtx());
    auto& e = expected();
    e.erase(std::remove_if(e.begin(), e.end(), [&](const std::pair<DWORD, HWND>& p) { return p.first == tid; }), e.end());
}

// the sentinel goes to a window that exists: the one last posted to, else any top-level of that thread. A thread without a window
// has nothing of ours left to retrieve.
struct LiveCtx { HWND h; };
static BOOL CALLBACK enumLive(HWND h, LPARAM l) { ((LiveCtx*)l)->h = h; return FALSE; }
static HWND liveWindowOf(DWORD tid, HWND prefer)
{
    if (prefer && IsWindow(prefer) && GetWindowThreadProcessId(prefer, nullptr) == tid) return prefer;
    LiveCtx c{ nullptr };
    EnumThreadWindows(tid, enumLive, (LPARAM)&c);
    return c.h;
}

struct ForceScope { bool old; ForceScope() : old(t_force) { t_force = true; } ~ForceScope() { t_force = old; } };

// Test seam (`_sim clipgapcmd=0xHWND:ID[+0xHWND:ID...]`, VCURSOR_TEST=1 only): WM_COMMANDs that the DRAIN itself sends, once, to windows of THIS process (a window of another
// process is refused when armed and again when sent: its clipboard is not the private one) in the gap between
// the first clipboard reset and the CAS that leaves Draining. The session is Draining there (virt() true) and stays so until the send has been
// handled, so what the app does with the clipboard in answer (a copy, a listener) always goes to the private clipboard, by construction. No test posts a
// clipboard command to the app itself: outside the drain nothing guarantees the state at the moment the app handles it.
static std::mutex& gapMtx() { static std::mutex& m = *new std::mutex; return m; }
static std::vector<std::pair<HWND, UINT>>& gapSends() { static auto& v = *new std::vector<std::pair<HWND, UINT>>; return v; }

void testSetClipGapSends(const std::string& spec)
{
    std::vector<std::pair<HWND, UINT>> v;
    for (size_t p = 0; p < spec.size();) {
        size_t e = spec.find('+', p);
        if (e == std::string::npos) e = spec.size();
        std::string item = spec.substr(p, e - p);
        size_t c = item.find(':');
        if (c != std::string::npos) {
            HWND h = (HWND)(uintptr_t)strtoull(item.substr(0, c).c_str(), nullptr, 16);
            UINT id = (UINT)strtoul(item.c_str() + c + 1, nullptr, 10);
            if (h && id && isOwnWindow(h)) v.push_back({ h, id });
            else logf("test seam: window %p is not a window of this process (or no command): not armed", h);
        }
        p = e + 1;
    }
    std::lock_guard<std::mutex> l(gapMtx());
    gapSends() = v;
}

static void runClipGapSends()
{
    std::vector<std::pair<HWND, UINT>> v;
    { std::lock_guard<std::mutex> l(gapMtx()); v.swap(gapSends()); }
    for (auto& s : v) {
        if (!IsWindow(s.first)) { logf("test seam: window %p is gone, command %u not sent", s.first, s.second); continue; }
        if (!isOwnWindow(s.first)) { logf("test seam: window %p does not belong to this process, command %u not sent", s.first, s.second); continue; }   // the handle may have been reused since it was armed
        DWORD_PTR r = 0;
        bool done = SendMessageTimeoutW(s.first, WM_COMMAND, MAKEWPARAM(s.second, 0), 0, SMTO_NORMAL, 10000, &r) != 0;
        // a timed-out send stays queued and runs whenever the thread pumps again: the drain does not go on (no CAS) until it has, or the thread / window is gone
        while (!done && IsWindow(s.first) && !g_shutdown) done = SendMessageTimeoutW(s.first, WM_NULL, 0, 0, SMTO_NORMAL, 1000, &r) != 0;
        logf("test seam: command %u sent to window %p in the drain gap, session still Draining: %s", s.second, s.first, done ? "handled" : "window gone or shutdown");
    }
}

void drainNow(const char* who)
{
    uint64_t w = g_sess.load();
    if (sessSt(w) != ST_DRAINING) return;
    uint64_t g = sessGen(w); Rs why = sessRs(w);
    ULONGLONG t0 = GetTickCount64();
    { std::lock_guard<std::recursive_mutex> barrier(postLock()); }   // every post that passed the gate while Attached has been made
    ForceScope force;
    try { refreshHooksSync(); } catch (...) {}
    try { releaseForDrain(); } catch (...) {}
    // sentinel: one per destination thread, behind everything posted above; the thread's WH_GETMESSAGE hook sees it when it
    // is retrieved, so every message posted in gen g was retrieved while virt was still true
    std::vector<std::pair<DWORD, HWND>> threads;
    { std::lock_guard<std::recursive_mutex> l(postLock()); threads = dests(); dests().clear(); }
    // gpost posts only to threads with the filter and a filter goes only with its thread, so every destination has one. Were one missing,
    // its sentinel could never be seen: it stays in the wait (to the bound, then drain-abandoned) instead of being dropped as if done.
    for (auto& t : threads) if (!hasThreadHook(t.first)) logf("drain gen %llu: thread %lu has no input filter (bug): waiting for it to the bound", (unsigned long long)g, t.first);
    for (auto& t : threads) t.second = liveWindowOf(t.first, t.second);
    threads.erase(std::remove_if(threads.begin(), threads.end(), [](const std::pair<DWORD, HWND>& t) { return !t.second; }), threads.end());
    {
        std::lock_guard<std::mutex> l(seMtx());
        expected() = threads;
        g_expectGen = g;
    }
    for (auto& t : threads) {
        BOOL r = PostMessageW(t.second, g_drainMsg, (WPARAM)g, 0);
        logf("drain gen %llu: sentinel %u to window %p of thread %lu: %s", (unsigned long long)g, g_drainMsg, t.second, t.first, r ? "posted" : "FAILED");
    }
    bool soft = false, timeout = false;
    for (;;) {
        std::vector<std::pair<DWORD, HWND>> repost;
        {
            std::lock_guard<std::mutex> l(seMtx());
            auto& e = expected();
            for (size_t i = 0; i < e.size();) {   // a gone thread counts as seen; a gone window loses the sentinel queued to it: send it to another window of the thread
                HANDLE th = OpenThread(SYNCHRONIZE, FALSE, e[i].first);
                bool dead = !th || WaitForSingleObject(th, 0) == WAIT_OBJECT_0;
                if (th) CloseHandle(th);
                if (!dead && !IsWindow(e[i].second)) {
                    HWND n = liveWindowOf(e[i].first, nullptr);
                    if (n) { e[i].second = n; repost.push_back(e[i]); } else dead = true;
                }
                if (dead) e.erase(e.begin() + i); else ++i;
            }
            if (e.empty()) break;
        }
        for (auto& t : repost) {
            BOOL r = PostMessageW(t.second, g_drainMsg, (WPARAM)g, 0);
            logf("drain gen %llu: sentinel re-posted to window %p of thread %lu (its window was destroyed): %s", (unsigned long long)g, t.second, t.first, r ? "posted" : "FAILED");
        }
        ULONGLONG el = GetTickCount64() - t0;
        if (el > 250 && !soft) { soft = true; logf("drain gen %llu: still waiting for the app threads after 250 ms", (unsigned long long)g); }
        if (el > 5000) { timeout = true; break; }
        if (g_shutdown) break;
        Sleep(2);
    }
    g_expectGen = 0;
    if (timeout) logf("drain-abandoned gen %llu: an app thread did not retrieve the release messages in 5 s", (unsigned long long)g);
    g_lastDrain = timeout ? 2 : 1;
    resetKeyboard();
    clipReset();   // the private clipboard ends with the session; the owner's real one was never touched
    runClipGapSends();   // test seam: the app uses the private clipboard in the gap before the CAS, commanded from inside the drain
    try { virtMaximizeResetAll(); } catch (...) {}   // virtual maximise does not outlive the session
    try { unparkAll(); } catch (...) {}
    for (;;) {   // the reason may have been escalated to human while we drained: finish with the word as it is now
        uint64_t cur = g_sess.load();
        if (sessSt(cur) != ST_DRAINING || sessGen(cur) != g) { logf("drain: the word changed under the drain owner (bug)"); break; }
        why = sessRs(cur);
        St to = why == RS_HUMAN ? ST_AUTO : ST_DETACHED;
        if (casSess(cur, packSess(to, why, g))) break;
    }
    clipReset();   // what the app put into the private clipboard while the state was still Draining (virt() is true until the CAS above): owner told, listeners registered for real
    try { virtMaximizeResetAll(); } catch (...) {}   // an app thread may have maximised after the first reset, while still Draining
    logf("drain gen %llu by %s done in %llu ms (%s)", (unsigned long long)g, who, (unsigned long long)(GetTickCount64() - t0), timeout ? "timeout" : "all");
}

// ---- the worker's part ------------------------------------------------------------------------------------------
void idleCheck()
{
    int idle = g_idleSec;
    if (idle <= 0) return;
    uint64_t w = g_sess.load();
    if (sessSt(w) != ST_ATTACHED && sessSt(w) != ST_CONTESTED) return;   // a dead controller must end a fight too
    if (GetTickCount64() - g_lastCmdTick > (ULONGLONG)idle * 1000) requestDrain(RS_IDLE, "no command for the idle time (the controller is gone)");
}

void sessionTick()
{
    idleCheck();
    if (sessSt(g_sess.load()) != ST_DRAINING) return;
    std::unique_lock<std::mutex> l(cmdMtx(), std::try_to_lock);
    if (l.owns_lock()) drainNow("worker");
}

} // namespace vc
