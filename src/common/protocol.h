// SPDX-License-Identifier: GPL-3.0-only
// see LICENSE (additional term on the name)
// Shared by vcursor.dll, vcursor.exe and the test target: pipe name and the line protocol helpers.
//
// Protocol (stable: the CLI, the DLL and older loaded DLL copies all speak it): \\.\pipe\vcursor-<pid>, one UTF-8 text command per line, one
// reply line "ok ..." or "err <reason>". Words are space separated; a word that may contain spaces (names, text) is
// percent-escaped (see esc/unesc). Commands the DLL understands:
//   hello | attach [main=<hex>] [name=..] [color=rrggbb] [idle=<sec>] | set [main= name= color=] | detach | status
//   move X Y | click X Y [btn=l|r|m] [count=1|2] [hold=alt,ctrl,shift] | drag X0 Y0 X1 Y1 [steps=N] [hold=..] [mid=..] [btn=..] [delay=ms]
//   wheel X Y DELTA [count=N] [h=1] [hold=..] | key COMBO | type TEXT(escaped) | calls | hit X Y
// X/Y are physical screen coordinates; the CLI converts window-client coordinates before sending.
#pragma once
#include <windows.h>
#include <string>
#include <vector>

namespace vcursor {

inline std::wstring pipeName(DWORD pid) { return L"\\\\.\\pipe\\vcursor-" + std::to_wstring(pid); }

// Percent-escape everything except [A-Za-z0-9._-~/:\] so a value is one word.
inline std::string esc(const std::string& s)
{
    std::string o;
    for (unsigned char c : s) {
        if (isalnum(c) || c == '.' || c == '_' || c == '-' || c == '~' || c == '/' || c == ':' || c == '\\') o += (char)c;
        else { char b[4]; snprintf(b, sizeof b, "%%%02X", c); o += b; }
    }
    return o;
}

inline std::string unesc(const std::string& s)
{
    std::string o;
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '%' && i + 2 < s.size() + 0 && isxdigit((unsigned char)s[i + 1]) && isxdigit((unsigned char)s[i + 2])) {
            o += (char)strtol(s.substr(i + 1, 2).c_str(), nullptr, 16);
            i += 2;
        } else o += s[i];
    }
    return o;
}

inline std::vector<std::string> words(const std::string& line)
{
    std::vector<std::string> w;
    size_t i = 0;
    while (i < line.size()) {
        while (i < line.size() && (line[i] == ' ' || line[i] == '\t')) ++i;
        size_t j = i;
        while (j < line.size() && line[j] != ' ' && line[j] != '\t') ++j;
        if (j > i) w.push_back(line.substr(i, j - i));
        i = j;
    }
    return w;
}

inline std::wstring widen(const std::string& s)
{
    if (s.empty()) return {};
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0);
    std::wstring w(n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), w.data(), n);
    return w;
}

inline std::string narrow(const std::wstring& w)
{
    if (w.empty()) return {};
    int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), nullptr, 0, nullptr, nullptr);
    std::string s(n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), s.data(), n, nullptr, nullptr);
    return s;
}

} // namespace vcursor
