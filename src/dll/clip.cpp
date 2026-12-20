// SPDX-License-Identifier: GPL-3.0-only
// see LICENSE (additional term on the name)
// A private clipboard for the attached process. While attached the app's clipboard calls (user32 / win32u, which ole32's OleSetClipboard /
// OleGetClipboard and the system Edit control go through) are answered from a store in this DLL: the owner's real clipboard is never read,
// written, opened or listened to, and what the app copies never reaches it. The store starts empty at every attach and is dropped at the
// drain, so detach leaves the real clipboard exactly as it was (nothing here ever called the real functions while virtual).
// At the drain (clipReset) the virtual owner is told its data is gone (WM_DESTROYCLIPBOARD: an OLE owner lets go of its data object and
// OleIsCurrentClipboard / OleFlushClipboard stop believing they own the real clipboard) and the format listeners the app registered while
// attached are registered for real, which is where they would be had the app registered them in pass-through. The drain runs it twice: before
// the state leaves Draining and once more after (virt() is true until the state changes, and what the app did meanwhile needs the same).
// Not done at the drain: the old viewer chain (SetClipboardViewer). The app holds the virtual "next viewer" (none); registering it for real
// would put it into the owner's real chain without a link to the real next viewer and break the chain for the other programs.
// Cross-thread sends here (WM_RENDERFORMAT, WM_DESTROYCLIPBOARD to the clipboard owner's window)
// are bounded SendMessageTimeout calls made with no lock held.
// `vcursor clipboard get|set` reads / writes the store (clipCommand).
//
// What is modelled: Open / Close / Empty / SetClipboardData / GetClipboardData with delayed rendering (WM_RENDERFORMAT to the owner,
// WM_DESTROYCLIPBOARD on Empty), the text family auto-conversion (CF_TEXT / CF_OEMTEXT / CF_UNICODETEXT), the enumeration and availability
// calls, owner / open-window / sequence number, format listeners (WM_CLIPBOARDUPDATE) and the old viewer chain (WM_DRAWCLIPBOARD).
// Not modelled: CF_BITMAP <-> CF_DIB / CF_DIBV5 conversion (a format is only available as the app set it). HGLOBAL data the app hands in is
// kept by handle and never freed here (the real clipboard owns it after SetClipboardData; a small leak per copy is the price of never
// freeing something the app may still read).
#include <intrin.h>
#include <algorithm>
#include "protocol.h"
#include "state.h"

namespace vc {

struct Item { UINT fmt; HANDLE h; bool synth; };

static std::mutex& cm() { static std::mutex& m = *new std::mutex; return m; }
static std::vector<Item>& items() { static auto& v = *new std::vector<Item>; return v; }
static std::vector<HWND>& listeners() { static auto& v = *new std::vector<HWND>; return v; }
static HWND g_owner = nullptr, g_viewer = nullptr, g_openWnd = nullptr;   // under cm()
static bool g_open = false, g_dirty = false;
static DWORD g_openTid = 0;
static std::atomic<DWORD> g_seq{1000};
// The WM_RENDERFORMAT we sent that its owner's thread is answering right now, one entry per owner thread (under cm()): SetClipboardData
// needs no open clipboard on that thread, and only on that thread (a global flag would also let another thread's call through).
struct Rendering { DWORD tid; UINT fmt; };
static std::vector<Rendering>& renderingNow() { static auto& v = *new std::vector<Rendering>; return v; }
static bool renderingOn(DWORD tid) { for (auto& r : renderingNow()) if (r.tid == tid) return true; return false; }

// SetClipboardData while attached: the private store takes the call when this thread has it open there, or is answering our own
// WM_RENDERFORMAT; anything else is refused with ERROR_CLIPBOARD_NOT_OPEN. It is NEVER handed to the real function while virtual: a real
// WM_RENDERFORMAT the system sends for delayed rendering set up before the attach would be answered with the app's CURRENT (attach-time) data,
// and the owner's real clipboard would receive what the app copied while attached.
static bool setClipboardAccepted(bool renderingVirtual, bool openVirtual) { return renderingVirtual || openVirtual; }
static std::atomic<unsigned> g_realSet{0};   // calls that reached the real SetClipboardData (only from the pass-through branch; `_unit-clip` checks it stays put while virtual)

#define CORIG(ret, name, params) static ret(WINAPI* O_##name) params = nullptr
CORIG(BOOL, OpenClipboard, (HWND));
CORIG(BOOL, CloseClipboard, (void));
CORIG(BOOL, EmptyClipboard, (void));
CORIG(HANDLE, SetClipboardData, (UINT, HANDLE));
CORIG(HANDLE, GetClipboardData, (UINT));
CORIG(BOOL, IsClipboardFormatAvailable, (UINT));
CORIG(int, CountClipboardFormats, (void));
CORIG(UINT, EnumClipboardFormats, (UINT));
CORIG(HWND, GetClipboardOwner, (void));
CORIG(HWND, GetOpenClipboardWindow, (void));
CORIG(DWORD, GetClipboardSequenceNumber, (void));
CORIG(int, GetPriorityClipboardFormat, (UINT*, int));
CORIG(BOOL, GetUpdatedClipboardFormats, (PUINT, UINT, PUINT));
CORIG(BOOL, AddClipboardFormatListener, (HWND));
CORIG(BOOL, RemoveClipboardFormatListener, (HWND));
CORIG(HWND, SetClipboardViewer, (HWND));
CORIG(BOOL, ChangeClipboardChain, (HWND, HWND));
CORIG(HWND, GetClipboardViewer, (void));

#define CGUARD(api) countApi(A_##api, _ReturnAddress())

static bool isTextFmt(UINT f) { return f == CF_TEXT || f == CF_OEMTEXT || f == CF_UNICODETEXT; }

static Item* find(UINT fmt, bool synth)
{
    for (auto& it : items()) if (it.fmt == fmt && it.synth == synth) return &it;
    return nullptr;
}

static bool readText(UINT fmt, HANDLE h, std::wstring& out)
{
    if (!h) return false;
    SIZE_T sz = GlobalSize(h);
    if (!sz) return false;
    const void* p = GlobalLock(h);
    if (!p) return false;
    if (fmt == CF_UNICODETEXT) {
        const wchar_t* s = (const wchar_t*)p;
        size_t n = sz / sizeof(wchar_t), len = 0;
        while (len < n && s[len]) ++len;
        out.assign(s, len);
    } else {
        const char* s = (const char*)p;
        size_t len = 0;
        while (len < sz && s[len]) ++len;
        UINT cp = fmt == CF_TEXT ? CP_ACP : CP_OEMCP;
        int n = len ? MultiByteToWideChar(cp, 0, s, (int)len, nullptr, 0) : 0;
        out.assign((size_t)n, L'\0');
        if (n) MultiByteToWideChar(cp, 0, s, (int)len, out.data(), n);
    }
    GlobalUnlock(h);
    return true;
}

static HANDLE makeText(UINT fmt, const std::wstring& w)
{
    if (fmt == CF_UNICODETEXT) {
        HGLOBAL g = GlobalAlloc(GMEM_MOVEABLE, (w.size() + 1) * sizeof(wchar_t));
        if (!g) return nullptr;
        wchar_t* p = (wchar_t*)GlobalLock(g);
        memcpy(p, w.c_str(), (w.size() + 1) * sizeof(wchar_t));
        GlobalUnlock(g);
        return g;
    }
    UINT cp = fmt == CF_TEXT ? CP_ACP : CP_OEMCP;
    int n = w.empty() ? 0 : WideCharToMultiByte(cp, 0, w.data(), (int)w.size(), nullptr, 0, nullptr, nullptr);
    HGLOBAL g = GlobalAlloc(GMEM_MOVEABLE, (size_t)n + 1);
    if (!g) return nullptr;
    char* p = (char*)GlobalLock(g);
    if (n) WideCharToMultiByte(cp, 0, w.data(), (int)w.size(), p, n, nullptr, nullptr);
    p[n] = 0;
    GlobalUnlock(g);
    return g;
}

// the app's formats in the order it set them, then the text formats the system would convert to
static std::vector<UINT> availableLocked()
{
    std::vector<UINT> v;
    bool text = false;
    for (auto& it : items()) if (!it.synth) { v.push_back(it.fmt); if (isTextFmt(it.fmt)) text = true; }
    if (text)
        for (UINT f : { (UINT)CF_TEXT, (UINT)CF_OEMTEXT, (UINT)CF_UNICODETEXT })
            if (std::find(v.begin(), v.end(), f) == v.end()) v.push_back(f);
    return v;
}

static void changed()
{
    std::vector<HWND> ls;
    HWND viewer;
    { std::lock_guard<std::mutex> l(cm()); ls = listeners(); viewer = g_viewer; }
    for (HWND h : ls) if (IsWindow(h)) PostMessageW(h, WM_CLIPBOARDUPDATE, 0, 0);
    if (viewer && IsWindow(viewer)) PostMessageW(viewer, WM_DRAWCLIPBOARD, 0, 0);
}

// delayed rendering: the owner is asked for the data (WM_RENDERFORMAT) and answers with SetClipboardData
static HANDLE renderIfNeeded(UINT fmt)
{
    HWND owner;
    {
        std::lock_guard<std::mutex> l(cm());
        Item* it = find(fmt, false);
        if (!it) return nullptr;
        if (it->h) return it->h;
        owner = g_owner;
    }
    if (!owner || !IsWindow(owner)) return nullptr;
    DWORD otid = GetWindowThreadProcessId(owner, nullptr);
    { std::lock_guard<std::mutex> l(cm()); renderingNow().push_back({ otid, fmt }); }
    DWORD_PTR r = 0;
    SendMessageTimeoutW(owner, WM_RENDERFORMAT, fmt, 0, SMTO_ABORTIFHUNG, 3000, &r);   // no lock held (no wait for an app thread under a lock)
    std::lock_guard<std::mutex> l(cm());
    auto& rn = renderingNow();
    for (size_t i = rn.size(); i-- > 0;) if (rn[i].tid == otid && rn[i].fmt == fmt) { rn.erase(rn.begin() + i); break; }
    Item* it = find(fmt, false);
    return it ? it->h : nullptr;
}

static HANDLE getData(UINT fmt)
{
    HANDLE h = renderIfNeeded(fmt);
    if (h) return h;
    if (!isTextFmt(fmt)) return nullptr;
    {   // an earlier conversion
        std::lock_guard<std::mutex> l(cm());
        if (Item* s = find(fmt, true)) return s->h;
        if (find(fmt, false)) return nullptr;   // the app set this format itself (delayed and never rendered)
    }
    for (UINT src : { (UINT)CF_UNICODETEXT, (UINT)CF_TEXT, (UINT)CF_OEMTEXT }) {
        if (src == fmt) continue;
        HANDLE sh = renderIfNeeded(src);
        std::wstring w;
        if (!sh || !readText(src, sh, w)) continue;
        HANDLE conv = makeText(fmt, w);
        if (!conv) return nullptr;
        std::lock_guard<std::mutex> l(cm());
        items().push_back({ fmt, conv, true });
        return conv;
    }
    return nullptr;
}

// ---- detours (only while virt(); otherwise the real function, untouched) ---------------------------------------
static BOOL WINAPI H_OpenClipboard(HWND h)
{
    CGUARD(OpenClipboard);
    if (!virt()) return O_OpenClipboard(h);
    std::unique_lock<std::mutex> l(cm());
    if (!virt()) { l.unlock(); return O_OpenClipboard(h); }   // the drain's final pass has run or is about to: a private "open" set now would outlive the session
    DWORD tid = GetCurrentThreadId();
    if (g_open && g_openTid != tid) { SetLastError(ERROR_ACCESS_DENIED); return FALSE; }   // another window has it open
    g_open = true; g_openTid = tid; g_openWnd = h;
    return TRUE;
}

static BOOL WINAPI H_CloseClipboard(void)
{
    CGUARD(CloseClipboard);
    if (!virt()) return O_CloseClipboard();
    bool ours, note = false;
    {
        std::lock_guard<std::mutex> l(cm());
        ours = g_open && g_openTid == GetCurrentThreadId();
        if (ours) {
            g_open = false; g_openTid = 0; g_openWnd = nullptr;
            note = g_dirty; g_dirty = false;
        }
    }
    // not ours: this thread may have opened the real clipboard before the attach; closing that one only lets go of what the app holds
    // (FALSE when it holds nothing)
    if (!ours) return O_CloseClipboard();
    if (note) changed();
    return TRUE;
}

static BOOL WINAPI H_EmptyClipboard(void)
{
    CGUARD(EmptyClipboard);
    if (!virt()) return O_EmptyClipboard();
    HWND prev;
    {
        std::lock_guard<std::mutex> l(cm());
        if (!(g_open && g_openTid == GetCurrentThreadId())) { SetLastError(ERROR_CLIPBOARD_NOT_OPEN); return FALSE; }
        prev = g_owner;
        items().clear();
        g_owner = g_openWnd;
        g_dirty = true;
        ++g_seq;
    }
    if (prev && IsWindow(prev)) { DWORD_PTR r; SendMessageTimeoutW(prev, WM_DESTROYCLIPBOARD, 0, 0, SMTO_ABORTIFHUNG, 1000, &r); }
    return TRUE;
}

static HANDLE WINAPI H_SetClipboardData(UINT fmt, HANDLE h)
{
    CGUARD(SetClipboardData);
    if (!virt()) { ++g_realSet; return O_SetClipboardData(fmt, h); }
    std::lock_guard<std::mutex> l(cm());
    DWORD tid = GetCurrentThreadId();
    bool rend = renderingOn(tid);   // answering our WM_RENDERFORMAT: the data goes in without an open clipboard
    if (!setClipboardAccepted(rend, g_open && g_openTid == tid)) { SetLastError(ERROR_CLIPBOARD_NOT_OPEN); return nullptr; }
    if (!rend) items().erase(std::remove_if(items().begin(), items().end(), [](const Item& i) { return i.synth; }), items().end());
    if (Item* it = find(fmt, false)) it->h = h;
    else items().push_back({ fmt, h, false });
    if (!rend) { g_dirty = true; ++g_seq; }
    SetLastError(0);
    return h;
}

static HANDLE WINAPI H_GetClipboardData(UINT fmt)
{
    CGUARD(GetClipboardData);
    if (!virt()) return O_GetClipboardData(fmt);
    {
        std::lock_guard<std::mutex> l(cm());
        if (!(g_open && g_openTid == GetCurrentThreadId())) { SetLastError(ERROR_CLIPBOARD_NOT_OPEN); return nullptr; }
    }
    HANDLE h = getData(fmt);
    SetLastError(0);
    return h;
}

static BOOL WINAPI H_IsClipboardFormatAvailable(UINT fmt)
{
    CGUARD(IsClipboardFormatAvailable);
    if (!virt()) return O_IsClipboardFormatAvailable(fmt);
    std::lock_guard<std::mutex> l(cm());
    auto v = availableLocked();
    return std::find(v.begin(), v.end(), fmt) != v.end();
}

static int WINAPI H_CountClipboardFormats(void)
{
    CGUARD(CountClipboardFormats);
    if (!virt()) return O_CountClipboardFormats();
    std::lock_guard<std::mutex> l(cm());
    return (int)availableLocked().size();
}

static UINT WINAPI H_EnumClipboardFormats(UINT fmt)
{
    CGUARD(EnumClipboardFormats);
    if (!virt()) return O_EnumClipboardFormats(fmt);
    std::lock_guard<std::mutex> l(cm());
    auto v = availableLocked();
    SetLastError(0);
    if (fmt == 0) return v.empty() ? 0 : v[0];
    for (size_t i = 0; i < v.size(); ++i) if (v[i] == fmt) return i + 1 < v.size() ? v[i + 1] : 0;
    return 0;
}

static HWND WINAPI H_GetClipboardOwner(void)
{
    CGUARD(GetClipboardOwner);
    if (!virt()) return O_GetClipboardOwner();
    std::lock_guard<std::mutex> l(cm());
    return g_owner && IsWindow(g_owner) ? g_owner : nullptr;
}

static HWND WINAPI H_GetOpenClipboardWindow(void)
{
    CGUARD(GetOpenClipboardWindow);
    if (!virt()) return O_GetOpenClipboardWindow();
    std::lock_guard<std::mutex> l(cm());
    return g_open ? g_openWnd : nullptr;
}

static DWORD WINAPI H_GetClipboardSequenceNumber(void)
{
    CGUARD(GetClipboardSequenceNumber);
    if (!virt()) return O_GetClipboardSequenceNumber();
    return g_seq.load();
}

static int WINAPI H_GetPriorityClipboardFormat(UINT* list, int n)
{
    CGUARD(GetPriorityClipboardFormat);
    if (!virt()) return O_GetPriorityClipboardFormat(list, n);
    std::lock_guard<std::mutex> l(cm());
    auto v = availableLocked();
    if (v.empty()) return 0;
    for (int i = 0; list && i < n; ++i) if (std::find(v.begin(), v.end(), list[i]) != v.end()) return (int)list[i];
    return -1;
}

static BOOL WINAPI H_GetUpdatedClipboardFormats(PUINT out, UINT cap, PUINT count)
{
    CGUARD(GetUpdatedClipboardFormats);
    if (!virt()) return O_GetUpdatedClipboardFormats(out, cap, count);
    std::lock_guard<std::mutex> l(cm());
    auto v = availableLocked();
    if (count) *count = (UINT)v.size();
    if (!out || cap < v.size()) { SetLastError(ERROR_INSUFFICIENT_BUFFER); return FALSE; }
    for (size_t i = 0; i < v.size(); ++i) out[i] = v[i];
    return TRUE;
}

static BOOL WINAPI H_AddClipboardFormatListener(HWND h)
{
    CGUARD(AddClipboardFormatListener);
    if (!virt()) return O_AddClipboardFormatListener(h);
    if (!h || !IsWindow(h)) { SetLastError(ERROR_INVALID_WINDOW_HANDLE); return FALSE; }
    std::unique_lock<std::mutex> l(cm());
    if (!virt()) { l.unlock(); return O_AddClipboardFormatListener(h); }   // the drain's final pass has run: it would never be registered
    if (std::find(listeners().begin(), listeners().end(), h) == listeners().end()) listeners().push_back(h);
    return TRUE;
}

static BOOL WINAPI H_RemoveClipboardFormatListener(HWND h)
{
    CGUARD(RemoveClipboardFormatListener);
    {   // the private list is looked at first, in any state: between the CAS and the drain's final pass a listener the app added is still only in it
        // (the pass registers it for real under this same lock, so after it the real function finds it)
        std::lock_guard<std::mutex> l(cm());
        auto& v = listeners();
        auto it = std::find(v.begin(), v.end(), h);
        if (it != v.end()) { v.erase(it); return TRUE; }
    }
    return O_RemoveClipboardFormatListener(h);   // registered before the attach (or after the drain): the real registration goes
}

static HWND WINAPI H_SetClipboardViewer(HWND h)
{
    CGUARD(SetClipboardViewer);
    if (!virt()) return O_SetClipboardViewer(h);
    std::lock_guard<std::mutex> l(cm());
    HWND prev = g_viewer;
    g_viewer = h;
    return prev;
}

static BOOL WINAPI H_ChangeClipboardChain(HWND h, HWND next)
{
    CGUARD(ChangeClipboardChain);
    if (!virt()) return O_ChangeClipboardChain(h, next);
    std::lock_guard<std::mutex> l(cm());
    if (g_viewer == h) g_viewer = next;
    return TRUE;
}

static HWND WINAPI H_GetClipboardViewer(void)
{
    CGUARD(GetClipboardViewer);
    if (!virt()) return O_GetClipboardViewer();
    std::lock_guard<std::mutex> l(cm());
    return g_viewer;
}

#define CH(name, nt) { A_##name, nt, (void*)H_##name, (void**)&O_##name },
const ApiHook kClipHooks[] = {
    CH(OpenClipboard, nullptr) CH(CloseClipboard, "NtUserCloseClipboard") CH(EmptyClipboard, "NtUserEmptyClipboard")
    CH(SetClipboardData, nullptr) CH(GetClipboardData, nullptr)
    CH(IsClipboardFormatAvailable, "NtUserIsClipboardFormatAvailable") CH(CountClipboardFormats, "NtUserCountClipboardFormats")
    CH(EnumClipboardFormats, nullptr) CH(GetClipboardOwner, "NtUserGetClipboardOwner") CH(GetOpenClipboardWindow, "NtUserGetOpenClipboardWindow")
    CH(GetClipboardSequenceNumber, "NtUserGetClipboardSequenceNumber") CH(GetPriorityClipboardFormat, "NtUserGetPriorityClipboardFormat")
    CH(GetUpdatedClipboardFormats, "NtUserGetUpdatedClipboardFormats") CH(AddClipboardFormatListener, "NtUserAddClipboardFormatListener")
    CH(RemoveClipboardFormatListener, "NtUserRemoveClipboardFormatListener") CH(SetClipboardViewer, "NtUserSetClipboardViewer")
    CH(ChangeClipboardChain, "NtUserChangeClipboardChain") CH(GetClipboardViewer, "NtUserGetClipboardViewer")
};
#undef CH
const int kClipHookCount = (int)(sizeof kClipHooks / sizeof kClipHooks[0]);

// ---- session edges and the `clipboard` command ---------------------------------------------------------------------
void clipReset()
{
    HWND owner;
    std::vector<std::pair<HWND, DWORD>> reg;   // listener, error of its real registration (0 = ok)
    {
        std::lock_guard<std::mutex> l(cm());
        owner = g_owner;
        // the listeners go real under the lock (a plain registration, it sends nothing), so a RemoveClipboardFormatListener that finds nothing in the
        // private list any more finds the real registration
        for (HWND h : listeners())
            if (IsWindow(h) && O_AddClipboardFormatListener) reg.push_back({ h, O_AddClipboardFormatListener(h) ? 0 : GetLastError() });
        items().clear();   // handles are not freed (see the top of the file)
        listeners().clear();
        g_owner = g_viewer = g_openWnd = nullptr;
        g_open = false; g_openTid = 0; g_dirty = false;
        renderingNow().clear();
        ++g_seq;
    }
    // No lock held: the virtual owner's data is gone (an OLE owner releases its data object here); the listeners go real
    if (owner && IsWindow(owner)) {
        DWORD_PTR r;
        LRESULT sent = SendMessageTimeoutW(owner, WM_DESTROYCLIPBOARD, 0, 0, SMTO_ABORTIFHUNG, 500, &r);
        logf("clipboard: WM_DESTROYCLIPBOARD sent to the virtual owner %p at the drain: %s", owner, sent ? "delivered" : "no answer in 500 ms");
    }
    for (auto& r : reg) logf("clipboard: format listener %p registered for real at the drain: %s (%lu)", r.first, r.second ? "failed" : "ok", r.second);
}

// `_unit-clip` (test seam): the pure routing decisions of the clipboard layer
std::string clipUnitTests(bool onlyL2)
{
    int ok = 0, n = 0;
    std::string fails;
    auto check = [&](const char* name, bool got, bool want) { ++n; if (got == want) ++ok; else fails += std::string(" FAIL:") + name; };
    {   // a listener that is still in the private list (the app added it while attached; the drain's final pass has not run) is removed THERE, whatever the state is
        // now: the real function would fail for it and the pass would register it for real afterwards. Runs in any state (a fake window handle, nothing real is touched).
        HWND fake = (HWND)(uintptr_t)0x7FFF0001;
        { std::lock_guard<std::mutex> l(cm()); listeners().push_back(fake); }
        BOOL r = H_RemoveClipboardFormatListener(fake);
        bool gone;
        { std::lock_guard<std::mutex> l(cm()); gone = std::find(listeners().begin(), listeners().end(), fake) == listeners().end(); }
        check("RemoveClipboardFormatListener of a privately registered listener removes it there (TRUE, list empty), in any session state", r && gone, true);
        if (!gone) { std::lock_guard<std::mutex> l(cm()); listeners().erase(std::remove(listeners().begin(), listeners().end(), fake), listeners().end()); }
    }
    if (onlyL2) return "unit-clip " + std::to_string(ok) + "/" + std::to_string(n) + fails;
    check("nothing open, not rendering -> refused (never the real function)", setClipboardAccepted(false, false), false);
    check("answering our WM_RENDERFORMAT -> the private store", setClipboardAccepted(true, false), true);
    check("private clipboard open on this thread -> the private store", setClipboardAccepted(false, true), true);
    check("both -> the private store", setClipboardAccepted(true, true), true);
    {   // the real thing, through the detour, while this session is virtual: refused, and the real SetClipboardData is not reached
        bool v = virt();
        unsigned before = g_realSet.load();
        SetLastError(0);
        HANDLE r = v ? H_SetClipboardData(CF_UNICODETEXT, nullptr) : (HANDLE)1;
        DWORD e = GetLastError();
        check("attached: SetClipboardData with nothing open returns NULL / ERROR_CLIPBOARD_NOT_OPEN", v && !r && e == ERROR_CLIPBOARD_NOT_OPEN, true);
        check("attached: that call never reached the real SetClipboardData", v && g_realSet.load() == before, true);
    }
    {
        std::lock_guard<std::mutex> l(cm());
        renderingNow().push_back({ 0xFFFF0001, CF_UNICODETEXT });
        check("rendering is per owner thread: that thread", renderingOn(0xFFFF0001), true);
        check("rendering is per owner thread: another thread", renderingOn(0xFFFF0002), false);
        renderingNow().pop_back();
        check("rendering entry removed", renderingOn(0xFFFF0001), false);
    }
    return "unit-clip " + std::to_string(ok) + "/" + std::to_string(n) + fails;
}

std::string clipCommand(const std::string& sub, const std::string& arg)
{
    if (sub == "set") {
        std::wstring w = arg.empty() ? L"" : vcursor::widen(vcursor::unesc(arg));
        HANDLE h = arg.empty() ? nullptr : makeText(CF_UNICODETEXT, w);   // no argument: empty the clipboard
        HWND prev;
        {
            std::lock_guard<std::mutex> l(cm());
            prev = g_owner;
            items().clear();
            g_owner = nullptr;
            if (h) items().push_back({ (UINT)CF_UNICODETEXT, h, false });
            ++g_seq;
        }
        if (prev && IsWindow(prev)) { DWORD_PTR r; SendMessageTimeoutW(prev, WM_DESTROYCLIPBOARD, 0, 0, SMTO_ABORTIFHUNG, 1000, &r); }
        changed();
        return std::string("ok set=") + std::to_string(w.size()) + "chars";
    }
    if (sub == "get") {
        std::string formats;
        {
            std::lock_guard<std::mutex> l(cm());
            for (UINT f : availableLocked()) formats += (formats.empty() ? "" : ",") + std::to_string(f);
        }
        std::wstring w;
        bool have = false;
        for (UINT src : { (UINT)CF_UNICODETEXT, (UINT)CF_TEXT, (UINT)CF_OEMTEXT }) {
            abortPoint();   // a delayed format can take up to 3 s to render; the abort is seen between formats
            HANDLE h = renderIfNeeded(src);
            if (h && readText(src, h, w)) { have = true; break; }
        }
        std::string r = "ok formats=" + (formats.empty() ? std::string("none") : formats);
        if (have) r += " text=" + vcursor::esc(vcursor::narrow(w));
        return r;
    }
    return "err usage: clipboard get | clipboard set <text>";
}

} // namespace vc
