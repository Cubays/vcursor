// SPDX-License-Identifier: GPL-3.0-only
// see LICENSE (additional term on the name)
// vcursor.exe internals shared between main.cpp, inject.cpp, overlay.cpp and shot.cpp.
#pragma once
#include <windows.h>
#include <map>
#include <string>
#include <vector>
#include "protocol.h"
#include "targetpolicy.h"

namespace vcursor {

// inject.cpp
bool pipeExists(DWORD pid);
// Sends one line, reads one reply line. false: could not connect / timed out (reply holds the reason).
bool pipeCall(DWORD pid, const std::string& line, std::string& reply, DWORD timeoutMs = 60000);
// `created`: the creation time (FILETIME as 64 bits) of the process selectPid applied the target policy to. The process opened here must still be
// that one and still pass the policy (the pid may have been reused since the selection); 0 = not a selected process, refused.
bool injectDll(DWORD pid, const std::wstring& dllPath, ULONGLONG created, std::string& err);
bool processCreationTime(HANDLE process, ULONGLONG& created);
bool processCreationTime(DWORD pid, ULONGLONG& created);
std::string refusalOf(const PolicyVerdict& v, DWORD pid, const std::wstring& image);   // main.cpp: "" when allowed
// main.cpp: the target policy this command runs under (loadPolicy: the given policy, --policy / VCURSOR_POLICY / beside vcursor.exe, on top
// of the per-user file whenever it exists; or none)
const Policy& currentPolicy();
const std::vector<PolicyLayer>& currentPolicyLayers();   // every policy file in effect, top first, with its text (handed to the DLL by injectDll)

// A persistent connection (the overlay polls status over one).
class Pipe {
public:
    ~Pipe() { close(); }
    bool open(DWORD pid, DWORD waitMs);
    bool call(const std::string& line, std::string& reply, DWORD timeoutMs = 3000);
    void close();
private:
    HANDLE h_ = INVALID_HANDLE_VALUE;
    std::string buf_;
};

// "ok a=1 b=2 ..." -> {a:1, b:2}
inline std::map<std::string, std::string> parseKv(const std::string& reply)
{
    std::map<std::string, std::string> m;
    for (auto& w : words(reply)) {
        size_t eq = w.find('=');
        if (eq != std::string::npos && eq > 0) m[w.substr(0, eq)] = w.substr(eq + 1);
    }
    return m;
}

// overlay.cpp
int runOverlay(DWORD pid);                          // `vcursor.exe _overlay --pid N`: the overlay daemon
bool spawnOverlay(DWORD pid, const std::wstring& exePath, const std::wstring& extraArgs);   // starts it detached unless one runs already

// shot.cpp
// The picture of a window is its DWM frame (what the eye sees, without the invisible resize border); frameRect() is where it sits on the
// screen. Click coordinates without --screen are pixels of that picture: screen = frameRect().left/top + pixel.
RECT frameRect(HWND hwnd);
struct RectBox { int x = 0, y = 0, w = 0, h = 0; };
struct ShotOpts {
    std::wstring outPng;         // output PNG path (may be empty when compare is non-empty)
    bool withCursor = true;      // draw virtual cursor sprite into the picture
    bool cursorExplicit = false; // true if caller explicitly passed --cursor or --no-cursor (default for --compare is cursor-free)
    double scale = 1.0;          // > 0 resizes the (cropped) picture
    bool scaleExplicit = false;  // true if caller passed --scale explicitly
    std::string crop;            // "x,y,w,h" in picture pixels (CLI --region)
    std::string aroundCursor;    // "" or "WxH" (e.g. "400x300"): crop around last virtual cursor, clamped to window
    bool changedCrop = false;    // crop to bounding box of changed regions vs prev + changedMargin (fallback: 0.5x full window)
    int changedMargin = 24;      // pixels added around changed bounding box (>= 0)
    std::string compare;         // "" or "prev" (previous shot of same window, cursor-free) or path to reference PNG
    int tolerance = 0;           // 0..255 per-channel RGB tolerance for compare / settle / changedCrop
    int settleMs = -1;           // -1 = default (1500 ms for compare/changedCrop, 0 for plain shot), 0 = off, >0 = timeout ms
    std::vector<RectBox> ignore; // window-shot pixel regions excluded from settle, compare, and changedCrop
};
bool shotWindow(HWND hwnd, DWORD pid, const ShotOpts& opts, std::string& info);

// Notices when the window's pixels change (wait-idle): a Windows.Graphics.Capture session (frames only arrive when the window was
// redrawn, and each one is compared by hash), PrintWindow polling where WGC refuses.
class FrameWatch {
public:
    FrameWatch();
    ~FrameWatch();
    bool start(HWND hwnd, std::string& err);
    bool changed(int waitMs);   // true: the pixels differ from the last picture seen (the first picture counts as a change)
    const char* method() const;
private:
    struct Impl;
    Impl* p_;
};

// menu.cpp: read open native popup menus (#32768) via MSAA OBJID_CLIENT, rects shifted by `origin` (shot pixels of originHwnd, or 0,0 for --screen)
std::vector<std::string> readPopupMenus(DWORD pid, POINT origin, HWND originHwnd = nullptr, const std::vector<HWND>* preEnumerated = nullptr);

// main.cpp
HWND pickMainWindow(DWORD pid);
double probeUi(DWORD pid, int timeoutMs);

} // namespace vcursor
