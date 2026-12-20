// SPDX-License-Identifier: GPL-3.0-only
// see LICENSE (additional term on the name)
// vcursor.exe: controller CLI. The interface below is stable (README.md, USAGE.md, the MCP server depend on it).
//   vcursor <cmd> (--pid <pid> | --target <name> | --title <substring>) [--hwnd <hex>] [--screen] [--name s] [--color rrggbb] ...
#include <objidl.h>
#include <shellscalingapi.h>
#include <gdiplus.h>
#include <tlhelp32.h>
#include <fcntl.h>
#include <io.h>
#include <algorithm>
#include <cstdio>
#include <vector>
#include "ctl.h"
#include "mainwin.h"
#include "targetpolicy.h"
#include "typeguard.h"

namespace vcursor {

struct Cli {
    std::string cmd;
    std::vector<std::string> pos;
    std::map<std::string, std::string> opt;
    bool has(const char* k) const { return opt.count(k) != 0; }
    std::string get(const char* k, const char* def = "") const { auto it = opt.find(k); return it == opt.end() ? def : it->second; }
};

// ---- output: straight to stdout / stderr, captured per step by `run`, or per request by `serve` ---------------------
struct Sink { bool capture = false; std::string out, err; };
static Sink g_sink;   // one step of `run`
static Sink g_req;    // one request of `serve`: what the command would have written to stdout / stderr (stdout is the reply channel there)
static const std::string* g_reqIn = nullptr;   // `serve`: the request's stdin (`run -`); the real stdin carries the requests

static void writeOut(const std::string& s)
{
    if (g_req.capture) g_req.out += s;
    else fputs(s.c_str(), stdout);
}

static void writeErr(const std::string& s)
{
    if (g_req.capture) g_req.err += s;
    else fputs(s.c_str(), stderr);
}

static void outLine(const std::string& s)
{
    if (g_sink.capture) g_sink.out += s + "\n";
    else writeOut(s + "\n");
}

static void noteLine(const std::string& s)   // a remark that is not the result (stderr, or the step's note)
{
    if (g_sink.capture) g_sink.err += s + "\n";
    else writeErr(s + "\n");
}

static int fail(int code, const std::string& msg)
{
    if (g_sink.capture) g_sink.err = msg;
    else writeErr(msg + "\n");
    return code;
}

static void usage()
{
    writeErr(
        "usage: vcursor <command> <target> [options]\n"
        "  target (one of): --pid <pid> | --title <substring of a window title> | --target <name> (a name the policy file defines)\n"
        "  policy: --policy <file> (else VCURSOR_POLICY, else vcursor-policy.json beside vcursor.exe), on top of %USERPROFILE%\\.vcursor\\policy.json\n"
        "          whenever that file exists (both apply); no policy file at all: every program may be targeted\n"
        "          --require-policy (or VCURSOR_REQUIRE_POLICY=1): refuse every command when there is no policy file\n"
        "  policy [test <image path> ...]   the policy in effect / the verdict for image paths (no target)\n"
        "  resolve                      the process id the target resolves to (changes nothing)\n"
        "  attach                       inject the DLL, start the overlay (--no-overlay: none)  [--name s] [--color rrggbb] [--idle sec] [--handback] [--experimental-park]\n"
        "                               (every command below attaches by itself when the target is not attached yet)\n"
        "  detach                       back to pass-through (the DLL stays in the target, idle), overlay exits\n"
        "  status | calls [--callers 0] | hit x y\n"
        "  windows                      text: the target's top-level windows (MAIN, VFG = virtual foreground, rect, zoomed, title), virtual focus, and any open popup menu (#32768) items\n"
        "  popup-menu [--hwnd H] [--screen]  text: read open native popup menu(s) (#32768) with item text, enabled/disabled, checked, submenu flag, rect and click center (at=x,y) in shot pixels\n"
        "  move x y [--steps n] | click x y | dblclick x y | rclick x y   [--hold alt,ctrl,shift] [--btn l|r|m]\n"
        "  drag x0 y0 x1 y1 [--steps n] [--hold alt|ctrl|shift,...] [--press-mid alt|...] [--delay ms]\n"
        "  wheel x y delta [--count n] [--h]     (delta 120 = one notch away from you)\n"
        "  down [x y] | up [x y]        press / release a button (--btn), to hold it across other commands\n"
        "  keydown <key> | keyup <key>  hold / release a key across commands, e.g. keydown alt\n"
        "                               a drag you can act on midway: keydown alt, down x y, move x y --steps 10, key esc, up, keyup alt\n"
        "  menu \"File>Save\"            invoke a native menu-bar item by its text (WM_COMMAND; the mouse cannot drive native menus)\n"
        "  menubar [mnemonic]           open the native menu bar by keyboard (then: key right/down/enter)\n"
        "  key <combo>                  e.g. ctrl+s, alt+f4, enter, shift+f10\n"
        "  type <text> [--any-focus]    one character at a time, each only while the virtual focus is a text field (Edit / RichEdit / owns a caret) in the foreground\n"
        "                               window and no popup menu is open: else `type refused (nothing typed)` / `type stopped (k of n characters typed)`;\n"
        "                               --any-focus (the MCP adapter's `type-raw` step) sends the whole text at once to whatever has the focus\n"
        "  clipboard get | clipboard set <text>    the target's own clipboard while attached (the owner's is never touched)\n"
        "  shot [--out file.png] [--region x y w h | --around-cursor [WxH] | --changed [margin]] [--scale n] [--no-cursor]\n"
        "       [--compare prev|<path>] [--tolerance N] [--settle [ms]] [--ignore x,y,w,h ...]\n"
        "                               without --compare: saves PNG (--out required); with --compare: text-only pixel diff + new/closed windows (--out optional)\n"
        "                               --changed crops to the changed bounding box + margin vs prev (falls back to 0.5x full window if scattered/large/no-prev)\n"
        "                               --settle waits for 2 consecutive frames to match (default 1500 ms for --compare/--changed, 0 for plain shot; --settle 0 disables)\n"
        "  wait <ms> | wait-idle [--timeout ms]    (idle: the UI thread answers and the window has not changed for 300 ms)\n"
        "  run <file|->                 one command per line (no `vcursor`, no target), plus `wait` / `wait-idle`; stops at the first error:\n"
        "                               err step <n> <command>: <reason>\n"
        "  serve                        (no target) a long-lived worker: one command per request on stdin (the MCP adapter's framing: main.cpp, serve)\n"
        "coordinates are pixels of the picture `shot` makes of the same window (same origin, same scale): click straight off a screenshot.\n"
        "--hwnd <hex> picks another window of the target; --screen: physical screen coordinates; --client (or VCURSOR_COORDS=client): relative to\n"
        "the client area's corner instead of the picture's (the older convention: the test scripts use it).\n");
}

static const char* kBoolOpts[] = { "screen", "client", "no-overlay", "h", "cursor", "no-cursor", "handback", "park", "experimental-park", "any-focus", "require-policy" };

static bool parseArgs(const std::vector<std::string>& args, Cli& c)
{
    if (args.empty()) return false;
    c.cmd = args[0];
    for (size_t i = 1; i < args.size(); ++i) {
        const std::string& a = args[i];
        if (a.size() > 2 && a[0] == '-' && a[1] == '-') {
            std::string k = a.substr(2);
            bool isBool = false;
            for (auto b : kBoolOpts) if (k == b) isBool = true;
            if (isBool) c.opt[k] = "1";
            else if (k == "region") {   // x y w h, or x,y,w,h
                if (i + 1 >= args.size()) return false;
                if (args[i + 1].find(',') != std::string::npos) c.opt[k] = args[++i];
                else {
                    if (i + 4 >= args.size()) return false;
                    c.opt[k] = args[i + 1] + "," + args[i + 2] + "," + args[i + 3] + "," + args[i + 4];
                    i += 4;
                }
            }
            else if (k == "around-cursor") {   // optional WxH (default 400x300)
                if (i + 1 < args.size() && args[i + 1].rfind("--", 0) != 0) c.opt[k] = args[++i];
                else c.opt[k] = "400x300";
            }
            else if (k == "changed") {   // optional margin px (default 24)
                if (i + 1 < args.size() && args[i + 1].rfind("--", 0) != 0) c.opt[k] = args[++i];
                else c.opt[k] = "24";
            }
            else if (k == "settle") {   // optional timeout ms (default 1500; 0 disables)
                if (i + 1 < args.size() && args[i + 1].rfind("--", 0) != 0) c.opt[k] = args[++i];
                else c.opt[k] = "1500";
            }
            else if (k == "ignore") {   // repeatable: x,y,w,h (or x1,y1,w1,h1;...) or 4 tokens x y w h
                if (i + 1 >= args.size()) return false;
                std::string val;
                if (args[i + 1].find(',') != std::string::npos || args[i + 1].find(';') != std::string::npos) {
                    val = args[++i];
                } else {
                    if (i + 4 >= args.size()) return false;
                    val = args[i + 1] + "," + args[i + 2] + "," + args[i + 3] + "," + args[i + 4];
                    i += 4;
                }
                if (c.opt.count(k) && !c.opt[k].empty()) c.opt[k] += ";" + val;
                else c.opt[k] = val;
            }
            else if (i + 1 < args.size()) c.opt[k] = args[++i];
            else return false;
        } else c.pos.push_back(a);
    }
    return true;
}

static bool num(const std::string& s, int& v)
{
    char* e = nullptr;
    long x = strtol(s.c_str(), &e, 10);
    if (s.empty() || *e) return false;
    v = (int)x;
    return true;
}

static std::wstring lowerW(std::wstring s) { for (auto& c : s) c = (wchar_t)towlower(c); return s; }

// ---- windows of the target ------------------------------------------------------------------------------
struct WinCtx { DWORD pid; std::vector<HWND> v; };
static BOOL CALLBACK enumWin(HWND h, LPARAM l)
{
    auto* c = (WinCtx*)l;
    DWORD p = 0;
    GetWindowThreadProcessId(h, &p);
    if (p == c->pid) c->v.push_back(h);
    return TRUE;
}

HWND pickMainWindow(DWORD pid)
{
    WinCtx c{ pid, {} };
    EnumWindows(enumWin, (LPARAM)&c);
    return chooseMainWindow(c.v);
}

static std::string winText(HWND h)
{
    wchar_t t[256] = L"";
    DWORD_PTR n = 0;
    SendMessageTimeoutW(h, WM_GETTEXT, 256, (LPARAM)t, SMTO_ABORTIFHUNG | SMTO_BLOCK, 300, &n);
    return narrow(t);
}

// a top-level window's title straight from the system (no message sent, so a busy app costs nothing: the old 300 ms timeout per window
// made `windows` slow when the UI thread was busy); winText stays for the focus control, whose text only the window itself knows
static std::string winTitle(HWND h)
{
    wchar_t t[256] = L"";
    titleNoWait(h, t, 256);
    return narrow(t);
}

static std::string winClass(HWND h)
{
    wchar_t c[128] = L"";
    GetClassNameW(h, c, 128);
    return narrow(c);
}

// ---- command plumbing ----------------------------------------------------------------------------------
static int send(DWORD pid, const std::string& line, bool printReply = true)
{
    std::string reply;
    if (!pipeCall(pid, line, reply)) return fail(1, reply);
    if (reply.rfind("ok", 0) != 0) return fail(1, reply.rfind("err ", 0) == 0 ? reply.substr(4) : reply);
    if (printReply) outLine(reply);
    return 0;
}

static std::string callReply(DWORD pid, const std::string& line, int& code, DWORD timeoutMs = 60000)
{
    std::string reply;
    code = 0;
    if (!pipeCall(pid, line, reply, timeoutMs)) { code = 1; return reply; }
    if (reply.rfind("ok", 0) != 0) { code = 1; return reply.rfind("err ", 0) == 0 ? reply.substr(4) : reply; }
    return reply;
}

// status of the DLL: false when there is no DLL in the target (never attached) or it does not answer
static bool queryStatus(DWORD pid, std::map<std::string, std::string>& kv)
{
    kv.clear();
    if (!pipeExists(pid)) return false;
    std::string reply;
    if (!pipeCall(pid, "status", reply, 5000) || reply.rfind("ok", 0) != 0) return false;
    kv = parseKv(reply);
    return true;
}

// ---- which process: --pid | --target | --title; only programs the target policy allows (src/common/targetpolicy.h) -----------------------
static std::wstring procImagePath(DWORD pid)   // "" when the image cannot be queried
{
    HANDLE p = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!p) return L"";
    wchar_t path[MAX_PATH * 2];
    DWORD n = (DWORD)(sizeof path / sizeof path[0]);
    std::wstring r;
    if (QueryFullProcessImageNameW(p, 0, path, &n)) r = path;
    CloseHandle(p);
    return r;
}

static std::wstring procBaseName(DWORD pid) { return policyBaseName(procImagePath(pid)); }

// ---- the target policy (src/common/targetpolicy.h, docs/policy.md) ---------------------------------------------------------
// Where it comes from: policyLoad (targetpolicy.h): the given policy (--policy <file>, else VCURSOR_POLICY, else vcursor-policy.json beside
// vcursor.exe: the build / release folder), and the per-user %USERPROFILE%\.vcursor\policy.json whenever it exists, under the given one: a
// program must be allowed by both. A policy that is found but cannot be read or parsed stops every command (exit 2): a broken file must
// never mean "no protection".
// --require-policy (or VCURSOR_REQUIRE_POLICY=1) also stops every command when there is no policy at all.
static std::wstring buildDir();
static Policy g_policy;
static std::vector<PolicyLayer> g_policyLayers;   // the files in effect, top first (handed to the DLL)
const Policy& currentPolicy() { return g_policy; }
const std::vector<PolicyLayer>& currentPolicyLayers() { return g_policyLayers; }

static std::wstring envW(const wchar_t* name)
{
    DWORD n = GetEnvironmentVariableW(name, nullptr, 0);
    if (n <= 1) return L"";
    std::wstring s(n, L'\0');
    DWORD got = GetEnvironmentVariableW(name, s.data(), n);
    if (!got || got >= n) return L"";
    s.resize(got);
    return s;
}

static bool policyRequired(const Cli& c)
{
    std::wstring r = envW(L"VCURSOR_REQUIRE_POLICY");
    return c.has("require-policy") || (!r.empty() && r != L"0");
}

// The policies in effect -> pol, layers: "" ok, else why the command must not run. besideDir and userFile: buildDir() and policyUserFile()
// for every command; the unit tests pass "" (no policy beside the exe) and paths of their own.
static std::string loadPolicyFrom(const std::wstring& given, const std::wstring& besideDir, const std::wstring& userFile, bool required,
                                  Policy& pol, std::vector<PolicyLayer>& layers)
{
    std::string err;
    if (!policyLoadFrom(given, besideDir, userFile, pol, layers, err)) {
        pol = Policy{};
        layers.clear();
        return "policy: " + err;
    }
    if (layers.empty() && required)
        return "policy: no target policy file, and one is required (--require-policy / VCURSOR_REQUIRE_POLICY): give --policy <file>, set "
               "VCURSOR_POLICY, or put one at %USERPROFILE%\\.vcursor\\policy.json";
    return "";
}

// "" ok (g_policy set, maybe to "no policy"); else why the command must not run
static std::string loadPolicy(const Cli& c)
{
    return loadPolicyFrom(c.has("policy") ? widen(c.get("policy")) : std::wstring(), buildDir(), policyUserFile(), policyRequired(c),
                          g_policy, g_policyLayers);
}

// Why pid may not be driven, "" when it may (the policy's verdict on its image path). Also used by injectDll (inject.cpp) on the handle it
// is about to write into.
std::string refusalOf(const PolicyVerdict& v, DWORD pid, const std::wstring& image)
{
    if (v.allowed) return "";
    std::string who = "pid " + std::to_string(pid) + (image.empty() ? "" : " (" + narrow(policyBaseName(image)) + ")");
    if (v.rule == -2) return "refused: cannot tell which program " + who + " is (its image name could not be read)";
    return "refused: " + who + " " + v.reason;
}

static std::string refusalOfPid(DWORD pid)
{
    std::wstring image = procImagePath(pid);
    return refusalOf(judgeImageFile(g_policy, image), pid, image);
}

struct TitleCtx { std::wstring needle; std::vector<std::pair<DWORD, std::wstring>> hits; DWORD self; };
static BOOL CALLBACK enumTitle(HWND h, LPARAM l)
{
    auto* c = (TitleCtx*)l;
    if (!IsWindowVisible(h)) return TRUE;
    DWORD pid = 0;
    GetWindowThreadProcessId(h, &pid);
    if (!pid || pid == c->self) return TRUE;
    wchar_t t[512];
    int n = GetWindowTextW(h, t, 512);
    if (n <= 0) return TRUE;
    if (lowerW(t).find(c->needle) == std::wstring::npos) return TRUE;
    c->hits.push_back({ pid, t });
    return TRUE;
}

// a process id is decimal (strtoul base 0 read "0123" as octal and "0x1F" as hex); the whole string, 1..2^32-1
static bool decimalPid(const std::string& s, DWORD& pid)
{
    if (s.empty() || s.size() > 10) return false;
    unsigned long long v = 0;
    for (char ch : s) {
        if (ch < '0' || ch > '9') return false;
        v = v * 10 + (unsigned)(ch - '0');
    }
    if (v == 0 || v > 0xFFFFFFFFull) return false;
    pid = (DWORD)v;
    return true;
}

// The process the target policy was applied to, by creation time: doAttach hands it to injectDll, which checks the handle it is about to
// write into against it, so a pid reused by another program between the selection and the injection (a long `run`) is never injected.
static DWORD g_selPid = 0;
static ULONGLONG g_selCreated = 0;

static bool selectPid(const Cli& c, DWORD& pid, std::string& err)
{
    // --instance: the name this option had before names came from the policy file (kept for existing scripts)
    std::string tname = c.has("target") ? c.get("target") : c.get("instance");
    bool byName = c.has("target") || c.has("instance");
    int n = (c.has("pid") ? 1 : 0) + (c.has("target") ? 1 : 0) + (c.has("instance") ? 1 : 0) + (c.has("title") ? 1 : 0);
    if (n == 0) { err = "missing target: --pid <pid> | --target <name> | --title <substring>"; return false; }
    if (n > 1) { err = "give exactly one of --pid, --target, --title"; return false; }
    pid = 0;
    if (c.has("pid")) {
        if (!decimalPid(c.get("pid"), pid)) { err = "bad --pid '" + c.get("pid") + "': a process id in decimal"; return false; }
    } else if (byName) {
        std::wstring exe;
        if (tname.empty()) { err = "empty --target"; return false; }
        if (!resolvePolicyName(g_policy, tname, exe, err)) return false;
        std::string up = tname;
        for (auto& ch : up) ch = (char)toupper((unsigned char)ch);
        // the name's program is judged before any process is looked at: a protected name is refused whether it runs or not
        PolicyVerdict v = judgeImage(g_policy, exe);
        if (!v.allowed) { err = "refused: target " + up + " (" + narrow(exe) + ") " + v.reason; return false; }
        std::vector<DWORD> procs, withWindow;
        HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
        if (snap != INVALID_HANDLE_VALUE) {
            PROCESSENTRY32W e{ sizeof e };
            std::wstring want = lowerW(exe);
            for (BOOL ok = Process32FirstW(snap, &e); ok; ok = Process32NextW(snap, &e))
                if (lowerW(e.szExeFile) == want) procs.push_back(e.th32ProcessID);
            CloseHandle(snap);
        }
        for (DWORD p : procs) if (pickMainWindow(p)) withWindow.push_back(p);
        if (procs.empty()) { err = "target " + up + " is not running (no process \"" + narrow(exe) + "\")"; return false; }
        if (withWindow.empty()) { err = "target " + up + " is running (pid " + std::to_string(procs[0]) + ") but shows no window yet"; return false; }
        if (withWindow.size() > 1) {
            err = "target " + up + " matches several processes with windows:";
            for (DWORD p : withWindow) err += " " + std::to_string(p);
            return false;
        }
        pid = withWindow[0];
    } else {
        TitleCtx tc; tc.needle = lowerW(widen(c.get("title"))); tc.self = GetCurrentProcessId();
        if (tc.needle.empty()) { err = "empty --title"; return false; }
        EnumWindows(enumTitle, (LPARAM)&tc);
        std::vector<std::pair<DWORD, std::wstring>> keep;
        std::string refused;   // the first refusal of a process whose window matched
        for (auto& h : tc.hits) {
            std::wstring image = procImagePath(h.first);
            if (lowerW(policyBaseName(image)) == L"vcursor.exe") continue;   // the overlay's own window
            std::string why = refusalOf(judgeImageFile(g_policy, image), h.first, image);
            if (!why.empty()) { if (refused.empty()) refused = why; continue; }
            bool dup = false;
            for (auto& k : keep) if (k.first == h.first) dup = true;
            if (!dup) keep.push_back(h);
        }
        if (keep.empty()) {
            err = !refused.empty() ? "--title '" + c.get("title") + "' matches only a program vcursor does not drive: " + refused.substr(9)
                                   : "no visible window with a title containing '" + c.get("title") + "'";
            return false;
        }
        if (keep.size() > 1) {
            err = "--title '" + c.get("title") + "' matches several processes, narrow it or use --pid:";
            for (auto& k : keep) err += "\n  pid " + std::to_string(k.first) + " " + narrow(procBaseName(k.first)) + " \"" + narrow(k.second) + "\"";
            return false;
        }
        pid = keep[0].first;
    }
    HANDLE p = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!p) { err = "no process " + std::to_string(pid) + " (or no access to it)"; return false; }
    CloseHandle(p);
    std::string why = refusalOfPid(pid);   // after every way of naming the target: the image decides, not the name the caller used
    if (!why.empty()) { err = why; return false; }
    g_selPid = pid;
    g_selCreated = 0;
    processCreationTime(pid, g_selCreated);   // 0 when unreadable: injectDll then refuses
    return true;
}

// the steps of a `run` go to the process that was selected. A `run` can take minutes, and the steps that do not inject (windows: WM_GETTEXT, shot:
// PrintWindow, wait-idle: WM_NULL) would otherwise go to whatever program got the pid after the target exited, a program the policy may refuse.
static bool stillSelected(DWORD pid, std::string& why)
{
    ULONGLONG now = 0;
    DWORD code = 0;
    HANDLE p = g_selCreated ? OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid) : nullptr;   // an exited process whose handle somebody still holds can be opened: ask for its exit code too
    bool alive = p && GetExitCodeProcess(p, &code) && code == STILL_ACTIVE, known = p && processCreationTime(p, now);
    if (p) CloseHandle(p);
    if (!alive || !known) { why = "pid " + std::to_string(pid) + " has exited (or its creation time cannot be read); nothing sent"; return false; }
    if (now != g_selCreated) { why = "pid " + std::to_string(pid) + " is not the process that was selected (it exited and the pid was reused); nothing sent"; return false; }
    return true;
}

// ---- which window, and where its picture starts -------------------------------------------------------------------
struct View {
    HWND hwnd = nullptr;
    POINT origin{ 0, 0 };   // screen position of the picture's pixel (0,0): the window's DWM frame; 0,0 with --screen
};

static bool ownsWindow(DWORD pid, HWND h)
{
    DWORD p = 0;
    return h && IsWindow(h) && GetWindowThreadProcessId(h, &p) && p == pid;
}

// The window of the target for coordinates and `shot`: --hwnd, else the window the attach chose (status main=), else the picked main one.
// `knownSt` / `fallbackMain` let cmdWindows reuse its already-queried status and window list without redundant pipe/EnumWindows calls.
static bool resolveViewFrom(const Cli& c, DWORD pid, const std::map<std::string, std::string>* knownSt, HWND fallbackMain, View& v, std::string& err, bool needWindow = true)
{
    if (c.has("hwnd")) {
        v.hwnd = (HWND)(uintptr_t)strtoull(c.get("hwnd").c_str(), nullptr, 16);
        if (!ownsWindow(pid, v.hwnd)) { err = "--hwnd " + c.get("hwnd") + " is not a window of pid " + std::to_string(pid); return false; }
    } else {
        std::map<std::string, std::string> stLocal;
        const std::map<std::string, std::string>* st = knownSt;
        if (!st && queryStatus(pid, stLocal)) st = &stLocal;
        if (st) {
            auto it = st->find("main");
            if (it != st->end()) {
                HWND m = (HWND)(uintptr_t)strtoull(it->second.c_str(), nullptr, 16);
                if (ownsWindow(pid, m) && IsWindowVisible(m) && !IsIconic(m)) v.hwnd = m;
            }
        }
        if (!v.hwnd) v.hwnd = fallbackMain ? fallbackMain : pickMainWindow(pid);
    }
    if (c.has("screen")) return true;
    if (!v.hwnd || !IsWindow(v.hwnd)) {
        if (!needWindow) return true;
        err = "no visible top-level window found for pid " + std::to_string(pid) + " (use --hwnd or --screen)";
        return false;
    }
    if (IsIconic(v.hwnd)) {
        if (!needWindow) return true;
        err = "the window is minimised: coordinates and pictures need it restored";
        return false;
    }
    RECT f = frameRect(v.hwnd);
    v.origin = POINT{ f.left, f.top };
    wchar_t env[16] = L"";
    if (c.has("client") || (GetEnvironmentVariableW(L"VCURSOR_COORDS", env, 16) && !_wcsicmp(env, L"client"))) {   // the old convention: the client area's corner
        POINT o{ 0, 0 };
        ClientToScreen(v.hwnd, &o);
        v.origin = o;
    }
    return true;
}

static bool resolveView(const Cli& c, DWORD pid, View& v, std::string& err, bool needWindow = true)
{
    return resolveViewFrom(c, pid, nullptr, nullptr, v, err, needWindow);
}

// positional ints starting at `at`, shifted by the window origin where `shift` is set
static bool coords(const Cli& c, const View& t, size_t at, size_t n, std::string& out, std::string& err, size_t shiftPairs = 99)
{
    if (c.pos.size() < at + n) { err = "missing coordinates"; return false; }
    for (size_t i = 0; i < n; ++i) {
        int v;
        if (!num(c.pos[at + i], v)) { err = "bad number: " + c.pos[at + i]; return false; }
        if (i / 2 < shiftPairs) v += (i % 2 == 0) ? t.origin.x : t.origin.y;
        out += " " + std::to_string(v);
    }
    return true;
}

static std::wstring selfDir()
{
    wchar_t p[MAX_PATH];
    GetModuleFileNameW(nullptr, p, MAX_PATH);
    std::wstring s = p;
    return s.substr(0, s.find_last_of(L'\\'));
}

// When a `serve` worker runs from a shadow copy in temp, VCURSOR_BUILD_DIR keeps vcursor.dll, loaded/, and the overlay exe in the build dir.
static std::wstring buildDir()
{
    DWORD n = GetEnvironmentVariableW(L"VCURSOR_BUILD_DIR", nullptr, 0);
    if (n > 1) {
        std::wstring s(n, L'\0');
        DWORD got = GetEnvironmentVariableW(L"VCURSOR_BUILD_DIR", s.data(), n);
        if (got > 0 && got < n) {
            s.resize(got);
            while (!s.empty() && (s.back() == L'\\' || s.back() == L'/')) s.pop_back();
            if (!s.empty()) return s;
        }
    }
    return selfDir();
}

static unsigned defaultColor(DWORD pid)
{
    static const unsigned pal[] = { 0x2E86DE, 0xE67E22, 0x27AE60, 0x9B59B6, 0xE74C3C, 0x16A085, 0xD35400, 0x2980B9 };
    return pal[pid % (sizeof pal / sizeof pal[0])];
}

// The DLL is never unloaded from a target, so a rebuilt vcursor.dll could not be loaded again under the same name (and the
// built file would be locked). Every build is injected from its own copy named by the file's hash: <builddir>\\loaded\\vcursor-<hash>.dll.
static bool hashedDll(std::wstring& out, std::string& err)
{
    std::wstring base = buildDir();
    std::wstring src = base + L"\\vcursor.dll";
    HANDLE f = CreateFileW(src.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
    if (f == INVALID_HANDLE_VALUE) { err = "vcursor.dll not found next to vcursor.exe: " + narrow(src); return false; }
    uint64_t h = 1469598103934665603ull;
    std::vector<char> buf(1 << 20);
    DWORD n;
    while (ReadFile(f, buf.data(), (DWORD)buf.size(), &n, nullptr) && n)
        for (DWORD i = 0; i < n; ++i) { h ^= (unsigned char)buf[i]; h *= 1099511628211ull; }
    CloseHandle(f);
    wchar_t name[48];
    swprintf(name, 48, L"vcursor-%016llx.dll", (unsigned long long)h);
    std::wstring dir = base + L"\\loaded";
    CreateDirectoryW(dir.c_str(), nullptr);
    out = dir + L"\\" + name;
    if (GetFileAttributesW(out.c_str()) == INVALID_FILE_ATTRIBUTES) {
        // copy to a temporary name and move it into place: a controller killed mid-copy must not leave a truncated file under the
        // hash name (every later inject would load it and fail)
        std::wstring tmp = out + L"." + std::to_wstring(GetCurrentProcessId()) + L".tmp";
        if (!CopyFileW(src.c_str(), tmp.c_str(), FALSE) ||
            (!MoveFileExW(tmp.c_str(), out.c_str(), MOVEFILE_WRITE_THROUGH) && GetFileAttributesW(out.c_str()) == INVALID_FILE_ATTRIBUTES)) {
            DWORD e = GetLastError();
            DeleteFileW(tmp.c_str());
            err = "cannot copy vcursor.dll to " + narrow(out) + " (error " + std::to_string(e) + ")";
            return false;
        }
        DeleteFileW(tmp.c_str());   // lost the race to another controller that moved the same file first: nothing left to move
    }
    return true;
}

// the build is identified by the hash in the copy's file name (vcursor-<hash>.dll), not by the directory it was copied to
static std::wstring dllId(const std::wstring& path) { size_t i = path.find_last_of(L"\\/"); return lowerW(i == std::wstring::npos ? path : path.substr(i + 1)); }

// Injects (when needed) and attaches. `hwnd`: the window to anchor on (0: the DLL picks). Prints nothing; the reply line is returned.
static int doAttach(const Cli& c, DWORD pid, HWND hwnd, std::string& replyOut)
{
    // parking is experimental (README: Known issues (parking)): only the explicit opt-in parks; the DLL checks it again
    if (c.has("park")) return fail(2, "parking is experimental and off: opt in with --experimental-park (known issues: README.md, \"Known issues (parking)\")");
    std::string err;
    std::wstring dll;
    if (!hashedDll(dll, err)) return fail(3, err);
    if (!pipeExists(pid) && !injectDll(pid, dll, pid == g_selPid ? g_selCreated : 0, err)) return fail(3, err);
    std::string reply;
    bool up = false;
    for (int i = 0; i < 200 && !up; ++i) {   // the DLL installs its hooks, then opens the pipe
        up = pipeCall(pid, "hello", reply, 2000) && reply.rfind("ok", 0) == 0;
        if (!up) Sleep(50);
    }
    if (!up) return fail(3, "the DLL did not open its pipe within 10 s (init failed, or the DLL refused this program by the target policy; see %TEMP%\\vcursor-dll-" + std::to_string(pid) + ".log)");
    {   // an older build may still be resident in the target (the DLL cannot be unloaded)
        auto kv = parseKv(reply);
        if (kv.count("dll") && dllId(widen(unesc(kv["dll"]))) != dllId(dll))
            return fail(3, "the target runs another build of vcursor.dll (" + unesc(kv["dll"]) + "); a DLL cannot be unloaded from a process, restart the target to load this build");
    }

    std::string line = "attach";
    if (hwnd) { char b[40]; snprintf(b, sizeof b, " main=0x%llX", (unsigned long long)(uintptr_t)hwnd); line += b; }
    line += " name=" + esc(c.get("name", "agent"));
    unsigned color = c.has("color") ? (unsigned)strtoul(c.get("color").c_str(), nullptr, 16) : defaultColor(pid);
    char cb[24]; snprintf(cb, sizeof cb, " color=%06X", color);
    line += cb;
    if (c.has("idle")) line += " idle=" + c.get("idle");
    if (c.has("handback")) line += " handback=1";   // the app has the real foreground: give it back first (refused when the human used it a moment ago)
    if (c.has("experimental-park")) line += " park=experimental";   // move the app's windows off every monitor (README: parking, experimental)
    if (!pipeCall(pid, line, reply)) return fail(1, reply);
    if (reply.rfind("ok", 0) != 0) return fail(1, reply.rfind("err ", 0) == 0 ? reply.substr(4) : reply);
    replyOut = reply;

    if (!c.has("no-overlay")) {
        std::wstring exe = buildDir() + L"\\vcursor.exe";
        if (GetFileAttributesW(exe.c_str()) == INVALID_FILE_ATTRIBUTES) {
            wchar_t self[MAX_PATH];
            GetModuleFileNameW(nullptr, self, MAX_PATH);
            exe = self;
        }
        // the overlay judges the target again under the same policy (a --policy given here is not in its environment)
        std::wstring extra = g_policy.present ? L" --policy \"" + widen(g_policy.source) + L"\"" : L"";
        if (policyRequired(c)) extra += L" --require-policy";
        if (!spawnOverlay(pid, exe, extra)) noteLine("warning: could not start the overlay");
    }
    return 0;
}

static int cmdAttach(const Cli& c, DWORD pid)
{
    HWND hwnd = nullptr;
    if (c.has("hwnd")) hwnd = (HWND)(uintptr_t)strtoull(c.get("hwnd").c_str(), nullptr, 16);
    else hwnd = pickMainWindow(pid);
    std::string reply;
    int rc = doAttach(c, pid, hwnd, reply);
    if (rc) return rc;
    outLine(reply);
    return 0;
}

// Every command that drives the app attaches first when the target is not attached yet (default name / colour, or the ones given).
static int ensureAttached(const Cli& c, DWORD pid)
{
    std::map<std::string, std::string> st;
    if (queryStatus(pid, st)) {
        const std::string s = st["state"];
        if (s == "attached" || s == "contested" || s == "draining") return 0;   // contested / draining: the command itself says why it is refused
        if (s == "auto-detached")   // the human used the app: only an explicit `attach` resumes, never the attach-first of a command
            return fail(1, "auto-detached: the owner used the app at " + st["human-at"] + "; stop and ask, then run `attach` to resume (this command did not run; attach is refused while the app has the real foreground or real input is recent)");
    }
    HWND hwnd = nullptr;
    if (c.has("hwnd")) hwnd = (HWND)(uintptr_t)strtoull(c.get("hwnd").c_str(), nullptr, 16);
    else hwnd = pickMainWindow(pid);
    std::string reply;
    int rc = doAttach(c, pid, hwnd, reply);
    if (rc) return rc;
    auto kv = parseKv(reply);
    noteLine("note: attached pid " + std::to_string(pid) + " (it was not attached) main=" + kv["main"]);
    return 0;
}

static int cmdDetach(DWORD pid)
{
    std::string reply;
    if (!pipeCall(pid, "detach", reply)) return fail(1, reply);
    // the overlay sees active=0 and exits; wait for it so that nothing of ours is left drawing
    for (int i = 0; i < 60; ++i) {
        HANDLE probe = OpenMutexW(SYNCHRONIZE, FALSE, (L"Local\\vcursor-overlay-" + std::to_wstring(pid)).c_str());
        if (!probe) break;
        CloseHandle(probe);
        Sleep(50);
    }
    outLine(reply + " (DLL stays in the target, pass-through)");
    return reply.rfind("ok", 0) == 0 ? 0 : 1;
}

static int cmdWindows(const Cli& cli, DWORD pid)
{
    WinCtx c{ pid, {} };
    EnumWindows(enumWin, (LPARAM)&c);
    HWND main = chooseMainWindow(c.v);   // what pickMainWindow(pid) answers, from the same enumeration (not a second EnumWindows)
    std::map<std::string, std::string> zoomed;   // what the app's own IsZoomed answers (virtual maximise), from the DLL
    if (pipeExists(pid)) {
        std::string r;
        if (pipeCall(pid, "zoomed", r, 3000) && r.rfind("ok", 0) == 0) zoomed = parseKv(r);
    }
    std::map<std::string, std::string> st;   // virtual foreground / focus, when a DLL is in the target
    bool haveSt = queryStatus(pid, st);
    HWND vfg = haveSt ? (HWND)(uintptr_t)strtoull(st["fg"].c_str(), nullptr, 16) : nullptr;
    for (HWND h : c.v) {
        RECT r; GetWindowRect(h, &r);
        char key[40]; snprintf(key, sizeof key, "0x%llX", (unsigned long long)(uintptr_t)h);
        std::string z;   // "IsZoomed,showCmd" as the app is told
        if (zoomed.count(key)) {
            std::string v = zoomed[key];
            size_t comma = v.find(',');
            z = " zoomed=" + v.substr(0, comma) + (comma == std::string::npos ? "" : " show=" + v.substr(comma + 1));
        }
        outLine(std::string(key) + " " + (h == main ? "MAIN " : "") + (IsWindowVisible(h) ? "visible" : "hidden") + (IsIconic(h) ? " iconic" : "") +
                " class=" + winClass(h) + " rect=" + std::to_string(r.left) + "," + std::to_string(r.top) + "," + std::to_string(r.right) + "," + std::to_string(r.bottom) + z +
                (haveSt && h == vfg ? " VFG" : "") + " title=\"" + winTitle(h) + "\"");
    }
    if (haveSt) {   // the virtual state the app is told: which top-level is the foreground, which control has the focus
        HWND foc = (HWND)(uintptr_t)strtoull(st["focus"].c_str(), nullptr, 16);
        std::string l = "state=" + st["state"] + " virtual-foreground=" + st["fg"] + " virtual-focus=" + st["focus"];
        if (ownsWindow(pid, foc)) l += " focus-class=" + winClass(foc) + " focus-text=\"" + winText(foc) + "\"";
        outLine(l);
    }
    bool hasPopup = false;
    for (HWND h : c.v) if (IsWindowVisible(h) && winClass(h) == "#32768") { hasPopup = true; break; }
    if (hasPopup) {
        View v;
        std::string err;
        if (!resolveViewFrom(cli, pid, haveSt ? &st : nullptr, main, v, err, false)) return fail(2, err);
        HWND origHwnd = (cli.has("screen") || !v.hwnd || IsIconic(v.hwnd)) ? nullptr : v.hwnd;
        for (const std::string& ln : readPopupMenus(pid, v.origin, origHwnd, &c.v)) outLine(ln);
    }
    return 0;
}

static int cmdPopupMenu(const Cli& c, DWORD pid)
{
    View v;
    std::string err;
    if (!resolveView(c, pid, v, err, !c.has("screen"))) return fail(2, err);
    HWND origHwnd = c.has("screen") ? nullptr : v.hwnd;
    auto lines = readPopupMenus(pid, v.origin, origHwnd);
    if (lines.empty()) { outLine("no open popup menu"); return 0; }
    for (const std::string& ln : lines) outLine(ln);
    return 0;
}

// ---- waiting ----------------------------------------------------------------------------------------------------
static double nowMs()
{
    static LARGE_INTEGER f = [] { LARGE_INTEGER x; QueryPerformanceFrequency(&x); return x; }();
    LARGE_INTEGER t; QueryPerformanceCounter(&t);
    return (double)t.QuadPart * 1000.0 / (double)f.QuadPart;
}

// How long the slowest GUI thread of the target takes to answer a sent message (WM_NULL): ~0 for a thread that pumps, the length of a long
// handler for a busy one, -1 when it does not answer within timeoutMs (hung).
double probeUi(DWORD pid, int timeoutMs)
{
    WinCtx c{ pid, {} };
    EnumWindows(enumWin, (LPARAM)&c);
    std::vector<DWORD> seen;
    double worst = 0;
    for (HWND h : c.v) {
        DWORD tid = GetWindowThreadProcessId(h, nullptr);
        if (std::find(seen.begin(), seen.end(), tid) != seen.end()) continue;
        seen.push_back(tid);
        double t0 = nowMs();
        DWORD_PTR r = 0;
        if (!SendMessageTimeoutW(h, WM_NULL, 0, 0, SMTO_ABORTIFHUNG | SMTO_BLOCK, (UINT)timeoutMs, &r)) return -1;
        worst = std::max(worst, nowMs() - t0);
    }
    return worst;
}

static int cmdWait(const Cli& c)
{
    int ms;
    if (c.pos.empty() || !num(c.pos[0], ms) || ms < 0) return fail(2, "wait needs milliseconds, e.g. wait 500");
    Sleep((DWORD)ms);
    outLine("ok waited=" + std::to_string(ms) + "ms");
    return 0;
}

// Idle = the UI threads answer (WM_NULL, and a posted marker the DLL's message hook sees when attached: everything we posted before it has
// been retrieved) in under 100 ms AND the window's pixels have not changed for `quiet` ms (default 300). A window that keeps changing
// (meters, an animation, a playing transport) never settles: the call ends in `err wait-idle: timeout`.
static const int kMaxWaitIdleMs = 120000;   // wait-idle on a window that never settles must not hold a caller (the MCP server, a `run` batch) for ever

static int cmdWaitIdle(const Cli& c, DWORD pid)
{
    int timeout = 10000, quiet = 300;
    if (c.has("timeout") && (!num(c.get("timeout"), timeout) || timeout < 0 || timeout > kMaxWaitIdleMs)) return fail(2, "bad --timeout (milliseconds, 0.." + std::to_string(kMaxWaitIdleMs) + ")");
    if (c.has("quiet") && (!num(c.get("quiet"), quiet) || quiet < 0)) return fail(2, "bad --quiet (milliseconds)");
    View v;
    std::string err;
    if (!resolveView(c, pid, v, err)) return fail(2, err);
    if (!v.hwnd) return fail(2, "wait-idle needs a window (no --screen)");
    FrameWatch fw;
    if (!fw.start(v.hwnd, err)) return fail(1, "wait-idle: cannot watch the window: " + err);
    std::map<std::string, std::string> st;
    bool attached = queryStatus(pid, st) && st["state"] == "attached";
    const double t0 = nowMs();
    double lastChange = t0, lastBusy = -1e9, ui = 0;
    for (;;) {
        double p = probeUi(pid, 250);
        bool busy = p < 0 || p > 100;
        ui = p;
        if (attached) {
            int code;
            std::string r = callReply(pid, "sync timeout=" + std::to_string(std::max(250, std::min(timeout, 5000))), code, 8000);
            if (code == 0) { auto kv = parseKv(r); if (atoi(kv["ms"].c_str()) > 100) busy = true; }
            else if (r.rfind("timeout", 0) == 0) busy = true;   // anything else (an older DLL without `sync`, a session that just ended) only loses this half of the test
        }
        double now = nowMs();
        if (busy) lastBusy = now;
        if (fw.changed(40)) lastChange = nowMs();
        now = nowMs();
        if (!busy && now - lastChange >= quiet) {
            char b[200];
            snprintf(b, sizeof b, "ok idle after=%dms ui=%dms quiet=%dms method=%s", (int)(now - t0), (int)std::max(0.0, ui), quiet, fw.method());
            outLine(b);
            return 0;
        }
        if (now - t0 >= timeout) {
            char b[240];
            if (busy || now - lastBusy < 1000)
                snprintf(b, sizeof b, "wait-idle: timeout after %d ms: the UI thread is busy (answered in %d ms, last busy %d ms ago)", timeout, (int)ui, (int)(now - lastBusy));
            else
                snprintf(b, sizeof b, "wait-idle: timeout after %d ms: the window is still changing (last change %d ms ago, needs %d ms of quiet)", timeout, (int)(now - lastChange), quiet);
            return fail(1, b);
        }
    }
}

// ---- type: refuse when the keys would not land in a text field -----------------------------------------------------
// With no usable virtual focus the DLL sends the characters to the foreground top-level, where they are the app's key commands (transport, mute,
// dialogs). The decision is src/common/typeguard.h; this gathers its facts from the target with the pipe commands that already exist (`sync`, `status`),
// so the guard needs no DLL or protocol change. It runs before every character: a text field that is recreated per character loses the focus mid-string.
static bool typeActivatable(DWORD pid, HWND h)
{
    if (!ownsWindow(pid, h) || (GetWindowLongPtrW(h, GWL_STYLE) & WS_CHILD)) return false;
    if (GetWindowLongPtrW(h, GWL_EXSTYLE) & (WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_TRANSPARENT)) return false;
    std::string c = winClass(h);
    return c != "#32768" && c.rfind("tooltips_class", 0) != 0;
}

static HWND typeOwnerChain(HWND w, HWND r)
{
    for (int i = 0; i < 16 && w; ++i) { if (w == r) return w; w = GetWindow(w, GW_OWNER); }
    return nullptr;
}

// The top-level the DLL routes keys into: its virtualFgRoot() (src/dll/input.cpp) from status fg= / main=: the foreground root if it can be one, else
// the main window; a hidden one hands over to its first visible owner; a disabled one (a modal dialog sits on it) to the topmost enabled top-level
// owned by it (or by its owner root / the main window), else to the topmost enabled one.
static HWND typeRoot(DWORD pid, HWND fg, HWND mainW, const std::vector<HWND>& wins)
{
    HWND r = typeActivatable(pid, fg) ? fg : mainW;
    if (!r || !IsWindow(r)) return nullptr;
    if (!IsWindowVisible(r)) {
        HWND found = nullptr;
        for (HWND o = GetWindow(r, GW_OWNER); o && !found; o = GetWindow(o, GW_OWNER))
            if (IsWindowVisible(o) && typeActivatable(pid, o)) found = o;
        r = found ? found : mainW;
        if (!r || !IsWindow(r)) return nullptr;
    }
    if (IsWindowEnabled(r)) return r;
    auto pick = [&](HWND root) -> HWND {
        for (HWND t : wins)
            if (t != root && IsWindowVisible(t) && !IsIconic(t) && typeActivatable(pid, t) && IsWindowEnabled(t) && typeOwnerChain(t, root)) return t;
        return nullptr;
    };
    if (HWND t = pick(r)) return t;
    HWND ro = r;
    for (int i = 0; i < 16; ++i) { HWND o = GetWindow(ro, GW_OWNER); if (!o) break; ro = o; }
    if (ro != r) if (HWND t = pick(ro)) return t;
    if (mainW && mainW != r && mainW != ro) if (HWND t = pick(mainW)) return t;
    for (HWND t : wins)
        if (IsWindowVisible(t) && !IsIconic(t) && typeActivatable(pid, t) && IsWindowEnabled(t)) return t;
    return r;
}

static std::string hexOf(HWND h) { char b[32]; snprintf(b, sizeof b, "0x%llX", (unsigned long long)(uintptr_t)h); return b; }

// "" when the next character may be typed (`typed` of `total` are already sent), else the refusal / stop line. First lets the target work through what
// was posted before (`sync`, 1 s at most; the timeouts of one step share kTypeBusyBudgetMs, `busyLeft`): a click's focus change, or the last character's,
// may still be queued. A timeout does not skip the check; a refusal says so.
static std::string typeGuard(DWORD pid, size_t typed, size_t total, int& busyLeft)
{
    TypeFacts f;
    int code = 0;
    if (busyLeft <= 0) return typeBusyLine(typed, total);
    const int to = std::min(1000, busyLeft);
    std::string sr = callReply(pid, "sync timeout=" + std::to_string(to), code, 4000);
    f.syncTimedOut = code != 0 && sr.rfind("timeout", 0) == 0;   // anything else (an older DLL without `sync`) only loses the wait
    if (f.syncTimedOut) busyLeft -= to;
    std::map<std::string, std::string> st;
    if (!queryStatus(pid, st)) return typeLine("the target did not answer status, so its focus is unknown", typed, total);
    auto hw = [&](const char* k) { return st.count(k) ? (HWND)(uintptr_t)strtoull(st[k].c_str(), nullptr, 16) : nullptr; };
    HWND foc = hw("focus");
    WinCtx c{ pid, {} };
    EnumWindows(enumWin, (LPARAM)&c);
    HWND root = typeRoot(pid, hw("fg"), hw("main"), c.v);
    f.focusSet = foc != nullptr;
    f.focusAlive = foc && IsWindow(foc);
    f.focusOwned = f.focusAlive && ownsWindow(pid, foc);
    f.rootHex = hexOf(root);
    f.focusHex = hexOf(foc);
    for (HWND h : c.v) if (IsWindowVisible(h) && winClass(h) == "#32768") { f.popupOpen = true; break; }
    if (f.focusOwned) {
        f.underRoot = root && GetAncestor(foc, GA_ROOT) == root;
        f.focusClass = winClass(foc);
        GUITHREADINFO gi{ sizeof gi };
        f.ownsCaret = GetGUIThreadInfo(GetWindowThreadProcessId(foc, nullptr), &gi) && gi.hwndCaret == foc;
        if (!isTextClass(f.focusClass) && !f.ownsCaret) f.focusText = winText(foc);   // only the message needs it
    }
    return typeVerdict(f, typed, total);
}

// ---- one command ------------------------------------------------------------------------------------------------
// `--hwnd` names the window of ONE command: the DLL's anchor (the window hits are tested against) is set for it and put back afterwards,
// so a later command without --hwnd goes to the main window again. The virtual foreground is left as the command made it (keepfg=1).
struct MainRestore {
    DWORD pid;
    std::string prev;   // the anchor before the command (status main=), "" when nothing was changed
    ~MainRestore()
    {
        if (prev.empty()) return;
        std::string r;
        pipeCall(pid, "set main=" + prev + " keepfg=1", r);
    }
};

static int execCommand(Cli& c, DWORD pid)
{
    std::string err;
    const std::string& cmd = c.cmd;

    if (cmd == "windows") return cmdWindows(c, pid);
    if (cmd == "popup-menu") return cmdPopupMenu(c, pid);
    if (cmd == "attach") return cmdAttach(c, pid);
    if (cmd == "detach") return cmdDetach(pid);
    if (cmd == "status") return send(pid, "status");
    if (cmd == "wait-idle") return cmdWaitIdle(c, pid);
    if (cmd == "raw") {   // one protocol line as is (tests: the `_sim` / `_conv` / `_race` seam of a DLL run with VCURSOR_TEST=1)
        std::string l;
        for (auto& w : c.pos) l += (l.empty() ? "" : " ") + w;
        return send(pid, l);
    }
    if (cmd == "calls") return send(pid, std::string("calls callers=") + (c.get("callers") == "0" ? "0" : "1"));

    bool known = cmd == "hit" || cmd == "move" || cmd == "click" || cmd == "dblclick" || cmd == "rclick" || cmd == "drag" || cmd == "wheel" ||
                 cmd == "down" || cmd == "up" || cmd == "menu" || cmd == "menubar" || cmd == "key" || cmd == "keydown" || cmd == "keyup" ||
                 cmd == "type" || cmd == "clipboard" || cmd == "shot";
    if (!known) { usage(); return fail(2, "unknown command: " + cmd); }

    if (cmd == "shot") {   // a picture is no input: it does not attach (the virtual cursor is drawn in only when the target is attached)
        if (!c.has("out") && !c.has("compare")) return fail(2, "shot needs --out file.png (or --compare prev|<path>)");
        View v;
        if (!resolveView(c, pid, v, err)) return fail(2, err);
        if (!v.hwnd) return fail(2, "no window to capture (use --hwnd)");
        ShotOpts so;
        if (c.has("out")) so.outPng = widen(c.get("out"));
        if (c.has("no-cursor")) { so.withCursor = false; so.cursorExplicit = true; }
        else if (c.has("cursor")) { so.withCursor = true; so.cursorExplicit = true; }
        if (c.has("scale")) {
            so.scale = atof(c.get("scale").c_str());
            if (!(so.scale > 0)) return fail(2, "bad --scale");
            so.scaleExplicit = true;
        }
        so.crop = c.has("region") ? c.get("region") : c.get("crop");
        if (c.has("around-cursor")) so.aroundCursor = c.get("around-cursor");
        if (c.has("changed")) {
            so.changedCrop = true;
            if (!num(c.get("changed"), so.changedMargin) || so.changedMargin < 0 || so.changedMargin > 4096)
                return fail(2, "bad --changed margin (0..4096)");
        }
        if (c.has("compare")) so.compare = c.get("compare");
        if (c.has("tolerance")) {
            if (!num(c.get("tolerance"), so.tolerance) || so.tolerance < 0 || so.tolerance > 255) return fail(2, "bad --tolerance (0..255)");
        }
        if (c.has("settle")) {
            if (!num(c.get("settle"), so.settleMs) || so.settleMs < 0 || so.settleMs > 30000)
                return fail(2, "bad --settle (0..30000 ms)");
        }
        if (c.has("ignore")) {
            std::string raw = c.get("ignore");
            size_t p = 0;
            while (p < raw.size()) {
                size_t scPos = raw.find(';', p);
                std::string tok = raw.substr(p, scPos == std::string::npos ? std::string::npos : scPos - p);
                p = (scPos == std::string::npos) ? raw.size() : scPos + 1;
                if (tok.empty()) continue;
                int ix = 0, iy = 0, iw = 0, ih = 0;
                char trail = 0;
                if (sscanf(tok.c_str(), "%d,%d,%d,%d%c", &ix, &iy, &iw, &ih, &trail) != 4 || iw <= 0 || ih <= 0)
                    return fail(2, "bad --ignore '" + tok + "' (expected x,y,w,h with w,h > 0)");
                so.ignore.push_back(RectBox{ ix, iy, iw, ih });
            }
            if (so.ignore.empty()) return fail(2, "bad --ignore (empty)");
        }
        std::string info;
        if (!shotWindow(v.hwnd, pid, so, info)) return fail(1, "shot failed: " + info);
        if (c.has("out")) {
            size_t nl = info.find('\n');
            if (nl == std::string::npos) outLine("ok " + info + " file=" + c.get("out"));
            else outLine("ok " + info.substr(0, nl) + " file=" + c.get("out") + info.substr(nl));
        } else {
            outLine("ok " + info);
        }
        return 0;
    }

    if (cmd != "hit") {   // `hit` answers in every state, the others drive the app
        int rc = ensureAttached(c, pid);
        if (rc) return rc;
    }
    View v;
    bool needsWindow = cmd != "key" && cmd != "keydown" && cmd != "keyup" && cmd != "type" && cmd != "menu" && cmd != "menubar" && cmd != "clipboard";
    if (!resolveView(c, pid, v, err, needsWindow)) return fail(2, err);

    // label changes and an explicit window ride along with any command; the window is for this command only (the anchor goes back after it)
    MainRestore restoreMain{ pid, "" };
    if (cmd != "hit" && (c.has("name") || c.has("color") || c.has("hwnd"))) {
        std::string line = "set";
        if (c.has("name")) line += " name=" + esc(c.get("name"));
        if (c.has("color")) line += " color=" + c.get("color");
        if (c.has("hwnd")) {
            std::map<std::string, std::string> st;
            if (queryStatus(pid, st) && st.count("main") && ownsWindow(pid, (HWND)(uintptr_t)strtoull(st["main"].c_str(), nullptr, 16))) restoreMain.prev = st["main"];
            line += " main=" + c.get("hwnd");
        }
        std::string r;
        pipeCall(pid, line, r);
    }

    std::string a;   // command arguments
    auto opts = [&](bool hold, bool mid) {
        if (c.has("btn") && cmd != "rclick") a += " btn=" + c.get("btn");   // rclick always means the right button
        if (hold && c.has("hold")) a += " hold=" + c.get("hold");
        if (mid && c.has("press-mid")) a += " mid=" + c.get("press-mid");
        if (c.has("delay")) a += " delay=" + c.get("delay");
    };

    if (cmd == "hit") { if (!coords(c, v, 0, 2, a, err)) return fail(2, err); return send(pid, "hit" + a); }
    if (cmd == "move") {
        if (!coords(c, v, 0, 2, a, err)) return fail(2, err);
        if (c.has("steps")) a += " steps=" + c.get("steps");
        if (c.has("delay")) a += " delay=" + c.get("delay");
        return send(pid, "move" + a);
    }
    if (cmd == "menu") {
        if (c.pos.empty()) return fail(2, "menu needs a path, e.g. \"File>Save\"");
        return send(pid, "menu " + esc(c.pos[0]));
    }
    if (cmd == "menubar") return send(pid, "menubar" + (c.pos.empty() ? std::string() : " " + c.pos[0]));
    if (cmd == "down" || cmd == "up") {
        if (!c.pos.empty() && !coords(c, v, 0, 2, a, err)) return fail(2, err);
        opts(false, false);
        return send(pid, cmd + a);
    }
    if (cmd == "click" || cmd == "dblclick" || cmd == "rclick") {
        if (!coords(c, v, 0, 2, a, err)) return fail(2, err);
        if (cmd == "dblclick") a += " count=2";
        if (cmd == "rclick") a += " btn=r";
        if (cmd == "click" && c.has("count")) a += " count=" + c.get("count");
        opts(true, false);
        return send(pid, "click" + a);
    }
    if (cmd == "drag") {
        if (!coords(c, v, 0, 4, a, err)) return fail(2, err);
        if (c.has("steps")) a += " steps=" + c.get("steps");
        opts(true, true);
        return send(pid, "drag" + a);
    }
    if (cmd == "wheel") {
        if (!coords(c, v, 0, 2, a, err, 1)) return fail(2, err);
        if (c.pos.size() < 3) return fail(2, "wheel needs x y delta");
        a += " " + c.pos[2];
        if (c.has("count")) a += " count=" + c.get("count");
        if (c.has("h")) a += " h=1";
        opts(true, false);
        return send(pid, "wheel" + a);
    }
    if (cmd == "key") {
        if (c.pos.empty()) return fail(2, "key needs a combo, e.g. ctrl+s");
        return send(pid, "key " + c.pos[0]);
    }
    if (cmd == "keydown" || cmd == "keyup") {
        if (c.pos.empty()) return fail(2, cmd + " needs a key, e.g. " + cmd + " alt");
        return send(pid, cmd + " " + c.pos[0]);
    }
    if (cmd == "type") {
        std::string text;
        if (c.has("text")) text = c.get("text");
        else for (size_t i = 0; i < c.pos.size(); ++i) text += (i ? " " : "") + c.pos[i];
        if (text.empty()) return fail(2, "type needs text");
        if (c.has("any-focus")) return send(pid, "type " + esc(text));   // type-raw: one send, no checks
        // guarded: one code point at a time, the focus checked before each; nothing more is sent once it is not a text field
        const std::vector<std::string> cps = typeCodePoints(text);
        int busyLeft = kTypeBusyBudgetMs;
        for (size_t k = 0; k < cps.size(); ++k) {
            std::string why = typeGuard(pid, k, cps.size(), busyLeft);
            if (!why.empty()) return fail(1, why);
            int rc = send(pid, "type " + esc(cps[k]), false);
            if (rc) return rc;
        }
        outLine("ok ok");
        return 0;
    }
    if (cmd == "clipboard") {
        std::string sub = c.pos.empty() ? "" : c.pos[0];
        if (sub == "get") {
            int code;
            std::string r = callReply(pid, "clipboard get", code);
            if (code) return fail(1, r);
            auto kv = parseKv(r);
            if (!kv.count("text")) return fail(1, "the clipboard holds no text (formats: " + kv["formats"] + ")");
            outLine(unesc(kv["text"]));
            return 0;
        }
        if (sub == "set") {
            std::string text;
            if (c.has("text")) text = c.get("text");
            else for (size_t i = 1; i < c.pos.size(); ++i) text += (i > 1 ? " " : "") + c.pos[i];
            int code;
            std::string r = callReply(pid, "clipboard set" + (text.empty() ? std::string() : " " + esc(text)), code);
            if (code) return fail(1, r);
            outLine(r);
            return 0;
        }
        return fail(2, "usage: clipboard get | clipboard set <text>");
    }
    return fail(2, "unknown command: " + cmd);
}

// ---- run: a batch of steps ---------------------------------------------------------------------------------------
// shell-like words: spaces separate, "double quotes" group (\" and \\ inside them), everything else is literal (Windows paths keep their backslashes)
static bool tokenize(const std::string& line, std::vector<std::string>& out, std::string& err)
{
    out.clear();
    std::string cur;
    bool have = false;
    for (size_t i = 0; i < line.size(); ++i) {
        char ch = line[i];
        if (ch == '"') {
            have = true;
            for (++i; i < line.size() && line[i] != '"'; ++i) {
                if (line[i] == '\\' && i + 1 < line.size() && (line[i + 1] == '"' || line[i + 1] == '\\')) ++i;
                cur += line[i];
            }
            if (i >= line.size()) { err = "unterminated quote"; return false; }
        } else if (ch == ' ' || ch == '\t') {
            if (have) { out.push_back(cur); cur.clear(); have = false; }
        } else { cur += ch; have = true; }
    }
    if (have) out.push_back(cur);
    return true;
}

static std::string oneLine(std::string s)
{
    while (!s.empty() && (s.back() == '\n' || s.back() == '\r')) s.pop_back();
    std::string o;
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '\r') continue;
        if (s[i] == '\n') { o += " | "; continue; }
        o += s[i];
    }
    return o;
}

// A batch that stops at an error leaves nothing pressed that it pressed itself: the buttons and keys held now that were not held when it
// started (all of them when the batch began in another session or before any) are released, buttons first, keys in reverse press order;
// what was already held before the batch stays and is named. The text goes at the end of the error line.
struct Held { bool active = false; std::string gen; int btn = 0; std::vector<std::string> keys; };
static bool heldNow(DWORD pid, Held& h)
{
    std::map<std::string, std::string> kv;
    if (!queryStatus(pid, kv)) return false;
    h = Held{};
    h.active = kv["active"] == "1"; h.gen = kv["gen"]; h.btn = atoi(kv["btn"].c_str());
    const std::string& k = kv["keys"];
    for (size_t i = 0; k != "-" && i < k.size();) {
        size_t j = k.find(',', i);
        if (j == std::string::npos) j = k.size();
        if (j > i) h.keys.push_back(k.substr(i, j - i));
        i = j + 1;
    }
    return true;
}

static std::string releaseAfterError(DWORD pid, const Held& base, bool haveBase)
{
    Held now;
    if (!heldNow(pid, now)) return "; held keys / buttons unknown (the target did not answer status)";
    if (!now.active) return "; the session has ended: its drain released every key and button";
    const bool same = haveBase && base.active && base.gen == now.gen;
    std::string rel, kept;
    auto add = [](std::string& s, const std::string& w) { s += (s.empty() ? "" : ",") + w; };
    static const struct { int bit; const char* name; } btns[] = { { 1, "l" }, { 2, "r" }, { 0x10, "m" } };   // MK_LBUTTON, MK_RBUTTON, MK_MBUTTON
    for (auto& b : btns) {
        if (!(now.btn & b.bit)) continue;
        if (same && (base.btn & b.bit)) { add(kept, std::string("button ") + b.name); continue; }
        std::string r;
        if (pipeCall(pid, std::string("up btn=") + b.name, r) && r.rfind("ok", 0) == 0) add(rel, std::string("button ") + b.name);
        else add(kept, std::string("button ") + b.name + " (up failed: " + r + ")");
    }
    for (auto it = now.keys.rbegin(); it != now.keys.rend(); ++it) {
        if (same && std::find(base.keys.begin(), base.keys.end(), *it) != base.keys.end()) { add(kept, *it); continue; }
        std::string r;
        if (pipeCall(pid, "keyup " + *it, r) && r.rfind("ok", 0) == 0) add(rel, *it);
        else add(kept, *it + " (keyup failed: " + r + ")");
    }
    std::string o;
    if (!rel.empty()) o += "; released what the batch had pressed: " + rel;
    if (!kept.empty()) o += "; still held (held before the batch): " + kept;
    return o.empty() ? "; nothing is held" : o;
}

static int cmdRun(const Cli& c, DWORD pid)
{
    if (c.pos.empty()) return fail(2, "run needs a file (or - for stdin)");
    std::string text;
    if (c.pos[0] == "-" && g_reqIn) text = *g_reqIn;   // `serve`: the request's own stdin
    else if (c.pos[0] == "-") {
        char buf[4096]; size_t n;
        while ((n = fread(buf, 1, sizeof buf, stdin)) > 0) text.append(buf, n);
    } else {
        FILE* f = _wfopen(widen(c.pos[0]).c_str(), L"rb");
        if (!f) return fail(2, "cannot read " + c.pos[0]);
        char buf[4096]; size_t n;
        while ((n = fread(buf, 1, sizeof buf, f)) > 0) text.append(buf, n);
        fclose(f);
    }
    if (text.compare(0, 3, "\xEF\xBB\xBF") == 0) text.erase(0, 3);

    Held base;
    const bool haveBase = heldNow(pid, base);   // false: no DLL in the target yet (the first step attaches)
    int step = 0;
    size_t pos = 0;
    while (pos <= text.size()) {
        size_t nl = text.find('\n', pos);
        std::string line = text.substr(pos, nl == std::string::npos ? std::string::npos : nl - pos);
        pos = nl == std::string::npos ? text.size() + 1 : nl + 1;
        while (!line.empty() && (line.back() == '\r' || line.back() == ' ' || line.back() == '\t')) line.pop_back();
        size_t a = line.find_first_not_of(" \t");
        if (a == std::string::npos || line[a] == '#') continue;
        line = line.substr(a);
        ++step;
        std::vector<std::string> w;
        std::string perr;
        Cli sc;
        int code = 0;
        std::string shown = line;
        bool ok = tokenize(line, w, perr);
        if (ok && !w.empty() && w[0] == "vcursor") w.erase(w.begin());   // tolerated: a pasted command line
        if (ok && !parseArgs(w, sc)) { ok = false; perr = "bad arguments"; }
        const std::string stepNo = "step " + std::to_string(step) + " " + shown + ": ";
        auto stepErr = [&](int rc, const std::string& why) {
            std::string held = step > 1 ? releaseAfterError(pid, base, haveBase) : "";
            writeErr("err " + stepNo + why + held + "\n");
            return rc;
        };
        if (!ok) return stepErr(2, perr);
        if (sc.has("pid") || sc.has("target") || sc.has("instance") || sc.has("title")) return stepErr(2, "a step does not name its target (run's target is used)");
        if (sc.cmd == "run") return stepErr(2, "run cannot be nested");
        wchar_t tb[8];
        if (sc.cmd == "_pidreuse" && GetEnvironmentVariableW(L"VCURSOR_TEST", tb, 8) && tb[0] == L'1') {   // test seam: what a reused pid looks like to the next step
            g_selCreated += 10000000ull;
            writeOut(stepNo + "ok\n");
            continue;
        }
        std::string gone;
        if (!stillSelected(pid, gone)) { writeErr("err " + stepNo + gone + "\n"); return 1; }
        g_sink = Sink{}; g_sink.capture = true;
        if (sc.cmd == "wait") code = cmdWait(sc);
        else code = execCommand(sc, pid);
        Sink s = g_sink;
        g_sink = Sink{};
        if (code) return stepErr(code, oneLine(s.err.empty() ? s.out : s.err));
        writeOut(stepNo + oneLine(s.out.empty() ? "ok" : s.out) + "\n");
        if (!s.err.empty()) writeErr(s.err);   // notes (auto-attach)
        if (!g_req.capture) fflush(stdout);
    }
    return 0;
}

// `vcursor.exe _selftest inject --pid P [--stale 1]`: injectDll's own check on a process the test script names. --stale 1 passes a creation
// time that is not the process's (what a reused pid looks like); without it the stamp is the true one, so only the policy on the image decides.
// Prints `inject ok` or `inject refused: <why>`; exit 0 / 1. On an allowed process with the true stamp this really injects (an attach).
static int selfTestInject(const Cli& c)
{
    DWORD pid = 0;
    if (!c.has("pid") || !decimalPid(c.get("pid"), pid)) return fail(2, "usage: _selftest inject --pid <pid> [--stale 1]");
    ULONGLONG created = 0;
    if (!processCreationTime(pid, created)) return fail(2, "cannot read the creation time of pid " + std::to_string(pid));
    if (c.has("stale")) created += 10000000ull;   // one second later than the process was really created
    std::wstring dll;
    std::string err;
    if (!hashedDll(dll, err)) return fail(3, err);
    if (!injectDll(pid, dll, created, err)) { outLine("inject refused: " + err); return 1; }
    outLine("inject ok");
    return 0;
}

// `vcursor.exe _selftest typeguard`: the `type` decision's table (src/common/typeguard.h); prints `typeguard N/M` and the failing cases, exit 1 on any
static int selfTestTypeGuard()
{
    struct Row { const char* name; TypeFacts f; const char* want; };   // want: "" = allowed, else a part of the refusal
    auto base = [](const char* cls, bool caret = false) {   // a healthy focus: set, alive, owned, under the root, no popup
        TypeFacts f;
        f.focusSet = f.focusAlive = f.focusOwned = f.underRoot = true;
        f.focusClass = cls; f.ownsCaret = caret; f.focusHex = "0x2A"; f.rootHex = "0x10"; f.focusText = "Name";
        return f;
    };
    auto with = [&](TypeFacts f, auto fn) { fn(f); return f; };
    const Row rows[] = {
        { "Edit", base("Edit"), "" }, { "EDIT", base("EDIT"), "" }, { "edit lower", base("edit"), "" },
        { "RichEdit20W", base("RichEdit20W"), "" }, { "RICHEDIT50W", base("RICHEDIT50W"), "" }, { "RichEdit", base("RichEdit"), "" },
        { "ComboBox's Edit child", base("Edit"), "" },
        { "custom canvas with a caret", base("AppCanvas", true), "" },
        { "custom canvas without a caret", base("AppCanvas"), "is not a text field" },
        { "button", base("Button"), "class=Button" },
        { "class that only contains edit", base("MyEditor"), "is not a text field" }, { "class ending in edit", base("SubEdit"), "is not a text field" },
        { "no focus", with(base("Edit"), [](TypeFacts& f) { f.focusSet = false; }), "no virtual focus" },
        { "focus gone", with(base("Edit"), [](TypeFacts& f) { f.focusAlive = false; }), "gone or not a window of the target" },
        { "focus not the target's", with(base("Edit"), [](TypeFacts& f) { f.focusOwned = false; }), "gone or not a window of the target" },
        { "focus under another root", with(base("Edit"), [](TypeFacts& f) { f.underRoot = false; }), "is not under the foreground window 0x10" },
        { "popup open, text focus", with(base("Edit"), [](TypeFacts& f) { f.popupOpen = true; }), "popup menu is open" },
        { "popup open, other focus", with(base("Button"), [](TypeFacts& f) { f.popupOpen = true; }), "popup menu is open" },
        { "sync timeout + non-text focus", with(base("Button"), [](TypeFacts& f) { f.syncTimedOut = true; }), "target was still busy" },
        { "sync timeout + text focus is allowed", with(base("Edit"), [](TypeFacts& f) { f.syncTimedOut = true; }), "" },
        { "sync timeout + no focus", with(base("Edit"), [](TypeFacts& f) { f.focusSet = false; f.syncTimedOut = true; }), "target was still busy" },
        { "no sync timeout: no busy note", with(base("Button"), [](TypeFacts& f) { f.focusText = "x"; }), "!busy" },
        { "text with a quote and a line break", with(base("Static"), [](TypeFacts& f) { f.focusText = "a\"b\nc"; }), "text=\"a b c\"" },
    };
    int ok = 0, n = 0;
    std::string fails;
    for (const Row& r : rows) {
        ++n;
        std::string got = typeRefusal(r.f), w = r.want;
        bool good;
        if (w.empty()) good = got.empty();
        else if (w == "!busy") good = got.rfind("type refused (nothing typed): ", 0) == 0 && got.find("still busy") == std::string::npos;
        else good = got.rfind("type refused (nothing typed): ", 0) == 0 && got.find(w) != std::string::npos && got.find('\n') == std::string::npos;
        if (good && !w.empty() && (got.find("`type-raw`") == std::string::npos || got.find("--any-focus") == std::string::npos)) good = false;   // the way out is always named
        if (good) ++ok;
        else fails += std::string(" FAIL:") + r.name + "(" + got + ")";
    }
    // the stopped line, the busy line and the code point split
    {
        TypeFacts f = base("Button");
        f.focusText = "Search";
        auto chk = [&](const char* name, bool good) { ++n; if (good) ++ok; else fails += std::string(" FAIL:") + name; };
        std::string a = typeVerdict(f, 3, 7), b = typeVerdict(f, 0, 7);
        chk("stopped line starts with the counts", a.rfind("type stopped (3 of 7 characters typed): the focus 0x2A class=Button", 0) == 0);
        chk("stopped line: one line, advice with the rest and type-raw", a.find('\n') == std::string::npos && a.find("retry with the rest") != std::string::npos && a.find("`type-raw`") != std::string::npos && a.find("--any-focus") != std::string::npos);
        chk("typed 0 is the refusal, not a stop", b.rfind("type refused (nothing typed): ", 0) == 0 && b.find("retry with the rest") == std::string::npos);
        f.syncTimedOut = true;
        chk("stopped line names a busy target", typeVerdict(f, 2, 5).find("still busy") != std::string::npos);
        chk("allowed focus: no stop", typeVerdict(base("Edit"), 4, 9).empty());
        chk("one text field to another (a recreated Edit) continues", typeVerdict(with(base("Edit"), [](TypeFacts& g) { g.focusHex = "0x2B"; }), 4, 9).empty());
        chk("popup stops after k", typeVerdict(with(base("Edit"), [](TypeFacts& g) { g.popupOpen = true; }), 1, 2).rfind("type stopped (1 of 2 characters typed): a popup menu is open", 0) == 0);
        chk("no focus stops after k", typeVerdict(with(base("Edit"), [](TypeFacts& g) { g.focusSet = false; }), 1, 2).rfind("type stopped (1 of 2 characters typed): the target has no virtual focus", 0) == 0);
        std::string bl = typeBusyLine(5, 40), b0 = typeBusyLine(0, 40);
        chk("busy budget line (stopped)", bl.rfind("type stopped (5 of 40 characters typed): the target stayed busy", 0) == 0 && bl.find("`type-raw`") != std::string::npos);
        chk("busy budget line (before the first)", b0.rfind("type refused (nothing typed): the target stayed busy", 0) == 0);
        const std::string cn = "\xE4\xB8\xAD", emo = "\xF0\x9F\x98\x80";   // U+4E2D, U+1F600 (a surrogate pair in UTF-16)
        auto cp = typeCodePoints("a" + cn + emo + "b");
        chk("code points: a, CJK, emoji, b stay whole (4)", cp.size() == 4 && cp[1] == cn && cp[2] == emo && cp[3] == "b");
        chk("code points: empty text", typeCodePoints("").empty());
        chk("code points: a cut sequence is one piece, nothing lost", typeCodePoints("x\xE4\xB8").size() == 2 && typeCodePoints("\xE4\xB8x").size() == 2);
    }
    outLine("typeguard " + std::to_string(ok) + "/" + std::to_string(n) + fails);
    return ok == n ? 0 : 1;
}

// `vcursor.exe _selftest policy`: the policy engine (src/common/targetpolicy.h) on a built-in test policy: JSON errors, wildcard and "re:"
// patterns, exe + path rules, first match, the default, target names, the unreadable image; prints `policy N/M` and the failing cases, exit 1 on any
static int selfTestPolicy()
{
    int ok = 0, n = 0;
    std::string fails;
    auto chk = [&](const std::string& name, bool good) { ++n; if (good) ++ok; else fails += " FAIL:" + name; };
    const char* text = R"({
      "vcursor_policy": 1, "_comment": "a comment",
      "rules": [
        { "action": "deny", "exe": ["Mine.exe", "Mine A.exe"], "reason": "is mine" },
        { "action": "allow", "exe": "re:^mine [a-z0-9]{1,8}\\.exe$" },
        { "action": "deny", "exe": ["mine*", "other?.exe"] },
        { "action": "deny", "path": "re:(^|\\\\)vendor[^\\\\]*\\\\", "reason": "is under a vendor folder" },
        { "action": "deny", "exe": "tool.exe", "path": "C:/Apps/*" }
      ],
      "targets": [ { "name": "re:^[a-z0-9]{1,8}$", "exe": "Mine {NAME}.exe", "about": "an id" }, { "name": "my-pad", "exe": "notepad.exe" } ],
      "monitors": { "keep_off": ["primary", "\\\\.\\DISPLAY2"] }
    })";
    Policy p;
    std::string err;
    chk("test policy parses (" + err + ")", parsePolicy(text, p, err) && p.rules.size() == 5 && p.names.size() == 2 && p.keepOff.size() == 2 && p.keepOff[1] == "\\\\.\\DISPLAY2");
    struct Row { const wchar_t* path; int want; };   // want: rule index, -1 the default (allowed), -2 unreadable
    const Row rows[] = {
        { L"Mine.exe", 0 }, { L"mine.EXE", 0 }, { L"C:\\x\\Mine A.exe", 0 }, { L"mine a.exe", 0 },
        { L"Mine B.exe", 1 }, { L"C:\\x\\mine b2.exe", 1 }, { L"Mine Z.exe", 1 },
        { L"Mine B C.exe", 2 }, { L"Mine BBBBBBBBB.exe", 2 }, { L"Mine .exe", 2 }, { L"Mine B.exe.bak", 2 }, { L"Mine B\u00e9.exe", 2 },
        { L"MineHelper.exe", 2 }, { L"other1.exe", 2 }, { L"other12.exe", -1 },
        { L"C:\\Program Files\\Vendor\\app.exe", 3 }, { L"C:/Program Files/Vendor X/app.exe", 3 }, { L"C:\\x\\myvendor\\app.exe", -1 },
        { L"C:\\vendor.exe", -1 }, { L"C:\\Apps\\sub\\tool.exe", 4 }, { L"C:\\Other\\tool.exe", -1 }, { L"C:\\Apps\\tool2.exe", -1 },
        { L"C:\\Windows\\notepad.exe", -1 }, { L"", -2 }, { L"C:\\", -2 }, { L"C:\\Program Files\\", -2 },
    };
    for (const Row& r : rows) {
        PolicyVerdict v = judgeImage(p, r.path);
        bool want = r.want == -1 || r.want == 1;
        chk("judge(" + narrow(r.path) + ")", v.rule == r.want && v.allowed == want && (v.allowed || !v.reason.empty()));
    }
    chk("reason of a rule without one names the rule", judgeImage(p, L"MineHelper.exe").reason.find("rule 3") != std::string::npos);
    chk("reason given by the rule", judgeImage(p, L"Mine.exe").reason == "is mine");
    std::wstring exe;
    chk("name b -> Mine B.exe", resolvePolicyName(p, "b", exe, err) && exe == L"Mine B.exe");
    chk("name my-pad -> notepad.exe (the first name pattern does not take a dash)", resolvePolicyName(p, "My-Pad", exe, err) && exe == L"notepad.exe");
    chk("bad name refused, names listed", !resolvePolicyName(p, "b!", exe, err) && err.find("an id") != std::string::npos);
    chk("name A -> Mine A.exe, which rule 0 denies", resolvePolicyName(p, "a", exe, err) && !judgeImage(p, exe).allowed);
    Policy none;
    chk("no policy: allowed", judgeImage(none, L"C:\\x\\Mine.exe").allowed && !judgeImage(none, L"").allowed);
    chk("no policy: no names", !resolvePolicyName(none, "b", exe, err));
    Policy d;
    chk("default deny", parsePolicy(R"({"vcursor_policy":1,"default":"deny","rules":[{"action":"allow","exe":"ok.exe"}]})", d, err) &&
        judgeImage(d, L"ok.exe").allowed && !judgeImage(d, L"x.exe").allowed && judgeImage(d, L"x.exe").reason.find("default") != std::string::npos);
    const char* bad[] = {
        "", "{", "[]", R"({"rules":[]})", R"({"vcursor_policy":2})", R"({"vcursor_policy":1,"rule":[]})",
        R"({"vcursor_policy":1,"rules":[{"action":"deny"}]})", R"({"vcursor_policy":1,"rules":[{"action":"block","exe":"x"}]})",
        R"({"vcursor_policy":1,"rules":[{"action":"deny","exe":"re:("}]})", R"({"vcursor_policy":1,"rules":[{"action":"deny","exe":[]}]})",
        R"({"vcursor_policy":1,"rules":[{"action":"deny","exe":"x","why":"typo"}]})", R"({"vcursor_policy":1,"default":"maybe"})",
        R"({"vcursor_policy":1,"targets":[{"name":"x","exe":"C:\\a\\x.exe"}]})", R"({"vcursor_policy":1,"monitors":{"keep_off":"primary"}})",
        R"({"vcursor_policy":1,"rules":[{"action":"deny","exe":"C:\x"}]})", R"({"vcursor_policy":1,"vcursor_policy":1})", R"({"vcursor_policy":1} x)",
        R"({"vcursor_policy":1,"rules":[{"action":"deny","exe":"a\u0000b"}]})",
        R"({"vcursor_policy":1,"rules":[{"action":"allow","path":"C:\\x\\*","_exe":"tool.exe"}]})", R"({"vcursor_policy":1,"_note":"x"})",
    };
    int bi = 0;
    for (const char* b : bad) { Policy q; chk("bad policy " + std::to_string(bi++) + " refused", !parsePolicy(b, q, err) && !err.empty() && !q.present); }
    Policy u;
    chk("BOM, \\u escapes and surrogate pairs", parsePolicy("\xEF\xBB\xBF{\"vcursor_policy\":1,\"rules\":[{\"action\":\"deny\",\"exe\":\"\\u4e2d\\ud83d\\ude00.exe\"}]}", u, err) &&
        !judgeImage(u, L"\u4e2d\U0001F600.exe").allowed);
    Policy cm;
    chk("_comment keys at every level", parsePolicy(R"({"vcursor_policy":1,"_comment":"a","rules":[{"_comment":"b","action":"deny","exe":"x.exe"}],)"
                                                    R"("targets":[{"_comment":"c","name":"t","exe":"t.exe"}],"monitors":{"_comment":"d","keep_off":[]}})", cm, err) &&
        !judgeImage(cm, L"x.exe").allowed);
    Policy hard;   // a pattern whose matching throws (std::regex complexity limit) must deny, never throw
    chk("a pattern that throws while matching means deny", parsePolicy(R"({"vcursor_policy":1,"rules":[{"action":"allow","exe":"re:^(a|aa)+(a|aa)+(a|aa)+(a|aa)+$"}]})", hard, err) &&
        [&] { PolicyVerdict v = judgeImage(hard, std::wstring(64, L'a') + L"b.exe"); return !v.allowed && v.rule == -3; }());
    // layers: a given policy on top of the per-user one can only add restrictions
    Policy top, low;
    bool lp = parsePolicy(R"({"vcursor_policy":1,"default":"allow","rules":[{"action":"allow","exe":"*"}],"targets":[{"name":"t","exe":"top {NAME}.exe"}],)"
                          R"("monitors":{"keep_off":["\\\\.\\DISPLAY2"]}})", top, err) &&
              parsePolicy(R"({"vcursor_policy":1,"rules":[{"action":"deny","exe":"owner.exe","reason":"is the owner's"}],)"
                          R"("targets":[{"name":"t","exe":"low {NAME}.exe"},{"name":"u","exe":"low {NAME}.exe"}],"monitors":{"keep_off":["primary"]}})", low, err);
    if (lp) policyAddUnder(top, low);
    chk("layers: a permissive top policy does not lift the one under it", lp && [&] { PolicyVerdict v = judgeImage(top, L"C:\\x\\owner.exe"); return !v.allowed && v.layer == 1 && v.reason == "is the owner's"; }());
    chk("layers: allowed by both", lp && judgeImage(top, L"C:\\x\\other.exe").allowed);
    chk("layers: keep_off is the union", lp && top.keepOff.size() == 2);
    std::wstring lx;
    chk("layers: target names, the top layer's first", lp && resolvePolicyName(top, "t", lx, err) && lx == L"top T.exe");
    chk("layers: target names, then the layer under it", lp && resolvePolicyName(top, "u", lx, err) && lx == L"low U.exe");
    std::vector<PolicyLayer> hl = { { L"C:\\a\\top.json", "--policy", R"({"vcursor_policy":1,"rules":[{"action":"allow","exe":"*"}]})" },
                                    { L"C:\\u\\policy.json", "per-user", R"({"vcursor_policy":1,"rules":[{"action":"deny","exe":"owner.exe"}]})" } };
    Policy hp;
    std::string srcs;
    std::vector<HandoverLayer> pu;
    chk("hand-over: both layers arrive and both apply", policyFromHandover(policyHandover(hl), hp, srcs, pu, err) && hp.under && pu.size() == 2 &&
        !judgeImage(hp, L"owner.exe").allowed && judgeImage(hp, L"x.exe").allowed && srcs.find("per-user") != std::string::npos);
    chk("hand-over: no layer is no policy", policyFromHandover(policyHandover({}), hp, srcs, pu, err) && !hp.present && srcs.empty() && pu.empty());
    chk("hand-over: a cut or malformed text is refused", !policyFromHandover(policyHandover(hl).substr(0, 60), hp, srcs, pu, err) &&
        !policyFromHandover("vcursor-policy 1\nx\n{}", hp, srcs, pu, err) && !policyFromHandover("vcursor-policy 2\nx\n99999999\n{}", hp, srcs, pu, err));
    // where the policies come from, on files of this test's own (the real per-user file is never touched): %TEMP%\vcursor-selftest-<pid>
    {
        wchar_t tmp[MAX_PATH];
        GetTempPathW(MAX_PATH, tmp);
        std::wstring dir = std::wstring(tmp) + L"vcursor-selftest-" + std::to_wstring(GetCurrentProcessId());
        CreateDirectoryW(dir.c_str(), nullptr);
        std::wstring user = dir + L"\\user-policy.json", given = dir + L"\\given-policy.json", none = dir + L"\\no-such-file.json";
        auto put = [](const std::wstring& f, const char* t) {
            HANDLE h = CreateFileW(f.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr);
            DWORD w = 0;
            if (h != INVALID_HANDLE_VALUE) { WriteFile(h, t, (DWORD)strlen(t), &w, nullptr); CloseHandle(h); }
        };
        put(user, R"({"vcursor_policy":1,"rules":[{"action":"deny","exe":"owner.exe","reason":"is the owner's"}],"monitors":{"keep_off":["primary"]}})");
        put(given, R"({"vcursor_policy":1,"default":"allow","rules":[{"action":"allow","exe":"*"}]})");
        std::wstring envPolicy = envW(L"VCURSOR_POLICY");   // policyLocate reads it: cleared for these cases, put back after
        SetEnvironmentVariableW(L"VCURSOR_POLICY", nullptr);
        Policy lp2;
        std::vector<PolicyLayer> ll;
        chk("lookup: no per-user file, none given, required: stops (the message says one is required)",
            loadPolicyFrom(L"", L"", none, true, lp2, ll).find("one is required") != std::string::npos);
        chk("lookup: no per-user file, none given, not required: no policy", loadPolicyFrom(L"", L"", none, false, lp2, ll).empty() && ll.empty() && !lp2.present);
        chk("lookup: the profile folder unknown: stops even when a policy is given",
            loadPolicyFrom(given, L"", L"", false, lp2, ll).find("profile folder") != std::string::npos);
        chk("lookup: per-user file alone, required: it is the policy", loadPolicyFrom(L"", L"", user, true, lp2, ll).empty() && ll.size() == 1 &&
            ll[0].via == "per-user" && !judgeImage(lp2, L"owner.exe").allowed);
        chk("lookup: a permissive given policy on top of the per-user file still refuses", loadPolicyFrom(given, L"", user, true, lp2, ll).empty() &&
            ll.size() == 2 && ll[1].via == "per-user" && !judgeImage(lp2, L"owner.exe").allowed && lp2.keepOff.size() == 1);
        chk("lookup: the per-user file given by --policy is one layer, the per-user one", loadPolicyFrom(user, L"", user, true, lp2, ll).empty() &&
            ll.size() == 1 && ll[0].via == "per-user");
        SetEnvironmentVariableW(L"VCURSOR_POLICY", given.c_str());
        chk("lookup: VCURSOR_POLICY is the given policy, the per-user file under it", loadPolicyFrom(L"", L"", user, false, lp2, ll).empty() &&
            ll.size() == 2 && ll[0].via == "VCURSOR_POLICY");
        std::wstring longName = dir + L"\\" + std::wstring(300, L'x') + L".json";   // longer than any fixed buffer: read whole, then not found
        SetEnvironmentVariableW(L"VCURSOR_POLICY", longName.c_str());
        chk("lookup: a VCURSOR_POLICY longer than MAX_PATH is read (and a missing file stops)",
            loadPolicyFrom(L"", L"", user, false, lp2, ll).find("cannot read") != std::string::npos);
        SetEnvironmentVariableW(L"VCURSOR_POLICY", envPolicy.empty() ? nullptr : envPolicy.c_str());
        // the DLL's check of a hand-over: the per-user layer as vcursor.exe sends it (its full path, its text now)
        std::vector<PolicyLayer> withUser, withoutUser, forged;
        std::string pe;
        bool two = loadPolicyFrom(given, L"", user, false, lp2, withUser).empty() && withUser.size() == 2;   // the cases below index it
        chk("hand-over gap: the layers vcursor.exe sends pass", two && policyFromHandover(policyHandover(withUser), hp, srcs, pu, pe) &&
            policyHandoverGap(pu, user).empty());
        if (two) {
            withoutUser = { withUser[0] };
            chk("hand-over gap: without the per-user layer while the file exists: refused",
                policyFromHandover(policyHandover(withoutUser), hp, srcs, pu, pe) && !policyHandoverGap(pu, user).empty());
            chk("hand-over gap: no layer at all while the file exists: refused",
                policyFromHandover(policyHandover({}), hp, srcs, pu, pe) && !policyHandoverGap(pu, user).empty());
            forged = withUser;
            forged[1].text = R"({"vcursor_policy":1})";
            chk("hand-over gap: a per-user layer whose text is not the file's: refused",
                policyFromHandover(policyHandover(forged), hp, srcs, pu, pe) && !policyHandoverGap(pu, user).empty());
            chk("hand-over gap: no per-user file: fine; profile folder unknown: refused",
                policyFromHandover(policyHandover(withoutUser), hp, srcs, pu, pe) && policyHandoverGap(pu, none).empty() &&
                !policyHandoverGap(pu, L"").empty());
        }
        DeleteFileW(user.c_str());
        DeleteFileW(given.c_str());
        RemoveDirectoryW(dir.c_str());
    }
    outLine("policy " + std::to_string(ok) + "/" + std::to_string(n) + fails);
    return ok == n ? 0 : 1;
}

static int selfTest(const Cli& c)
{
    const std::string what = c.pos.empty() ? "" : c.pos[0];
    if (what == "inject") return selfTestInject(c);
    if (what == "typeguard") return selfTestTypeGuard();
    if (what == "policy") return selfTestPolicy();
    return fail(2, "usage: _selftest policy | typeguard | inject --pid <pid> [--stale 1]");
}

// `vcursor policy`: which policy is in effect (exit 2 when it is broken or required and missing). `vcursor policy test <image path> ...`:
// the verdict per path, one line each (`allow <path>` / `deny <path>: <reason>`), without touching any process.
static int cmdPolicy(const Cli& c, const std::string& loadErr)
{
    if (!loadErr.empty()) return fail(2, loadErr);
    const Policy& p = g_policy;
    if (c.pos.empty()) {
        if (!p.present) outLine("ok policy=none (no policy file: every program vcursor can open may be targeted; see docs/policy.md)");
        else {
            // one line per policy file in effect, top first ("also": a layer under it, which applies as well)
            size_t i = 0;
            for (const Policy* l = &p; l; l = l->under.get(), ++i)
                outLine(std::string(i ? "also" : "ok") + " policy=" + esc(l->source) + " rules=" + std::to_string(l->rules.size()) +
                        " targets=" + std::to_string(l->names.size()) + " default=" + (l->defaultAllow ? "allow" : "deny") +
                        " via=" + (i < g_policyLayers.size() ? g_policyLayers[i].via : std::string("?")));
            for (auto* t : policyAllNames(p)) outLine("target " + t->name.text + " -> " + t->exe + (t->about.empty() ? "" : "  (" + t->about + ")"));
            for (auto& k : p.keepOff) outLine("keep-off " + k);
        }
        return 0;
    }
    if (c.pos[0] != "test" || c.pos.size() < 2) return fail(2, "usage: policy [test <image path> ...]");
    for (size_t i = 1; i < c.pos.size(); ++i) {
        PolicyVerdict v = judgeImageFile(p, widen(c.pos[i]));
        std::string layer = v.layer ? "per-user " : "";   // a refusal by the layer under the given policy (the per-user file)
        if (v.layer && (size_t)v.layer < g_policyLayers.size() && g_policyLayers[v.layer].via != "per-user") layer = "layer " + std::to_string(v.layer + 1) + " ";
        outLine((v.allowed ? "allow " : "deny ") + c.pos[i] + (v.allowed ? "" : ": " + v.reason) +
                (v.rule >= 0 ? " [" + layer + "rule " + std::to_string(v.rule + 1) + "]" : v.rule == -2 ? " [built in]" : v.rule == -3 ? " [" + layer + "judge error]" : " [" + layer + "default]"));
    }
    return 0;
}

// One command line (without the program name), as `vcursor <args>` runs it.
static int runArgs(const std::vector<std::string>& args)
{
    Cli c;
    if (!parseArgs(args, c)) { usage(); return 2; }
    if (c.cmd == "help" || c.cmd == "--help" || c.cmd == "-h") { usage(); return 0; }
    std::string perr = loadPolicy(c);
    if (c.cmd == "_selftest") {   // `_selftest inject` judges under the policy in effect; the pure tables need none
        if (!c.pos.empty() && c.pos[0] == "inject" && !perr.empty()) return fail(2, perr);
        return selfTest(c);
    }
    if (c.cmd == "policy") return cmdPolicy(c, perr);
    if (!perr.empty()) return fail(2, perr);
    if (c.cmd == "_overlay") {   // spawned by attach: the same target policy as every other way in (it was never checked here before)
        DWORD opid = 0;
        if (!c.has("pid") || !decimalPid(c.get("pid"), opid)) return 2;
        if (!refusalOfPid(opid).empty()) return 2;
        return runOverlay(opid);
    }
    if (c.cmd == "wait") return cmdWait(c);
    DWORD pid = 0;
    std::string err;
    if (!selectPid(c, pid, err)) { if (err.rfind("missing target", 0) == 0) usage(); return fail(2, err); }
    if (c.cmd == "run") return cmdRun(c, pid);
    if (c.cmd == "resolve") {   // which process the target names resolve to (the MCP adapter locks per process, not per name)
        outLine("ok pid=" + std::to_string(pid) + " exe=" + narrow(procBaseName(pid)));
        return 0;
    }
    return execCommand(c, pid);
}

// ---- serve: one process for many commands (the MCP adapter, mcp/cli.py) -----------------------------------------------
// A process start costs about as much as a short command itself, and the adapter used to start two per call (`resolve`, then the
// command). `vcursor serve` reads requests from stdin and runs each exactly as `vcursor <args>` would, one after the other; it ends
// when stdin closes. Binary framing, lengths in bytes (UTF-8):
//   start:    "vcursor-serve 1\n"
//   request:  "<argc> <stdin length, -1 = none>\n", then per argument "<length>\n<bytes>", then the stdin bytes (`run -` reads them)
//   reply:    "<exit code> <stdout length> <stderr length>\n<stdout bytes><stderr bytes>"
// The target is selected again by every request (the policy check of selectPid included), as in a fresh process.
static bool readLine(std::string& s)
{
    s.clear();
    for (int ch; (ch = getc(stdin)) != EOF;) {
        if (ch == '\n') return true;
        s += (char)ch;
        if (s.size() > 64) return false;   // a header line is two numbers
    }
    return false;
}

static bool readBytes(long long n, std::string& s)
{
    s.assign((size_t)n, '\0');
    return n == 0 || fread(s.data(), 1, (size_t)n, stdin) == (size_t)n;
}

static int serve()
{
    _setmode(_fileno(stdin), _O_BINARY);
    _setmode(_fileno(stdout), _O_BINARY);
    fputs("vcursor-serve 1\n", stdout);
    fflush(stdout);
    const long long kMaxBytes = 64ll << 20;
    for (;;) {
        std::string hdr;
        if (!readLine(hdr)) return 0;   // stdin closed: the adapter is gone
        long long argc = -1, inLen = -2;
        if (sscanf(hdr.c_str(), "%lld %lld", &argc, &inLen) != 2 || argc < 0 || argc > 4096 || inLen < -1 || inLen > kMaxBytes) return 2;
        std::vector<std::string> args;
        for (long long i = 0; i < argc; ++i) {
            std::string len, a;
            long long n = -1;
            if (!readLine(len) || sscanf(len.c_str(), "%lld", &n) != 1 || n < 0 || n > kMaxBytes || !readBytes(n, a)) return 2;
            args.push_back(std::move(a));
        }
        std::string in;
        if (inLen > 0 && !readBytes(inLen, in)) return 2;

        g_req = Sink{}; g_req.capture = true;
        g_sink = Sink{};
        g_selPid = 0; g_selCreated = 0;
        g_reqIn = &in;   // also without stdin (-1): `run -` reads an empty batch instead of the request stream
        int code;
        if (!args.empty() && (args[0] == "serve" || args[0] == "_overlay")) code = fail(2, args[0] + " cannot run inside serve");
        else {
            try { code = runArgs(args); }
            catch (const std::exception& e) { code = 1; g_req.err += std::string("internal error: ") + e.what() + "\n"; }
            catch (...) { code = 1; g_req.err += "internal error\n"; }
        }
        Sink r = g_req;
        g_req = Sink{};
        g_reqIn = nullptr;
        fprintf(stdout, "%d %zu %zu\n", code, r.out.size(), r.err.size());
        fwrite(r.out.data(), 1, r.out.size(), stdout);
        fwrite(r.err.data(), 1, r.err.size(), stdout);
        fflush(stdout);
    }
}

static int run(int argc, wchar_t** argv)
{
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    std::vector<std::string> args;
    for (int i = 1; i < argc; ++i) args.push_back(narrow(argv[i]));
    if (args.size() == 1 && args[0] == "serve") return serve();
    return runArgs(args);
}

} // namespace vcursor

int wmain(int argc, wchar_t** argv) { return vcursor::run(argc, argv); }
