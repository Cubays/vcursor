// SPDX-License-Identifier: GPL-3.0-only
// see LICENSE (additional term on the name)
// `shot`: window screenshot that works while the window is covered or in the background. Windows.Graphics.Capture
// first (what the design asks for); PrintWindow(PW_RENDERFULLCONTENT) as the fallback for windows WGC refuses.
// The virtual cursor is composited into the picture (the overlay is its own window and is not part of the target's
// pixels), unless the target is not attached.
// The picture is the window's DWM frame (WGC returns exactly that; a PrintWindow fallback is cropped to it): its pixel (0,0) is the
// screen point frameRect().left/top, in physical pixels, so a click coordinate = a pixel of the picture (main.cpp adds the origin).
// FrameWatch (wait-idle) is the same capture kept open: it hashes every frame WGC delivers.
#include <objidl.h>
#include <winrt/base.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Graphics.Capture.h>
#include <winrt/Windows.Graphics.DirectX.h>
#include <winrt/Windows.Graphics.DirectX.Direct3D11.h>
#include <Windows.Graphics.Capture.Interop.h>
#include <Windows.Graphics.DirectX.Direct3D11.Interop.h>
#include <d3d11.h>
#include <dwmapi.h>
#include <compressapi.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <queue>
#include <set>
#include <unordered_map>
#include <vector>
#include "ctl.h"
#include "mainwin.h"
#include "sprite.h"

#pragma comment(lib, "dwmapi.lib")

using namespace winrt;
namespace wgc = winrt::Windows::Graphics::Capture;
namespace wdx = winrt::Windows::Graphics::DirectX;
namespace wd3d = winrt::Windows::Graphics::DirectX::Direct3D11;
using ::Windows::Graphics::DirectX::Direct3D11::IDirect3DDxgiInterfaceAccess;   // the interop header's ABI interface

namespace vcursor {

struct Image { int w = 0, h = 0; std::vector<uint8_t> bgra; };

struct TopWinInfo {
    uint64_t hwnd = 0;
    RECT rect{};
    std::string cls;
    std::string title;
};

RECT frameRect(HWND hwnd)
{
    RECT r{};
    if (FAILED(DwmGetWindowAttribute(hwnd, DWMWA_EXTENDED_FRAME_BOUNDS, &r, sizeof r))) GetWindowRect(hwnd, &r);
    return r;
}

static bool isWindowCloaked(HWND h)
{
    DWORD cloaked = 0;
    return SUCCEEDED(DwmGetWindowAttribute(h, DWMWA_CLOAKED, &cloaked, sizeof cloaked)) && cloaked != 0;
}

// One WGC session on a window: frames are copied to a CPU image on request.
struct WgcSession {
    com_ptr<ID3D11Device> dev;
    com_ptr<ID3D11DeviceContext> ctx;
    wgc::Direct3D11CaptureFramePool pool{ nullptr };
    wgc::GraphicsCaptureSession session{ nullptr };
    com_ptr<ID3D11Texture2D> staging;
    D3D11_TEXTURE2D_DESC sd{};
    HANDLE ev = nullptr;
    event_token token{};

    ~WgcSession() { close(); }

    void close()
    {
        if (pool && token.value) { try { pool.FrameArrived(token); } catch (...) {} token = {}; }
        if (session) { try { session.Close(); } catch (...) {} session = nullptr; }
        if (pool) { try { pool.Close(); } catch (...) {} pool = nullptr; }
        if (ev) { CloseHandle(ev); ev = nullptr; }
        staging = nullptr;
        ctx = nullptr;
        dev = nullptr;
    }

    bool start(HWND hwnd, std::string& err)
    {
        try {
            thread_local const bool comInit = [] {
                try { init_apartment(apartment_type::multi_threaded); } catch (...) {}
                return true;
            }();
            (void)comInit;
            if (!wgc::GraphicsCaptureSession::IsSupported()) { err = "WGC not supported"; return false; }
            auto interop = get_activation_factory<wgc::GraphicsCaptureItem, IGraphicsCaptureItemInterop>();
            wgc::GraphicsCaptureItem item{ nullptr };
            check_hresult(interop->CreateForWindow(hwnd, guid_of<wgc::GraphicsCaptureItem>(), put_abi(item)));
            check_hresult(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0,
                                            D3D11_SDK_VERSION, dev.put(), nullptr, ctx.put()));
            auto dxgi = dev.as<IDXGIDevice>();
            com_ptr<::IInspectable> insp;
            check_hresult(CreateDirect3D11DeviceFromDXGIDevice(dxgi.get(), insp.put()));
            auto d3dDevice = insp.as<wd3d::IDirect3DDevice>();
            pool = wgc::Direct3D11CaptureFramePool::CreateFreeThreaded(d3dDevice, wdx::DirectXPixelFormat::B8G8R8A8UIntNormalized, 2, item.Size());
            session = pool.CreateCaptureSession(item);
            ev = CreateEventW(nullptr, FALSE, FALSE, nullptr);
            if (!ev) { err = "CreateEventW failed"; close(); return false; }
            token = pool.FrameArrived([this](auto&&, auto&&) { if (ev) SetEvent(ev); });
            try { session.IsCursorCaptureEnabled(false); } catch (...) {}
            try { session.IsBorderRequired(false); } catch (...) {}
            session.StartCapture();
            return true;
        } catch (const hresult_error& e) {
            char hr[16]; snprintf(hr, sizeof hr, "0x%08X", (unsigned)e.code().value);
            err = "WGC failed: " + narrow(std::wstring(e.message().c_str())) + " (" + hr + ")";
        } catch (...) {
            err = "WGC failed";
        }
        close();
        return false;
    }

    bool copyFrame(const wgc::Direct3D11CaptureFrame& frame, Image& img, std::string& err)
    {
        try {
            auto access = frame.Surface().as<IDirect3DDxgiInterfaceAccess>();
            com_ptr<ID3D11Texture2D> tex;
            check_hresult(access->GetInterface(guid_of<ID3D11Texture2D>(), tex.put_void()));
            D3D11_TEXTURE2D_DESC d{};
            tex->GetDesc(&d);
            if (!staging || sd.Width != d.Width || sd.Height != d.Height || sd.Format != d.Format) {
                sd = d;
                sd.Usage = D3D11_USAGE_STAGING; sd.BindFlags = 0; sd.CPUAccessFlags = D3D11_CPU_ACCESS_READ; sd.MiscFlags = 0;
                staging = nullptr;
                check_hresult(dev->CreateTexture2D(&sd, nullptr, staging.put()));
            }
            ctx->CopyResource(staging.get(), tex.get());
            D3D11_MAPPED_SUBRESOURCE m{};
            check_hresult(ctx->Map(staging.get(), 0, D3D11_MAP_READ, 0, &m));
            auto cs = frame.ContentSize();
            img.w = std::min<int>(cs.Width, d.Width);
            img.h = std::min<int>(cs.Height, d.Height);
            img.bgra.resize((size_t)img.w * img.h * 4);
            for (int y = 0; y < img.h; ++y) {
                const uint8_t* src = (const uint8_t*)m.pData + (size_t)y * m.RowPitch;
                uint8_t* dst = &img.bgra[(size_t)y * img.w * 4];
                memcpy(dst, src, (size_t)img.w * 4);
                for (int x = 0; x < img.w; ++x) dst[x * 4 + 3] = 255;
            }
            ctx->Unmap(staging.get(), 0);
            return true;
        } catch (const hresult_error& e) {
            char hr[16]; snprintf(hr, sizeof hr, "0x%08X", (unsigned)e.code().value);
            err = "WGC failed: " + narrow(std::wstring(e.message().c_str())) + " (" + hr + ")";
        } catch (...) {
            err = "WGC failed";
        }
        return false;
    }

    // The newest frame, copied out. false with an empty `err`: none arrived within waitMs.
    bool next(Image& img, int waitMs, std::string& err)
    {
        try {
            if (WaitForSingleObject(ev, (DWORD)std::max(0, waitMs)) != WAIT_OBJECT_0) return false;
            wgc::Direct3D11CaptureFrame frame{ nullptr };
            for (;;) {   // keep the newest: the content of the older ones is stale
                auto f = pool.TryGetNextFrame();
                if (!f) break;
                frame = f;
            }
            if (!frame) return false;
            return copyFrame(frame, img, err);
        } catch (const hresult_error& e) {
            char hr[16]; snprintf(hr, sizeof hr, "0x%08X", (unsigned)e.code().value);
            err = "WGC failed: " + narrow(std::wstring(e.message().c_str())) + " (" + hr + ")";
        } catch (...) {
            err = "WGC failed";
        }
        return false;
    }

    // Wait for `waitMs` ms draining incoming WGC frames; copies the newest frame once at the end (gotNew=false if none arrived).
    bool drainFor(Image& img, int waitMs, bool& gotNew, std::string& err)
    {
        gotNew = false;
        try {
            wgc::Direct3D11CaptureFrame latest{ nullptr };
            auto drain = [&]() {
                for (;;) {
                    auto f = pool.TryGetNextFrame();
                    if (!f) break;
                    latest = f;
                }
            };
            ULONGLONG end = GetTickCount64() + (ULONGLONG)std::max(0, waitMs);
            for (;;) {
                ULONGLONG now = GetTickCount64();
                DWORD left = now >= end ? 0 : (DWORD)(end - now);
                if (left == 0) break;
                DWORD wr = WaitForSingleObject(ev, left);
                if (wr == WAIT_OBJECT_0) drain();
                else break;
            }
            drain();
            if (!latest) return true;
            gotNew = true;
            return copyFrame(latest, img, err);
        } catch (const hresult_error& e) {
            char hr[16]; snprintf(hr, sizeof hr, "0x%08X", (unsigned)e.code().value);
            err = "WGC failed: " + narrow(std::wstring(e.message().c_str())) + " (" + hr + ")";
        } catch (...) {
            err = "WGC failed";
        }
        return false;
    }
};

static bool capturePrintWindow(HWND hwnd, Image& img, std::string& err)
{
    RECT r;
    if (!GetWindowRect(hwnd, &r)) { err = "GetWindowRect failed"; return false; }
    img.w = r.right - r.left; img.h = r.bottom - r.top;
    if (img.w <= 0 || img.h <= 0) { err = "window has no size"; return false; }
    HDC screen = GetDC(nullptr);
    HDC mem = CreateCompatibleDC(screen);
    BITMAPINFO bi{};
    bi.bmiHeader = { sizeof(BITMAPINFOHEADER), img.w, -img.h, 1, 32, BI_RGB };
    void* bits = nullptr;
    HBITMAP bmp = CreateDIBSection(screen, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
    HGDIOBJ old = SelectObject(mem, bmp);
    BOOL ok = PrintWindow(hwnd, mem, 2 /*PW_RENDERFULLCONTENT*/);
    if (ok) {
        img.bgra.assign((uint8_t*)bits, (uint8_t*)bits + (size_t)img.w * img.h * 4);
        for (size_t i = 3; i < img.bgra.size(); i += 4) img.bgra[i] = 255;
    } else err = "PrintWindow failed";
    SelectObject(mem, old);
    DeleteObject(bmp);
    DeleteDC(mem);
    ReleaseDC(nullptr, screen);
    return ok != FALSE;
}

// PrintWindow draws the whole window rectangle; the picture is the DWM frame inside it (what WGC returns)
static void cropToFrame(HWND hwnd, Image& img)
{
    RECT wr, fr = frameRect(hwnd);
    if (!GetWindowRect(hwnd, &wr)) return;
    int dx = std::max<int>(0, fr.left - wr.left), dy = std::max<int>(0, fr.top - wr.top);
    int w = std::min<int>(fr.right - fr.left, img.w - dx), h = std::min<int>(fr.bottom - fr.top, img.h - dy);
    if (w <= 0 || h <= 0 || (dx == 0 && dy == 0 && w == img.w && h == img.h)) return;
    Image o; o.w = w; o.h = h; o.bgra.resize((size_t)w * h * 4);
    for (int y = 0; y < h; ++y) memcpy(&o.bgra[(size_t)y * w * 4], &img.bgra[((size_t)(y + dy) * img.w + dx) * 4], (size_t)w * 4);
    img = std::move(o);
}

static uint64_t hashImage(const Image& im)
{
    uint64_t h = 1469598103934665603ull ^ ((uint64_t)im.w << 32 | (uint32_t)im.h);
    const uint64_t* p = (const uint64_t*)im.bgra.data();
    size_t n = im.bgra.size() / 8;
    for (size_t i = 0; i < n; ++i) { h ^= p[i]; h *= 1099511628211ull; }
    for (size_t i = n * 8; i < im.bgra.size(); ++i) { h ^= im.bgra[i]; h *= 1099511628211ull; }
    return h;
}

struct FrameWatch::Impl {
    HWND h = nullptr;
    WgcSession ws;
    bool usePrint = false;
    bool have = false;
    uint64_t last = 0;
};

FrameWatch::FrameWatch() : p_(new Impl) {}
FrameWatch::~FrameWatch() { delete p_; }
const char* FrameWatch::method() const { return p_->usePrint ? "printwindow" : "wgc"; }

bool FrameWatch::start(HWND hwnd, std::string& err)
{
    p_->h = hwnd;
    std::string e1;
    if (p_->ws.start(hwnd, e1)) return true;
    p_->usePrint = true;   // PrintWindow polling (it asks the window to paint itself: only where WGC will not work)
    Image im; std::string e2;
    if (capturePrintWindow(hwnd, im, e2)) return true;
    err = e1 + "; " + e2;
    return false;
}

bool FrameWatch::changed(int waitMs)
{
    ULONGLONG end = GetTickCount64() + (ULONGLONG)std::max(0, waitMs);
    for (;;) {
        Image im; std::string err;
        ULONGLONG now = GetTickCount64();
        int left = now >= end ? 0 : (int)(end - now);
        if (p_->usePrint) {
            Sleep((DWORD)std::min(left, 100));
            if (!capturePrintWindow(p_->h, im, err)) return false;
        } else if (!p_->ws.next(im, left, err)) {
            if (!err.empty()) { p_->ws.close(); p_->usePrint = true; }   // WGC died (window gone, minimised): fall back for what is left
            return false;
        }
        uint64_t hs = hashImage(im);
        if (!p_->have || hs != p_->last) { p_->have = true; p_->last = hs; return true; }
        if (GetTickCount64() >= end) return false;
    }
}

static bool encoderClsid(const wchar_t* mime, CLSID& clsid)
{
    UINT n = 0, sz = 0;
    Gdiplus::GetImageEncodersSize(&n, &sz);
    if (!sz) return false;
    std::vector<uint8_t> buf(sz);
    auto* ci = (Gdiplus::ImageCodecInfo*)buf.data();
    Gdiplus::GetImageEncoders(n, sz, ci);
    for (UINT i = 0; i < n; ++i)
        if (!wcscmp(ci[i].MimeType, mime)) { clsid = ci[i].Clsid; return true; }
    return false;
}

// other visible top-level windows of the process that lie ABOVE the window in Z order and overlap `frame` (native menus, tooltips, floating panels), bottom first
struct PopCtx { DWORD pid; HWND main; RECT frame; std::vector<HWND> v; };
static BOOL CALLBACK enumPopups(HWND h, LPARAM l)
{
    auto* c = (PopCtx*)l;
    DWORD pid = 0;
    GetWindowThreadProcessId(h, &pid);
    if (h == c->main) return FALSE;   // EnumWindows is top-down: what follows lies BELOW the window and cannot sit on it (a big editor behind a plug-in window hid it)
    if (pid != c->pid || !IsWindowVisible(h) || IsIconic(h) || isWindowCloaked(h)) return TRUE;
    RECT r, x;
    if (!GetWindowRect(h, &r) || r.right <= r.left || r.bottom <= r.top || !IntersectRect(&x, &r, &c->frame)) return TRUE;
    // a menu or floating panel sits on the window; another top-level that merely shares a sliver of the rectangle does not
    if ((long long)(x.right - x.left) * (x.bottom - x.top) * 4 < (long long)(r.right - r.left) * (r.bottom - r.top)) return TRUE;
    c->v.insert(c->v.begin(), h);   // EnumWindows is top-down: prepend to get bottom-up
    return TRUE;
}

// All visible, non-iconic, non-cloaked top-level windows of `pid` other than `exclude` (menus, dialogs, floating tools, secondary editors).
struct AllTopCtx { DWORD pid; HWND exclude; std::vector<TopWinInfo> v; };
static BOOL CALLBACK enumAllTopWins(HWND h, LPARAM l)
{
    auto* c = (AllTopCtx*)l;
    if (h == c->exclude) return TRUE;
    DWORD pid = 0;
    GetWindowThreadProcessId(h, &pid);
    if (pid != c->pid || !IsWindowVisible(h) || IsIconic(h) || isWindowCloaked(h)) return TRUE;
    RECT r{};
    if (!GetWindowRect(h, &r) || (r.right - r.left) <= 1 || (r.bottom - r.top) <= 1) return TRUE;
    wchar_t cls[128] = L"";
    GetClassNameW(h, cls, 128);
    wchar_t ttl[256] = L"";
    titleNoWait(h, ttl, 256);
    c->v.push_back(TopWinInfo{ (uint64_t)(uintptr_t)h, r, narrow(cls), narrow(ttl) });
    return TRUE;
}

static std::vector<TopWinInfo> enumProcessTopWindows(DWORD pid, HWND exclude)
{
    AllTopCtx ctx{ pid, exclude, {} };
    EnumWindows(enumAllTopWins, (LPARAM)&ctx);
    return ctx.v;
}

static bool sameTopWinSet(const std::vector<TopWinInfo>& a, const std::vector<TopWinInfo>& b)
{
    if (a.size() != b.size()) return false;
    for (const auto& wa : a) {
        bool found = false;
        for (const auto& wb : b) {
            if (wa.hwnd == wb.hwnd) {
                found = (wa.rect.left == wb.rect.left && wa.rect.top == wb.rect.top &&
                         wa.rect.right == wb.rect.right && wa.rect.bottom == wb.rect.bottom);
                break;
            }
        }
        if (!found) return false;
    }
    return true;
}

static std::string cleanTitle(const std::string& s)
{
    std::string o;
    o.reserve(s.size());
    for (char ch : s) {
        if (ch == '"') o += '\'';
        else if (ch == '\r' || ch == '\n') o += ' ';
        else o += ch;
    }
    return o;
}

static bool parseWxH(const std::string& s, int& w, int& h)
{
    int a = 0, b = 0;
    char trail = 0;
    if (sscanf(s.c_str(), "%dx%d%c", &a, &b, &trail) != 2) return false;
    if (a <= 0 || b <= 0 || a > 16384 || b > 16384) return false;
    w = a; h = b;
    return true;
}

static std::wstring prevCacheDir()
{
    wchar_t tmp[MAX_PATH] = L"";
    DWORD n = GetTempPathW(MAX_PATH, tmp);
    std::wstring d = (n > 0 && n < MAX_PATH) ? std::wstring(tmp, n) : L".\\";
    while (!d.empty() && (d.back() == L'\\' || d.back() == L'/')) d.pop_back();
    d += L"\\vcursor-prev";
    CreateDirectoryW(d.c_str(), nullptr);
    return d;
}

static std::wstring prevCachePath(DWORD pid, HWND hwnd)
{
    wchar_t name[96];
    swprintf(name, 96, L"\\prev-%lu-%016llx.vcbgra", (unsigned long)pid, (unsigned long long)(uintptr_t)hwnd);
    return prevCacheDir() + name;
}

static bool writeExact(HANDLE h, const void* buf, size_t len)
{
    const uint8_t* p = (const uint8_t*)buf;
    size_t left = len;
    while (left > 0) {
        DWORD chunk = (DWORD)std::min<size_t>(left, 1u << 24);
        DWORD wr = 0;
        if (!WriteFile(h, p, chunk, &wr, nullptr) || wr == 0) return false;
        p += wr;
        left -= wr;
    }
    return true;
}

static bool readExact(HANDLE h, void* buf, size_t len)
{
    uint8_t* p = (uint8_t*)buf;
    size_t left = len;
    while (left > 0) {
        DWORD chunk = (DWORD)std::min<size_t>(left, 1u << 24);
        DWORD rd = 0;
        if (!ReadFile(h, p, chunk, &rd, nullptr) || rd == 0) return false;
        p += rd;
        left -= rd;
    }
    return true;
}

static bool compressXpress(const uint8_t* src, size_t srcLen, std::vector<uint8_t>& out)
{
    COMPRESSOR_HANDLE comp = nullptr;
    if (!CreateCompressor(COMPRESS_ALGORITHM_XPRESS, nullptr, &comp)) return false;
    SIZE_T needed = 0;
    Compress(comp, src, srcLen, nullptr, 0, &needed);
    bool ok = false;
    // `needed` is the worst-case upper bound (typically slightly > srcLen); check `actual < srcLen` after compressing.
    if (needed > 0 && needed <= srcLen + 1048576) {
        out.resize(needed);
        SIZE_T actual = 0;
        if (Compress(comp, src, srcLen, out.data(), out.size(), &actual) && actual > 0 && actual < srcLen) {
            out.resize(actual);
            ok = true;
        }
    }
    CloseCompressor(comp);
    if (!ok) out.clear();
    return ok;
}

static bool decompressXpress(const uint8_t* src, size_t srcLen, uint8_t* dst, size_t dstLen)
{
    DECOMPRESSOR_HANDLE decomp = nullptr;
    if (!CreateDecompressor(COMPRESS_ALGORITHM_XPRESS, nullptr, &decomp)) return false;
    SIZE_T actual = 0;
    bool ok = Decompress(decomp, src, srcLen, dst, dstLen, &actual) && actual == dstLen;
    CloseDecompressor(decomp);
    return ok;
}

static uint64_t filetimeToU64(const FILETIME& ft)
{
    return ((uint64_t)ft.dwHighDateTime << 32) | (uint64_t)ft.dwLowDateTime;
}

static const size_t kMaxCachePerPid = 8;
static const ULONGLONG kSweepThrottleMs = 30000;
static const uint64_t kTmpOrphanAge100ns = 60ull * 10000000ull;        // 60 seconds
static const uint64_t kCacheMaxAge100ns = 24ull * 3600ull * 10000000ull; // 24 hours

static void sweepStalePrevCache(const std::wstring& dir, DWORD keepPid, bool force = false)
{
    static ULONGLONG lastSweepTick = 0;
    ULONGLONG nowTick = GetTickCount64();
    if (!force && lastSweepTick != 0 && (nowTick - lastSweepTick) < kSweepThrottleMs) return;
    lastSweepTick = nowTick;

    FILETIME nowFt{};
    GetSystemTimeAsFileTime(&nowFt);
    const uint64_t now100ns = filetimeToU64(nowFt);

    std::unordered_map<DWORD, bool> pidAlive;
    pidAlive[keepPid] = true;
    auto isAlive = [&](DWORD p) -> bool {
        if (p == 0) return false;
        auto it = pidAlive.find(p);
        if (it != pidAlive.end()) return it->second;
        bool alive = true;
        HANDLE hp = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, p);
        if (!hp) {
            if (GetLastError() == ERROR_INVALID_PARAMETER) alive = false;
        } else {
            DWORD code = 0;
            if (!GetExitCodeProcess(hp, &code) || code != STILL_ACTIVE) alive = false;
            CloseHandle(hp);
        }
        pidAlive[p] = alive;
        return alive;
    };

    std::vector<std::pair<uint64_t, std::wstring>> liveFiles;
    WIN32_FIND_DATAW fd{};
    HANDLE fh = FindFirstFileW((dir + L"\\prev-*").c_str(), &fd);
    if (fh == INVALID_HANDLE_VALUE) return;
    do {
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
        std::wstring name(fd.cFileName);
        uint64_t mtime = filetimeToU64(fd.ftLastWriteTime);
        uint64_t age = (now100ns > mtime) ? (now100ns - mtime) : 0;

        // Orphan .tmp files from crashes: prev-<targetPid>-<hwnd>.vcbgra.<writerPid>.<tid>.tmp
        if (name.size() > 4 && name.compare(name.size() - 4, 4, L".tmp") == 0) {
            unsigned long targetP = 0, writerP = 0, tid = 0;
            unsigned long long hval = 0;
            bool deadWriter = false;
            if (swscanf(name.c_str(), L"prev-%lu-%llx.vcbgra.%lu.%lu.tmp", &targetP, &hval, &writerP, &tid) == 4) {
                if (writerP != GetCurrentProcessId() && !isAlive((DWORD)writerP)) deadWriter = true;
            }
            if (deadWriter || age > kTmpOrphanAge100ns)
                DeleteFileW((dir + L"\\" + name).c_str());
            continue;
        }

        if (name.size() <= 7 || name.compare(name.size() - 7, 7, L".vcbgra") != 0) continue;
        unsigned long p = 0;
        if (swscanf(name.c_str(), L"prev-%lu-", &p) == 1 && p != 0) {
            if (p == keepPid) {
                liveFiles.push_back({ mtime, name });
            } else if (!isAlive((DWORD)p) || age > kCacheMaxAge100ns) {
                DeleteFileW((dir + L"\\" + name).c_str());
            }
        }
    } while (FindNextFileW(fh, &fd));
    FindClose(fh);

    // Cap cached windows per live PID (keep newest kMaxCachePerPid files by last-write time).
    if (liveFiles.size() > kMaxCachePerPid) {
        std::sort(liveFiles.begin(), liveFiles.end(), [](const auto& a, const auto& b) {
            if (a.first != b.first) return a.first > b.first;
            return a.second > b.second;
        });
        for (size_t i = kMaxCachePerPid; i < liveFiles.size(); ++i)
            DeleteFileW((dir + L"\\" + liveFiles[i].second).c_str());
    }
}

// Atomic file replace that succeeds on NTFS even while a reader holds `dst` open with FILE_SHARE_DELETE.
// Uses FileRenameInfoEx + FILE_RENAME_FLAG_POSIX_SEMANTICS | FILE_RENAME_FLAG_REPLACE_IF_EXISTS, with MoveFileExW fallback.
static bool atomicReplaceFile(const std::wstring& tmp, const std::wstring& dst)
{
    const size_t nameBytes = dst.size() * sizeof(wchar_t);
    const size_t infoSize = offsetof(FILE_RENAME_INFO, FileName) + nameBytes + sizeof(wchar_t);
    std::vector<uint8_t> buf(infoSize, 0);
    auto* ri = reinterpret_cast<FILE_RENAME_INFO*>(buf.data());
    ri->Flags = FILE_RENAME_FLAG_REPLACE_IF_EXISTS | FILE_RENAME_FLAG_POSIX_SEMANTICS;
    ri->RootDirectory = nullptr;
    ri->FileNameLength = (DWORD)nameBytes;
    memcpy(ri->FileName, dst.c_str(), nameBytes + sizeof(wchar_t));

    for (int attempt = 0; attempt < 5; ++attempt) {
        HANDLE hTmp = CreateFileW(tmp.c_str(), DELETE | SYNCHRONIZE,
                                  FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                  nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        DWORD err = 0;
        if (hTmp != INVALID_HANDLE_VALUE) {
            BOOL ok = SetFileInformationByHandle(hTmp, FileRenameInfoEx, ri, (DWORD)buf.size());
            err = ok ? 0 : GetLastError();
            CloseHandle(hTmp);
            if (ok) return true;
        } else {
            err = GetLastError();
        }
        if (err == ERROR_INVALID_PARAMETER || err == ERROR_NOT_SUPPORTED || err == ERROR_INVALID_FUNCTION) {
            if (MoveFileExW(tmp.c_str(), dst.c_str(), MOVEFILE_REPLACE_EXISTING)) return true;
            err = GetLastError();
        }
        if (err != ERROR_ACCESS_DENIED && err != ERROR_SHARING_VIOLATION) return false;
        Sleep(15);
    }
    return false;
}

static bool savePrevCache(DWORD pid, HWND hwnd, const Image& img, const std::vector<TopWinInfo>& wins)
{
    if (img.w <= 0 || img.h <= 0 || img.bgra.size() != (size_t)img.w * img.h * 4) return false;
    std::wstring dir = prevCacheDir();
    std::wstring path = prevCachePath(pid, hwnd);
    std::wstring tmp = path + L"." + std::to_wstring(GetCurrentProcessId()) + L"." + std::to_wstring(GetCurrentThreadId()) + L".tmp";
    HANDLE hf = CreateFileW(tmp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (hf == INVALID_HANDLE_VALUE) return false;

    std::vector<uint8_t> comp;
    bool compressed = compressXpress(img.bgra.data(), img.bgra.size(), comp);
    static const char kMagic[8] = { 'V', 'C', 'B', 'G', 'R', 'A', '0', '3' };
    uint32_t dims[2] = { (uint32_t)img.w, (uint32_t)img.h };
    uint32_t compLen = compressed ? (uint32_t)comp.size() : 0u;
    bool ok = writeExact(hf, kMagic, 8) && writeExact(hf, dims, sizeof dims) && writeExact(hf, &compLen, 4) &&
              (compressed ? writeExact(hf, comp.data(), comp.size()) : writeExact(hf, img.bgra.data(), img.bgra.size()));
    uint32_t wc = (uint32_t)std::min<size_t>(wins.size(), 4096);
    if (ok) ok = writeExact(hf, &wc, 4);
    for (uint32_t i = 0; ok && i < wc; ++i) {
        const auto& w = wins[i];
        int32_t rc[4] = { (int32_t)w.rect.left, (int32_t)w.rect.top, (int32_t)w.rect.right, (int32_t)w.rect.bottom };
        uint32_t cl = (uint32_t)std::min<size_t>(w.cls.size(), 512);
        uint32_t tl = (uint32_t)std::min<size_t>(w.title.size(), 1024);
        ok = writeExact(hf, &w.hwnd, 8) && writeExact(hf, rc, sizeof rc) &&
             writeExact(hf, &cl, 4) && (cl == 0 || writeExact(hf, w.cls.data(), cl)) &&
             writeExact(hf, &tl, 4) && (tl == 0 || writeExact(hf, w.title.data(), tl));
    }
    CloseHandle(hf);
    if (!ok) {
        DeleteFileW(tmp.c_str());
        return false;
    }

    if (!atomicReplaceFile(tmp, path)) {
        DeleteFileW(tmp.c_str());
        return false;
    }
    sweepStalePrevCache(dir, pid);
    return true;
}

static bool loadPrevCache(DWORD pid, HWND hwnd, Image& out, std::vector<TopWinInfo>& outWins, bool& haveWins)
{
    outWins.clear();
    haveWins = false;
    std::wstring path = prevCachePath(pid, hwnd);
    // Open with FILE_SHARE_DELETE so concurrent atomic MoveFileExW replacements never hit ERROR_ACCESS_DENIED.
    HANDLE hf = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                            nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (hf == INVALID_HANDLE_VALUE) return false;
    char magic[8] = {};
    uint32_t dims[2] = {};
    bool isV1 = false, isV2 = false, isV3 = false;
    bool ok = readExact(hf, magic, 8);
    if (ok) {
        isV1 = memcmp(magic, "VCBGRA01", 8) == 0;
        isV2 = memcmp(magic, "VCBGRA02", 8) == 0;
        isV3 = memcmp(magic, "VCBGRA03", 8) == 0;
        ok = (isV1 || isV2 || isV3) && readExact(hf, dims, sizeof dims) &&
             dims[0] > 0 && dims[1] > 0 && dims[0] <= 16384 && dims[1] <= 16384;
    }
    if (ok) {
        size_t bytes = (size_t)dims[0] * dims[1] * 4;
        out.w = (int)dims[0];
        out.h = (int)dims[1];
        out.bgra.resize(bytes);
        if (isV3) {
            uint32_t compLen = 0;
            ok = readExact(hf, &compLen, 4);
            if (ok && compLen == 0) {
                ok = readExact(hf, out.bgra.data(), bytes);
            } else if (ok && compLen <= bytes) {
                std::vector<uint8_t> comp(compLen);
                ok = readExact(hf, comp.data(), compLen) && decompressXpress(comp.data(), compLen, out.bgra.data(), bytes);
            } else {
                ok = false;
            }
        } else {
            ok = readExact(hf, out.bgra.data(), bytes);
        }
    }
    if (ok && (isV2 || isV3)) {
        uint32_t wc = 0;
        ok = readExact(hf, &wc, 4) && wc <= 4096;
        for (uint32_t i = 0; ok && i < wc; ++i) {
            TopWinInfo w{};
            int32_t rc[4] = {};
            uint32_t cl = 0, tl = 0;
            ok = readExact(hf, &w.hwnd, 8) && readExact(hf, rc, sizeof rc) && readExact(hf, &cl, 4) && cl <= 512;
            if (ok) {
                w.rect = { rc[0], rc[1], rc[2], rc[3] };
                w.cls.resize(cl);
                ok = (cl == 0 || readExact(hf, w.cls.data(), cl)) && readExact(hf, &tl, 4) && tl <= 1024;
            }
            if (ok) {
                w.title.resize(tl);
                ok = (tl == 0 || readExact(hf, w.title.data(), tl));
            }
            if (ok) outWins.push_back(std::move(w));
        }
        if (ok) haveWins = true;
    }
    CloseHandle(hf);
    if (!ok) { out.w = out.h = 0; out.bgra.clear(); outWins.clear(); haveWins = false; }
    return ok;
}

// Copy only the cropped rectangle (cx, cy, cw, ch) from `src` into same-sized `dst` (never swallow unseen changes outside a crop).
static void patchImageRect(Image& dst, const Image& src, int cx, int cy, int cw, int ch)
{
    if (dst.w != src.w || dst.h != src.h || cw <= 0 || ch <= 0) return;
    int x0 = std::max(0, std::min(cx, dst.w));
    int y0 = std::max(0, std::min(cy, dst.h));
    int x1 = std::max(x0, std::min(cx + cw, dst.w));
    int y1 = std::max(y0, std::min(cy + ch, dst.h));
    size_t rowBytes = (size_t)(x1 - x0) * 4;
    if (rowBytes == 0) return;
    for (int y = y0; y < y1; ++y) {
        memcpy(&dst.bgra[((size_t)y * dst.w + x0) * 4], &src.bgra[((size_t)y * src.w + x0) * 4], rowBytes);
    }
}

// Update the prev baseline for an --out shot: full-window shots replace the baseline; cropped shots patch ONLY the
// visible crop into an existing same-size baseline (preserving its window list) and never create/replace a baseline on
// missing or size-mismatched cache so a later compare="prev" cannot miss changes outside the crop.
static bool updatePrevBaselineForOut(DWORD pid, HWND hwnd, const Image& cleanImg, const std::vector<TopWinInfo>& topWins,
                                     bool hasCrop, int cx, int cy, int cw, int ch)
{
    if (!hasCrop) return savePrevCache(pid, hwnd, cleanImg, topWins);
    Image prevImg;
    std::vector<TopWinInfo> prevWins;
    bool havePrevWins = false;
    if (!loadPrevCache(pid, hwnd, prevImg, prevWins, havePrevWins)) return true;
    if (prevImg.w != cleanImg.w || prevImg.h != cleanImg.h) return true;
    patchImageRect(prevImg, cleanImg, cx, cy, cw, ch);
    return savePrevCache(pid, hwnd, prevImg, prevWins);
}

static uint32_t readBe32(const uint8_t* p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

static void writeBe32(uint8_t* p, uint32_t v)
{
    p[0] = (uint8_t)((v >> 24) & 0xFF);
    p[1] = (uint8_t)((v >> 16) & 0xFF);
    p[2] = (uint8_t)((v >> 8) & 0xFF);
    p[3] = (uint8_t)(v & 0xFF);
}

static uint32_t crc32Png(const uint8_t* data, size_t len)
{
    static uint32_t tbl[256] = {};
    static bool init = false;
    if (!init) {
        for (uint32_t n = 0; n < 256; ++n) {
            uint32_t c = n;
            for (int k = 0; k < 8; ++k) c = (c & 1) ? (0xEDB88320u ^ (c >> 1)) : (c >> 1);
            tbl[n] = c;
        }
        init = true;
    }
    uint32_t c = 0xFFFFFFFFu;
    for (size_t i = 0; i < len; ++i) c = tbl[(c ^ data[i]) & 0xFFu] ^ (c >> 8);
    return c ^ 0xFFFFFFFFu;
}

static const char kPngWinsKey[] = "vcursor-wins";

static std::string serializeTopWinsText(const std::vector<TopWinInfo>& wins)
{
    std::string out;
    size_t n = std::min<size_t>(wins.size(), 4096);
    for (size_t i = 0; i < n; ++i) {
        const auto& w = wins[i];
        char hdr[128];
        snprintf(hdr, sizeof hdr, "%llX\t%ld,%ld,%ld,%ld\t",
                 (unsigned long long)w.hwnd, w.rect.left, w.rect.top, w.rect.right, w.rect.bottom);
        out += hdr;
        out += esc(w.cls);
        out += '\t';
        out += esc(w.title);
        out += '\n';
    }
    return out;
}

// Embed a standard PNG `tEXt` chunk ("vcursor-wins") right before IEND so reference PNGs carry the target's
// extra visible top-level windows without sidecar files.
static void embedPngWinsChunk(const std::wstring& path, const std::vector<TopWinInfo>& wins)
{
    HANDLE hr = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                            nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (hr == INVALID_HANDLE_VALUE) return;
    LARGE_INTEGER fsz{};
    bool okSize = GetFileSizeEx(hr, &fsz) && fsz.QuadPart >= 33 && fsz.QuadPart <= 128ll * 1024 * 1024;
    std::vector<uint8_t> data;
    if (okSize) {
        data.resize((size_t)fsz.QuadPart);
        if (!readExact(hr, data.data(), data.size())) data.clear();
    }
    CloseHandle(hr);
    static const uint8_t kSig[8] = { 0x89, 'P', 'N', 'G', '\r', '\n', 0x1A, '\n' };
    if (data.size() < 33 || memcmp(data.data(), kSig, 8) != 0) return;

    size_t off = 8;
    size_t iendOff = 0;
    while (off + 12 <= data.size()) {
        uint32_t len = readBe32(&data[off]);
        if ((size_t)len > data.size() - off - 12) return;
        if (memcmp(&data[off + 4], "IEND", 4) == 0) { iendOff = off; break; }
        off += 12 + (size_t)len;
    }
    if (!iendOff) return;

    std::string payload = serializeTopWinsText(wins);
    std::vector<uint8_t> chunkData;
    chunkData.reserve(sizeof(kPngWinsKey) + payload.size());
    chunkData.insert(chunkData.end(), kPngWinsKey, kPngWinsKey + sizeof(kPngWinsKey));   // includes NUL separator
    chunkData.insert(chunkData.end(), payload.begin(), payload.end());

    std::vector<uint8_t> chunk(12 + chunkData.size());
    writeBe32(&chunk[0], (uint32_t)chunkData.size());
    memcpy(&chunk[4], "tEXt", 4);
    memcpy(&chunk[8], chunkData.data(), chunkData.size());
    uint32_t crc = crc32Png(&chunk[4], 4 + chunkData.size());
    writeBe32(&chunk[8 + chunkData.size()], crc);

    HANDLE hw = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (hw == INVALID_HANDLE_VALUE) return;
    writeExact(hw, data.data(), iendOff);
    writeExact(hw, chunk.data(), chunk.size());
    writeExact(hw, data.data() + iendOff, data.size() - iendOff);
    CloseHandle(hw);
}

static void readPngWinsChunk(const std::wstring& path, std::vector<TopWinInfo>& outWins, bool& haveWins)
{
    outWins.clear();
    haveWins = false;
    HANDLE hr = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                            nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (hr == INVALID_HANDLE_VALUE) return;
    LARGE_INTEGER fsz{};
    bool okSize = GetFileSizeEx(hr, &fsz) && fsz.QuadPart >= 33 && fsz.QuadPart <= 128ll * 1024 * 1024;
    std::vector<uint8_t> data;
    if (okSize) {
        data.resize((size_t)fsz.QuadPart);
        if (!readExact(hr, data.data(), data.size())) data.clear();
    }
    CloseHandle(hr);
    static const uint8_t kSig[8] = { 0x89, 'P', 'N', 'G', '\r', '\n', 0x1A, '\n' };
    if (data.size() < 33 || memcmp(data.data(), kSig, 8) != 0) return;

    const size_t keyWithNul = sizeof(kPngWinsKey);   // includes '\0'
    size_t off = 8;
    while (off + 12 <= data.size()) {
        uint32_t len = readBe32(&data[off]);
        if ((size_t)len > data.size() - off - 12) return;
        if (memcmp(&data[off + 4], "tEXt", 4) == 0 && len >= keyWithNul &&
            memcmp(&data[off + 8], kPngWinsKey, keyWithNul) == 0) {
            std::string body((const char*)&data[off + 8 + keyWithNul], len - keyWithNul);
            size_t pos = 0;
            while (pos < body.size() && outWins.size() < 4096) {
                size_t nl = body.find('\n', pos);
                std::string ln = body.substr(pos, nl == std::string::npos ? std::string::npos : nl - pos);
                pos = (nl == std::string::npos) ? body.size() : nl + 1;
                if (ln.empty()) continue;
                size_t t1 = ln.find('\t');
                size_t t2 = (t1 == std::string::npos) ? std::string::npos : ln.find('\t', t1 + 1);
                size_t t3 = (t2 == std::string::npos) ? std::string::npos : ln.find('\t', t2 + 1);
                if (t1 == std::string::npos || t2 == std::string::npos || t3 == std::string::npos) continue;
                TopWinInfo wi{};
                wi.hwnd = strtoull(ln.substr(0, t1).c_str(), nullptr, 16);
                long l = 0, t = 0, r = 0, b = 0;
                if (sscanf(ln.substr(t1 + 1, t2 - t1 - 1).c_str(), "%ld,%ld,%ld,%ld", &l, &t, &r, &b) != 4) continue;
                wi.rect = { l, t, r, b };
                wi.cls = unesc(ln.substr(t2 + 1, t3 - t2 - 1));
                wi.title = unesc(ln.substr(t3 + 1));
                outWins.push_back(std::move(wi));
            }
            haveWins = true;
            return;
        }
        if (memcmp(&data[off + 4], "IEND", 4) == 0) break;
        off += 12 + (size_t)len;
    }
}

static bool loadPngImage(const std::wstring& path, Image& out, std::string& err)
{
    Gdiplus::Bitmap bmp(path.c_str());
    if (bmp.GetLastStatus() != Gdiplus::Ok) { err = "cannot open reference image " + narrow(path); return false; }
    int w = (int)bmp.GetWidth(), h = (int)bmp.GetHeight();
    if (w <= 0 || h <= 0) { err = "empty reference image " + narrow(path); return false; }
    Gdiplus::Rect rc(0, 0, w, h);
    Gdiplus::BitmapData bd{};
    if (bmp.LockBits(&rc, Gdiplus::ImageLockModeRead, PixelFormat32bppARGB, &bd) != Gdiplus::Ok) {
        err = "cannot read pixels of " + narrow(path);
        return false;
    }
    out.w = w; out.h = h;
    out.bgra.resize((size_t)w * h * 4);
    for (int y = 0; y < h; ++y) {
        const uint8_t* src = (const uint8_t*)bd.Scan0 + (ptrdiff_t)y * bd.Stride;
        uint8_t* dst = &out.bgra[(size_t)y * w * 4];
        memcpy(dst, src, (size_t)w * 4);
        for (int x = 0; x < w; ++x) dst[x * 4 + 3] = 255;
    }
    bmp.UnlockBits(&bd);
    return true;
}

struct DiffRegion {
    int x = 0, y = 0, w = 0, h = 0;
    uint64_t changedPx = 0;
    uint64_t sumDiff = 0;
    int maxDiff = 0;
    uint64_t boxArea = 0; // non-zero when mapped from scaled comparison back to full-window pixels (preserves compared-pixel denominator)
};

struct DiffResult {
    uint64_t totalChanged = 0;
    uint64_t comparedPx = 0;
    uint64_t ignoredPx = 0;
    uint64_t totalSum = 0;
    int globalMax = 0;
    std::vector<DiffRegion> regions;
};

static DiffResult computeDiff(const Image& ref, const Image& cur, int bx, int by, int bw, int bh,
                              int refOffX, int refOffY, int tol, const std::vector<RectBox>& ignore)
{
    DiffResult res;
    if (bw <= 0 || bh <= 0) return res;
    const int kCell = 16;
    const int gw = (bw + kCell - 1) / kCell;
    const int gh = (bh + kCell - 1) / kCell;
    struct Cell {
        bool active = false;
        int minX = 0, minY = 0, maxX = 0, maxY = 0;
        uint64_t changed = 0, sum = 0;
        int maxD = 0;
    };
    std::vector<Cell> grid((size_t)gw * gh);
    std::vector<std::pair<int, int>> rowIgnores;
    rowIgnores.reserve(ignore.size());

    for (int ry = 0; ry < bh; ++ry) {
        const int wy = by + ry;
        rowIgnores.clear();
        for (const auto& ig : ignore) {
            if (wy >= ig.y && wy < ig.y + ig.h)
                rowIgnores.push_back({ ig.x, ig.x + ig.w });
        }
        const uint8_t* pCurRow = &cur.bgra[((size_t)wy * cur.w + bx) * 4];
        const uint8_t* pRefRow = &ref.bgra[((size_t)(refOffY + ry) * ref.w + refOffX) * 4];
        const int gy = ry / kCell;
        for (int rx = 0; rx < bw; ++rx) {
            const int wx = bx + rx;
            if (!rowIgnores.empty()) {
                bool skip = false;
                for (const auto& span : rowIgnores) {
                    if (wx >= span.first && wx < span.second) { skip = true; break; }
                }
                if (skip) { ++res.ignoredPx; continue; }
            }
            ++res.comparedPx;
            const uint8_t* pc = pCurRow + (size_t)rx * 4;
            const uint8_t* pr = pRefRow + (size_t)rx * 4;
            int db = abs((int)pc[0] - (int)pr[0]);
            int dg = abs((int)pc[1] - (int)pr[1]);
            int dr = abs((int)pc[2] - (int)pr[2]);
            int d = std::max(db, std::max(dg, dr));
            if (d > res.globalMax) res.globalMax = d;
            if (d > tol) {
                ++res.totalChanged;
                res.totalSum += (uint64_t)d;
                Cell& cell = grid[(size_t)gy * gw + (rx / kCell)];
                if (!cell.active) {
                    cell.active = true;
                    cell.minX = cell.maxX = wx;
                    cell.minY = cell.maxY = wy;
                } else {
                    if (wx < cell.minX) cell.minX = wx;
                    if (wx > cell.maxX) cell.maxX = wx;
                    if (wy < cell.minY) cell.minY = wy;
                    if (wy > cell.maxY) cell.maxY = wy;
                }
                ++cell.changed;
                cell.sum += (uint64_t)d;
                if (d > cell.maxD) cell.maxD = d;
            }
        }
    }

    if (res.totalChanged == 0) return res;

    std::vector<uint8_t> vis((size_t)gw * gh, 0);
    std::queue<std::pair<int, int>> q;
    for (int gy = 0; gy < gh; ++gy) {
        for (int gx = 0; gx < gw; ++gx) {
            size_t idx = (size_t)gy * gw + gx;
            if (!grid[idx].active || vis[idx]) continue;
            vis[idx] = 1;
            q.push({ gx, gy });
            int minX = grid[idx].minX, minY = grid[idx].minY, maxX = grid[idx].maxX, maxY = grid[idx].maxY;
            uint64_t cPx = 0, cSum = 0;
            int cMax = 0;
            while (!q.empty()) {
                auto [cx, cy] = q.front(); q.pop();
                const Cell& c = grid[(size_t)cy * gw + cx];
                if (c.minX < minX) minX = c.minX;
                if (c.minY < minY) minY = c.minY;
                if (c.maxX > maxX) maxX = c.maxX;
                if (c.maxY > maxY) maxY = c.maxY;
                cPx += c.changed;
                cSum += c.sum;
                if (c.maxD > cMax) cMax = c.maxD;
                for (int dy = -1; dy <= 1; ++dy) {
                    for (int dx = -1; dx <= 1; ++dx) {
                        if (dx == 0 && dy == 0) continue;
                        int nx = cx + dx, ny = cy + dy;
                        if (nx < 0 || nx >= gw || ny < 0 || ny >= gh) continue;
                        size_t ni = (size_t)ny * gw + nx;
                        if (grid[ni].active && !vis[ni]) { vis[ni] = 1; q.push({ nx, ny }); }
                    }
                }
            }
            res.regions.push_back(DiffRegion{ minX, minY, maxX - minX + 1, maxY - minY + 1, cPx, cSum, cMax });
        }
    }
    std::sort(res.regions.begin(), res.regions.end(), [](const DiffRegion& a, const DiffRegion& b) {
        if (a.changedPx != b.changedPx) return a.changedPx > b.changedPx;
        if (a.y != b.y) return a.y < b.y;
        return a.x < b.x;
    });
    return res;
}

static void formatDiffText(const DiffResult& dr, int tol, int winAdded, int winRemoved,
                           std::string& header, std::string& details, int openWinsUnchecked = 0)
{
    const bool winDiff = (winAdded > 0 || winRemoved > 0);
    const bool winChanged = (winDiff || openWinsUnchecked > 0);
    char hb[320];
    if (dr.totalChanged == 0 && !winChanged) {
        snprintf(hb, sizeof hb, "compare=unchanged changed_px=0/%llu (0.00%%) max_diff=%d tol=%d",
                 (unsigned long long)dr.comparedPx, dr.globalMax, tol);
        header = hb;
        if (dr.ignoredPx > 0) header += " ignored_px=" + std::to_string(dr.ignoredPx);
        details.clear();
        return;
    }

    double pct = dr.comparedPx ? (100.0 * (double)dr.totalChanged / (double)dr.comparedPx) : 0.0;
    if (dr.totalChanged > 0) {
        double mean = (double)dr.totalSum / (double)dr.totalChanged;
        snprintf(hb, sizeof hb, "compare=changed changed_px=%llu/%llu (%.2f%%) max_diff=%d mean_diff=%.1f tol=%d regions=%zu",
                 (unsigned long long)dr.totalChanged, (unsigned long long)dr.comparedPx, pct, dr.globalMax, mean, tol, dr.regions.size());
    } else {
        snprintf(hb, sizeof hb, "compare=changed changed_px=0/%llu (0.00%%) max_diff=%d tol=%d regions=0",
                 (unsigned long long)dr.comparedPx, dr.globalMax, tol);
    }
    header = hb;
    if (dr.ignoredPx > 0) header += " ignored_px=" + std::to_string(dr.ignoredPx);
    if (winDiff) header += " windows=+" + std::to_string(winAdded) + "/-" + std::to_string(winRemoved);
    else if (openWinsUnchecked > 0) header += " open_windows=" + std::to_string(openWinsUnchecked);

    const size_t kMaxList = 12;
    size_t show = std::min(dr.regions.size(), kMaxList);
    details.clear();
    for (size_t i = 0; i < show; ++i) {
        const auto& r = dr.regions[i];
        uint64_t area = r.boxArea ? r.boxArea : (uint64_t)r.w * r.h;
        double rpct = area ? (100.0 * (double)r.changedPx / (double)area) : 0.0;
        double rmean = r.changedPx ? ((double)r.sumDiff / (double)r.changedPx) : 0.0;
        char rb[256];
        snprintf(rb, sizeof rb, "\n  region[%zu] box=%d,%d,%d,%d changed_px=%llu/%llu (%.1f%%) mean_diff=%.1f max_diff=%d",
                 i, r.x, r.y, r.w, r.h, (unsigned long long)r.changedPx, (unsigned long long)area, rpct, rmean, r.maxDiff);
        details += rb;
    }
    if (dr.regions.size() > kMaxList)
        details += "\n  ... (+" + std::to_string(dr.regions.size() - kMaxList) + " smaller regions)";
}

static void diffTopWindows(const std::vector<TopWinInfo>& prevWins, const std::vector<TopWinInfo>& curWins,
                           const std::set<uint64_t>& compositedHwnds,
                           int& addedCount, int& removedCount, std::string& winDetails)
{
    addedCount = removedCount = 0;
    winDetails.clear();
    std::set<uint64_t> prevSet, curSet;
    for (const auto& w : prevWins) prevSet.insert(w.hwnd);
    for (const auto& w : curWins) curSet.insert(w.hwnd);
    for (const auto& w : curWins) {
        if (prevSet.count(w.hwnd)) continue;
        ++addedCount;
        char wb[512];
        snprintf(wb, sizeof wb, "\n  window+ 0x%llX class=%s rect=%ld,%ld,%ld,%ld composited=%d title=\"%s\"",
                 (unsigned long long)w.hwnd, w.cls.c_str(), w.rect.left, w.rect.top, w.rect.right, w.rect.bottom,
                 compositedHwnds.count(w.hwnd) ? 1 : 0, cleanTitle(w.title).c_str());
        winDetails += wb;
    }
    for (const auto& w : prevWins) {
        if (curSet.count(w.hwnd)) continue;
        ++removedCount;
        char wb[512];
        snprintf(wb, sizeof wb, "\n  window- 0x%llX class=%s rect=%ld,%ld,%ld,%ld title=\"%s\"",
                 (unsigned long long)w.hwnd, w.cls.c_str(), w.rect.left, w.rect.top, w.rect.right, w.rect.bottom,
                 cleanTitle(w.title).c_str());
        winDetails += wb;
    }
}

static std::string formatStillBoxes(const std::vector<DiffRegion>& regs, bool winsChanged, bool uiBusy = false)
{
    std::string s;
    const size_t kMaxStill = 6;
    size_t show = std::min(regs.size(), kMaxStill);
    for (size_t i = 0; i < show; ++i) {
        const auto& r = regs[i];
        if (!s.empty()) s += ";";
        s += std::to_string(r.x) + "," + std::to_string(r.y) + "," + std::to_string(r.w) + "," + std::to_string(r.h);
    }
    if (regs.size() > kMaxStill) s += ";+" + std::to_string(regs.size() - kMaxStill);
    if (winsChanged) {
        if (!s.empty()) s += ";";
        s += "windows";
    }
    if (uiBusy) {
        if (!s.empty()) s += ";";
        s += "ui-busy";
    }
    if (s.empty()) s = "settling";
    return s;
}

// Map scaled diff regions back to full-window shot pixels, clamped to [clampX, clampX+clampW) x [clampY, clampY+clampH).
static void mapScaledRegionsToWindow(DiffResult& dr, int originX, int originY, int spanW, int spanH,
                                     int scaledW, int scaledH, int clampX, int clampY, int clampW, int clampH)
{
    if (scaledW <= 0 || scaledH <= 0 || spanW <= 0 || spanH <= 0) return;
    const double invX = (double)spanW / (double)scaledW;
    const double invY = (double)spanH / (double)scaledH;
    for (auto& r : dr.regions) {
        r.boxArea = (uint64_t)r.w * r.h;
        int wx1 = originX + (int)std::floor(r.x * invX);
        int wy1 = originY + (int)std::floor(r.y * invY);
        int wx2 = originX + (int)std::ceil((r.x + r.w) * invX);
        int wy2 = originY + (int)std::ceil((r.y + r.h) * invY);
        wx1 = std::max(clampX, std::min(wx1, clampX + clampW - 1));
        wy1 = std::max(clampY, std::min(wy1, clampY + clampH - 1));
        wx2 = std::max(wx1 + 1, std::min(wx2, clampX + clampW));
        wy2 = std::max(wy1 + 1, std::min(wy2, clampY + clampH));
        r.x = wx1; r.y = wy1; r.w = wx2 - wx1; r.h = wy2 - wy1;
    }
}

static std::vector<RectBox> scaleIgnoreBoxes(const std::vector<RectBox>& ignore, int originX, int originY,
                                             int spanW, int spanH, int scaledW, int scaledH)
{
    std::vector<RectBox> out;
    if (spanW <= 0 || spanH <= 0 || scaledW <= 0 || scaledH <= 0) return out;
    const double sx = (double)scaledW / (double)spanW;
    const double sy = (double)scaledH / (double)spanH;
    for (const auto& ig : ignore) {
        int sx1 = std::max(0, (int)std::floor((ig.x - originX) * sx));
        int sy1 = std::max(0, (int)std::floor((ig.y - originY) * sy));
        int sx2 = std::min(scaledW, (int)std::ceil((ig.x + ig.w - originX) * sx));
        int sy2 = std::min(scaledH, (int)std::ceil((ig.y + ig.h - originY) * sy));
        if (sx2 > sx1 && sy2 > sy1) out.push_back(RectBox{ sx1, sy1, sx2 - sx1, sy2 - sy1 });
    }
    return out;
}

static bool resizeImage(const Image& src, int cx, int cy, int cw, int ch, int sw, int sh, Image& dst)
{
    Gdiplus::Bitmap sb(src.w, src.h, src.w * 4, PixelFormat32bppARGB, const_cast<uint8_t*>(src.bgra.data()));
    Gdiplus::Bitmap tb(sw, sh, PixelFormat32bppARGB);
    Gdiplus::Graphics g(&tb);
    g.SetInterpolationMode(Gdiplus::InterpolationModeHighQualityBicubic);
    g.SetPixelOffsetMode(Gdiplus::PixelOffsetModeHalf);
    g.DrawImage(&sb, Gdiplus::Rect(0, 0, sw, sh), cx, cy, cw, ch, Gdiplus::UnitPixel);
    Gdiplus::Rect rc(0, 0, sw, sh);
    Gdiplus::BitmapData bd{};
    if (tb.LockBits(&rc, Gdiplus::ImageLockModeRead, PixelFormat32bppARGB, &bd) != Gdiplus::Ok) return false;
    dst.w = sw; dst.h = sh;
    dst.bgra.resize((size_t)sw * sh * 4);
    for (int y = 0; y < sh; ++y) {
        const uint8_t* srow = (const uint8_t*)bd.Scan0 + (ptrdiff_t)y * bd.Stride;
        uint8_t* drow = &dst.bgra[(size_t)y * sw * 4];
        memcpy(drow, srow, (size_t)sw * 4);
        for (int x = 0; x < sw; ++x) drow[x * 4 + 3] = 255;
    }
    tb.UnlockBits(&bd);
    return true;
}

// Composite visible popups above `hwnd` onto a copy of `baseImg` and enumerate all visible top-level windows of `pid`.
static void compositePopupsAndEnumWins(const Image& baseImg, HWND hwnd, DWORD pid, const RECT& frame,
                                       Image& outImg, std::set<uint64_t>& compositedHwnds,
                                       std::vector<HWND>& compositedOrder, std::vector<TopWinInfo>& topWins)
{
    outImg = baseImg;
    compositedHwnds.clear();
    compositedOrder.clear();
    Gdiplus::Bitmap bmp(outImg.w, outImg.h, outImg.w * 4, PixelFormat32bppARGB, outImg.bgra.data());
    PopCtx pc{ pid, hwnd, frame, {} };
    EnumWindows(enumPopups, (LPARAM)&pc);
    Gdiplus::Graphics g(&bmp);
    for (HWND p : pc.v) {
        Image pi; std::string e;
        RECT r;
        if (!capturePrintWindow(p, pi, e) || !GetWindowRect(p, &r)) continue;
        Gdiplus::Bitmap pb(pi.w, pi.h, pi.w * 4, PixelFormat32bppARGB, pi.bgra.data());
        g.DrawImage(&pb, (int)(r.left - frame.left), (int)(r.top - frame.top));
        compositedHwnds.insert((uint64_t)(uintptr_t)p);
        compositedOrder.push_back(p);
    }
    topWins = enumProcessTopWindows(pid, hwnd);
}

static const int kDefaultSettleMs = 1500;
static const int kSettleIntervalMs = 150;
static const int kSettleQuietMs = 300;   // matches wait-idle's quiet period (2 x 150 ms intervals)
static const int kMaxSettleMs = 30000;

// The idle barrier (same barrier as wait-idle in main.cpp):
//   1. When attached, DLL `sync` posts a marker to EVERY own GUI thread in FIFO posted order, so it does not return
//      until every previously posted click/key/menu has been retrieved and its handler finished.
//   2. `probeUi` sends WM_NULL to every own GUI thread of `pid`; >100 ms or timeout marks the UI busy.
// Returns true if the barrier timed out (sync timeout or probeUi < 0).
static bool checkUiIdleBarrier(DWORD pid, bool isAttached, int budgetMs, bool& busy)
{
    busy = false;
    bool timedOut = false;
    int cl = std::max(50, budgetMs);
    if (isAttached) {
        std::string r;
        int syncTo = std::max(100, std::min(cl, 5000));
        DWORD pipeTo = (DWORD)std::max(500, std::min(syncTo + 1000, 8000));
        if (pipeCall(pid, "sync timeout=" + std::to_string(syncTo), r, pipeTo)) {
            if (r.rfind("ok", 0) == 0) {
                auto kv = parseKv(r);
                if (atoi(kv["ms"].c_str()) > 100) busy = true;
            } else if (r.find("timeout") != std::string::npos) {
                busy = true;
                timedOut = true;
            }
        }
    }
    double p = probeUi(pid, std::min(250, cl));
    if (p < 0) { busy = true; timedOut = true; }
    else if (p > 100.0) busy = true;
    return timedOut;
}

bool shotWindow(HWND hwnd, DWORD pid, const ShotOpts& opts, std::string& info)
{
    int cropModes = (!opts.crop.empty() ? 1 : 0) + (!opts.aroundCursor.empty() ? 1 : 0) + (opts.changedCrop ? 1 : 0);
    if (cropModes > 1) {
        info = "give at most one of --region, --around-cursor, or --changed";
        return false;
    }
    if (opts.changedCrop && !opts.compare.empty()) {
        info = "cannot combine --changed and --compare";
        return false;
    }
    if (opts.changedMargin < 0 || opts.changedMargin > 4096) {
        info = "bad --changed margin (must be 0..4096)";
        return false;
    }
    if (opts.tolerance < 0 || opts.tolerance > 255) {
        info = "bad --tolerance (must be 0..255)";
        return false;
    }
    if (opts.settleMs > kMaxSettleMs) {
        info = "bad --settle (must be 0.." + std::to_string(kMaxSettleMs) + " ms)";
        return false;
    }
    if (opts.outPng.empty() && opts.compare.empty()) {
        info = "shot needs --out file.png (or --compare prev|<path>)";
        return false;
    }
    int acW = 0, acH = 0;
    if (!opts.aroundCursor.empty() && !parseWxH(opts.aroundCursor, acW, acH)) {
        info = "bad --around-cursor '" + opts.aroundCursor + "' (expected WxH, e.g. 400x300)";
        return false;
    }

    const int settleMs = (opts.settleMs >= 0) ? opts.settleMs : ((!opts.compare.empty() || opts.changedCrop) ? kDefaultSettleMs : 0);

    // default to cursor-free when comparing (as prev already does) unless caller explicitly requested --cursor.
    const bool drawCursor = opts.cursorExplicit ? opts.withCursor : opts.compare.empty();

    // Query virtual cursor status once up front if needed for settle barrier, cursor overlay, or --around-cursor.
    std::map<std::string, std::string> stKv;
    bool haveActive = false;
    bool isAttached = false;
    if ((settleMs > 0 || drawCursor || !opts.aroundCursor.empty()) && pipeExists(pid)) {
        std::string reply;
        if (pipeCall(pid, "status", reply, 3000)) {
            stKv = parseKv(reply);
            haveActive = (stKv["active"] == "1");
            isAttached = (stKv["state"] == "attached");
        }
    }

    // before Frame 0, wait for every GUI thread to drain previously posted clicks/keys/menus (DLL `sync`
    // posted-order barrier when attached) + all-thread UI responsiveness probe (`probeUi`). Unlike SendMessageTimeout(WM_NULL)
    // alone, `sync` cannot jump ahead of posted input and covers every GUI thread of the target.
    ULONGLONG barrierMs = 0;
    bool preBarrierTimedOut = false;
    if (settleMs > 0) {
        ULONGLONG bt0 = GetTickCount64();
        bool preBusy = false;
        preBarrierTimedOut = checkUiIdleBarrier(pid, isAttached, settleMs, preBusy);
        barrierMs = GetTickCount64() - bt0;
    }

    Gdiplus::GdiplusStartupInput gin;
    ULONG_PTR tok = 0;
    Gdiplus::GdiplusStartup(&tok, &gin, nullptr);
    bool ok = false;
    std::string refuse;
    {
        WgcSession ws;
        bool usePrint = false;
        const char* method = "wgc";
        std::string err1, err2;
        Image baseImg;
        if (ws.start(hwnd, err1)) {
            if (!ws.next(baseImg, 4000, err1)) {
                if (err1.empty()) err1 = "WGC delivered no frame (window minimised or cloaked?)";
                ws.close();
                usePrint = true;
            }
        } else {
            usePrint = true;
        }
        if (usePrint) {
            method = "printwindow";
            if (!capturePrintWindow(hwnd, baseImg, err2)) {
                info = err1 + "; " + err2;
                Gdiplus::GdiplusShutdown(tok);
                return false;
            }
            cropToFrame(hwnd, baseImg);
        }

        // Helper to resolve explicit --region or --around-cursor against a frame size
        auto resolveFixedCrop = [&](int w, int h, const RECT& fr, int& rx, int& ry, int& rw, int& rh, std::string& note) -> bool {
            rx = 0; ry = 0; rw = w; rh = h;
            if (!opts.crop.empty()) {
                int a, b, c, d;
                if (sscanf(opts.crop.c_str(), "%d,%d,%d,%d", &a, &b, &c, &d) == 4) {
                    rx = std::max(0, std::min(a, w - 1)); ry = std::max(0, std::min(b, h - 1));
                    rw = std::max(1, std::min(c, w - rx)); rh = std::max(1, std::min(d, h - ry));
                    note += " region=" + std::to_string(rx) + "," + std::to_string(ry) + "," + std::to_string(rw) + "," + std::to_string(rh);
                    return true;
                }
            } else if (!opts.aroundCursor.empty()) {
                int px = w / 2, py = h / 2;
                if (haveActive) {
                    px = std::max(0, std::min(atoi(stKv["x"].c_str()) - (int)fr.left, w - 1));
                    py = std::max(0, std::min(atoi(stKv["y"].c_str()) - (int)fr.top, h - 1));
                }
                rw = std::max(1, std::min(acW, w));
                rh = std::max(1, std::min(acH, h));
                rx = std::max(0, std::min(px - rw / 2, w - rw));
                ry = std::max(0, std::min(py - rh / 2, h - rh));
                note += " region=" + std::to_string(rx) + "," + std::to_string(ry) + "," + std::to_string(rw) + "," + std::to_string(rh);
                if (!haveActive) note += " around-cursor=center(not-attached)";
                return true;
            }
            return false;
        };

        RECT frame = frameRect(hwnd);
        Image cleanImg;
        std::set<uint64_t> compositedHwnds;
        std::vector<HWND> compositedOrder;
        std::vector<TopWinInfo> topWins;
        compositePopupsAndEnumWins(baseImg, hwnd, pid, frame, cleanImg, compositedHwnds, compositedOrder, topWins);

        // Optional settle loop: require continuous quiet (2 x 150 ms = 300 ms, matching wait-idle, or 1 interval when settleMs < 300)
        // with matching pixels (respecting tolerance/ignore), unchanged top-level window set, AND idle GUI threads (sync + probeUi).
        std::string settleNote;
        if (settleMs > 0) {
            const int minInterval = std::min(kSettleIntervalMs, std::max(1, settleMs));
            const int requiredQuietIntervals = (settleMs >= kSettleQuietMs) ? (kSettleQuietMs / kSettleIntervalMs) : 1;
            const int remBudget = (int)std::max<long long>(0, (long long)settleMs - (long long)barrierMs);
            if (preBarrierTimedOut || remBudget < minInterval) {
                settleNote = " settle=timeout(" + std::to_string(barrierMs) + "ms,1f) still_changing=" +
                             formatStillBoxes({}, false, true);
            } else {
                const ULONGLONG loopT0 = GetTickCount64();
                const ULONGLONG deadline = loopT0 + (ULONGLONG)remBudget;
                int frames = 1;
                int quietStreak = 0;
                Image prevClean = cleanImg;
                std::vector<TopWinInfo> prevFrameWins = topWins;
                bool prevPopEmpty = compositedHwnds.empty();
                DiffResult lastDiff;
                bool lastWinsSame = true;
                bool lastUiBusy = false;

                for (;;) {
                    ULONGLONG now = GetTickCount64();
                    int left = now >= deadline ? 0 : (int)(deadline - now);
                    int stepWait = (frames == 1) ? minInterval : std::min(kSettleIntervalMs, left);
                    if (frames > 1 && stepWait < minInterval) {
                        // Less than a full settle interval remains before deadline: a truncated tail wait cannot prove stillness.
                        ULONGLONG elapsed = barrierMs + (now - loopT0);
                        settleNote = " settle=timeout(" + std::to_string(elapsed) + "ms," + std::to_string(frames) + "f) still_changing=" +
                                     formatStillBoxes(lastDiff.regions, !lastWinsSame, lastUiBusy);
                        break;
                    }
                    bool gotNew = false;
                    if (!usePrint) {
                        std::string wErr;
                        if (!ws.drainFor(baseImg, stepWait, gotNew, wErr)) {
                            ws.close();
                            usePrint = true;
                            method = "printwindow";
                            std::string pErr;
                            if (capturePrintWindow(hwnd, baseImg, pErr)) { cropToFrame(hwnd, baseImg); gotNew = true; }
                        }
                    } else {
                        Sleep((DWORD)stepWait);
                        std::string pErr;
                        if (capturePrintWindow(hwnd, baseImg, pErr)) { cropToFrame(hwnd, baseImg); gotNew = true; }
                    }
                    ++frames;
                    frame = frameRect(hwnd);
                    compositePopupsAndEnumWins(baseImg, hwnd, pid, frame, cleanImg, compositedHwnds, compositedOrder, topWins);

                    ULONGLONG afterCap = GetTickCount64();
                    int uiBudget = (afterCap >= deadline) ? 100 : std::min(250, std::max(100, (int)(deadline - afterCap)));
                    bool uiBusy = false;
                    checkUiIdleBarrier(pid, isAttached, uiBudget, uiBusy);

                    bool winsSame = sameTopWinSet(prevFrameWins, topWins);
                    bool framesMatched = false;
                    DiffResult sd;
                    if (!gotNew && compositedHwnds.empty() && prevPopEmpty && winsSame &&
                        cleanImg.w == prevClean.w && cleanImg.h == prevClean.h) {
                        framesMatched = true;
                    } else if (cleanImg.w == prevClean.w && cleanImg.h == prevClean.h) {
                        int sbx = 0, sby = 0, sbw = cleanImg.w, sbh = cleanImg.h;
                        std::string dummyNote;
                        resolveFixedCrop(cleanImg.w, cleanImg.h, frame, sbx, sby, sbw, sbh, dummyNote);
                        sd = computeDiff(prevClean, cleanImg, sbx, sby, sbw, sbh, sbx, sby, opts.tolerance, opts.ignore);
                        framesMatched = (sd.totalChanged == 0 && winsSame);
                    } else {
                        // Window resized between frames
                        sd.regions.push_back(DiffRegion{ 0, 0, cleanImg.w, cleanImg.h, (uint64_t)cleanImg.w * cleanImg.h, 0, 255 });
                        framesMatched = false;
                    }

                    ULONGLONG elapsed = barrierMs + (GetTickCount64() - loopT0);
                    if (framesMatched && !uiBusy) {
                        ++quietStreak;
                        if (quietStreak >= requiredQuietIntervals) {
                            settleNote = " settle=settled(" + std::to_string(elapsed) + "ms," + std::to_string(frames) + "f)";
                            break;
                        }
                    } else {
                        quietStreak = 0;
                        lastDiff = sd;
                        lastWinsSame = winsSame;
                        lastUiBusy = uiBusy;
                    }
                    if (GetTickCount64() >= deadline) {
                        settleNote = " settle=timeout(" + std::to_string(elapsed) + "ms," + std::to_string(frames) + "f) still_changing=" +
                                     formatStillBoxes(framesMatched ? lastDiff.regions : sd.regions,
                                                      framesMatched ? !lastWinsSame : !winsSame,
                                                      framesMatched ? (lastUiBusy || uiBusy) : uiBusy);
                        break;
                    }
                    prevClean = cleanImg;
                    prevFrameWins = topWins;
                    prevPopEmpty = compositedHwnds.empty();
                }
            }
        }
        ws.close();

        // Working copy for optional virtual cursor drawing and PNG output
        Image img = cleanImg;
        Gdiplus::Bitmap bmp(img.w, img.h, img.w * 4, PixelFormat32bppARGB, img.bgra.data());
        std::string cursorNote;
        // Normal (non-compare, non-changed) shots keep +window:<dec> for backward compatibility; compare/changed report windows once via window+/window-/window=.
        if (opts.compare.empty() && !opts.changedCrop) {
            for (HWND p : compositedOrder)
                cursorNote += " +window:" + std::to_string((unsigned long long)(uintptr_t)p);
        }

        int cx = 0, cy = 0, cw = img.w, ch = img.h;
        std::string zoomNote;
        bool hasCrop = resolveFixedCrop(img.w, img.h, frame, cx, cy, cw, ch, zoomNote);

        if (drawCursor && haveActive) {
            Gdiplus::Graphics g(&bmp);
            Sprite sp;
            sp.name = widen(unesc(stKv["name"]));
            sp.rgb = (unsigned)strtoul(stKv["color"].c_str(), nullptr, 16);
            sp.pressed = (atoi(stKv["btn"].c_str()) & (MK_LBUTTON | MK_RBUTTON | MK_MBUTTON)) != 0;
            float tx = (float)(atoi(stKv["x"].c_str()) - frame.left), ty = (float)(atoi(stKv["y"].c_str()) - frame.top);
            drawSprite(g, tx, ty, sp);
            cursorNote += " cursor=" + std::to_string((int)tx) + "," + std::to_string((int)ty);
        }

        double sc = opts.scale > 0 ? opts.scale : 1.0;

        // Optional --changed crop mode: diff against prev baseline, crop to changed bbox + margin, or fall back to 0.5x full window.
        std::string changedNote, extraDetails;
        if (opts.changedCrop) {
            Image prevImg;
            std::vector<TopWinInfo> prevWins;
            bool havePrevWins = false;
            bool havePrev = loadPrevCache(pid, hwnd, prevImg, prevWins, havePrevWins);
            if (!havePrev) {
                sc = 0.5;
                changedNote = " changed=fallback(no-prev)";
            } else if (prevImg.w != cleanImg.w || prevImg.h != cleanImg.h) {
                sc = 0.5;
                changedNote = " changed=fallback(size-mismatch)";
            } else {
                int winAdd = 0, winRem = 0;
                std::string winDet;
                if (havePrevWins) diffTopWindows(prevWins, topWins, compositedHwnds, winAdd, winRem, winDet);
                if (winAdd || winRem) {
                    changedNote += " windows=+" + std::to_string(winAdd) + "/-" + std::to_string(winRem);
                    extraDetails += winDet;
                }
                DiffResult dr = computeDiff(prevImg, cleanImg, 0, 0, cleanImg.w, cleanImg.h, 0, 0, opts.tolerance, opts.ignore);
                if (dr.totalChanged == 0) {
                    sc = 0.5;
                    changedNote = " changed=fallback(unchanged)" + changedNote;
                } else {
                    int minX = cleanImg.w, minY = cleanImg.h, maxX = 0, maxY = 0;
                    uint64_t regAreaSum = 0;
                    for (const auto& r : dr.regions) {
                        minX = std::min(minX, r.x);
                        minY = std::min(minY, r.y);
                        maxX = std::max(maxX, r.x + r.w);
                        maxY = std::max(maxY, r.y + r.h);
                        regAreaSum += (uint64_t)r.w * r.h;
                    }
                    int bx = std::max(0, minX - opts.changedMargin);
                    int by = std::max(0, minY - opts.changedMargin);
                    int bx2 = std::min(cleanImg.w, maxX + opts.changedMargin);
                    int by2 = std::min(cleanImg.h, maxY + opts.changedMargin);
                    int bw = std::max(1, bx2 - bx), bh = std::max(1, by2 - by);
                    uint64_t winArea = (uint64_t)cleanImg.w * cleanImg.h;
                    uint64_t cropArea = (uint64_t)bw * bh;
                    double cov = winArea ? (double)cropArea / (double)winArea : 1.0;
                    double fill = cropArea ? (double)std::min(regAreaSum, cropArea) / (double)cropArea : 1.0;
                    bool tooLarge = (cov > 0.50);
                    bool tooScattered = (dr.regions.size() >= 2 && cov > 0.30 && fill < 0.25);
                    char cb[160];
                    if (tooLarge || tooScattered) {
                        sc = 0.5;
                        snprintf(cb, sizeof cb, " changed=fallback(%s,bbox=%dx%d,%.1f%%,regions=%zu)",
                                 tooScattered ? "scattered" : "too-large", bw, bh, cov * 100.0, dr.regions.size());
                        changedNote = std::string(cb) + changedNote;
                    } else {
                        cx = bx; cy = by; cw = bw; ch = bh;
                        hasCrop = true;
                        sc = opts.scaleExplicit ? sc : 1.0;
                        zoomNote += " region=" + std::to_string(cx) + "," + std::to_string(cy) + "," + std::to_string(cw) + "," + std::to_string(ch);
                        snprintf(cb, sizeof cb, " changed=cropped(regions=%zu,margin=%d,%.1f%%)",
                                 dr.regions.size(), opts.changedMargin, cov * 100.0);
                        changedNote = std::string(cb) + changedNote;
                    }
                }
            }
            bool savedBase = false;
            if (hasCrop && havePrev && prevImg.w == cleanImg.w && prevImg.h == cleanImg.h) {
                patchImageRect(prevImg, cleanImg, cx, cy, cw, ch);
                savedBase = savePrevCache(pid, hwnd, prevImg, topWins);
            } else {
                savedBase = savePrevCache(pid, hwnd, cleanImg, topWins);
            }
            if (!savedBase) changedNote += " saved-baseline=0";
        }

        // Optional compare mode (text-only when outPng is empty)
        std::string cmpHeader, cmpDetails;
        bool cmpOk = true;
        if (!opts.compare.empty()) {
            if (opts.compare == "prev") {
                Image prevImg;
                std::vector<TopWinInfo> prevWins;
                bool havePrevWins = false;
                if (!loadPrevCache(pid, hwnd, prevImg, prevWins, havePrevWins)) {
                    bool savedBase = savePrevCache(pid, hwnd, cleanImg, topWins);
                    cmpHeader = std::string("compare=no-prev saved-baseline=") + (savedBase ? "1" : "0");
                } else {
                    int winAdd = 0, winRem = 0;
                    std::string winDet;
                    if (havePrevWins) diffTopWindows(prevWins, topWins, compositedHwnds, winAdd, winRem, winDet);
                    if (prevImg.w != cleanImg.w || prevImg.h != cleanImg.h) {
                        cmpHeader = "compare=changed reason=size-mismatch prev=" + std::to_string(prevImg.w) + "x" + std::to_string(prevImg.h) +
                                    " now=" + std::to_string(cleanImg.w) + "x" + std::to_string(cleanImg.h);
                        if (winAdd || winRem) cmpHeader += " windows=+" + std::to_string(winAdd) + "/-" + std::to_string(winRem);
                        cmpDetails = winDet;
                        if (!savePrevCache(pid, hwnd, cleanImg, topWins)) cmpHeader += " saved-baseline=0";
                    } else {
                        DiffResult dr = computeDiff(prevImg, cleanImg, cx, cy, cw, ch, cx, cy, opts.tolerance, opts.ignore);
                        formatDiffText(dr, opts.tolerance, winAdd, winRem, cmpHeader, cmpDetails);
                        cmpDetails += winDet;
                        // cropped compare="prev" patches only the compared crop into prevImg so unseen changes outside
                        // the crop are preserved for a later full-window compare="prev".
                        bool savedBase = false;
                        if (hasCrop) {
                            patchImageRect(prevImg, cleanImg, cx, cy, cw, ch);
                            savedBase = savePrevCache(pid, hwnd, prevImg, topWins);
                        } else {
                            savedBase = savePrevCache(pid, hwnd, cleanImg, topWins);
                        }
                        if (!savedBase) cmpHeader += " saved-baseline=0";
                    }
                }
            } else {
                Image refImg;
                std::string loadErr;
                std::wstring refPathW = widen(opts.compare);
                if (!loadPngImage(refPathW, refImg, loadErr)) {
                    refuse = loadErr;
                    cmpOk = false;
                } else {
                    // read embedded "vcursor-wins" PNG tEXt metadata (saved by vcursor shot --out) so
                    // new/closed top-level windows of the target count in the compare verdict, not only in the list.
                    // For external/legacy PNGs without metadata, any currently open extra top-level window counts as changed.
                    std::vector<TopWinInfo> refWins;
                    bool haveRefWins = false;
                    readPngWinsChunk(refPathW, refWins, haveRefWins);
                    int refWinAdd = 0, refWinRem = 0, refOpenUnchecked = 0;
                    std::string refWinDet;
                    if (haveRefWins) {
                        diffTopWindows(refWins, topWins, compositedHwnds, refWinAdd, refWinRem, refWinDet);
                    } else if (!topWins.empty()) {
                        refOpenUnchecked = (int)topWins.size();
                        for (const auto& w : topWins) {
                            char wb[512];
                            snprintf(wb, sizeof wb, "\n  window= 0x%llX class=%s rect=%ld,%ld,%ld,%ld composited=%d title=\"%s\"",
                                     (unsigned long long)w.hwnd, w.cls.c_str(), w.rect.left, w.rect.top, w.rect.right, w.rect.bottom,
                                     compositedHwnds.count(w.hwnd) ? 1 : 0, cleanTitle(w.title).c_str());
                            refWinDet += wb;
                        }
                    }

                    const Image& curCmp = drawCursor ? img : cleanImg;
                    bool sizeMismatch = false;
                    auto runScaledCropDiff = [&](double effSc, int sw, int sh) {
                        Image scaled;
                        if (!resizeImage(curCmp, cx, cy, cw, ch, sw, sh, scaled)) {
                            refuse = "cannot scale image for comparison";
                            cmpOk = false;
                            return;
                        }
                        auto scaledIg = scaleIgnoreBoxes(opts.ignore, cx, cy, cw, ch, sw, sh);
                        DiffResult dr = computeDiff(refImg, scaled, 0, 0, sw, sh, 0, 0, opts.tolerance, scaledIg);
                        mapScaledRegionsToWindow(dr, cx, cy, cw, ch, sw, sh, cx, cy, cw, ch);
                        formatDiffText(dr, opts.tolerance, refWinAdd, refWinRem, cmpHeader, cmpDetails, refOpenUnchecked);
                        char sb[32]; snprintf(sb, sizeof sb, " ref_scale=%g", effSc);
                        cmpHeader += sb;
                    };
                    auto runScaledFullDiff = [&](double effSc, int fullSw, int fullSh) {
                        Image scaled;
                        if (!resizeImage(curCmp, 0, 0, curCmp.w, curCmp.h, fullSw, fullSh, scaled)) {
                            refuse = "cannot scale image for comparison";
                            cmpOk = false;
                            return;
                        }
                        const double sx = (double)fullSw / (double)curCmp.w;
                        const double sy = (double)fullSh / (double)curCmp.h;
                        int bx1 = hasCrop ? std::max(0, (int)std::floor(cx * sx)) : 0;
                        int by1 = hasCrop ? std::max(0, (int)std::floor(cy * sy)) : 0;
                        int bx2 = hasCrop ? std::min(fullSw, (int)std::ceil((cx + cw) * sx)) : fullSw;
                        int by2 = hasCrop ? std::min(fullSh, (int)std::ceil((cy + ch) * sy)) : fullSh;
                        int sbw = std::max(1, bx2 - bx1), sbh = std::max(1, by2 - by1);
                        auto scaledIg = scaleIgnoreBoxes(opts.ignore, 0, 0, curCmp.w, curCmp.h, fullSw, fullSh);
                        DiffResult dr = computeDiff(refImg, scaled, bx1, by1, sbw, sbh, bx1, by1, opts.tolerance, scaledIg);
                        mapScaledRegionsToWindow(dr, 0, 0, curCmp.w, curCmp.h, fullSw, fullSh, cx, cy, cw, ch);
                        formatDiffText(dr, opts.tolerance, refWinAdd, refWinRem, cmpHeader, cmpDetails, refOpenUnchecked);
                        char sb[32]; snprintf(sb, sizeof sb, " ref_scale=%g", effSc);
                        cmpHeader += sb;
                    };

                    const int halfFullW = std::max(1, (int)(curCmp.w * 0.5 + 0.5));
                    const int halfFullH = std::max(1, (int)(curCmp.h * 0.5 + 0.5));
                    const int halfCropW = std::max(1, (int)(cw * 0.5 + 0.5));
                    const int halfCropH = std::max(1, (int)(ch * 0.5 + 0.5));

                    if (opts.scaleExplicit && abs(sc - 1.0) > 1e-9) {
                        int sw = std::max(1, (int)(cw * sc + 0.5)), sh = std::max(1, (int)(ch * sc + 0.5));
                        int fullSw = std::max(1, (int)(curCmp.w * sc + 0.5)), fullSh = std::max(1, (int)(curCmp.h * sc + 0.5));
                        if (sw > 16384 || sh > 16384) {
                            refuse = "scale " + std::to_string(sc) + " makes the picture " + std::to_string(sw) + "x" + std::to_string(sh) + " (limit 16384)";
                            cmpOk = false;
                        } else if (refImg.w == sw && refImg.h == sh) {
                            runScaledCropDiff(sc, sw, sh);
                        } else if (hasCrop && fullSw <= 16384 && fullSh <= 16384 && refImg.w == fullSw && refImg.h == fullSh) {
                            runScaledFullDiff(sc, fullSw, fullSh);
                        } else {
                            sizeMismatch = true;
                            cmpHeader = "compare=changed reason=size-mismatch ref=" + std::to_string(refImg.w) + "x" + std::to_string(refImg.h) +
                                        " now=" + std::to_string(sw) + "x" + std::to_string(sh);
                        }
                    } else if (refImg.w == curCmp.w && refImg.h == curCmp.h) {
                        DiffResult dr = computeDiff(refImg, curCmp, cx, cy, cw, ch, cx, cy, opts.tolerance, opts.ignore);
                        formatDiffText(dr, opts.tolerance, refWinAdd, refWinRem, cmpHeader, cmpDetails, refOpenUnchecked);
                    } else if (hasCrop && refImg.w == cw && refImg.h == ch) {
                        DiffResult dr = computeDiff(refImg, curCmp, cx, cy, cw, ch, 0, 0, opts.tolerance, opts.ignore);
                        formatDiffText(dr, opts.tolerance, refWinAdd, refWinRem, cmpHeader, cmpDetails, refOpenUnchecked);
                    } else if (!opts.scaleExplicit && refImg.w == halfFullW && refImg.h == halfFullH) {
                        // auto-match 0.5x references saved with MCP default shot(save_to=...).
                        runScaledFullDiff(0.5, halfFullW, halfFullH);
                    } else if (!opts.scaleExplicit && hasCrop && refImg.w == halfCropW && refImg.h == halfCropH) {
                        runScaledCropDiff(0.5, halfCropW, halfCropH);
                    } else {
                        sizeMismatch = true;
                        cmpHeader = "compare=changed reason=size-mismatch ref=" + std::to_string(refImg.w) + "x" + std::to_string(refImg.h) +
                                    " now=" + std::to_string(hasCrop ? cw : curCmp.w) + "x" + std::to_string(hasCrop ? ch : curCmp.h);
                        if (refImg.w == halfFullW && refImg.h == halfFullH) cmpHeader += " (ref is 0.5x?)";
                    }
                    if (cmpOk) {
                        if (sizeMismatch) {
                            if (refWinAdd || refWinRem) cmpHeader += " windows=+" + std::to_string(refWinAdd) + "/-" + std::to_string(refWinRem);
                            else if (refOpenUnchecked > 0) cmpHeader += " open_windows=" + std::to_string(refOpenUnchecked);
                        }
                        cmpDetails += refWinDet;
                    }
                }
            }
        }

        if (cmpOk && !opts.outPng.empty()) {
            // Refresh prev baseline for every --out shot (including compare=<png> --out),
            // (a cropped --out patches only the visible crop into an existing same-size baseline).
            if (opts.compare != "prev" && !opts.changedCrop) {
                if (!updatePrevBaselineForOut(pid, hwnd, cleanImg, topWins, hasCrop, cx, cy, cw, ch))
                    zoomNote += " saved-baseline=0";
            }
            CLSID png;
            bool saved = false;
            if (encoderClsid(L"image/png", png)) {
                if (abs(sc - 1.0) > 1e-9 || cw != img.w || ch != img.h) {
                    int sw = std::max(1, (int)(cw * sc + 0.5)), sh = std::max(1, (int)(ch * sc + 0.5));
                    if (sw > 16384 || sh > 16384) refuse = "scale " + std::to_string(sc) + " makes the picture " + std::to_string(sw) + "x" + std::to_string(sh) + " (limit 16384)";
                    else {
                        Gdiplus::Bitmap thumb(sw, sh, PixelFormat32bppARGB);
                        Gdiplus::Graphics sg(&thumb);
                        sg.SetInterpolationMode(Gdiplus::InterpolationModeHighQualityBicubic);
                        sg.SetPixelOffsetMode(Gdiplus::PixelOffsetModeHalf);
                        sg.DrawImage(&bmp, Gdiplus::Rect(0, 0, sw, sh), cx, cy, cw, ch, Gdiplus::UnitPixel);
                        saved = thumb.Save(opts.outPng.c_str(), &png, nullptr) == Gdiplus::Ok;
                        if (abs(sc - 1.0) > 1e-9) { char sb[24]; snprintf(sb, sizeof sb, " scale=%g", sc); zoomNote += sb; }
                        zoomNote += " out=" + std::to_string(sw) + "x" + std::to_string(sh);
                    }
                } else saved = bmp.Save(opts.outPng.c_str(), &png, nullptr) == Gdiplus::Ok;
            }
            if (!refuse.empty()) ok = false;
            else if (!saved) { refuse = "could not write " + narrow(opts.outPng); ok = false; }
            else {
                embedPngWinsChunk(opts.outPng, topWins);
                ok = true;
            }
        } else if (cmpOk) {
            ok = true;
        }

        std::string meta = std::string("method=") + method + " size=" + std::to_string(img.w) + "x" + std::to_string(img.h) +
                           " origin=" + std::to_string(frame.left) + "," + std::to_string(frame.top) + zoomNote + settleNote + changedNote;
        if (!opts.compare.empty()) {
            info = cmpHeader + " " + meta + (opts.compare == "prev" ? "" : cursorNote) + cmpDetails;
        } else {
            info = meta + cursorNote + extraDetails;
        }
        if (!refuse.empty()) { info = refuse; ok = false; }
    }
    Gdiplus::GdiplusShutdown(tok);
    return ok;
}

} // namespace vcursor
