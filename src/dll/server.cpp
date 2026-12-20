// SPDX-License-Identifier: GPL-3.0-only
// see LICENSE (additional term on the name)
// The command pipe: \\.\pipe\vcursor-<pid>. One thread per connection (the overlay keeps one open and polls `status`;
// every CLI call opens its own), the input-producing commands are serialised by one lock.
// The DLL is never unloaded: `detach` only switches to pass-through (a DLL that unmaps itself while hook trampolines,
// message threads or a late TranslateMessage may still run in it is a crash waiting for the right timing).
#include <map>
#include <thread>
#include "protocol.h"
#include "state.h"

namespace vc {

static std::atomic<bool> g_posInit{false};
static std::string& g_hookReport = *new std::string;

struct Args {
    std::vector<std::string> pos;
    std::map<std::string, std::string> kv;
    std::string get(const char* k, const char* def = "") const { auto it = kv.find(k); return it == kv.end() ? def : it->second; }
    bool has(const char* k) const { return kv.count(k) != 0; }
};

static Args parseArgs(const std::vector<std::string>& w)
{
    Args a;
    for (size_t i = 1; i < w.size(); ++i) {
        size_t eq = w[i].find('=');
        bool isKv = eq != std::string::npos && eq > 0 && isalpha((unsigned char)w[i][0]);
        if (isKv) a.kv[w[i].substr(0, eq)] = vcursor::unesc(w[i].substr(eq + 1));
        else a.pos.push_back(w[i]);
    }
    return a;
}

static bool toInt(const std::string& s, int& v)
{
    char* e = nullptr;
    long x = strtol(s.c_str(), &e, 10);
    if (s.empty() || *e) return false;
    v = (int)x;
    return true;
}

static bool toBtn(const std::string& s, Btn& b)
{
    if (s.empty() || s == "l" || s == "left") b = BTN_L;
    else if (s == "r" || s == "right") b = BTN_R;
    else if (s == "m" || s == "middle") b = BTN_M;
    else return false;
    return true;
}

static std::string ok(const std::string& s = "") { return s.empty() ? "ok" : "ok " + s; }
static std::string err(const std::string& s) { return "err " + s; }

static std::string fmtHwnd(HWND h) { char b[32]; snprintf(b, sizeof b, "0x%llX", (unsigned long long)(uintptr_t)h); return b; }

static std::string statusLine()
{
    POINT p = getPos();
    char c[16]; snprintf(c, sizeof c, "%06X", colorRef().load());
    char b[640];
    HWND foc = g_focus.load();
    if (foc && (!IsWindow(foc) || !isOwnWindow(foc))) foc = nullptr;
    snprintf(b, sizeof b, "active=%d x=%ld y=%ld btn=%d keys=%s seq=%u cx=%d cy=%d cb=%d color=%s main=%s fg=%s focus=%s name=%s",
             virt() ? 1 : 0, p.x, p.y, g_buttons.load(), heldKeys().c_str(), g_clickSeq.load(), g_clickX.load(), g_clickY.load(), g_clickBtn.load(), c,
             fmtHwnd(g_main).c_str(), fmtHwnd(g_fgRoot).c_str(), fmtHwnd(foc).c_str(), vcursor::esc(getName()).c_str());
    return std::string(b) + " " + statusFields();
}

static bool needPoint(const Args& a, size_t at, POINT& p)
{
    int x, y;
    if (a.pos.size() < at + 2 || !toInt(a.pos[at], x) || !toInt(a.pos[at + 1], y)) return false;
    p = POINT{ x, y };
    return true;
}

// Runs under the command lock, so nobody else can be draining: an orphaned Draining (requested by another thread, not yet
// drained) is finished here.
static std::string handleAttach(const Args& a)
{
    // parking is experimental (README: Known issues (parking)): refused before anything changes unless the caller says park=experimental
    // (the CLI's --experimental-park); an old controller or a raw pipe client sending park=1 cannot park by accident
    std::string pk = a.get("park");
    if (!pk.empty() && pk != "0" && pk != "experimental") return err("parking is experimental and off: opt in with --experimental-park (known issues: README.md, \"Known issues (parking)\")");
    uint64_t w = g_sess.load();
    if (sessSt(w) == ST_ATTACHED || sessSt(w) == ST_CONTESTED) requestDrain(RS_CMD, "re-attach");
    drainNow("attach");
    w = g_sess.load();
    if (sessSt(w) != ST_DETACHED && sessSt(w) != ST_AUTO) return refusal(w);
    HWND m = nullptr;
    if (a.has("main")) m = (HWND)(uintptr_t)strtoull(a.get("main").c_str(), nullptr, 16);
    if (!m || !IsWindow(m) || !isOwnWindow(m)) m = pickMainWindow();
    // fail closed: without the input filter on every own GUI thread, real input would reach the app while virtual and the drain could
    // not tell when the app retrieved what we posted (it would release under the app's feet: a late handler's SetCursorPos goes real).
    // Checked before the gate: a refused attach changes nothing, the real foreground included (handback=1 gives it away in the gate)
    refreshHooksSync();
    std::string fm = filterMissing(false);
    if (!fm.empty()) {
        logf("attach refused: no input filter on %s", fm.c_str());
        return err("input filter not installed on " + fm + ": attach refused, nothing is virtual and nothing was sent to the app");
    }
    std::string gate = attachGate(a.get("handback") == "1");   // never become virtual under the human's hands
    if (!gate.empty()) return err(gate);
    g_main = m;
    setAppActThread(m);   // fix the thread that receives virtual WM_ACTIVATEAPP for this generation (unaffected by `set main=`)
    if (a.has("name")) setName(a.get("name"));
    if (a.has("color")) colorRef() = (uint32_t)strtoul(a.get("color").c_str(), nullptr, 16);
    int idle;
    g_idleSec = 600;   // every attach starts from the default (a short --idle of an earlier attach must not stick)
    if (a.has("idle") && toInt(a.get("idle"), idle)) g_idleSec = idle;
    if (!g_posInit.exchange(true) && m) {   // first attach: start in the middle of the window
        RECT r; GetClientRect(m, &r);
        POINT c{ (r.right - r.left) / 2, (r.bottom - r.top) / 2 };
        ClientToScreen(m, &c);
        setPos(c);
    }
    resetKeyboard();
    clipReset();   // a new session starts with an empty private clipboard (never a copy of the owner's)
    g_fgRoot = m;
    // the app's own focus (a dialog's default control, an Edit being edited) is where keys go until it moves the focus
    g_focus = nullptr;
    if (m) {
        GUITHREADINFO gi{ sizeof gi };
        if (GetGUIThreadInfo(GetWindowThreadProcessId(m, nullptr), &gi) && gi.hwndFocus && isOwnWindow(gi.hwndFocus)) g_focus = gi.hwndFocus;
    }
    g_lastCmdTick = GetTickCount64();
    uint64_t gen = 0;
    if (!toAttached(&gen)) return err("attach raced with another state change: retry");
    logf("attach gen=%llu main=%p", (unsigned long long)gen, m);
    guardRecheckAfterAttach();   // a foreground event that arrived while we were still Detached was ignored
    {   // the re-check may have ended in Contested (a failed give-back) or Draining(human): leave the session clean, not virtual
        uint64_t w2 = g_sess.load();
        if (sessSt(w2) != ST_ATTACHED) {
            bool contested = sessSt(w2) == ST_CONTESTED;
            if (contested) requestDrain(RS_CMD, "attach: the app took the real foreground and could not be given back");
            drainNow("attach");
            if (contested) return err("target has the real foreground and handing it back failed (attach refused, nothing is virtual)");
            return refusal(g_sess.load());
        }
    }
    notifyAppActivate(true);   // align app-level WM_ACTIVATEAPP state with virtual foreground (no real activation)
    std::string parked;
    if (pk == "experimental") { g_park = true; parked = " parked=" + std::to_string(parkAll()); }
    return ok("pid=" + std::to_string(g_pid) + " gen=" + std::to_string((unsigned long long)gen) + " main=" + fmtHwnd(m) + parked + " hooks=\"" + g_hookReport + "\"");
}

static std::string runInput(const std::string& cmd, const Args& a, const std::string& line);
static std::string testCommand(const std::string& cmd, const Args& a, const std::string& line);

static std::string handle(const std::string& line)
{
    auto w = vcursor::words(line);
    if (w.empty()) return err("empty");
    const std::string& cmd = w[0];

    if (cmd == "hello") {   // dll= lets the CLI tell a resident older build from the one it just injected
        wchar_t path[MAX_PATH] = L"";
        GetModuleFileNameW(g_self, path, MAX_PATH);
        return ok("vcursor=1 pid=" + std::to_string(g_pid) + " active=" + (virt() ? "1" : "0") + " " + statusFields() + " dll=" + vcursor::esc(vcursor::narrow(path)));
    }
    if (cmd == "status") return ok(statusLine());
    if (cmd == "calls") {
        Args a = parseArgs(w);
        return ok(std::string("hooks=\"") + g_hookReport + "\" fg-restored=" + std::to_string(g_fgRestored.load()) + " fg-restore-failed=" +
                  std::to_string(g_fgRestoreFailed.load()) + " fg-unresolved=" + std::to_string(g_fgUnresolved.load()) + callsReport(a.get("callers") == "1"));
    }

    Args a = parseArgs(w);
    if (cmd == "detach") {   // the session leaves Attached BEFORE we wait for the lock, so a running command aborts and lets go of it
        St s = sessSt(g_sess.load());
        if (s == ST_ATTACHED || s == ST_CONTESTED) requestDrain(RS_CMD, "detach");
        std::lock_guard<std::mutex> lock(cmdMtx());
        drainNow("detach");
        logf("detach");
        return ok("drained=" + drainResult() + " " + statusFields());
    }
    if (testSeamOn() && cmd[0] == '_') return testCommand(cmd, a, line);
    std::lock_guard<std::mutex> lock(cmdMtx());
    if (cmd == "attach") return handleAttach(a);
    if (cmd == "set") {
        if (a.has("name")) setName(a.get("name"));
        if (a.has("color")) colorRef() = (uint32_t)strtoul(a.get("color").c_str(), nullptr, 16);
        // main=: the anchor window; keepfg=1 (the CLI putting the anchor back after a command that had --hwnd) leaves the virtual foreground alone
        if (a.has("main")) { HWND m = (HWND)(uintptr_t)strtoull(a.get("main").c_str(), nullptr, 16); if (isOwnWindow(m)) { g_main = m; if (a.get("keepfg") != "1") g_fgRoot = m; } }
        return ok();
    }
    if (cmd == "hit") {
        POINT p;
        if (!needPoint(a, 0, p)) return err("usage: hit X Y");
        return ok(hitInfo(p));
    }
    if (cmd == "zoomed") {   // what the app's IsZoomed / GetWindowPlacement say (the CLI's `windows`)
        std::string z = zoomedReport();
        return ok(z.empty() ? z : z.substr(1));
    }
    uint64_t w0 = g_sess.load();
    if (sessSt(w0) != ST_ATTACHED) return refusal(w0);
    struct GenScope { GenScope(uint64_t g) { t_gen = g; } ~GenScope() { t_gen = 0; } } genScope(sessGen(w0));
    g_lastCmdTick = GetTickCount64();
    try {
        std::string r = runInput(cmd, a, line);
        g_lastCmdTick = GetTickCount64();
        return r;
    } catch (const Aborted& ab) {
        logf("command %s aborted: %s", cmd.c_str(), rsName(ab.reason));
        return err(std::string("aborted:") + rsName(ab.reason) + (ab.reason == RS_ABORT ? " " + filterField() : ""));
    }
}

// the input-producing commands; every post inside goes through the gate (state.h)
static std::string runInput(const std::string& cmd, const Args& a, const std::string& line)
{
    std::vector<int> hold, mid;
    if (!parseModifiers(a.get("hold"), hold)) return err("bad hold= (use alt,ctrl,shift)");
    if (!parseModifiers(a.get("mid"), mid)) return err("bad mid= (use alt,ctrl,shift)");
    Btn btn;
    if (!toBtn(a.get("btn"), btn)) return err("bad btn= (l, r, m)");
    int delay = 12;
    if (a.has("delay") && !toInt(a.get("delay"), delay)) return err("bad delay=");

    POINT p;
    if (cmd == "move") {   // steps=n: in n relative steps from where the cursor is (a drag held open by `down`)
        if (!needPoint(a, 0, p)) return err("usage: move X Y [steps=n]");
        int steps = 1;
        if (a.has("steps") && (!toInt(a.get("steps"), steps) || steps < 1 || steps > 1000)) return err("bad steps= (1..1000)");
        return ok(doMove(p, steps, delay));
    }
    if (cmd == "menu") {
        if (a.pos.empty()) return err("usage: menu \"File>Save\"");
        std::string r = doMenu(vcursor::unesc(a.pos[0]));
        return r.rfind("err ", 0) == 0 ? r : ok(r);
    }
    if (cmd == "menubar") {   // WM_SYSCOMMAND SC_KEYMENU: the keyboard route into the native menu bar (see README: mouse cannot)
        HWND m = g_main;
        if (!m || !IsWindow(m)) return err("no window");
        WPARAM ch = a.pos.empty() ? 0 : (WPARAM)(unsigned char)a.pos[0][0];
        gpost(m, WM_SYSCOMMAND, SC_KEYMENU, (LPARAM)ch);
        return ok();
    }
    if (cmd == "down" || cmd == "up") {   // one half of a click: for holding a button across other commands
        if (a.pos.size() >= 2 && !needPoint(a, 0, p)) return err("usage: " + cmd + " [X Y]");
        std::string note;
        if (cmd == "down" && btn == BTN_L) {   // the help button refuses, the title bar / a border says the window will not follow
            POINT at = a.pos.size() >= 2 ? p : getPos();
            std::string r = ncRefusal(at, false);
            if (!r.empty()) return r;
            note = ncNote(at);
        }
        if (a.pos.size() >= 2) { mouseMove(p); Sleep(20); }
        mouseButton(btn, cmd == "down");
        return ok(note);
    }
    if (cmd == "keydown" || cmd == "keyup") {   // hold keys across commands (a modifier through a drag made of down / move / up)
        if (a.pos.empty()) return err("usage: " + cmd + " KEY (e.g. alt, shift, ctrl+alt, space)");
        std::string r = doKeyHold(a.pos[0], cmd == "keydown");
        return r.empty() ? err("unknown key: " + a.pos[0]) : ok(r);
    }
    if (cmd == "click") {
        if (!needPoint(a, 0, p)) return err("usage: click X Y");
        int count = 1;
        if (a.has("count") && !toInt(a.get("count"), count)) return err("bad count=");
        std::string r = doClick(p, btn, std::max(1, std::min(count, 3)), hold, delay);
        return r.rfind("err ", 0) == 0 ? r : ok(r);
    }
    if (cmd == "drag") {
        POINT q;
        if (!needPoint(a, 0, p) || !needPoint(a, 2, q)) return err("usage: drag X0 Y0 X1 Y1");
        int steps = 20;
        if (a.has("steps") && !toInt(a.get("steps"), steps)) return err("bad steps=");
        std::string r = doDrag(p, q, steps, btn, hold, mid, delay);
        return r.rfind("err ", 0) == 0 ? r : ok(r);
    }
    if (cmd == "wheel") {
        int delta;
        if (!needPoint(a, 0, p) || a.pos.size() < 3 || !toInt(a.pos[2], delta)) return err("usage: wheel X Y DELTA");
        int count = 1;
        if (a.has("count") && !toInt(a.get("count"), count)) return err("bad count=");
        return ok(doWheel(p, delta, std::max(1, count), a.get("h") == "1", hold));
    }
    if (cmd == "sync") {   // wait-idle: every GUI thread has worked through what was posted to it
        int to = 5000;
        if (a.has("timeout") && !toInt(a.get("timeout"), to)) return err("bad timeout=");
        return doSync(to);
    }
    if (cmd == "clipboard") {   // the process's private clipboard (clip.cpp)
        if (a.pos.empty()) return err("usage: clipboard get | clipboard set <text>");
        return clipCommand(a.pos[0], a.pos.size() > 1 ? a.pos[1] : "");
    }
    if (cmd == "key") {
        if (a.pos.empty()) return err("usage: key COMBO");
        std::string r = doKey(a.pos[0]);
        return r.empty() ? err("unknown key combo: " + a.pos[0]) : ok();
    }
    if (cmd == "type") {
        // everything after "type " is one percent-escaped word
        std::string text = line.size() > 5 ? vcursor::unesc(line.substr(5)) : "";
        return ok(doType(vcursor::widen(text)));
    }
    return err("unknown command: " + cmd);
}

// ---- pipe plumbing -------------------------------------------------------------------------------------
// Pipe I/O is overlapped: a blocking wait per connection instead of a 2 ms polling loop, and the wait ends on shutdown.
struct Io {
    HANDLE ev = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    ~Io() { if (ev) CloseHandle(ev); }
    // waits for a pending operation; false: the pipe broke or the DLL is shutting down
    bool finish(HANDLE pipe, OVERLAPPED& ov, BOOL started, DWORD& n)
    {
        if (!started) {
            if (GetLastError() != ERROR_IO_PENDING) return false;
            for (;;) {
                DWORD w = WaitForSingleObject(ev, 500);
                if (w == WAIT_OBJECT_0) break;
                if (w == WAIT_TIMEOUT && !g_shutdown) continue;
                // shutdown or WAIT_FAILED / ABANDONED: the kernel still owns `ov` until the operation completes: cancel it and wait
                CancelIoEx(pipe, &ov);
                DWORD ignored;
                GetOverlappedResult(pipe, &ov, &ignored, TRUE);
                return false;
            }
        }
        return GetOverlappedResult(pipe, &ov, &n, FALSE) != 0;
    }
};

static bool pipeRead(Io& io, HANDLE pipe, char* buf, DWORD cap, DWORD& n)
{
    OVERLAPPED ov{}; ov.hEvent = io.ev; ResetEvent(io.ev);
    return io.finish(pipe, ov, ReadFile(pipe, buf, cap, nullptr, &ov), n) && n;
}

static bool pipeWrite(Io& io, HANDLE pipe, const std::string& data)
{
    OVERLAPPED ov{}; ov.hEvent = io.ev; ResetEvent(io.ev);
    DWORD n = 0;
    return io.finish(pipe, ov, WriteFile(pipe, data.data(), (DWORD)data.size(), nullptr, &ov), n);
}

static DWORD WINAPI connMain(LPVOID param)
{
    HANDLE pipe = (HANDLE)param;
    SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    Io io;
    std::string buf;
    while (!g_shutdown && buf.size() < (1u << 20)) {
        char tmp[4096]; DWORD n = 0;
        if (!pipeRead(io, pipe, tmp, sizeof tmp, n)) break;   // client gone
        buf.append(tmp, n);
        size_t nl;
        while ((nl = buf.find('\n')) != std::string::npos) {
            std::string line = buf.substr(0, nl);
            buf.erase(0, nl + 1);
            if (!line.empty() && line.back() == '\r') line.pop_back();
            std::string reply;
            try { reply = handle(line); } catch (...) { reply = "err internal exception"; }
            reply += "\n";
            pipeWrite(io, pipe, reply);
        }
    }
    DisconnectNamedPipe(pipe);
    CloseHandle(pipe);
    return 0;
}

static DWORD WINAPI listenMain(LPVOID)
{
    SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    std::wstring name = vcursor::pipeName(g_pid);
    Io io;
    while (!g_shutdown) {
        HANDLE pipe = CreateNamedPipeW(name.c_str(), PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED,
                                       PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS,
                                       PIPE_UNLIMITED_INSTANCES, 65536, 65536, 0, nullptr);
        if (pipe == INVALID_HANDLE_VALUE) { logf("CreateNamedPipe failed %lu", GetLastError()); Sleep(200); continue; }
        OVERLAPPED ov{}; ov.hEvent = io.ev; ResetEvent(io.ev);
        BOOL c = ConnectNamedPipe(pipe, &ov);
        DWORD n = 0;
        bool connected = c || GetLastError() == ERROR_PIPE_CONNECTED || io.finish(pipe, ov, FALSE, n);
        if (g_shutdown || !connected) { CloseHandle(pipe); continue; }
        HANDLE t = CreateThread(nullptr, 0, connMain, pipe, 0, nullptr);
        if (t) CloseHandle(t); else CloseHandle(pipe);
    }
    return 0;
}

static DWORD WINAPI workerMain(LPVOID)
{
    markWorkerThread();
    SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    while (!g_shutdown) {
        static ULONGLONG lastMon = 0;
        if (GetTickCount64() - lastMon > 500) { lastMon = GetTickCount64(); try { refreshMonitors(); } catch (...) {} }
        try { sessionTick(); workerTick(); } catch (...) {}
        try { hooksServiceWorker(); } catch (...) {}
        WaitForSingleObject(g_wake, 16);   // woken at once by an app warp / TrackMouseEvent / drain request, else every 16 ms
    }
    return 0;
}

static void CALLBACK fgEvent(HWINEVENTHOOK, DWORD, HWND h, LONG, LONG, DWORD, DWORD)
{
    try { guardOnForeground(h); } catch (...) {}
}

// Foreground changes arrive as events (not by polling): the last-line guard in onForegroundEvent and g_realFgOurs live on them.
static DWORD WINAPI fgMain(LPVOID)
{
    SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    HWINEVENTHOOK hk = SetWinEventHook(EVENT_SYSTEM_FOREGROUND, EVENT_SYSTEM_FOREGROUND, nullptr, fgEvent, 0, 0, WINEVENT_OUTOFCONTEXT);
    if (!hk) logf("SetWinEventHook failed %lu", GetLastError());
    guardOnForeground(realForeground());   // initial state (history)
    while (!g_shutdown) {
        MsgWaitForMultipleObjects(0, nullptr, FALSE, 250, QS_ALLINPUT);
        MSG m;
        while (PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE)) { TranslateMessage(&m); DispatchMessageW(&m); }
    }
    if (hk) UnhookWinEvent(hk);
    return 0;
}

// ---- test seam (env VCURSOR_TEST=1, never in a normal run) -------------------------------------------------
static std::string testCommand(const std::string& cmd, const Args& a, const std::string& line)
{
    (void)line;
    if (cmd == "_unit") return ok(runUnitTests());
    if (cmd == "_unit-clip") return ok(clipUnitTests(a.get("only") == "l2"));
    if (cmd == "_sim") {
        std::vector<std::pair<std::string, std::string>> kv(a.kv.begin(), a.kv.end());
        return ok(simCommand(kv));
    }
    if (cmd == "_stats") {
        return ok(statusFields() + inputFilterStats() + " downs=" + std::to_string(g_nDown.load()) + " ups=" + std::to_string(g_nUp.load()) +
                  " buttons=" + std::to_string(g_buttons.load()));
    }
    if (cmd == "_conv") {   // _conv X Y [ctx=system|unaware]: physical point -> that view, and back
        POINT p;
        if (!needPoint(a, 0, p)) return err("usage: _conv X Y [ctx=system|unaware]");
        std::string c = a.get("ctx", "unaware");
        DpiKind k = c == "system" ? DK_SYSTEM : c == "pmv2" ? DK_IDENT : DK_UNAWARE;
        POINT v = physToView(p, k), back = viewToPhys(v, k);
        RECT pr{}, vr{};
        absRect(false, &pr); absRect(true, &vr);
        char b[320];
        snprintf(b, sizeof b, "phys=%ld,%ld view=%ld,%ld back=%ld,%ld primary=%ld,%ld,%ld,%ld virtdesk=%ld,%ld,%ld,%ld", p.x, p.y, v.x, v.y, back.x, back.y,
                 pr.left, pr.top, pr.right, pr.bottom, vr.left, vr.top, vr.right, vr.bottom);
        return ok(b);
    }
    if (cmd == "_nchit") {   // _nchit X Y hwnd=0x..: WM_NCHITTEST with the lParam in the physical space and in the window's view (a DPI measurement)
        POINT p;
        if (!needPoint(a, 0, p)) return err("usage: _nchit X Y hwnd=0x..");
        HWND h = (HWND)(uintptr_t)strtoull(a.get("hwnd").c_str(), nullptr, 16);
        if (!h || !IsWindow(h)) return err("no window");
        POINT v = viewOfWindow(h, p);
        DWORD_PTR rp = 99, rv = 99;
        SendMessageTimeoutW(h, WM_NCHITTEST, 0, packPt(p.x, p.y), SMTO_ABORTIFHUNG, 300, &rp);
        SendMessageTimeoutW(h, WM_NCHITTEST, 0, packPt(v.x, v.y), SMTO_ABORTIFHUNG, 300, &rv);
        char b[200];
        snprintf(b, sizeof b, "phys=%ld,%ld view=%ld,%ld code-with-physical-lParam=%d code-with-view-lParam=%d", p.x, p.y, v.x, v.y, (int)rp, (int)rv);
        return ok(b);
    }
    if (cmd == "_s2c") {   // _s2c X Y hwnd=0x..: ScreenToClient of a physical point / its view under different thread contexts (a DPI measurement)
        POINT p;
        if (!needPoint(a, 0, p)) return err("usage: _s2c X Y hwnd=0x..");
        HWND h = (HWND)(uintptr_t)strtoull(a.get("hwnd").c_str(), nullptr, 16);
        if (!h || !IsWindow(h)) return err("no window");
        POINT v = viewOfWindow(h, p);
        POINT a1 = p, a2 = p, a3 = v, a4 = v;
        ScreenToClient(h, &a1);                                      // PMv2 thread, physical point
        { WindowDpiScope sc(h); ScreenToClient(h, &a2); a4 = v; ScreenToClient(h, &a4); }   // window's context: physical point, view point
        a3 = v; ScreenToClient(h, &a3);                              // PMv2 thread, view point
        char b[300];
        snprintf(b, sizeof b, "phys=%ld,%ld view=%ld,%ld pmv2:phys->%ld,%ld pmv2:view->%ld,%ld winctx:phys->%ld,%ld winctx:view->%ld,%ld", p.x, p.y, v.x, v.y,
                 a1.x, a1.y, a3.x, a3.y, a2.x, a2.y, a4.x, a4.y);
        return ok(b);
    }
    if (cmd == "_race") {   // _race attach-vs-abort N: a command thread hammers buttons and keys while the session is drained under it
        int n = 0;
        if (a.pos.size() < 2 || a.pos[0] != "attach-vs-abort" || !toInt(a.pos[1], n) || n < 1) return err("usage: _race attach-vs-abort N");
        std::lock_guard<std::mutex> lock(cmdMtx());
        unsigned bad = 0, aborted = 0, failed = 0;
        for (int i = 0; i < n; ++i) {
            Args none;
            std::string r = handleAttach(none);
            if (r.rfind("ok", 0) != 0) { ++failed; logf("race: attach failed: %s", r.c_str()); continue; }
            uint64_t gen = sessGen(g_sess.load());
            std::atomic<unsigned> ab{0};
            std::thread t([&]() {
                t_gen = gen;
                try { for (;;) { mouseButton(BTN_L, true); mouseButton(BTN_L, false); keyEvent('A', true); keyEvent('A', false); } }
                catch (const Aborted&) { ++ab; }
            });
            Sleep((DWORD)(i % 5));
            requestDrain(RS_CMD, "race");
            drainNow("race");
            t.join();
            aborted += ab;
            if (g_nDown.load() != g_nUp.load() || g_buttons.load() != 0 || (g_key['A'].load() & 0x80)) { ++bad; logf("race %d: downs=%u ups=%u buttons=%d", i, g_nDown.load(), g_nUp.load(), g_buttons.load()); }
        }
        return ok("race=" + std::to_string(n) + " bad=" + std::to_string(bad) + " aborted=" + std::to_string(aborted) + " attach-failed=" + std::to_string(failed) + " " + statusFields());
    }
    return err("unknown test command: " + cmd);
}

bool startServer()
{
    g_lastCmdTick = GetTickCount64();
    g_wake = CreateEventW(nullptr, FALSE, FALSE, nullptr);   // auto-reset, never closed
    g_rtlShutdown = (BOOLEAN(NTAPI*)(void))GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "RtlDllShutdownInProgress");
    std::string rep;
    bool hooked = installHooks(rep);
    g_hookReport = rep;
    logf("hooks: %s (%s)", hooked ? "ok" : "FAILED", rep.c_str());
    if (!hooked) return false;
    guardInit();
    refreshMonitors();
    casSess(g_sess.load(), packSess(ST_DETACHED, RS_NONE, 0));
    for (LPTHREAD_START_ROUTINE f : { (LPTHREAD_START_ROUTINE)listenMain, (LPTHREAD_START_ROUTINE)workerMain, (LPTHREAD_START_ROUTINE)fgMain })
        if (HANDLE t = CreateThread(nullptr, 0, f, nullptr, 0, nullptr)) CloseHandle(t);
    return true;
}

} // namespace vc
