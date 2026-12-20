// SPDX-License-Identifier: GPL-3.0-only
// see LICENSE (additional term on the name)
// Read open native Win32 popup menus (#32768) of a target process via MSAA (oleacc.dll, OBJID_CLIENT).
// Rects are converted to the caller's coordinate space by subtracting `origin` (the shot window's DWM frame top-left,
// or 0,0 for --screen), so `at=cx,cy` can be passed straight to `click` / `move`.
#include <windows.h>
#include <oleacc.h>
#include <oleauto.h>
#include <cstdio>
#include <string>
#include <vector>
#include "ctl.h"

namespace vcursor {

namespace {

void ensureCom()
{
    static thread_local bool done = false;
    if (done) return;
    HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    if (SUCCEEDED(hr) || hr == RPC_E_CHANGED_MODE) done = true;
}

std::string classOf(HWND h)
{
    wchar_t c[128] = L"";
    GetClassNameW(h, c, 128);
    return narrow(c);
}

std::string quoteMenuText(const std::wstring& w)
{
    std::string u = narrow(w);
    std::string o;
    o.reserve(u.size() + 4);
    for (size_t i = 0; i < u.size(); ++i) {
        char ch = u[i];
        if (ch == '\t') o += "  ";
        else if (ch == '\r' || ch == '\n') o += ' ';
        else if (ch == '\\' || ch == '"') { o += '\\'; o += ch; }
        else o += ch;
    }
    return o;
}

struct EnumPopCtx {
    DWORD pid;
    std::vector<HWND> out;
};

BOOL CALLBACK enumPopupProc(HWND h, LPARAM l)
{
    auto* c = (EnumPopCtx*)l;
    DWORD p = 0;
    GetWindowThreadProcessId(h, &p);
    if (p == c->pid && IsWindowVisible(h) && classOf(h) == "#32768")
        c->out.push_back(h);
    return TRUE;
}

std::string originSuffix(HWND originHwnd)
{
    if (!originHwnd) return " origin=screen";
    char b[40];
    snprintf(b, sizeof b, " origin=0x%llX", (unsigned long long)(uintptr_t)originHwnd);
    return b;
}

void dumpOnePopup(HWND h, POINT origin, HWND originHwnd, std::vector<std::string>& lines)
{
    RECT wr{};
    GetWindowRect(h, &wr);
    int mx = wr.left - origin.x;
    int my = wr.top - origin.y;
    int mw = wr.right - wr.left;
    int mh = wr.bottom - wr.top;
    std::string orig = originSuffix(originHwnd);

    // Avoid blocking `windows` / serve workers if the target UI thread is hung while a popup menu exists.
    DWORD_PTR probeRes = 0;
    if (!SendMessageTimeoutW(h, WM_NULL, 0, 0, SMTO_ABORTIFHUNG | SMTO_BLOCK, 300, &probeRes)) {
        char hdr[200];
        snprintf(hdr, sizeof hdr, "popup-menu 0x%llX rect=%d,%d,%d,%d items=? (target busy)%s",
                 (unsigned long long)(uintptr_t)h, mx, my, mw, mh, orig.c_str());
        lines.push_back(hdr);
        return;
    }

    IAccessible* acc = nullptr;
    HRESULT hr = AccessibleObjectFromWindow(h, OBJID_CLIENT, IID_IAccessible, (void**)&acc);
    if (FAILED(hr) || !acc) {
        char hdr[200];
        snprintf(hdr, sizeof hdr, "popup-menu 0x%llX rect=%d,%d,%d,%d items=0 (msaa hr=0x%08lX)%s",
                 (unsigned long long)(uintptr_t)h, mx, my, mw, mh, (unsigned long)hr, orig.c_str());
        lines.push_back(hdr);
        return;
    }

    long count = 0;
    if (FAILED(acc->get_accChildCount(&count)) || count < 0) count = 0;
    if (count > 512) count = 512;

    std::vector<VARIANT> children((size_t)count);
    for (auto& v : children) VariantInit(&v);
    long obtained = 0;
    if (count > 0 && FAILED(AccessibleChildren(acc, 0, count, children.data(), &obtained)))
        obtained = 0;

    std::vector<std::string> itemLines;
    itemLines.reserve((size_t)obtained);

    for (long i = 0; i < obtained; ++i) {
        IAccessible* itemAcc = acc;
        IAccessible* ownedAcc = nullptr;
        VARIANT varChild;
        VariantInit(&varChild);

        long subCount = 0;
        if (children[i].vt == VT_I4) {
            varChild.vt = VT_I4;
            varChild.lVal = children[i].lVal;
        } else if (children[i].vt == VT_DISPATCH && children[i].pdispVal) {
            if (SUCCEEDED(children[i].pdispVal->QueryInterface(IID_IAccessible, (void**)&ownedAcc)) && ownedAcc) {
                itemAcc = ownedAcc;
                varChild.vt = VT_I4;
                varChild.lVal = CHILDID_SELF;
                long cc = 0;
                if (SUCCEEDED(ownedAcc->get_accChildCount(&cc)) && cc > 0) subCount = cc;
            } else {
                continue;
            }
        } else {
            continue;
        }

        VARIANT vRole; VariantInit(&vRole);
        long role = 0;
        if (SUCCEEDED(itemAcc->get_accRole(varChild, &vRole)) && vRole.vt == VT_I4) role = vRole.lVal;
        VariantClear(&vRole);

        VARIANT vState; VariantInit(&vState);
        long state = 0;
        if (SUCCEEDED(itemAcc->get_accState(varChild, &vState)) && vState.vt == VT_I4) state = vState.lVal;
        VariantClear(&vState);

        long lx = 0, ly = 0, lw = 0, lh = 0;
        bool hasLoc = SUCCEEDED(itemAcc->accLocation(&lx, &ly, &lw, &lh, varChild)) && lw > 0 && lh > 0;
        int rx = (int)lx - origin.x;
        int ry = (int)ly - origin.y;
        int rw = (int)lw;
        int rh = (int)lh;

        // Long scrolling menus: items scrolled outside the visible menu window (or marked INVISIBLE/OFFSCREEN) get no click center.
        bool offscreen = (state & (STATE_SYSTEM_INVISIBLE | STATE_SYSTEM_OFFSCREEN)) != 0;
        if (hasLoc && !offscreen) {
            long cx = lx + lw / 2;
            long cy = ly + lh / 2;
            if (cx < wr.left || cx >= wr.right || cy < wr.top || cy >= wr.bottom ||
                ly < wr.top - 2 || ly + lh > wr.bottom + 2)
                offscreen = true;
        }

        BSTR bName = nullptr;
        std::wstring nameW;
        if (SUCCEEDED(itemAcc->get_accName(varChild, &bName)) && bName) {
            nameW.assign(bName, SysStringLen(bName));
            SysFreeString(bName);
        }

        if (ownedAcc) ownedAcc->Release();

        int idx = (int)itemLines.size() + 1;
        if (role == ROLE_SYSTEM_SEPARATOR) {
            char b[128];
            if (hasLoc) snprintf(b, sizeof b, "  %d --- rect=%d,%d,%d,%d%s", idx, rx, ry, rw, rh, offscreen ? " offscreen" : "");
            else snprintf(b, sizeof b, "  %d ---%s", idx, offscreen ? " offscreen" : "");
            itemLines.push_back(b);
            continue;
        }

        bool enabled = (state & STATE_SYSTEM_UNAVAILABLE) == 0;
        bool checked = (state & STATE_SYSTEM_CHECKED) != 0;
        bool submenu = ((state & STATE_SYSTEM_HASPOPUP) != 0) || (subCount > 0);

        // Win32 #32768 menus encode accelerator text after '\t' inside accName (e.g. "Remove Selected Tracks\tShift+Del.").
        std::wstring labelW = nameW, accelW;
        size_t tab = nameW.find(L'\t');
        if (tab != std::wstring::npos) {
            labelW = nameW.substr(0, tab);
            accelW = nameW.substr(tab + 1);
            while (!accelW.empty() && accelW.front() == L'\t') accelW.erase(accelW.begin());
        }

        std::string line = "  " + std::to_string(idx) + " \"" + quoteMenuText(labelW) + "\"";
        if (hasLoc) {
            char loc[96];
            if (!offscreen)
                snprintf(loc, sizeof loc, " rect=%d,%d,%d,%d at=%d,%d", rx, ry, rw, rh, rx + rw / 2, ry + rh / 2);
            else
                snprintf(loc, sizeof loc, " rect=%d,%d,%d,%d", rx, ry, rw, rh);
            line += loc;
        }
        line += enabled ? " enabled" : " disabled";
        if (checked) line += " checked";
        if (submenu) line += " submenu";
        if (offscreen) line += " offscreen";
        if (!accelW.empty()) line += " accel=\"" + quoteMenuText(accelW) + "\"";
        itemLines.push_back(std::move(line));
    }

    for (auto& v : children) VariantClear(&v);
    acc->Release();

    char hdr[200];
    snprintf(hdr, sizeof hdr, "popup-menu 0x%llX rect=%d,%d,%d,%d items=%zu%s",
             (unsigned long long)(uintptr_t)h, mx, my, mw, mh, itemLines.size(), orig.c_str());
    lines.push_back(hdr);
    for (auto& ln : itemLines) lines.push_back(std::move(ln));
}

} // namespace

std::vector<std::string> readPopupMenus(DWORD pid, POINT origin, HWND originHwnd, const std::vector<HWND>* preEnumerated)
{
    std::vector<HWND> popups;
    if (preEnumerated) {
        for (HWND h : *preEnumerated)
            if (IsWindowVisible(h) && classOf(h) == "#32768") popups.push_back(h);
    } else {
        EnumPopCtx ctx{ pid, {} };
        EnumWindows(enumPopupProc, (LPARAM)&ctx);
        popups = std::move(ctx.out);
    }
    if (popups.empty()) return {};
    ensureCom();
    std::vector<std::string> lines;
    for (HWND h : popups) dumpOnePopup(h, origin, originHwnd, lines);
    return lines;
}

} // namespace vcursor
