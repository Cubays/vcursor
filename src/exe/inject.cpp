// SPDX-License-Identifier: GPL-3.0-only
// see LICENSE (additional term on the name)
// DLL injection (CreateRemoteThread + LoadLibraryW) and the pipe client.
#include "ctl.h"

namespace vcursor {

static std::string lastErrorText(DWORD e)
{
    wchar_t* msg = nullptr;
    FormatMessageW(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, nullptr, e, 0, (LPWSTR)&msg, 0, nullptr);
    std::string s = "error " + std::to_string(e);
    if (msg) { std::string t = narrow(msg); while (!t.empty() && (t.back() == '\n' || t.back() == '\r' || t.back() == ' ')) t.pop_back(); s += ": " + t; LocalFree(msg); }
    return s;
}

bool pipeExists(DWORD pid)
{
    return WaitNamedPipeW(pipeName(pid).c_str(), 1) || GetLastError() == ERROR_SEM_TIMEOUT;
}

bool processCreationTime(HANDLE process, ULONGLONG& created)
{
    FILETIME c, e, k, u;
    if (!GetProcessTimes(process, &c, &e, &k, &u)) return false;
    created = ((ULONGLONG)c.dwHighDateTime << 32) | c.dwLowDateTime;
    return true;
}

bool processCreationTime(DWORD pid, ULONGLONG& created)
{
    HANDLE p = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!p) return false;
    bool ok = processCreationTime(p, created);
    CloseHandle(p);
    return ok;
}

// the check on the handle that is about to be written into, so the process judged is the process injected (no pid lookup in between)
static bool stillTheSelected(HANDLE p, DWORD pid, ULONGLONG created, std::string& err)
{
    ULONGLONG now = 0;
    DWORD code = 0;
    if (!created) { err = "refused: pid " + std::to_string(pid) + " was not selected by this command (no creation time recorded); nothing injected"; return false; }
    if (!GetExitCodeProcess(p, &code) || code != STILL_ACTIVE) { err = "pid " + std::to_string(pid) + " has exited; nothing injected"; return false; }
    if (!processCreationTime(p, now) || now != created) {
        err = "refused: pid " + std::to_string(pid) + " is not the process that was selected (it exited and the pid was reused); nothing injected";
        return false;
    }
    wchar_t path[MAX_PATH * 2];
    DWORD n = (DWORD)(sizeof path / sizeof path[0]);
    std::wstring image = QueryFullProcessImageNameW(p, 0, path, &n) ? std::wstring(path, n) : std::wstring();
    std::string why = refusalOf(judgeImageFile(currentPolicy(), image), pid, image);
    if (!why.empty()) { err = why + "; nothing injected"; return false; }
    return true;
}

bool injectDll(DWORD pid, const std::wstring& dllPath, ULONGLONG created, std::string& err)
{
    HANDLE p = OpenProcess(PROCESS_CREATE_THREAD | PROCESS_QUERY_INFORMATION | PROCESS_VM_OPERATION | PROCESS_VM_WRITE | PROCESS_VM_READ, FALSE, pid);
    if (!p) {
        DWORD e = GetLastError();
        err = "cannot open process " + std::to_string(pid) + " (" + lastErrorText(e) + ")" +
              (e == ERROR_ACCESS_DENIED ? "; the target runs elevated / at another integrity level / in another container, run vcursor at the same level" : "");
        return false;
    }
    if (!stillTheSelected(p, pid, created, err)) { CloseHandle(p); return false; }
    USHORT machine = 0, native = 0;
    if (IsWow64Process2(p, &machine, &native) && machine != IMAGE_FILE_MACHINE_UNKNOWN) {
        err = "target is a 32-bit process; vcursor injects 64-bit processes only";
        CloseHandle(p);
        return false;
    }
    // the policy goes to the DLL through a named mapping (the DLL judges its own process again and refuses itself without one); offset 0 is
    // the DLL's "read it" mark, the text starts at offset 16
    std::string handover = policyHandover(currentPolicyLayers());   // every policy file in effect, top first
    if (handover.size() + 17 > kPolicyMappingBytes) { err = "the policy files are too large to hand to the DLL"; CloseHandle(p); return false; }
    HANDLE map = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, (DWORD)kPolicyMappingBytes, policyMappingName(pid).c_str());
    if (map && GetLastError() == ERROR_ALREADY_EXISTS) {   // another vcursor is injecting into this pid right now (or someone made the name)
        err = "another vcursor is injecting into pid " + std::to_string(pid) + " right now (its policy hand-over exists); retry in a moment";
        CloseHandle(map);
        CloseHandle(p);
        return false;
    }
    char* view = map ? (char*)MapViewOfFile(map, FILE_MAP_READ | FILE_MAP_WRITE, 0, 0, 0) : nullptr;
    MEMORY_BASIC_INFORMATION mbi{};
    if (view && (!VirtualQuery(view, &mbi, sizeof mbi) || mbi.RegionSize < handover.size() + 17)) {
        UnmapViewOfFile(view);
        view = nullptr;
        SetLastError(ERROR_INSUFFICIENT_BUFFER);
    }
    if (!view) {
        err = "cannot create the policy hand-over for pid " + std::to_string(pid) + " (" + lastErrorText(GetLastError()) + ")";
        if (map) CloseHandle(map);
        CloseHandle(p);
        return false;
    }
    memset(view, 0, 16);
    memcpy(view + 16, handover.c_str(), handover.size() + 1);
    size_t bytes = (dllPath.size() + 1) * sizeof(wchar_t);
    void* remote = VirtualAllocEx(p, nullptr, bytes, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    bool ok = false;
    bool freeRemote = true;   // not while the remote thread may still be reading the path (timeout)
    if (!remote) err = "VirtualAllocEx failed (" + lastErrorText(GetLastError()) + ")";
    else if (!WriteProcessMemory(p, remote, dllPath.c_str(), bytes, nullptr)) err = "WriteProcessMemory failed (" + lastErrorText(GetLastError()) + ")";
    else {
        auto load = (LPTHREAD_START_ROUTINE)GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "LoadLibraryW");   // same base in every process
        HANDLE t = CreateRemoteThread(p, nullptr, 0, load, remote, 0, nullptr);
        if (!t) err = "CreateRemoteThread failed (" + lastErrorText(GetLastError()) + ")";
        else {
            DWORD w = WaitForSingleObject(t, 15000), code = 0;
            GetExitCodeThread(t, &code);
            CloseHandle(t);
            if (w != WAIT_OBJECT_0) { err = "LoadLibrary in the target did not finish within 15 s"; freeRemote = false; }
            else if (!code) err = "LoadLibraryW failed inside the target (DLL missing, not readable by the target, or wrong bitness): " + narrow(dllPath);
            else ok = true;
        }
    }
    // the DLL reads the hand-over on its init thread, after LoadLibrary returned: keep the mapping until it marked it read (a copy that was
    // already loaded runs no init and marks nothing: then the pipe check of the caller decides)
    for (ULONGLONG end = GetTickCount64() + 5000; ok && !((volatile char*)view)[0] && GetTickCount64() < end;) Sleep(5);
    UnmapViewOfFile(view);
    CloseHandle(map);
    if (remote && freeRemote) VirtualFreeEx(p, remote, 0, MEM_RELEASE);
    CloseHandle(p);
    return ok;
}

bool Pipe::open(DWORD pid, DWORD waitMs)
{
    close();
    std::wstring name = pipeName(pid);
    ULONGLONG end = GetTickCount64() + waitMs;
    for (;;) {
        h_ = CreateFileW(name.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
        if (h_ != INVALID_HANDLE_VALUE) return true;
        DWORD e = GetLastError();
        if (GetTickCount64() >= end) return false;
        if (e == ERROR_PIPE_BUSY) WaitNamedPipeW(name.c_str(), 100);
        else Sleep(50);
    }
}

void Pipe::close()
{
    if (h_ != INVALID_HANDLE_VALUE) { CloseHandle(h_); h_ = INVALID_HANDLE_VALUE; }
    buf_.clear();
}

bool Pipe::call(const std::string& line, std::string& reply, DWORD timeoutMs)
{
    if (h_ == INVALID_HANDLE_VALUE) { reply = "not connected"; return false; }
    std::string out = line + "\n";
    DWORD w;
    if (!WriteFile(h_, out.data(), (DWORD)out.size(), &w, nullptr)) { reply = "pipe write failed (" + lastErrorText(GetLastError()) + ")"; return false; }
    ULONGLONG end = GetTickCount64() + timeoutMs;
    for (;;) {
        size_t nl = buf_.find('\n');
        if (nl != std::string::npos) {
            reply = buf_.substr(0, nl);
            if (!reply.empty() && reply.back() == '\r') reply.pop_back();
            buf_.erase(0, nl + 1);
            return true;
        }
        DWORD avail = 0;
        if (!PeekNamedPipe(h_, nullptr, 0, nullptr, &avail, nullptr)) { reply = "pipe closed by the target"; return false; }
        if (avail) {
            char tmp[8192]; DWORD n = 0;
            if (!ReadFile(h_, tmp, std::min<DWORD>(avail, sizeof tmp), &n, nullptr) || !n) { reply = "pipe closed by the target"; return false; }
            buf_.append(tmp, n);
            continue;
        }
        if (GetTickCount64() >= end) { reply = "timeout waiting for the target's reply"; return false; }
        Sleep(1);
    }
}

bool pipeCall(DWORD pid, const std::string& line, std::string& reply, DWORD timeoutMs)
{
    Pipe p;
    if (!p.open(pid, 3000)) { reply = "not attached: no pipe " + narrow(pipeName(pid)) + " (run: vcursor attach --pid " + std::to_string(pid) + ")"; return false; }
    return p.call(line, reply, timeoutMs);
}

} // namespace vcursor
