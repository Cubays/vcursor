// SPDX-License-Identifier: GPL-3.0-only
// see LICENSE (additional term on the name)
// vcursor-testtarget.exe: a tiny ordinary Win32 app (classic window classes, native menu bar and popup menu, an Edit
// control, mouse capture, SetCursorPos warping like a knob, Alt-drag duplicate, Esc / right button cancel a drag, a list box
// with a non-client scroll bar, the title-bar buttons' rectangles in the log) that logs every input message it
// receives together with what GetCursorPos / GetMessagePos / GetKeyState / GetAsyncKeyState / GetForegroundWindow answer
// at that moment. Run it, attach vcursor to it, drive it, and read the log: that is the generic-Win32 check.
//   vcursor-testtarget.exe [--log path] [--pos x y] [--slow ms] [--upwarp] [--dpi unaware|system|pmv2] [--mixed] [--title text]
//   --slow ms   mouse handlers take ms to run (a UI thread that is busy while the session is drained under it)
//   --upwarp    the track's WM_LBUTTONUP handler calls SetCursorPos (a late warp must never reach the real cursor)
//   --dpi       the process DPI awareness (default pmv2); --mixed adds a top-level created on a thread of another awareness
//   --policy file  the target policy whose monitors.keep_off this target obeys (else VCURSOR_POLICY, else vcursor-policy.json beside it):
//               no top-level window of this target then opens on a monitor it lists (see "home monitor" below); without one, no rule
//   --prehook   puts pass-through inline hooks (MinHook, kept for the life of the process) on user32 ShowWindow, SetWindowPos,
//               SetWindowPlacement and DefWindowProcW before any window, like a host app's own placement hooks
#include <windows.h>
#include <MinHook.h>
#include "targetpolicy.h"
#include <windowsx.h>
#include <commctrl.h>
#include <objbase.h>
#include <oleidl.h>
#include <shellapi.h>
#include <shellscalingapi.h>
#include <shlobj.h>
#include <tlhelp32.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdarg>
#include <string>
#include <vector>

static HWND g_main, g_edit, g_btn, g_track, g_knob, g_dragSrc, g_dropZone, g_list;
static HWND g_transOuter, g_transInner, g_canvas;
static int g_canvasClicks;
static FILE* g_log;
static std::wstring g_logPath;

// counters shown in the window (and in the log)
static int g_lclick, g_ldbl, g_rclick, g_wheel, g_hwheel, g_menuItems, g_btnClicks, g_knobValue = 64, g_dups, g_leave, g_hover;
static std::wstring g_lastKeys, g_lastMenu = L"-";
static int g_slow;            // --slow
static int g_ncUpSlow;        // --ncupslow ms: the main window's WM_NCLBUTTONUP handler sleeps that long before DefWindowProc (a release
                              // handled late, after the next command has begun)
static bool g_upwarp;         // --upwarp
static bool g_kfFight;        // the edit takes the focus back whenever it loses it
static HWND g_modeless;       // a modeless dialog (hidden, then shown again)
static HWND g_mixed;          // a window of a thread with another DPI awareness
static bool g_nestedOnce;

enum { ID_EDIT = 1, ID_BTN, ID_TRACK, ID_KNOB, ID_FILE_ITEM = 201, ID_FILE_EXIT, ID_CTX_A = 301, ID_CTX_B, ID_CTX_DISABLED, ID_CTX_CHECKED, ID_EDIT_DUMMY = 401,
       // activation paths of the app itself (what the foreground guard has to survive), all in the File menu
       ID_MODAL = 210, ID_MAXIMIZE, ID_RESTORE, ID_MAXIMIZE_ASYNC, ID_MAXIMIZE_PLACEMENT, ID_NEW_WINDOW,
       // focus / foreground cases and DPI probes
       ID_MODELESS_SHOW = 220, ID_MODELESS_HIDE, ID_MODAL_UNOWNED, ID_MODAL_NESTED, ID_KF_FIGHT, ID_DPI_PROBE, ID_STATE, ID_OWNER_DLG, ID_STRESS_CLOSE, ID_CLOAK, ID_KEEP_WINDOW, ID_CTX_SUB, ID_CTX_SUB_ITEM,
       // clipboard, OLE clipboard, the Edit's text as code points
       ID_CLIP_COPY = 250, ID_CLIP_PASTE, ID_OLE_COPY, ID_OLE_PASTE, ID_EDIT_TEXT, ID_ANIMATE, ID_BUSY, ID_BIG_WINDOW, ID_THREAD_WINDOW,
       // what the clipboard layer does at the edges
       ID_OLE_CURRENT, ID_LISTENER_ADD, ID_SET_NOOPEN, ID_LISTENER_REMOVE,
       // the input filter: a thread with only a child window of the main window, a worker that always has a post to make, thread id reuse
       ID_CHILD_THREAD = 280, ID_CHILD_FOCUS, ID_TRACK_SPAM, ID_REUSE_A, ID_REUSE_B,   // 280..284 (test-contract posts 280, 283, 284 itself)
       // a list box with a non-client scroll bar; the close button greyed through the system menu; simulate OS WM_ACTIVATEAPP(FALSE); stale kernel LButton state; slow / delayed modeless dialog; canvas: HTTRANSPARENT wrapper chain hosting a clickable child canvas
       ID_LIST = 290, ID_CLOSE_DISABLE, ID_MAX_WINDOW, ID_XTHREAD_DWP, ID_SIM_DEACTIVATE, ID_STALE_LBTN, ID_SLOW_MODELESS, ID_DELAYED_MODELESS, ID_CANVAS_HOST };
static int g_anim;            // the "Animate" item: a counter redrawn every 30 ms (a window that never settles, for wait-idle)
static bool g_animOn;

static void log(const char* fmt, ...)
{
    if (!g_log) return;
    char b[700];
    va_list ap; va_start(ap, fmt); vsnprintf(b, sizeof b, fmt, ap); va_end(ap);
    fprintf(g_log, "%llu %s\n", GetTickCount64(), b);
    fflush(g_log);
}

// what the system input state looks like to this process right now
static std::string snap()
{
    POINT p{}, q{};
    GetCursorPos(&p);
    DWORD mp = GetMessagePos();
    q = { (short)LOWORD(mp), (short)HIWORD(mp) };
    char b[300];
    snprintf(b, sizeof b, "GetCursorPos=%ld,%ld GetMessagePos=%ld,%ld GetKeyState[L=%d R=%d Alt=%d Ctrl=%d Shift=%d] Async[L=%d Alt=%d] fg=%s",
             p.x, p.y, q.x, q.y, (GetKeyState(VK_LBUTTON) & 0x8000) != 0, (GetKeyState(VK_RBUTTON) & 0x8000) != 0,
             (GetKeyState(VK_MENU) & 0x8000) != 0, (GetKeyState(VK_CONTROL) & 0x8000) != 0, (GetKeyState(VK_SHIFT) & 0x8000) != 0,
             (GetAsyncKeyState(VK_LBUTTON) & 0x8000) != 0, (GetAsyncKeyState(VK_MENU) & 0x8000) != 0,
             GetForegroundWindow() == g_main ? "own" : (GetForegroundWindow() ? "other" : "none"));
    return b;
}

static void refreshInfo()
{
    InvalidateRect(g_main, nullptr, FALSE);
}

// text for the log: ASCII as is, everything else as U+XXXX (the log is plain bytes)
static std::string logText(const std::wstring& w)
{
    std::string s;
    for (wchar_t c : w) {
        char b[16];
        if (c >= 32 && c < 127) { b[0] = (char)c; b[1] = 0; }
        else snprintf(b, sizeof b, "<U+%04X>", (unsigned)c);
        s += b;
    }
    return s;
}

// ---- clipboard: plain Win32 (File > Clipboard ...) and OLE (File > OLE clipboard ...) -------------------------------
static const wchar_t kClipText[] = L"TT-COPY \x4E2D\x6587";   // "TT-COPY 中文"

// The clipboard writers (copy, OLE copy) run only in a process that has a vcursor DLL: without one the clipboard is the owner's real one (a stray command
// once wrote the owner's clipboard through a bare target). With the DLL in but detached this cannot tell: the tests reach these commands only through
// vcursor (attached) or from the DLL's own drain (`_sim clipgapcmd=`), never by posting them from outside.
static bool vcursorDllLoaded()
{
    HANDLE s = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE | TH32CS_SNAPMODULE32, GetCurrentProcessId());
    if (s == INVALID_HANDLE_VALUE) return false;
    MODULEENTRY32W m{ sizeof m };
    bool found = false;
    for (BOOL ok = Module32FirstW(s, &m); ok && !found; ok = Module32NextW(s, &m)) {
        std::wstring n = m.szModule;
        for (auto& c : n) c = (wchar_t)towlower(c);
        found = n.rfind(L"vcursor", 0) == 0 && n.size() > 4 && n.compare(n.size() - 4, 4, L".dll") == 0;
    }
    CloseHandle(s);
    return found;
}

static void clipCopy()
{
    if (!vcursorDllLoaded()) { log("clip copy refused: no vcursor DLL in this process (the clipboard would be the real one)"); return; }
    BOOL o = OpenClipboard(g_main);
    BOOL e = o ? EmptyClipboard() : FALSE;
    HGLOBAL g = GlobalAlloc(GMEM_MOVEABLE, sizeof kClipText);
    memcpy(GlobalLock(g), kClipText, sizeof kClipText);
    GlobalUnlock(g);
    HANDLE r = o ? SetClipboardData(CF_UNICODETEXT, g) : nullptr;
    if (o) CloseClipboard();
    log("clip copy open=%d empty=%d set=%d", o, e, r != nullptr);
}

static void clipPaste()
{
    BOOL o = OpenClipboard(g_main);
    std::wstring t = L"";
    bool has = o && IsClipboardFormatAvailable(CF_UNICODETEXT);
    HANDLE h = o ? GetClipboardData(CF_UNICODETEXT) : nullptr;
    if (h) { const wchar_t* p = (const wchar_t*)GlobalLock(h); if (p) { t = p; GlobalUnlock(h); } }
    int n = o ? CountClipboardFormats() : -1;
    DWORD seq = GetClipboardSequenceNumber();
    if (o) CloseClipboard();
    log("clip paste open=%d available=%d got=%d formats=%d seq=%lu text=[%s]", o, has, h != nullptr, n, seq, logText(t).c_str());
}

struct TextData : IDataObject {   // CF_UNICODETEXT only
    LONG ref = 1;
    std::wstring text;
    explicit TextData(std::wstring t) : text(std::move(t)) {}
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID r, void** p) override { if (r == IID_IUnknown || r == IID_IDataObject) { *p = this; AddRef(); return S_OK; } *p = nullptr; return E_NOINTERFACE; }
    ULONG STDMETHODCALLTYPE AddRef() override { return InterlockedIncrement(&ref); }
    ULONG STDMETHODCALLTYPE Release() override { LONG r = InterlockedDecrement(&ref); log("ole data object release ref=%ld", (long)r); if (!r) delete this; return r; }   // the log shows who lets go of the clipboard's reference, and when
    HRESULT STDMETHODCALLTYPE GetData(FORMATETC* f, STGMEDIUM* m) override
    {
        if (!f || f->cfFormat != CF_UNICODETEXT || !(f->tymed & TYMED_HGLOBAL)) return DV_E_FORMATETC;
        size_t bytes = (text.size() + 1) * sizeof(wchar_t);
        HGLOBAL g = GlobalAlloc(GMEM_MOVEABLE, bytes);
        memcpy(GlobalLock(g), text.c_str(), bytes);
        GlobalUnlock(g);
        m->tymed = TYMED_HGLOBAL; m->hGlobal = g; m->pUnkForRelease = nullptr;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetDataHere(FORMATETC*, STGMEDIUM*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE QueryGetData(FORMATETC* f) override { return f && f->cfFormat == CF_UNICODETEXT && (f->tymed & TYMED_HGLOBAL) ? S_OK : DV_E_FORMATETC; }
    HRESULT STDMETHODCALLTYPE GetCanonicalFormatEtc(FORMATETC*, FORMATETC* o) override { o->ptd = nullptr; return DATA_S_SAMEFORMATETC; }
    HRESULT STDMETHODCALLTYPE SetData(FORMATETC*, STGMEDIUM*, BOOL) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE EnumFormatEtc(DWORD dir, IEnumFORMATETC** e) override
    {
        if (dir != DATADIR_GET) return E_NOTIMPL;
        FORMATETC f{ CF_UNICODETEXT, nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL };
        return SHCreateStdEnumFmtEtc(1, &f, e);
    }
    HRESULT STDMETHODCALLTYPE DAdvise(FORMATETC*, DWORD, IAdviseSink*, DWORD*) override { return OLE_E_ADVISENOTSUPPORTED; }
    HRESULT STDMETHODCALLTYPE DUnadvise(DWORD) override { return OLE_E_ADVISENOTSUPPORTED; }
    HRESULT STDMETHODCALLTYPE EnumDAdvise(IEnumSTATDATA**) override { return OLE_E_ADVISENOTSUPPORTED; }
};

static std::wstring textOf(IDataObject* d)
{
    FORMATETC f{ CF_UNICODETEXT, nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL };
    STGMEDIUM m{};
    std::wstring t;
    if (d && SUCCEEDED(d->GetData(&f, &m))) {
        if (const wchar_t* p = (const wchar_t*)GlobalLock(m.hGlobal)) { t = p; GlobalUnlock(m.hGlobal); }
        ReleaseStgMedium(&m);
    }
    return t;
}

static IDataObject* g_oleData;   // what the last OLE copy put on the clipboard (OleSetClipboard holds its own reference)

static void oleCopy()
{
    if (!vcursorDllLoaded()) { log("ole copy refused: no vcursor DLL in this process (the clipboard would be the real one)"); return; }
    g_oleData = new TextData(kClipText);
    HRESULT hr = OleSetClipboard(g_oleData);
    log("ole copy hr=0x%08lx", (unsigned long)hr);
}

// read-only: does OLE still believe that the data object it was given is the clipboard's? (after a detach it must not)
static void oleCurrent()
{
    HRESULT hr = g_oleData ? OleIsCurrentClipboard(g_oleData) : E_POINTER;
    log("ole current hr=0x%08lx owner=%p", (unsigned long)hr, GetClipboardOwner());
}

// SetClipboardData with no clipboard open: the real function refuses (ERROR_CLIPBOARD_NOT_OPEN = 1418), so nothing is ever written; the
// hook decides whether it answers or passes it on
static void setNoOpen()
{
    HGLOBAL g = GlobalAlloc(GMEM_MOVEABLE, sizeof kClipText);
    memcpy(GlobalLock(g), kClipText, sizeof kClipText);
    GlobalUnlock(g);
    SetLastError(0);
    HANDLE r = SetClipboardData(CF_UNICODETEXT, g);
    DWORD e = GetLastError();
    if (!r) GlobalFree(g);
    log("set without open set=%d err=%lu", r != nullptr, (unsigned long)e);
}

static void olePaste()
{
    IDataObject* d = nullptr;
    HRESULT hr = OleGetClipboard(&d);
    std::wstring t = textOf(d);
    if (d) d->Release();
    log("ole paste hr=0x%08lx text=[%s]", (unsigned long)hr, logText(t).c_str());
}

// ---- OLE drag and drop (in-process, DoDragDrop): a green source box and a blue drop zone ---------------------------------
static const wchar_t kDragText[] = L"DRAGGED-TEXT";

struct DropSource : IDropSource {
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID r, void** p) override { if (r == IID_IUnknown || r == IID_IDropSource) { *p = this; return S_OK; } *p = nullptr; return E_NOINTERFACE; }
    ULONG STDMETHODCALLTYPE AddRef() override { return 2; }
    ULONG STDMETHODCALLTYPE Release() override { return 1; }
    HRESULT STDMETHODCALLTYPE QueryContinueDrag(BOOL esc, DWORD keys) override
    {
        if (esc) return DRAGDROP_S_CANCEL;
        if (!(keys & MK_LBUTTON)) return DRAGDROP_S_DROP;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GiveFeedback(DWORD) override { return DRAGDROP_S_USEDEFAULTCURSORS; }
};

struct DropTarget : IDropTarget {
    int enters = 0, overs = 0;
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID r, void** p) override { if (r == IID_IUnknown || r == IID_IDropTarget) { *p = this; return S_OK; } *p = nullptr; return E_NOINTERFACE; }
    ULONG STDMETHODCALLTYPE AddRef() override { return 2; }
    ULONG STDMETHODCALLTYPE Release() override { return 1; }
    HRESULT STDMETHODCALLTYPE DragEnter(IDataObject*, DWORD, POINTL pt, DWORD* eff) override { ++enters; log("drop DragEnter pt=%ld,%ld", pt.x, pt.y); *eff = DROPEFFECT_COPY; return S_OK; }
    HRESULT STDMETHODCALLTYPE DragOver(DWORD, POINTL, DWORD* eff) override { ++overs; *eff = DROPEFFECT_COPY; return S_OK; }
    HRESULT STDMETHODCALLTYPE DragLeave() override { log("drop DragLeave (overs=%d)", overs); return S_OK; }
    HRESULT STDMETHODCALLTYPE Drop(IDataObject* d, DWORD, POINTL pt, DWORD* eff) override
    {
        log("drop Drop pt=%ld,%ld text=[%s]", pt.x, pt.y, logText(textOf(d)).c_str());
        *eff = DROPEFFECT_COPY;
        return S_OK;
    }
};
static DropTarget g_dropTarget;
static bool g_srcDown;
static POINT g_srcPt;

static LRESULT CALLBACK srcProc(HWND h, UINT m, WPARAM w, LPARAM l)
{
    switch (m) {
    case WM_LBUTTONDOWN: g_srcDown = true; g_srcPt = { GET_X_LPARAM(l), GET_Y_LPARAM(l) }; log("dragsrc WM_LBUTTONDOWN %d,%d", g_srcPt.x, g_srcPt.y); return 0;
    case WM_LBUTTONUP: g_srcDown = false; return 0;
    case WM_MOUSEMOVE:
        if (g_srcDown && (w & MK_LBUTTON) && (abs(GET_X_LPARAM(l) - g_srcPt.x) > 4 || abs(GET_Y_LPARAM(l) - g_srcPt.y) > 4)) {
            g_srcDown = false;
            DropSource ds;
            TextData* d = new TextData(kDragText);
            DWORD eff = 0;
            log("dragsrc DoDragDrop begins");
            HRESULT hr = DoDragDrop(d, &ds, DROPEFFECT_COPY, &eff);
            log("dragsrc DoDragDrop returned hr=0x%08lx effect=%lu", (unsigned long)hr, (unsigned long)eff);
            d->Release();
        }
        return 0;
    }
    return DefWindowProcW(h, m, w, l);
}

// ---- the "timeline": a lane with draggable events (capture, Alt-drag duplicates) --------------------------
struct Ev { RECT r; };
static std::vector<Ev> g_evs = { { { 30, 20, 130, 60 } }, { { 200, 20, 300, 60 } } };
static int g_sel = -1, g_drag = -1, g_trackHot;
static POINT g_dragStart; static RECT g_dragOrig;
static bool g_tracking;
static bool g_eatRUp;   // the right button cancelled a drag: its button-up opens no context menu

// Esc (polled with the edge bit, so a short press between two polls still counts, or as a key message) or the right button cancels a
// drag: the event goes back where it was
static void trackCancel(HWND h, const char* by)
{
    if (g_drag < 0) return;
    g_evs[g_drag].r = g_dragOrig;
    log("track drag CANCELLED by=%s rect=%ld,%ld %s", by, g_dragOrig.left, g_dragOrig.top, snap().c_str());
    g_drag = -1;
    KillTimer(h, 1);
    if (GetCapture() == h) ReleaseCapture();
    InvalidateRect(h, nullptr, FALSE); refreshInfo();
}

static LRESULT CALLBACK trackProc(HWND h, UINT m, WPARAM w, LPARAM l)
{
    switch (m) {
    case WM_LBUTTONDOWN: case WM_LBUTTONDBLCLK: {
        POINT p{ GET_X_LPARAM(l), GET_Y_LPARAM(l) };
        log("track %s lp=%d,%d wp=%llx %s", m == WM_LBUTTONDOWN ? "WM_LBUTTONDOWN" : "WM_LBUTTONDBLCLK", p.x, p.y, (unsigned long long)w, snap().c_str());
        if (m == WM_LBUTTONDBLCLK) ++g_ldbl; else ++g_lclick;
        g_sel = g_drag = -1;
        for (int i = (int)g_evs.size() - 1; i >= 0; --i)
            if (PtInRect(&g_evs[i].r, p)) { g_sel = i; break; }
        if (g_sel >= 0 && m == WM_LBUTTONDOWN) { g_drag = g_sel; g_dragStart = p; g_dragOrig = g_evs[g_sel].r; SetCapture(h); GetAsyncKeyState(VK_ESCAPE); SetTimer(h, 1, 10, nullptr); }
        InvalidateRect(h, nullptr, FALSE); refreshInfo();
        return 0;
    }
    case WM_MOUSEMOVE: {
        if (g_slow) Sleep(g_slow);
        POINT p{ GET_X_LPARAM(l), GET_Y_LPARAM(l) };
        if (!g_tracking) {
            TRACKMOUSEEVENT t{ sizeof t, TME_LEAVE | TME_HOVER, h, 250 };
            TrackMouseEvent(&t);
            g_tracking = true; g_trackHot = 1;
            InvalidateRect(h, nullptr, FALSE);
        }
        if (g_drag >= 0) {
            POINT gp; GetCursorPos(&gp); ScreenToClient(h, &gp);   // what GetCursorPos says, in this window's client space
            g_evs[g_drag].r = g_dragOrig;
            OffsetRect(&g_evs[g_drag].r, p.x - g_dragStart.x, p.y - g_dragStart.y);
            log("track drag lp=%d,%d viaGetCursorPos=%ld,%ld rect=%ld,%ld alt=%d", p.x, p.y, gp.x, gp.y, g_evs[g_drag].r.left, g_evs[g_drag].r.top, (GetKeyState(VK_MENU) & 0x8000) != 0);
            InvalidateRect(h, nullptr, FALSE);
        } else {
            log("track WM_MOUSEMOVE lp=%d,%d %s", p.x, p.y, snap().c_str());
        }
        return 0;
    }
    case WM_LBUTTONUP:
        if (g_drag >= 0) {
            bool alt = (GetKeyState(VK_MENU) & 0x8000) != 0 || (GetAsyncKeyState(VK_MENU) & 0x8000) != 0;
            log("track WM_LBUTTONUP lp=%d,%d alt=%d %s", GET_X_LPARAM(l), GET_Y_LPARAM(l), alt, snap().c_str());
            if (g_upwarp) {   // an app that warps the cursor when a drag ends
                SetCursorPos(150, 150);
                log("track WM_LBUTTONUP after SetCursorPos(150,150): %s", snap().c_str());
            }
            if (alt) { g_evs.push_back({ g_dragOrig }); ++g_dups; log("track DUPLICATED event (count now %d)", (int)g_evs.size()); }   // Alt-drag copies, the copy stays behind
            g_drag = -1;
            KillTimer(h, 1);
            if (GetCapture() == h) ReleaseCapture();
            InvalidateRect(h, nullptr, FALSE); refreshInfo();
        }
        return 0;
    case WM_TIMER:
        if (w == 1 && g_drag >= 0 && (GetAsyncKeyState(VK_ESCAPE) & 0x8001)) trackCancel(h, "esc");
        return 0;
    case WM_KEYDOWN: case WM_SYSKEYDOWN:
        if (w == VK_ESCAPE && g_drag >= 0) { trackCancel(h, "esc-key"); return 0; }
        break;
    case WM_RBUTTONDOWN:
        if (g_drag >= 0) { trackCancel(h, "rbutton"); g_eatRUp = true; }
        return 0;
    case WM_RBUTTONUP: {
        if (g_eatRUp) { g_eatRUp = false; log("track WM_RBUTTONUP after a cancel: no menu"); return 0; }
        POINT p{ GET_X_LPARAM(l), GET_Y_LPARAM(l) };
        log("track WM_RBUTTONUP lp=%d,%d %s", p.x, p.y, snap().c_str());
        ++g_rclick;
        ClientToScreen(h, &p);
        HMENU menu = CreatePopupMenu();
        AppendMenuW(menu, MF_STRING, ID_CTX_A, L"Context item A");
        AppendMenuW(menu, MF_STRING, ID_CTX_B, L"Context item B");
        HMENU sub = CreatePopupMenu();   // a cascaded submenu
        AppendMenuW(sub, MF_STRING, ID_CTX_SUB_ITEM, L"Submenu item");
        AppendMenuW(menu, MF_POPUP, (UINT_PTR)sub, L"Submenu");
        AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(menu, MF_STRING | MF_GRAYED, ID_CTX_DISABLED, L"Disabled item");
        AppendMenuW(menu, MF_STRING | MF_CHECKED, ID_CTX_CHECKED, L"Checked item\tCtrl+K");
        log("track TrackPopupMenu at %ld,%ld", p.x, p.y);
        int cmd = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_LEFTALIGN | TPM_TOPALIGN, p.x, p.y, 0, h, nullptr);
        log("track TrackPopupMenu returned %d", cmd);
        DestroyMenu(menu);
        if (cmd) {
            g_lastMenu = cmd == ID_CTX_A ? L"Context item A" : cmd == ID_CTX_B ? L"Context item B"
                       : cmd == ID_CTX_CHECKED ? L"Checked item" : cmd == ID_CTX_SUB_ITEM ? L"Submenu item" : L"other";
            log("MENU context item picked: %d", cmd);
        }
        refreshInfo();
        return 0;
    }
    case WM_MOUSELEAVE: ++g_leave; g_tracking = false; g_trackHot = 0; log("track WM_MOUSELEAVE %s", snap().c_str()); InvalidateRect(h, nullptr, FALSE); refreshInfo(); return 0;
    case WM_MOUSEHOVER: ++g_hover; log("track WM_MOUSEHOVER"); refreshInfo(); return 0;
    case WM_MOUSEWHEEL: g_wheel += GET_WHEEL_DELTA_WPARAM(w); log("track WM_MOUSEWHEEL delta=%d %s", GET_WHEEL_DELTA_WPARAM(w), snap().c_str()); refreshInfo(); return 0;
    case WM_MOUSEHWHEEL: g_hwheel += GET_WHEEL_DELTA_WPARAM(w); log("track WM_MOUSEHWHEEL delta=%d", GET_WHEEL_DELTA_WPARAM(w)); refreshInfo(); return 0;
    case WM_PAINT: {
        PAINTSTRUCT ps; HDC dc = BeginPaint(h, &ps);
        RECT rc; GetClientRect(h, &rc);
        HBRUSH bg = CreateSolidBrush(g_trackHot ? RGB(60, 66, 80) : RGB(45, 48, 58));
        FillRect(dc, &rc, bg); DeleteObject(bg);
        for (size_t i = 0; i < g_evs.size(); ++i) {
            HBRUSH b = CreateSolidBrush((int)i == g_sel ? RGB(255, 180, 60) : RGB(90, 160, 220));
            FillRect(dc, &g_evs[i].r, b); DeleteObject(b);
        }
        SetBkMode(dc, TRANSPARENT); SetTextColor(dc, RGB(220, 220, 220));
        wchar_t t[80]; swprintf(t, 80, L"track: %d events, selected %d", (int)g_evs.size(), g_sel);
        TextOutW(dc, 6, 90, t, (int)wcslen(t));
        EndPaint(h, &ps);
        return 0;
    }
    }
    return DefWindowProcW(h, m, w, l);
}

// ---- the "knob": drag up/down, the app warps the cursor back to the press point each time (like a DAW's knobs) -----
static POINT g_knobAnchor; static bool g_knobDown;

static LRESULT CALLBACK knobProc(HWND h, UINT m, WPARAM w, LPARAM l)
{
    switch (m) {
    case WM_LBUTTONDOWN:
        GetCursorPos(&g_knobAnchor);
        g_knobDown = true;
        SetCapture(h);
        log("knob WM_LBUTTONDOWN anchor=%ld,%ld value=%d %s", g_knobAnchor.x, g_knobAnchor.y, g_knobValue, snap().c_str());
        return 0;
    case WM_MOUSEMOVE:
        if (g_knobDown) {
            POINT cur; GetCursorPos(&cur);
            int dy = g_knobAnchor.y - cur.y;
            if (dy) {
                g_knobValue = std::max(0, std::min(127, g_knobValue + dy));
                SetCursorPos(g_knobAnchor.x, g_knobAnchor.y);   // relative mode: put the cursor back
                log("knob drag dy=%d value=%d (warped to %ld,%ld)", dy, g_knobValue, g_knobAnchor.x, g_knobAnchor.y);
                InvalidateRect(h, nullptr, FALSE); refreshInfo();
            }
        }
        return 0;
    case WM_LBUTTONUP:
        if (g_knobDown) { g_knobDown = false; ReleaseCapture(); log("knob WM_LBUTTONUP value=%d", g_knobValue); }
        return 0;
    case WM_PAINT: {
        PAINTSTRUCT ps; HDC dc = BeginPaint(h, &ps);
        RECT rc; GetClientRect(h, &rc);
        FillRect(dc, &rc, (HBRUSH)GetStockObject(DKGRAY_BRUSH));
        Ellipse(dc, 10, 10, 90, 90);
        double a = (-225.0 + 270.0 * g_knobValue / 127.0) * 3.14159265 / 180.0;
        MoveToEx(dc, 50, 50, nullptr); LineTo(dc, 50 + (int)(35 * cos(a)), 50 - (int)(35 * sin(a)));
        SetBkMode(dc, TRANSPARENT); SetTextColor(dc, RGB(255, 255, 255));
        wchar_t t[32]; swprintf(t, 32, L"%d", g_knobValue);
        TextOutW(dc, 40, 0, t, (int)wcslen(t));
        EndPaint(h, &ps);
        return 0;
    }
    }
    return DefWindowProcW(h, m, w, l);
}

// ---- main window ---------------------------------------------------------------------------------------------
static const char* msgName(UINT m)
{
    switch (m) {
    case WM_KEYDOWN: return "WM_KEYDOWN"; case WM_KEYUP: return "WM_KEYUP"; case WM_SYSKEYDOWN: return "WM_SYSKEYDOWN";
    case WM_SYSKEYUP: return "WM_SYSKEYUP"; case WM_CHAR: return "WM_CHAR"; case WM_SYSCHAR: return "WM_SYSCHAR";
    }
    return "?";
}

// Mimics a DAW's no-mouse-handling wrapper / plug-in wrapper -> custom canvas nesting:
// transparent container windows returning HTTRANSPARENT from WM_NCHITTEST that host a clickable leaf child window.
static LRESULT CALLBACK transWrapProc(HWND h, UINT m, WPARAM w, LPARAM l)
{
    if (m == WM_NCHITTEST) return HTTRANSPARENT;
    return DefWindowProcW(h, m, w, l);
}

static LRESULT CALLBACK canvasProc(HWND h, UINT m, WPARAM w, LPARAM l)
{
    switch (m) {
    case WM_LBUTTONDOWN:
        SetFocus(h);
        SetCapture(h);
        log("canvas %p WM_LBUTTONDOWN lp=%d,%d", h, GET_X_LPARAM(l), GET_Y_LPARAM(l));
        return 0;
    case WM_LBUTTONUP:
        if (GetCapture() == h) ReleaseCapture();
        ++g_canvasClicks;
        InvalidateRect(h, nullptr, FALSE);
        log("canvas %p WM_LBUTTONUP lp=%d,%d clicks=%d", h, GET_X_LPARAM(l), GET_Y_LPARAM(l), g_canvasClicks);
        return 0;
    case WM_PAINT: {
        PAINTSTRUCT ps; HDC dc = BeginPaint(h, &ps);
        RECT rc; GetClientRect(h, &rc);
        HBRUSH br = CreateSolidBrush(g_canvasClicks & 1 ? RGB(80, 180, 120) : RGB(60, 100, 170));
        FillRect(dc, &rc, br); DeleteObject(br);
        EndPaint(h, &ps);
        return 0;
    }
    }
    return DefWindowProcW(h, m, w, l);
}

// A window that cancels every close (WM_CLOSE is never passed to DefWindowProc) while system commands still reach DefWindowProc.
static LRESULT CALLBACK keepProc(HWND h, UINT m, WPARAM w, LPARAM l)
{
    if (m == WM_CLOSE) { log("keep window %p WM_CLOSE cancelled", h); return 0; }
    return DefWindowProcW(h, m, w, l);
}

// A modeless dialog (own Edit child): logs where keys arrive. WM_CLOSE only hides it.
static LRESULT CALLBACK dlgProc(HWND h, UINT m, WPARAM w, LPARAM l)
{
    switch (m) {
    case WM_KEYDOWN: case WM_CHAR:
        log("dlg %p %s wp=0x%llx fg=%p", h, msgName(m), (unsigned long long)w, GetForegroundWindow());
        break;
    case WM_ACTIVATE: log("dlg %p WM_ACTIVATE %d", h, LOWORD(w)); break;
    case WM_SETFOCUS: log("dlg %p WM_SETFOCUS", h); break;
    case WM_KILLFOCUS: log("dlg %p WM_KILLFOCUS", h); break;
    case WM_CLOSE: ShowWindow(h, SW_HIDE); return 0;
    }
    return DefWindowProcW(h, m, w, l);
}

static LRESULT CALLBACK editFight(HWND h, UINT m, WPARAM w, LPARAM l);
static WNDPROC g_editOrig;
static LRESULT CALLBACK editFight(HWND h, UINT m, WPARAM w, LPARAM l)
{
    if (m == WM_KILLFOCUS && g_kfFight) { log("edit WM_KILLFOCUS -> SetFocus(edit) again"); SetFocus(h); }
    if (m == WM_KEYDOWN || m == WM_CHAR) log("edit %p %s wp=0x%llx", h, msgName(m), (unsigned long long)w);
    LRESULT r = CallWindowProcW(g_editOrig, h, m, w, l);
    if (m == WM_CHAR && w == L'~') { log("edit marker ~ typed: focus moves to the list box"); SetFocus(g_list); }   // type-guard test: the focus leaves the Edit in the middle of a string
    return r;
}

static void probeDpi(const char* tag)
{
    POINT p{}; GetCursorPos(&p);
    DWORD mp = GetMessagePos();
    CURSORINFO ci{ sizeof ci }; GetCursorInfo(&ci);
    DPI_AWARENESS_CONTEXT c = GetThreadDpiAwarenessContext();
    log("dpi-probe %s ctx=%d GetCursorPos=%ld,%ld GetMessagePos=%d,%d GetCursorInfo=%ld,%ld", tag, (int)GetAwarenessFromDpiAwarenessContext(c), p.x, p.y,
        (int)(short)LOWORD(mp), (int)(short)HIWORD(mp), ci.ptScreenPos.x, ci.ptScreenPos.y);
}

// ---- home monitor: no top-level window of this target is ever shown on a monitor the policy keeps test windows off (monitors.keep_off) ----
// Off without a policy, or with no keep_off. The home monitor is the one the main window opened on (an avoided one is never home: then the
// first other monitor). A top-level window of a per-monitor v2 thread whose rectangle would touch an avoided monitor is put at the home monitor
// instead, before it is first shown: at HCBT_CREATEWND for a window created visible (the creation rectangle: explicit, or CW_USEDEFAULT) and at
// the WM_WINDOWPOSCHANGING that shows it (windows created hidden, and the ones the system places by itself: MessageBox, popup menus). Nothing
// else changes: a window that is not headed for an avoided monitor, a window that is already visible, a child, a hidden helper and the main
// window are left alone, an unowned box stays unowned, a modal one modal. The --mixed thread (another DPI awareness) moves its own window
// while it is still hidden.
static std::vector<std::string> g_keepOff;   // from the policy
static std::vector<RECT> g_avoidRc;
static POINT g_homePt;       // where a displaced window is put (physical pixels)
static bool g_homeOk;        // false: no rule, or no monitor that is not avoided (nothing can be done)
static bool touchesAvoided(const RECT& r)
{
    for (auto& a : g_avoidRc) if (r.left < a.right && r.right > a.left && r.top < a.bottom && r.bottom > a.top) return true;
    return false;
}
static bool pmv2Thread() { return AreDpiAwarenessContextsEqual(GetThreadDpiAwarenessContext(), DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2); }

// The policies as vcursor.exe finds them (policyLoad: the given one, --policy / VCURSOR_POLICY / vcursor-policy.json beside this exe, and
// the per-user file under it) -> g_keepOff, the union. false: a policy is found but cannot be used (the target exits).
static bool readKeepOff(const std::wstring& given, std::string& what)
{
    wchar_t self[MAX_PATH]; GetModuleFileNameW(nullptr, self, MAX_PATH);
    std::wstring dir = self; dir = dir.substr(0, dir.find_last_of(L'\\'));
    vcursor::Policy p; std::vector<vcursor::PolicyLayer> layers; std::string err;
    if (!vcursor::policyLoad(given, dir, p, layers, err)) { what = err; return false; }
    if (layers.empty()) { what = "no policy"; return true; }
    g_keepOff = p.keepOff;
    what.clear();
    for (auto& l : layers) what += (what.empty() ? "" : ", ") + vcursor::policyNarrow(l.path) + " (" + l.via + ")";
    return true;
}

static void initHome()
{
    DPI_AWARENESS_CONTEXT old = SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    struct Ctx { std::vector<RECT> avoid; RECT firstOther{}; bool other = false; } c;
    EnumDisplayMonitors(nullptr, nullptr, [](HMONITOR m, HDC, LPRECT, LPARAM l) -> BOOL {
        Ctx* c = (Ctx*)l;
        MONITORINFOEXW mi{}; mi.cbSize = sizeof mi; GetMonitorInfoW(m, &mi);
        bool avoid = false;
        for (auto& k : g_keepOff)
            if ((k == "primary" && (mi.dwFlags & MONITORINFOF_PRIMARY)) || !_wcsicmp(vcursor::policyWide(k).c_str(), mi.szDevice)) avoid = true;
        if (avoid) c->avoid.push_back(mi.rcMonitor);
        else if (!c->other) { c->other = true; c->firstOther = mi.rcWork; }
        return TRUE; }, (LPARAM)&c);
    g_avoidRc = c.avoid;
    HMONITOR hm = MonitorFromWindow(g_main, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi{ sizeof mi }; GetMonitorInfoW(hm, &mi);
    RECT home = mi.rcWork;
    bool avoidedHome = touchesAvoided(mi.rcMonitor);
    if (avoidedHome) home = c.firstOther;
    g_homeOk = !g_avoidRc.empty() && (!avoidedHome || c.other);
    g_homePt = { home.left + 120, home.top + 120 };
    SetThreadDpiAwarenessContext(old);
    log("home monitor: ok=%d point=%ld,%ld avoided=%d (main window on an avoided monitor: %d)", (int)g_homeOk, g_homePt.x, g_homePt.y,
        (int)g_avoidRc.size(), (int)avoidedHome);
}

// Every top-level window of a per-monitor v2 thread is subclassed as it is created (HCBT_CREATEWND), so that the WM_WINDOWPOSCHANGING which shows
// it can be rewritten: a WH_CALLWNDPROC hook sees only a copy of WINDOWPOS, a window procedure's change is the one that counts.
static const wchar_t kHomeProp[] = L"vcHomeProc";
static LRESULT CALLBACK homeProc(HWND h, UINT m, WPARAM w, LPARAM l)
{
    WNDPROC orig = (WNDPROC)GetPropW(h, kHomeProp);
    if (m == WM_WINDOWPOSCHANGING && g_homeOk && h != g_main && pmv2Thread()) {
        WINDOWPOS* wp = (WINDOWPOS*)l;
        if (wp && (wp->flags & SWP_SHOWWINDOW) && !IsWindowVisible(h)) {
            RECT cur; GetWindowRect(h, &cur);
            int x = (wp->flags & SWP_NOMOVE) ? cur.left : wp->x, y = (wp->flags & SWP_NOMOVE) ? cur.top : wp->y;
            int cx = (wp->flags & SWP_NOSIZE) ? cur.right - cur.left : wp->cx, cy = (wp->flags & SWP_NOSIZE) ? cur.bottom - cur.top : wp->cy;
            RECT r{ x, y, x + cx, y + cy };
            if (touchesAvoided(r)) {
                wchar_t cls[64] = L""; GetClassNameW(h, cls, 64);
                log("home: %p class=%ls shown at %d,%d (%d x %d) -> %ld,%ld", h, cls, x, y, cx, cy, g_homePt.x, g_homePt.y);
                wp->x = g_homePt.x; wp->y = g_homePt.y; wp->flags &= ~SWP_NOMOVE;
            }
        }
    }
    if (m == WM_NCDESTROY && orig) { SetWindowLongPtrW(h, GWLP_WNDPROC, (LONG_PTR)orig); RemovePropW(h, kHomeProp); }
    return orig ? CallWindowProcW(orig, h, m, w, l) : DefWindowProcW(h, m, w, l);
}

static LRESULT CALLBACK homeCbt(int code, WPARAM w, LPARAM l)
{
    if (code == HCBT_CREATEWND && g_homeOk && pmv2Thread()) {
        HWND h = (HWND)w;
        CREATESTRUCTW* cs = ((CBT_CREATEWNDW*)l)->lpcs;
        if (cs && !(cs->style & WS_CHILD)) {
            wchar_t cls[64] = L""; GetClassNameW(h, cls, 64);
            // created visible, or a dialog (MessageBox places itself from its creation rectangle): the creation rectangle; any other window created
            // hidden is caught when it is shown, in homeProc (the system's hidden helpers, like OLE's clipboard window, are left as they are)
            if ((cs->style & WS_VISIBLE) || !wcscmp(cls, L"#32770")) {
                int cx = cs->cx == CW_USEDEFAULT ? 300 : cs->cx, cy = cs->cy == CW_USEDEFAULT ? 200 : cs->cy;
                RECT r{ cs->x, cs->y, cs->x + cx, cs->y + cy };
                if (cs->x == CW_USEDEFAULT || cs->y == CW_USEDEFAULT || touchesAvoided(r)) {
                    log("home: new top-level %p class=%ls at %d,%d (size %d x %d) -> %ld,%ld", h, cls, cs->x, cs->y, cs->cx, cs->cy, g_homePt.x, g_homePt.y);
                    cs->x = g_homePt.x; cs->y = g_homePt.y; cs->cx = cx; cs->cy = cy;
                }
            }
            WNDPROC orig = (WNDPROC)GetWindowLongPtrW(h, GWLP_WNDPROC);
            if (orig && SetPropW(h, kHomeProp, (HANDLE)orig)) SetWindowLongPtrW(h, GWLP_WNDPROC, (LONG_PTR)homeProc);
        }
    }
    return CallNextHookEx(nullptr, code, w, l);
}

// the calling thread's windows are watched (a hook is per thread: every thread that makes top-level windows calls this first)
static void watchHome()
{
    if (!g_homeOk) return;
    SetWindowsHookExW(WH_CBT, homeCbt, nullptr, GetCurrentThreadId());
}

static LRESULT CALLBACK mixedProc(HWND h, UINT m, WPARAM w, LPARAM l)
{
    switch (m) {
    case WM_LBUTTONDOWN: case WM_LBUTTONUP: case WM_MOUSEMOVE: {
        if (m == WM_MOUSEMOVE) break;
        POINT p{}; GetCursorPos(&p);
        POINT c = p; ScreenToClient(h, &c);
        RECT r; GetWindowRect(h, &r);
        log("mixed msg=0x%x lParam=%d,%d GetCursorPos=%ld,%ld ScreenToClient(GetCursorPos)=%ld,%ld winrect=%ld,%ld,%ld,%ld ctx=%d", m, GET_X_LPARAM(l), GET_Y_LPARAM(l),
            p.x, p.y, c.x, c.y, r.left, r.top, r.right, r.bottom, (int)GetAwarenessFromDpiAwarenessContext(GetThreadDpiAwarenessContext()));
        if (m == WM_LBUTTONDOWN) {   // SetCursorPos round trip in this thread's view: must come back within a pixel
            SetCursorPos(p.x, p.y);
            POINT q{}; GetCursorPos(&q);
            log("mixed SetCursorPos(%ld,%ld) -> GetCursorPos=%ld,%ld", p.x, p.y, q.x, q.y);
        }
        break;
    }
    case WM_USER + 1: probeDpi("mixed-thread"); return 0;
    case WM_USER + 2: {   // the system's own view of this window's rectangle (calibration of the physical <-> view formula)
        RECT r; GetWindowRect(h, &r);
        POINT o{ 0, 0 }; ClientToScreen(h, &o);
        log("mixed rect view=%ld,%ld,%ld,%ld client-origin=%ld,%ld", r.left, r.top, r.right, r.bottom, o.x, o.y);
        return 0;
    }
    case WM_DESTROY: PostQuitMessage(0); return 0;
    }
    return DefWindowProcW(h, m, w, l);
}

static DWORD WINAPI mixedMain(LPVOID)
{
    SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_UNAWARE);
    WNDCLASSEXW wc{ sizeof wc };
    wc.hInstance = GetModuleHandleW(nullptr); wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
    wc.lpszClassName = L"VCTestMixed"; wc.lpfnWndProc = mixedProc; wc.hbrBackground = (HBRUSH)(COLOR_WINDOW + 1);
    RegisterClassExW(&wc);
    g_mixed = CreateWindowExW(0, L"VCTestMixed", L"mixed unaware", WS_OVERLAPPEDWINDOW, 100, 100, 300, 200, nullptr, nullptr, wc.hInstance, nullptr);
    if (g_homeOk) {   // the window is born hidden at 100,100 of this thread's view (maybe an avoided monitor): moved, as a per-monitor v2 call, before it is shown
        RECT r; DPI_AWARENESS_CONTEXT old = SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
        GetWindowRect(g_mixed, &r);
        if (touchesAvoided(r)) { log("home: mixed window %p born at %ld,%ld -> %ld,%ld", g_mixed, r.left, r.top, g_homePt.x, g_homePt.y); SetWindowPos(g_mixed, nullptr, g_homePt.x, g_homePt.y, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE); }
        SetThreadDpiAwarenessContext(old);
    }
    ShowWindow(g_mixed, SW_SHOWNOACTIVATE);
    log("mixed window %p created on an UNAWARE thread", g_mixed);
    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) { TranslateMessage(&msg); DispatchMessageW(&msg); }
    return 0;
}

static DWORD WINAPI threadWindowMain(LPVOID p)
{
    watchHome();
    WNDCLASSEXW wc{ sizeof wc };
    wc.hInstance = GetModuleHandleW(nullptr); wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
    wc.lpszClassName = L"VCTestThreadWin"; wc.lpfnWndProc = DefWindowProcW; wc.hbrBackground = (HBRUSH)(COLOR_WINDOW + 1);
    RegisterClassExW(&wc);
    HWND n = CreateWindowExW(0, L"VCTestThreadWin", L"window on its own thread", WS_OVERLAPPEDWINDOW, (short)LOWORD((DWORD)(intptr_t)p),
                             (short)HIWORD((DWORD)(intptr_t)p), 300, 160, nullptr, nullptr, wc.hInstance, nullptr);
    ShowWindow(n, SW_SHOWNOACTIVATE);
    log("thread window %p created on thread %lu", n, GetCurrentThreadId());
    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) { TranslateMessage(&msg); DispatchMessageW(&msg); }
    return 0;
}

// A thread that owns only a child window of the main window (a plug-in editor's thread does that): it gets real input like any GUI
// thread. Its IME is off (ImmDisableIME before its first window, as an app may do), so it has no top-level "Default IME" window either:
// nothing but the child window shows the thread. WM_USER+3: it takes the focus (SetFocus on its own thread).
static int g_childThreads;   // how many there are: the next one sits 70 px above the last
static LRESULT CALLBACK childThreadProc(HWND h, UINT m, WPARAM w, LPARAM l)
{
    switch (m) {
    case WM_LBUTTONDOWN: case WM_LBUTTONUP: case WM_KEYDOWN: case WM_KEYUP: case WM_CHAR:
        log("child-thread %p msg=0x%x wp=0x%llx thread=%lu", h, m, (unsigned long long)w, GetCurrentThreadId());
        return 0;
    case WM_USER + 3: { HWND o = SetFocus(h); log("child-thread %p SetFocus -> previous %p", h, o); return 0; }
    }
    return DefWindowProcW(h, m, w, l);
}
static DWORD WINAPI childThreadMain(LPVOID p)
{
    int k = (int)(intptr_t)p;
    typedef BOOL(WINAPI * DisableIme)(DWORD);
    DisableIme off = (DisableIme)GetProcAddress(LoadLibraryW(L"imm32.dll"), "ImmDisableIME");
    BOOL imeOff = off ? off(GetCurrentThreadId()) : FALSE;
    HWND c = CreateWindowExW(WS_EX_CLIENTEDGE, L"VCTestChildThread", L"", WS_CHILD | WS_VISIBLE, 560, 300 - 70 * k, 120, 60, g_main, nullptr, GetModuleHandleW(nullptr), nullptr);
    log("child-thread window %p created on thread %lu (parent %p of thread %lu, ime off=%d)", c, GetCurrentThreadId(), g_main, GetWindowThreadProcessId(g_main, nullptr), imeOff);
    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) { TranslateMessage(&msg); DispatchMessageW(&msg); }
    return 0;
}

// TrackMouseEvent(TME_LEAVE) on the track from a thread of its own, every 5 ms, also while the main thread is busy (answered by vcursor
// while attached; detached it is the system's own call: no input, at most a WM_MOUSELEAVE)
static volatile bool g_trackSpam;
static DWORD WINAPI trackSpamMain(LPVOID)
{
    while (g_trackSpam) { TRACKMOUSEEVENT t{ sizeof t, TME_LEAVE, g_track, 0 }; TrackMouseEvent(&t); Sleep(5); }
    return 0;
}

// A top-level that is really maximised (WS_MAXIMIZE from its creation, shown with SW_SHOWNA: no activation), on the main window's monitor:
// the state of a DAW's project window (its restore button). It logs its system commands, activation and size; "Log state" its state.
static HWND g_maxWnd;
static LRESULT CALLBACK maxProc(HWND h, UINT m, WPARAM w, LPARAM l)
{
    if (m == WM_SYSCOMMAND) log("maxwin WM_SYSCOMMAND wp=0x%llX", (unsigned long long)w);
    if (m == WM_ACTIVATE) log("maxwin WM_ACTIVATE %d", LOWORD(w));
    if (m == WM_SIZE) log("maxwin WM_SIZE type=%d", (int)w);
    return DefWindowProcW(h, m, w, l);
}
static void logMaxWindow()
{
    if (!g_maxWnd) return;
    RECT r; GetWindowRect(g_maxWnd, &r);
    WINDOWPLACEMENT wp{ sizeof wp }; GetWindowPlacement(g_maxWnd, &wp);
    log("maxwin state hwnd=%p wsmax=%d zoomed=%d showcmd=%u rect=%ld,%ld,%ld,%ld", g_maxWnd, (GetWindowLongPtrW(g_maxWnd, GWL_STYLE) & WS_MAXIMIZE) ? 1 : 0,
        IsZoomed(g_maxWnd), wp.showCmd, r.left, r.top, r.right, r.bottom);
}

// Thread id reuse: thread A owns a top-level; "end A" closes it, waits for the thread to end and creates short threads until one gets
// A's id (or 4 s pass), which then becomes thread B with a window of its own.
static HWND g_reuseWnd; static HANDLE g_reuseTh; static DWORD g_reuseTid;
static volatile LONG g_probeBecomes;   // the suspended probe thread that got A's id becomes B
static LRESULT CALLBACK reuseProc(HWND h, UINT m, WPARAM w, LPARAM l)
{
    if (m == WM_LBUTTONDOWN) log("reuse window %p WM_LBUTTONDOWN thread=%lu", h, GetCurrentThreadId());
    if (m == WM_CLOSE) { DestroyWindow(h); PostQuitMessage(0); return 0; }
    return DefWindowProcW(h, m, w, l);
}
static DWORD WINAPI reuseWindowMain(LPVOID)
{
    watchHome();
    RECT r; GetWindowRect(g_main, &r);
    HWND n = CreateWindowExW(0, L"VCTestReuse", L"reuse window", WS_OVERLAPPED | WS_CAPTION, r.left + 60, r.top + 60, 260, 140, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    ShowWindow(n, SW_SHOWNOACTIVATE);
    g_reuseWnd = n;
    log("reuse window %p on thread %lu", n, GetCurrentThreadId());
    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) { TranslateMessage(&msg); DispatchMessageW(&msg); }
    log("reuse thread %lu ends", GetCurrentThreadId());
    return 0;
}
static DWORD WINAPI reuseProbeMain(LPVOID) { return InterlockedCompareExchange(&g_probeBecomes, 0, 1) == 1 ? reuseWindowMain(nullptr) : 0; }
static void reuseStartA()
{
    if (g_reuseTh) return;
    g_reuseTh = CreateThread(nullptr, 0, reuseWindowMain, nullptr, 0, &g_reuseTid);
}
static void reuseEndA()
{
    if (!g_reuseTh || !g_reuseWnd) return;
    DWORD want = g_reuseTid;
    PostMessageW(g_reuseWnd, WM_CLOSE, 0, 0);
    DWORD wr = WaitForSingleObject(g_reuseTh, 5000);
    CloseHandle(g_reuseTh); g_reuseTh = nullptr; g_reuseWnd = nullptr;
    int tries = 0; HANDLE b = nullptr; DWORD tid = 0;
    ULONGLONG t0 = GetTickCount64();
    while (GetTickCount64() - t0 < 4000) {
        ++tries;
        HANDLE t = CreateThread(nullptr, 0, reuseProbeMain, nullptr, CREATE_SUSPENDED, &tid);
        if (!t) break;
        if (tid == want) { b = t; break; }
        ResumeThread(t); WaitForSingleObject(t, INFINITE); CloseHandle(t);
    }
    bool reused = b != nullptr;
    if (!b) b = CreateThread(nullptr, 0, reuseProbeMain, nullptr, CREATE_SUSPENDED, &tid);
    g_probeBecomes = 1;
    ResumeThread(b);
    g_reuseTh = b; g_reuseTid = tid;
    log("reuse B thread=%lu (A was %lu, A ended=%d) reused=%d tries=%d in %llu ms", tid, want, wr == WAIT_OBJECT_0, (int)reused, tries, GetTickCount64() - t0);
}

// where the title-bar buttons of the main window are (screen pixels: physical for the default per-monitor aware process): tests click them
static void logTitleBar()
{
    TITLEBARINFOEX ti{ sizeof ti };
    SendMessageW(g_main, WM_GETTITLEBARINFOEX, 0, (LPARAM)&ti);
    RECT wr; GetWindowRect(g_main, &wr);
    auto rs = [](const RECT& r) { char b[64]; snprintf(b, sizeof b, "%ld,%ld,%ld,%ld", r.left, r.top, r.right, r.bottom); return std::string(b); };
    log("titlebar window=%s caption=%s min=%s max=%s close=%s", rs(wr).c_str(), rs(ti.rcTitleBar).c_str(), rs(ti.rgrect[2]).c_str(), rs(ti.rgrect[3]).c_str(), rs(ti.rgrect[5]).c_str());
}

static void showModeless(HWND parent, const char* tag = "modeless shown")
{
    if (!g_modeless) g_modeless = CreateWindowExW(0, L"VCTestDlg", L"modeless", WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU, 420, 260, 300, 120, parent, nullptr, GetModuleHandleW(nullptr), nullptr);
    if (g_modeless && !GetDlgItem(g_modeless, 5)) CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"", WS_CHILD | WS_VISIBLE, 10, 10, 200, 24, g_modeless, (HMENU)5, GetModuleHandleW(nullptr), nullptr);
    ShowWindow(g_modeless, SW_SHOW);
    log("%s %p", tag, g_modeless);
}

static LRESULT CALLBACK mainProc(HWND h, UINT m, WPARAM w, LPARAM l)
{
    switch (m) {
    case WM_KEYDOWN: case WM_KEYUP: case WM_SYSKEYDOWN: case WM_SYSKEYUP: case WM_CHAR: case WM_SYSCHAR:
        log("main %s wp=0x%llx lp=0x%llx %s", msgName(m), (unsigned long long)w, (unsigned long long)l, snap().c_str());
        if (m == WM_KEYDOWN || m == WM_SYSKEYDOWN) { wchar_t t[40]; swprintf(t, 40, L"vk=0x%02X", (unsigned)w); g_lastKeys = t; refreshInfo(); }
        break;   // DefWindowProc still handles Alt+letter menu mnemonics
    case WM_COMMAND:
        log("main WM_COMMAND id=%d notify=%d %s", LOWORD(w), HIWORD(w), snap().c_str());
        if (LOWORD(w) == ID_FILE_ITEM) { ++g_menuItems; g_lastMenu = L"File > Harmless item"; refreshInfo(); }
        if (LOWORD(w) == ID_BTN) {
            if (GetKeyState(VK_SHIFT) & 0x8000) {
                log("btn shift-click: slow modeless 800 ms begins");
                Sleep(800);
                showModeless(h);
            } else {
                ++g_btnClicks; refreshInfo();
            }
        }
        if (LOWORD(w) == ID_FILE_EXIT) DestroyWindow(h);
        if (LOWORD(w) == ID_MODAL) {   // a modal dialog: Enter must reach it, not the window it blocks
            int r = MessageBoxW(h, L"vcursor modal test: press Enter for OK", L"vcursor test target", MB_OKCANCEL);
            log("modal result=%d (1=OK 2=Cancel)", r);
        }
        if (LOWORD(w) == ID_MAXIMIZE) { ShowWindow(h, SW_MAXIMIZE); log("ShowWindow(SW_MAXIMIZE) zoomed=%d", IsZoomed(h)); }
        if (LOWORD(w) == ID_RESTORE) { ShowWindow(h, SW_RESTORE); log("ShowWindow(SW_RESTORE) zoomed=%d", IsZoomed(h)); }
        if (LOWORD(w) == ID_MAXIMIZE_ASYNC) { ShowWindowAsync(h, SW_MAXIMIZE); log("ShowWindowAsync(SW_MAXIMIZE) sent"); }
        if (LOWORD(w) == ID_MAXIMIZE_PLACEMENT) {
            WINDOWPLACEMENT wp{ sizeof wp };
            GetWindowPlacement(h, &wp); wp.showCmd = SW_SHOWMAXIMIZED;
            SetWindowPlacement(h, &wp);
            log("SetWindowPlacement(SW_SHOWMAXIMIZED) zoomed=%d", IsZoomed(h));
        }
        if (LOWORD(w) == ID_NEW_WINDOW) {   // a visible top-level created with WS_VISIBLE
            HWND n = CreateWindowExW(0, L"VCTestMain", L"vcursor test target 2", WS_OVERLAPPEDWINDOW | WS_VISIBLE, 300, 300, 300, 160, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
            log("CreateWindowEx(WS_VISIBLE) -> %p", n);
        }
        if (LOWORD(w) == ID_MODELESS_SHOW) showModeless(h);
        if (LOWORD(w) == ID_SLOW_MODELESS) { log("slow modeless 800 ms begins"); Sleep(800); showModeless(h); }
        if (LOWORD(w) == ID_DELAYED_MODELESS) { SetTimer(h, 89, 550, nullptr); log("delayed modeless 550 ms armed"); }
        if (LOWORD(w) == ID_CANVAS_HOST) {
            if (!g_transOuter) {
                HINSTANCE inst = GetModuleHandleW(nullptr);
                g_transOuter = CreateWindowExW(WS_EX_TRANSPARENT | WS_EX_NOACTIVATE, L"VCTestTransWrap", L"",
                                               WS_CHILD | WS_VISIBLE | WS_CLIPCHILDREN, 430, 10, 240, 32, h, nullptr, inst, nullptr);
                g_transInner = CreateWindowExW(0, L"VCTestTransWrap", L"",
                                               WS_CHILD | WS_VISIBLE | WS_CLIPCHILDREN, 10, 2, 130, 28, g_transOuter, nullptr, inst, nullptr);
                g_canvas = CreateWindowExW(0, L"VCTestCanvas", L"",
                                           WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS | WS_CLIPCHILDREN, 0, 0, 130, 28, g_transInner, nullptr, inst, nullptr);
                g_canvasClicks = 0;
            }
            RECT cr{}, or_{}; GetWindowRect(g_canvas, &cr); GetWindowRect(g_transOuter, &or_);
            log("canvas-host outer=%p inner=%p canvas=%p canvas_center=%ld,%ld passthrough=%ld,%ld",
                g_transOuter, g_transInner, g_canvas, (cr.left + cr.right) / 2, (cr.top + cr.bottom) / 2,
                or_.right - 30, (or_.top + or_.bottom) / 2);
        }
        if (LOWORD(w) == ID_MODELESS_HIDE && g_modeless) { ShowWindow(g_modeless, SW_HIDE); log("modeless hidden %p", g_modeless); }
        if (LOWORD(w) == ID_MODAL_UNOWNED) { int r = MessageBoxW(nullptr, L"unowned modal: Enter for OK", L"vcursor test target", MB_OKCANCEL); log("unowned modal result=%d", r); }
        if (LOWORD(w) == ID_MODAL_NESTED) {
            g_nestedOnce = true;
            SetTimer(h, 77, 400, nullptr);
            int r = MessageBoxW(h, L"outer modal: Enter for OK", L"vcursor test target", MB_OKCANCEL);
            log("outer modal result=%d", r);
        }
        if (LOWORD(w) == ID_KF_FIGHT) { g_kfFight = !g_kfFight; SetFocus(g_edit); log("focus fight=%d", g_kfFight); }
        if (LOWORD(w) == ID_DPI_PROBE) {
            probeDpi("main-thread");
            if (g_mixed) PostMessageW(g_mixed, WM_USER + 1, 0, 0);
            for (DPI_AWARENESS_CONTEXT c : { DPI_AWARENESS_CONTEXT_UNAWARE, DPI_AWARENESS_CONTEXT_SYSTEM_AWARE, DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2 }) {
                DPI_AWARENESS_CONTEXT old = SetThreadDpiAwarenessContext(c);
                probeDpi(c == DPI_AWARENESS_CONTEXT_UNAWARE ? "switch-unaware" : c == DPI_AWARENESS_CONTEXT_SYSTEM_AWARE ? "switch-system" : "switch-pmv2");
                SetThreadDpiAwarenessContext(old);
            }
        }
        if (LOWORD(w) == ID_STATE) {
            RECT r; GetWindowRect(h, &r);
            log("state fg=%p active=%p focus=%p main=%p modeless=%p zoomed=%d iconic=%d rect=%ld,%ld,%ld,%ld lbtop=%d wsmax=%d", GetForegroundWindow(), GetActiveWindow(), GetFocus(), g_main, g_modeless,
                IsZoomed(h), IsIconic(h), r.left, r.top, r.right, r.bottom, (int)SendMessageW(g_list, LB_GETTOPINDEX, 0, 0), (GetWindowLongPtrW(h, GWL_STYLE) & WS_MAXIMIZE) ? 1 : 0);
            logTitleBar();
            logMaxWindow();
        }
        if (LOWORD(w) == ID_XTHREAD_DWP) {   // another thread calls DefWindowProc for the main window (a press on its title bar) while this thread is busy
            HANDLE t = CreateThread(nullptr, 0, [](LPVOID) -> DWORD {
                RECT r; GetWindowRect(g_main, &r);
                ULONGLONG t0 = GetTickCount64();
                DefWindowProcW(g_main, WM_NCLBUTTONDOWN, HTCAPTION, MAKELPARAM(r.left + 80, r.top + 10));
                log("xthread DefWindowProc returned after %llu ms", GetTickCount64() - t0);
                return 0;
            }, nullptr, 0, nullptr);
            if (t) CloseHandle(t);
            Sleep(700);
            log("xthread busy 700 ms done");
        }
        if (LOWORD(w) == ID_SIM_DEACTIVATE) {
            SendMessageW(h, WM_ACTIVATEAPP, FALSE, 0);
        }
        if (LOWORD(w) == ID_STALE_LBTN) {
            BYTE ks[256] = {};
            GetKeyboardState(ks);
            ks[VK_LBUTTON] |= 0x80;
            BOOL ok = SetKeyboardState(ks);
            log("stale kernel LButton set ok=%d", (int)ok);
        }
        if (LOWORD(w) == ID_MAX_WINDOW && !g_maxWnd) {
            RECT r; GetWindowRect(h, &r);
            g_maxWnd = CreateWindowExW(0, L"VCTestMax", L"maximised window", WS_OVERLAPPEDWINDOW | WS_MAXIMIZE, r.left + 20, r.top + 20, 500, 300, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
            ShowWindow(g_maxWnd, SW_SHOWNA);
            log("maxwin created hwnd=%p", g_maxWnd);
            logMaxWindow();
        }
        if (LOWORD(w) == ID_STRESS_CLOSE) {   // the lock stress test: an on-monitor window shown, the thread busy (not pumping) for longer than a park tick, then WM_CLOSE sent to it
            HWND n = CreateWindowExW(0, L"VCTestStress", L"stress", WS_OVERLAPPEDWINDOW | WS_VISIBLE, CW_USEDEFAULT, CW_USEDEFAULT, 300, 160, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
            log("stress window %p created, busy 400 ms", n);
            Sleep(400);
            SendMessageW(n, WM_CLOSE, 0, 0);
            log("stress window closed alive=%d", (int)IsWindow(n));
            if (g_modeless) { DestroyWindow(g_modeless); log("stress: modeless dialog %p destroyed", g_modeless); g_modeless = nullptr; }   // the window the drain's sentinel went to
        }
        if (LOWORD(w) == ID_CLOAK) {   // a cloaked window (another virtual desktop looks like this to the parker)
            static bool cloaked = false;
            cloaked = !cloaked;
            typedef HRESULT(WINAPI * Fn)(HWND, DWORD, LPCVOID, DWORD);
            Fn f = (Fn)GetProcAddress(LoadLibraryW(L"dwmapi.dll"), "DwmSetWindowAttribute");
            BOOL c = cloaked;
            HRESULT hr = f ? f(h, 13 /*DWMWA_CLOAK*/, &c, sizeof c) : E_FAIL;
            log("cloak=%d hr=0x%lx", (int)cloaked, (unsigned long)hr);
        }
        if (LOWORD(w) == ID_KEEP_WINDOW) {   // a window that refuses to close
            HWND n = CreateWindowExW(0, L"VCTestKeep", L"keep", WS_OVERLAPPEDWINDOW | WS_VISIBLE, CW_USEDEFAULT, CW_USEDEFAULT, 300, 160, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
            log("keep window %p created", n);
        }
        if (LOWORD(w) == ID_OWNER_DLG) {   // a dialog the app positions from its owner's CURRENT rectangle (born off-screen while the owner is parked)
            RECT r; GetWindowRect(h, &r);
            HWND d = CreateWindowExW(0, L"VCTestDlg", L"owner-relative dialog", WS_POPUP | WS_CAPTION | WS_SYSMENU | WS_VISIBLE, r.left + 40, r.top + 40, 260, 100, h, nullptr, GetModuleHandleW(nullptr), nullptr);
            RECT q; GetWindowRect(d, &q);
            log("owner dialog %p created at %ld,%ld (owner at %ld,%ld)", d, q.left, q.top, r.left, r.top);
        }
        if (LOWORD(w) == ID_ANIMATE) {
            g_animOn = !g_animOn;
            if (g_animOn) SetTimer(h, 88, 30, nullptr); else KillTimer(h, 88);
            log("animate=%d", (int)g_animOn);
        }
        if (LOWORD(w) == ID_BIG_WINDOW) {   // a later, bigger, unowned top-level with a menu bar (an editor in its own window): it must not become "the main window"
            RECT r; GetWindowRect(h, &r);
            HMENU m2 = CreateMenu(); AppendMenuW(m2, MF_STRING, 1, L"&Editor");
            HWND n = CreateWindowExW(0, L"VCTestKeep", L"editor window (bigger than the main one)", WS_OVERLAPPEDWINDOW | WS_VISIBLE, r.left + 30, r.top + 30, 1000, 700, nullptr, m2, GetModuleHandleW(nullptr), nullptr);
            log("big window %p created", n);
        }
        if (LOWORD(w) == ID_THREAD_WINDOW) {   // a GUI thread that appears while attached (it needs its own input filter)
            RECT r; GetWindowRect(h, &r);
            HANDLE t = CreateThread(nullptr, 0, threadWindowMain, (LPVOID)(intptr_t)MAKELONG((short)(r.left + 40), (short)(r.top + 40)), 0, nullptr);
            if (t) CloseHandle(t);
        }
        if (LOWORD(w) == ID_CHILD_THREAD) {   // never waits for the new thread: creating a child of a window of this thread sends to it
            HANDLE t = CreateThread(nullptr, 0, childThreadMain, (LPVOID)(intptr_t)g_childThreads++, 0, nullptr);
            if (t) CloseHandle(t);
        }
        if (LOWORD(w) == ID_CHILD_FOCUS) {   // the newest child-thread window takes the focus, on its own thread
            HWND c = nullptr;
            for (HWND k = GetWindow(h, GW_CHILD); k; k = GetWindow(k, GW_HWNDNEXT)) { wchar_t n[40] = L""; GetClassNameW(k, n, 40); if (!wcscmp(n, L"VCTestChildThread")) { c = k; break; } }
            log("child focus: posting to %p", c);
            if (c) PostMessageW(c, WM_USER + 3, 0, 0);
        }
        if (LOWORD(w) == ID_TRACK_SPAM) {   // another thread asks for a leave on the track every 5 ms: while attached the worker has one to post every tick
            g_trackSpam = !g_trackSpam;
            if (g_trackSpam) { HANDLE t = CreateThread(nullptr, 0, trackSpamMain, nullptr, 0, nullptr); if (t) CloseHandle(t); }
            log("track spam=%d", (int)g_trackSpam);
        }
        if (LOWORD(w) == ID_REUSE_A) reuseStartA();
        if (LOWORD(w) == ID_REUSE_B) reuseEndA();
        if (LOWORD(w) == ID_CLOSE_DISABLE) log("close disabled: %d", EnableMenuItem(GetSystemMenu(h, FALSE), SC_CLOSE, MF_BYCOMMAND | MF_GRAYED) != -1);
        if (LOWORD(w) == ID_BUSY) { log("busy 700 ms begins"); Sleep(700); log("busy ends"); }   // a UI thread that is stuck in a handler (wait-idle)
        if (LOWORD(w) == ID_CLIP_COPY) clipCopy();
        if (LOWORD(w) == ID_CLIP_PASTE) clipPaste();
        if (LOWORD(w) == ID_OLE_COPY) oleCopy();
        if (LOWORD(w) == ID_OLE_PASTE) olePaste();
        if (LOWORD(w) == ID_OLE_CURRENT) oleCurrent();
        if (LOWORD(w) == ID_LISTENER_ADD) { BOOL ok = AddClipboardFormatListener(h); log("listener add ok=%d err=%lu", ok, ok ? 0ul : GetLastError()); }
        if (LOWORD(w) == ID_SET_NOOPEN) setNoOpen();
        if (LOWORD(w) == ID_LISTENER_REMOVE) { BOOL ok = RemoveClipboardFormatListener(h); log("listener remove ok=%d err=%lu", ok, ok ? 0ul : GetLastError()); }   // TRUE only when the REAL list holds the window
        if (LOWORD(w) == ID_EDIT_TEXT) { wchar_t t[200]; GetWindowTextW(g_edit, t, 200); log("edit text [%s]", logText(t).c_str()); }
        if (LOWORD(w) == ID_EDIT && HIWORD(w) == EN_CHANGE) { wchar_t t[200]; GetWindowTextW(g_edit, t, 200); log("edit text now \"%s\"", logText(t).c_str()); }
        return 0;
    case WM_TIMER:
        if (w == 88) { ++g_anim; RECT ar{ 125, 262, 265, 290 }; InvalidateRect(h, &ar, FALSE); return 0; }
        if (w == 89) { KillTimer(h, 89); showModeless(h, "delayed modeless shown"); return 0; }
        if (w == 77) {
            KillTimer(h, 77);
            if (g_nestedOnce) { g_nestedOnce = false; int r = MessageBoxW(nullptr, L"inner modal: Enter for OK", L"vcursor test target (inner)", MB_OKCANCEL); log("inner modal result=%d", r); }
        }
        return 0;
    case WM_CLIPBOARDUPDATE: log("main WM_CLIPBOARDUPDATE"); return 0;
    case WM_DESTROYCLIPBOARD: log("main WM_DESTROYCLIPBOARD"); return 0;
    case WM_ENTERMENULOOP: log("main WM_ENTERMENULOOP popup=%d", (int)w); break;
    case WM_EXITMENULOOP: log("main WM_EXITMENULOOP"); break;
    case WM_ACTIVATE: log("main WM_ACTIVATE %d fg=%p", LOWORD(w), GetForegroundWindow()); break;
    case WM_ACTIVATEAPP: log("main WM_ACTIVATEAPP %d tid=%lu", (int)w, (unsigned long)l); break;
    case WM_SYSCOMMAND: log("main WM_SYSCOMMAND wp=0x%llX", (unsigned long long)w); break;
    case WM_NCLBUTTONDOWN: case WM_NCLBUTTONUP: case WM_NCLBUTTONDBLCLK: case WM_NCRBUTTONDOWN: case WM_NCRBUTTONUP:
        log("main nc msg=0x%x hit=%d pt=%d,%d", m, (int)w, GET_X_LPARAM(l), GET_Y_LPARAM(l));
        if (m == WM_NCLBUTTONUP && g_ncUpSlow) Sleep(g_ncUpSlow);
        break;
    case WM_CLOSE: log("main WM_CLOSE"); break;
    case WM_ENTERSIZEMOVE: log("main WM_ENTERSIZEMOVE"); break;
    case WM_EXITSIZEMOVE: log("main WM_EXITSIZEMOVE"); break;
    case WM_SIZE: if (w == SIZE_MINIMIZED || w == SIZE_MAXIMIZED) log("main WM_SIZE %s", w == SIZE_MINIMIZED ? "minimized" : "maximized"); break;
    case WM_SETFOCUS: log("main WM_SETFOCUS"); break;
    case WM_LBUTTONDOWN: case WM_LBUTTONDBLCLK: case WM_RBUTTONUP: case WM_MOUSEMOVE: case WM_LBUTTONUP:
        if (m != WM_MOUSEMOVE) log("main mouse msg=0x%x lp=%d,%d %s", m, GET_X_LPARAM(l), GET_Y_LPARAM(l), snap().c_str());
        break;
    case WM_PAINT: {
        PAINTSTRUCT ps; HDC dc = BeginPaint(h, &ps);
        RECT rc; GetClientRect(h, &rc);
        FillRect(dc, &rc, (HBRUSH)(COLOR_BTNFACE + 1));
        SetBkMode(dc, TRANSPARENT);
        wchar_t t[400];
        swprintf(t, 400, L"clicks=%d dbl=%d rclick=%d wheel=%d hwheel=%d dups=%d", g_lclick, g_ldbl, g_rclick, g_wheel, g_hwheel, g_dups);
        TextOutW(dc, 130, 200, t, (int)wcslen(t));
        swprintf(t, 400, L"button=%d menu-item=%d last-menu=%ls last-key=%ls", g_btnClicks, g_menuItems, g_lastMenu.c_str(), g_lastKeys.c_str());
        TextOutW(dc, 130, 222, t, (int)wcslen(t));
        swprintf(t, 400, L"knob=%d leave=%d hover=%d", g_knobValue, g_leave, g_hover);
        TextOutW(dc, 130, 244, t, (int)wcslen(t));
        swprintf(t, 400, L"anim=%d", g_anim);
        TextOutW(dc, 130, 266, t, (int)wcslen(t));
        {   // a magenta marker at client (500,220)-(524,244): tests find it in a shot and click its centre (centre = client 512,232)
            RECT mk{ 500, 220, 524, 244 };
            HBRUSH b = CreateSolidBrush(RGB(255, 0, 255));
            FillRect(dc, &mk, b); DeleteObject(b);
        }
        EndPaint(h, &ps);
        return 0;
    }
    case WM_DESTROY: PostQuitMessage(0); return 0;
    }
    return DefWindowProcW(h, m, w, l);
}

// --prehook: a foreign hook already on the exports when vcursor comes (vcursor must still find the win32u function behind them)
static BOOL(WINAPI* g_oShow)(HWND, int);
static BOOL(WINAPI* g_oPos)(HWND, HWND, int, int, int, int, UINT);
static BOOL(WINAPI* g_oPlace)(HWND, const WINDOWPLACEMENT*);
static LRESULT(WINAPI* g_oDef)(HWND, UINT, WPARAM, LPARAM);
static BOOL WINAPI preShow(HWND h, int c) { return g_oShow(h, c); }
static BOOL WINAPI prePos(HWND h, HWND a, int x, int y, int cx, int cy, UINT f) { return g_oPos(h, a, x, y, cx, cy, f); }
static BOOL WINAPI prePlace(HWND h, const WINDOWPLACEMENT* p) { return g_oPlace(h, p); }
static LRESULT WINAPI preDef(HWND h, UINT m, WPARAM w, LPARAM l) { return g_oDef(h, m, w, l); }

static void installPrehooks()
{
    int n = 0;
    if (MH_Initialize() == MH_OK) {
        n += MH_CreateHookApi(L"user32", "ShowWindow", (void*)preShow, (void**)&g_oShow) == MH_OK;
        n += MH_CreateHookApi(L"user32", "SetWindowPos", (void*)prePos, (void**)&g_oPos) == MH_OK;
        n += MH_CreateHookApi(L"user32", "SetWindowPlacement", (void*)prePlace, (void**)&g_oPlace) == MH_OK;
        n += MH_CreateHookApi(L"user32", "DefWindowProcW", (void*)preDef, (void**)&g_oDef) == MH_OK;
        if (MH_EnableHook(MH_ALL_HOOKS) != MH_OK) n = -n;
    }
    log("prehook: %d of 4 installed", n);
}

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE, PWSTR, int)
{
    bool prehook = false;
    bool dpiGiven = false;   // the process awareness can be set once: --dpi, else per-monitor v2 (set after the arguments, before the first window)
    bool mixed = false;
    std::wstring policyArg;   // --policy: whose monitors.keep_off to obey
    std::wstring title = L"vcursor test target";   // --title: another caption (tests tell several targets apart by it)
    int argc; wchar_t** argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    int px = 200, py = 200;
    wchar_t tmp[MAX_PATH]; GetTempPathW(MAX_PATH, tmp);
    g_logPath = std::wstring(tmp) + L"vcursor-testtarget-" + std::to_wstring(GetCurrentProcessId()) + L".log";
    for (int i = 1; i < argc; ++i) {
        if (!wcscmp(argv[i], L"--log") && i + 1 < argc) g_logPath = argv[++i];
        else if (!wcscmp(argv[i], L"--pos") && i + 2 < argc) { px = _wtoi(argv[++i]); py = _wtoi(argv[++i]); }
        else if (!wcscmp(argv[i], L"--slow") && i + 1 < argc) g_slow = _wtoi(argv[++i]);
        else if (!wcscmp(argv[i], L"--ncupslow") && i + 1 < argc) g_ncUpSlow = _wtoi(argv[++i]);
        else if (!wcscmp(argv[i], L"--upwarp")) g_upwarp = true;
        else if (!wcscmp(argv[i], L"--dpi") && i + 1 < argc) {
            ++i;
            dpiGiven = true;
            SetProcessDpiAwarenessContext(!wcscmp(argv[i], L"unaware") ? DPI_AWARENESS_CONTEXT_UNAWARE : !wcscmp(argv[i], L"system") ? DPI_AWARENESS_CONTEXT_SYSTEM_AWARE
                                                                                                                                   : DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
        }
        else if (!wcscmp(argv[i], L"--mixed")) mixed = true;
        else if (!wcscmp(argv[i], L"--title") && i + 1 < argc) title = argv[++i];
        else if (!wcscmp(argv[i], L"--prehook")) prehook = true;
        else if (!wcscmp(argv[i], L"--policy") && i + 1 < argc) policyArg = argv[++i];
    }
    if (!dpiGiven) SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    g_log = _wfopen(g_logPath.c_str(), L"ab");
    log("testtarget start pid=%lu", GetCurrentProcessId());
    {
        std::string what;
        bool good = readKeepOff(policyArg, what);
        log("monitor rule: %s keep_off=%d", what.c_str(), (int)g_keepOff.size());
        if (!good) { log("the policy is named but cannot be used: exit"); return 3; }   // never show a window against a rule it could not read
    }
    if (prehook) installPrehooks();
    InitCommonControls();

    WNDCLASSEXW wc{ sizeof wc };
    wc.hInstance = inst; wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
    wc.style = CS_DBLCLKS;
    wc.lpszClassName = L"VCTestMain"; wc.lpfnWndProc = mainProc; wc.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
    RegisterClassExW(&wc);
    wc.lpszClassName = L"VCTestTrack"; wc.lpfnWndProc = trackProc; wc.hbrBackground = nullptr;
    RegisterClassExW(&wc);
    wc.lpszClassName = L"VCTestKnob"; wc.lpfnWndProc = knobProc; wc.style = 0;
    RegisterClassExW(&wc);
    wc.lpszClassName = L"VCTestDlg"; wc.lpfnWndProc = dlgProc; wc.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
    RegisterClassExW(&wc);
    wc.lpszClassName = L"VCTestStress"; wc.lpfnWndProc = DefWindowProcW;   // WM_CLOSE goes straight to DefWindowProc (the lock stress test)
    RegisterClassExW(&wc);
    wc.lpszClassName = L"VCTestKeep"; wc.lpfnWndProc = keepProc;
    RegisterClassExW(&wc);
    wc.lpszClassName = L"VCTestSrc"; wc.lpfnWndProc = srcProc; wc.hbrBackground = CreateSolidBrush(RGB(60, 180, 90));
    RegisterClassExW(&wc);
    wc.lpszClassName = L"VCTestDrop"; wc.lpfnWndProc = DefWindowProcW; wc.hbrBackground = CreateSolidBrush(RGB(60, 110, 200));
    RegisterClassExW(&wc);
    wc.lpszClassName = L"VCTestChildThread"; wc.lpfnWndProc = childThreadProc; wc.hbrBackground = CreateSolidBrush(RGB(230, 140, 40));
    RegisterClassExW(&wc);
    wc.lpszClassName = L"VCTestReuse"; wc.lpfnWndProc = reuseProc; wc.hbrBackground = (HBRUSH)(COLOR_WINDOW + 1);
    RegisterClassExW(&wc);
    wc.lpszClassName = L"VCTestMax"; wc.lpfnWndProc = maxProc; wc.style = CS_DBLCLKS;
    RegisterClassExW(&wc);
    wc.lpszClassName = L"VCTestTransWrap"; wc.lpfnWndProc = transWrapProc; wc.style = 0; wc.hbrBackground = nullptr;
    RegisterClassExW(&wc);
    wc.lpszClassName = L"VCTestCanvas"; wc.lpfnWndProc = canvasProc; wc.style = CS_DBLCLKS; wc.hbrBackground = nullptr;
    RegisterClassExW(&wc);
    OleInitialize(nullptr);

    HMENU bar = CreateMenu(), file = CreatePopupMenu(), edit = CreatePopupMenu();
    AppendMenuW(file, MF_STRING, ID_FILE_ITEM, L"Harmless item");
    AppendMenuW(file, MF_STRING, ID_MODAL, L"Modal dialog");
    AppendMenuW(file, MF_STRING, ID_MAXIMIZE, L"Maximize (ShowWindow)");
    AppendMenuW(file, MF_STRING, ID_RESTORE, L"Restore (ShowWindow)");
    AppendMenuW(file, MF_STRING, ID_MAXIMIZE_ASYNC, L"Maximize (ShowWindowAsync)");
    AppendMenuW(file, MF_STRING, ID_MAXIMIZE_PLACEMENT, L"Maximize (SetWindowPlacement)");
    AppendMenuW(file, MF_STRING, ID_NEW_WINDOW, L"New window (CreateWindowEx WS_VISIBLE)");
    AppendMenuW(file, MF_STRING, ID_MODELESS_SHOW, L"Modeless dialog show");
    AppendMenuW(file, MF_STRING, ID_MODELESS_HIDE, L"Modeless dialog hide");
    AppendMenuW(file, MF_STRING, ID_MODAL_UNOWNED, L"Modal unowned");
    AppendMenuW(file, MF_STRING, ID_MODAL_NESTED, L"Modal nested");
    AppendMenuW(file, MF_STRING, ID_KF_FIGHT, L"Focus fight toggle");
    AppendMenuW(file, MF_STRING, ID_DPI_PROBE, L"DPI probe");
    AppendMenuW(file, MF_STRING, ID_STATE, L"Log state");
    AppendMenuW(file, MF_STRING, ID_OWNER_DLG, L"Owner dialog");
    AppendMenuW(file, MF_STRING, ID_STRESS_CLOSE, L"Stress close (busy window)");
    AppendMenuW(file, MF_STRING, ID_CLOAK, L"Cloak toggle");
    AppendMenuW(file, MF_STRING, ID_KEEP_WINDOW, L"Keep window (refuses to close)");
    AppendMenuW(file, MF_STRING, ID_CLIP_COPY, L"Clipboard copy");
    AppendMenuW(file, MF_STRING, ID_CLIP_PASTE, L"Clipboard paste");
    AppendMenuW(file, MF_STRING, ID_OLE_COPY, L"OLE clipboard copy");
    AppendMenuW(file, MF_STRING, ID_OLE_PASTE, L"OLE clipboard paste");
    AppendMenuW(file, MF_STRING, ID_OLE_CURRENT, L"OLE is current clipboard?");
    AppendMenuW(file, MF_STRING, ID_LISTENER_ADD, L"Clipboard listener add");
    AppendMenuW(file, MF_STRING, ID_SET_NOOPEN, L"SetClipboardData without open");
    AppendMenuW(file, MF_STRING, ID_LISTENER_REMOVE, L"Clipboard listener remove");
    AppendMenuW(file, MF_STRING, ID_EDIT_TEXT, L"Log edit text");
    AppendMenuW(file, MF_STRING, ID_ANIMATE, L"Animate toggle");
    AppendMenuW(file, MF_STRING, ID_BUSY, L"Busy 700 ms");
    AppendMenuW(file, MF_STRING, ID_BIG_WINDOW, L"Big editor window");
    AppendMenuW(file, MF_STRING, ID_THREAD_WINDOW, L"Window on new thread");
    AppendMenuW(file, MF_STRING, ID_CHILD_THREAD, L"Child window on new thread");
    AppendMenuW(file, MF_STRING, ID_CHILD_FOCUS, L"Child window takes the focus");
    AppendMenuW(file, MF_STRING, ID_TRACK_SPAM, L"Track leave from another thread toggle");
    AppendMenuW(file, MF_STRING, ID_REUSE_A, L"Reuse: thread A window");
    AppendMenuW(file, MF_STRING, ID_REUSE_B, L"Reuse: end A, reuse its id");
    AppendMenuW(file, MF_STRING, ID_CLOSE_DISABLE, L"Close button disable");
    AppendMenuW(file, MF_STRING, ID_MAX_WINDOW, L"Maximized window");
    AppendMenuW(file, MF_STRING, ID_XTHREAD_DWP, L"Cross-thread DefWindowProc");
    AppendMenuW(file, MF_STRING, ID_SIM_DEACTIVATE, L"Simulate app deactivate");
    AppendMenuW(file, MF_STRING, ID_STALE_LBTN, L"Stale kernel LButton down");
    AppendMenuW(file, MF_STRING, ID_SLOW_MODELESS, L"Slow modeless dialog");
    AppendMenuW(file, MF_STRING, ID_DELAYED_MODELESS, L"Delayed modeless dialog");
    AppendMenuW(file, MF_STRING, ID_CANVAS_HOST, L"Canvas host (HTTRANSPARENT wrapper)");
    AppendMenuW(file, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(file, MF_STRING, ID_FILE_EXIT, L"E&xit");
    AppendMenuW(edit, MF_STRING | MF_GRAYED, ID_EDIT_DUMMY, L"Nothing here");
    AppendMenuW(bar, MF_POPUP, (UINT_PTR)file, L"&File");
    AppendMenuW(bar, MF_POPUP, (UINT_PTR)edit, L"&Edit");

    g_main = CreateWindowExW(0, L"VCTestMain", title.c_str(), WS_OVERLAPPEDWINDOW, px, py, 700, 420, nullptr, bar, inst, nullptr);
    initHome();
    watchHome();
    g_edit = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"", WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL, 10, 10, 300, 26, g_main, (HMENU)ID_EDIT, inst, nullptr);
    g_btn = CreateWindowExW(0, L"BUTTON", L"Press me", WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON, 320, 10, 100, 26, g_main, (HMENU)ID_BTN, inst, nullptr);
    g_track = CreateWindowExW(WS_EX_CLIENTEDGE, L"VCTestTrack", L"", WS_CHILD | WS_VISIBLE, 10, 50, 660, 120, g_main, (HMENU)ID_TRACK, inst, nullptr);
    g_knob = CreateWindowExW(0, L"VCTestKnob", L"", WS_CHILD | WS_VISIBLE, 10, 190, 100, 100, g_main, (HMENU)ID_KNOB, inst, nullptr);
    g_dragSrc = CreateWindowExW(0, L"VCTestSrc", L"", WS_CHILD | WS_VISIBLE, 10, 300, 100, 50, g_main, nullptr, inst, nullptr);
    g_dropZone = CreateWindowExW(0, L"VCTestDrop", L"", WS_CHILD | WS_VISIBLE, 300, 300, 150, 50, g_main, nullptr, inst, nullptr);
    // the list box sits between the drop zone and the child-thread windows (x 560..680), above the bottom of the smallest client area
    g_list = CreateWindowExW(WS_EX_CLIENTEDGE, L"LISTBOX", L"", WS_CHILD | WS_VISIBLE | WS_VSCROLL | LBS_NOINTEGRALHEIGHT, 458, 250, 96, 88, g_main, (HMENU)ID_LIST, inst, nullptr);
    for (int i = 0; i < 40; ++i) { wchar_t t[16]; swprintf(t, 16, L"item %d", i); SendMessageW(g_list, LB_ADDSTRING, 0, (LPARAM)t); }
    log("RegisterDragDrop hr=0x%08lx", (unsigned long)RegisterDragDrop(g_dropZone, &g_dropTarget));
    SendMessageW(g_edit, EM_SETLIMITTEXT, 100, 0);
    g_editOrig = (WNDPROC)SetWindowLongPtrW(g_edit, GWLP_WNDPROC, (LONG_PTR)editFight);
    if (mixed) { HANDLE t = CreateThread(nullptr, 0, mixedMain, nullptr, 0, nullptr); if (t) CloseHandle(t); }
    // WM_COMMAND/EN_CHANGE needs ES_NOTIFY-less EDIT: notifications come by default
    ShowWindow(g_main, SW_SHOWNOACTIVATE);   // never take the foreground from whoever is working
    // Keep at the bottom of the non-topmost Z-order so FindNextTopWindow never activates testtarget when another foreground window closes.
    SetWindowPos(g_main, HWND_BOTTOM, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    UpdateWindow(g_main);
    log("main hwnd=%p edit=%p btn=%p track=%p knob=%p list=%p", g_main, g_edit, g_btn, g_track, g_knob, g_list);
    logTitleBar();

    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        // MSG.pt of a posted mouse message is stamped by the system from the REAL cursor, not from anything we can hook
        if ((msg.message >= WM_LBUTTONDOWN && msg.message <= WM_LBUTTONDBLCLK) || msg.message == WM_RBUTTONDOWN || msg.message == WM_RBUTTONUP)
            log("LOOP mouse msg=0x%x lParam=%d,%d msg.pt=%ld,%ld (a hooked GetMessagePos says %ld,%ld)", msg.message, GET_X_LPARAM(msg.lParam),
                GET_Y_LPARAM(msg.lParam), msg.pt.x, msg.pt.y, (long)(short)LOWORD(GetMessagePos()), (long)(short)HIWORD(GetMessagePos()));
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    log("testtarget exit");
    return 0;
}
