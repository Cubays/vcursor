// SPDX-License-Identifier: GPL-3.0-only
// see LICENSE (additional term on the name)
// vcursor.dll entry: DllMain only starts the init thread (hooks + pipe server), nothing else happens under the loader lock.
// Once injected the DLL stays for the life of the host (see server.cpp).
#include "state.h"
#include "targetpolicy.h"

static DWORD WINAPI initMain(LPVOID)
{
    SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    vc::logf("vcursor.dll loaded in pid %lu", vc::g_pid);
    // the target policy again, from inside: whatever got this DLL into the process (a stale pid in the controller, a hand-made injection),
    // it installs no hooks and opens no pipe in a program vcursor does not drive (a program the policy protects, an unknown image, no policy
    // handed over, or a hand-over without this account's per-user policy while that file exists). vcursor.exe hands the policy over in a named mapping (src/exe/inject.cpp); without one the DLL was not loaded by it.
    wchar_t image[1024];
    DWORD imageLen = (DWORD)(sizeof image / sizeof image[0]);
    std::wstring img = QueryFullProcessImageNameW(GetCurrentProcess(), 0, image, &imageLen) ? std::wstring(image, imageLen) : std::wstring();
    std::string why;
    HANDLE map = OpenFileMappingW(FILE_MAP_READ | FILE_MAP_WRITE, FALSE, vcursor::policyMappingName(vc::g_pid).c_str());
    char* view = map ? (char*)MapViewOfFile(map, FILE_MAP_READ | FILE_MAP_WRITE, 0, 0, vcursor::kPolicyMappingBytes) : nullptr;
    if (!view) why = "no policy hand-over from vcursor.exe";
    else try {
        std::string handover(view + 16, strnlen(view + 16, vcursor::kPolicyMappingBytes - 16));
        view[0] = 1;   // read: the injector may let the mapping go
        vcursor::Policy pol;
        std::string sources, err;
        std::vector<vcursor::HandoverLayer> got;
        if (!vcursor::policyFromHandover(handover, pol, sources, got, err)) why = err;   // every layer: a program must be allowed by each
        else {
            why = vcursor::policyHandoverGap(got, vcursor::policyUserFile());   // the per-user layer must be in it when the file exists
            if (why.empty()) {
                vcursor::PolicyVerdict v = vcursor::judgeImageFile(pol, img);
                if (!v.allowed) why = v.reason;
                vc::logf("target policy: %s -> %s", sources.empty() ? "none" : sources.c_str(), v.allowed ? "allowed" : "refused");
            }
        }
    } catch (...) {   // never an exception on the target's init thread: a hand-over that cannot be handled is a refusal
        why = "the policy hand-over could not be handled";
    }
    if (view) UnmapViewOfFile(view);
    if (map) CloseHandle(map);
    if (!why.empty()) {
        vc::logf("refused by the target policy (image \"%ls\": %s): no hooks, no pipe, this copy unloads itself", img.c_str(), why.c_str());
        FreeLibraryAndExitThread(vc::g_self, 0);   // not pinned yet: the refused program is left without a vcursor module
    }
    // pinned: hooks and threads live in this image, nothing (a stray FreeLibrary, a host unloading "its" modules) may unmap it
    HMODULE pinned = nullptr;
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_PIN | GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS, (LPCWSTR)&initMain, &pinned);
    // Another copy (an older build injected earlier) is already resident: two copies would hook the same functions twice
    // and fight over the pipe. This one stays inert; the CLI sees the other copy's dll= in `hello` and says so.
    wchar_t name[64];
    swprintf(name, 64, L"Local\\vcursor-resident-%lu", vc::g_pid);
    HANDLE mtx = CreateMutexW(nullptr, FALSE, name);   // deliberately never closed: it lives as long as the process
    if (mtx && GetLastError() == ERROR_ALREADY_EXISTS) { vc::logf("another vcursor.dll is resident: this copy stays inert"); return 0; }
    if (!vc::startServer()) vc::logf("init failed: the DLL stays loaded but inactive");
    return 0;
}

BOOL WINAPI DllMain(HINSTANCE inst, DWORD reason, LPVOID)
{
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(inst);
        vc::g_self = inst;
        vc::g_pid = GetCurrentProcessId();
        HANDLE t = CreateThread(nullptr, 0, initMain, nullptr, 0, nullptr);
        if (t) CloseHandle(t);
    } else if (reason == DLL_PROCESS_DETACH) {   // process exit: hooks must not answer from the virtual state any more
        vc::g_sess = vc::packSess(vc::ST_SHUTDOWN, vc::RS_NONE, vc::sessGen(vc::g_sess.load()));   // post nothing, lock nothing
        vc::g_shutdown = true;
    }
    return TRUE;
}
