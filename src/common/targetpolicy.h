// SPDX-License-Identifier: GPL-3.0-only
// see LICENSE (additional term on the name)
// The target policy: which programs vcursor may drive, the names a policy gives to targets, and the monitors test windows keep off.
// Pure functions on text (no process or file access here), shared by vcursor.exe, vcursor.dll and the test target; unit-tested by
// `vcursor.exe _selftest policy` (src/exe/main.cpp). The file format is documented in docs/policy.md.
//
//   {
//     "vcursor_policy": 1,                       required: format version
//     "default": "allow" | "deny",               what a program no rule matches gets (default "allow")
//     "rules": [                                 first match wins
//       { "action": "deny" | "allow",
//         "exe":  "<pattern>" | ["<pattern>", ...],   the image's file name (any of them)
//         "path": "<pattern>" | ["<pattern>", ...],   the image's full path, backslashes (any of them); exe and path: both must match
//         "reason": "text" }                          shown in a refusal ("refused: pid N (x.exe) <reason>")
//     ],
//     "targets": [                               names for --target <name> (MCP: target)
//       { "name": "<pattern>", "exe": "File {NAME}.exe", "about": "text" }   {NAME} = the name in upper case, {name} = as given
//     ],
//     "monitors": { "keep_off": ["primary" | "\\\\.\\DISPLAY2", ...] }   test windows (test target, test scripts) stay off these
//   }
//   <pattern>: a wildcard pattern (* and ?), or "re:" + an ECMAScript regular expression (searched, anchor it with ^ $); always
//   case-insensitive. "_comment" keys are comments; any other unknown key is an error (a typo must not drop or widen a rule).
// Built in, whatever the policy says: a process whose image name cannot be read is refused, and so is one the judge cannot evaluate.
// Where the files are: policyLoad() below (the same for vcursor.exe, the test target, the MCP server and the test scripts). The per-user file
// %USERPROFILE%\.vcursor\policy.json, when there is one, always applies; a given policy (--policy, VCURSOR_POLICY, beside vcursor.exe)
// applies on top of it and can only add restrictions: a program must be allowed by both, keep_off is the union.
#pragma once
#include <windows.h>
#include <shlobj.h>
#include <knownfolders.h>
#include <cstring>
#include <cwctype>
#include <initializer_list>
#include <memory>
#include <regex>
#include <string>
#include <utility>
#include <vector>

namespace vcursor {

// ---- a small JSON reader (UTF-8 in, values out) ---------------------------------------------------------------------
struct JVal {
    enum Kind { Null, Bool, Num, Str, Arr, Obj } kind = Null;
    bool b = false;
    double n = 0;
    std::string s;
    std::vector<JVal> a;
    std::vector<std::pair<std::string, JVal>> o;
    const JVal* get(const char* key) const
    {
        for (auto& kv : o) if (kv.first == key) return &kv.second;
        return nullptr;
    }
};

class JReader {
public:
    explicit JReader(const std::string& t) : t_(t) {}
    bool parse(JVal& v, std::string& err)
    {
        skip();
        if (t_.compare(0, 3, "\xEF\xBB\xBF") == 0 && i_ == 0) { i_ = 3; skip(); }   // a UTF-8 byte order mark
        if (!value(v, 0)) { err = err_; return false; }
        skip();
        if (i_ != t_.size()) { err = at("text after the end of the JSON value"); return false; }
        return true;
    }
private:
    const std::string& t_;
    size_t i_ = 0;
    std::string err_;
    std::string at(const std::string& what)
    {
        int line = 1, col = 1;
        for (size_t k = 0; k < i_ && k < t_.size(); ++k) { if (t_[k] == '\n') { ++line; col = 1; } else ++col; }
        return what + " (line " + std::to_string(line) + ", column " + std::to_string(col) + ")";
    }
    bool bad(const std::string& what) { if (err_.empty()) err_ = at(what); return false; }
    void skip() { while (i_ < t_.size() && (t_[i_] == ' ' || t_[i_] == '\t' || t_[i_] == '\r' || t_[i_] == '\n')) ++i_; }
    bool lit(const char* w) { size_t n = strlen(w); if (t_.compare(i_, n, w) != 0) return false; i_ += n; return true; }
    static void put(std::string& o, unsigned cp)
    {
        if (cp < 0x80) o += (char)cp;
        else if (cp < 0x800) { o += (char)(0xC0 | (cp >> 6)); o += (char)(0x80 | (cp & 0x3F)); }
        else if (cp < 0x10000) { o += (char)(0xE0 | (cp >> 12)); o += (char)(0x80 | ((cp >> 6) & 0x3F)); o += (char)(0x80 | (cp & 0x3F)); }
        else { o += (char)(0xF0 | (cp >> 18)); o += (char)(0x80 | ((cp >> 12) & 0x3F)); o += (char)(0x80 | ((cp >> 6) & 0x3F)); o += (char)(0x80 | (cp & 0x3F)); }
    }
    bool hex4(unsigned& v)
    {
        if (i_ + 4 > t_.size()) return false;
        v = 0;
        for (int k = 0; k < 4; ++k) {
            char c = t_[i_++];
            v <<= 4;
            if (c >= '0' && c <= '9') v |= c - '0';
            else if (c >= 'a' && c <= 'f') v |= c - 'a' + 10;
            else if (c >= 'A' && c <= 'F') v |= c - 'A' + 10;
            else return false;
        }
        return true;
    }
    bool str(std::string& o)
    {
        ++i_;   // the opening quote
        for (;;) {
            if (i_ >= t_.size()) return bad("unterminated string");
            char c = t_[i_++];
            if (c == '"') return true;
            if ((unsigned char)c < 0x20) return bad("control character in a string");
            if (c != '\\') { o += c; continue; }
            if (i_ >= t_.size()) return bad("unterminated string");
            char e = t_[i_++];
            switch (e) {
            case '"': o += '"'; break;
            case '\\': o += '\\'; break;
            case '/': o += '/'; break;
            case 'b': o += '\b'; break;
            case 'f': o += '\f'; break;
            case 'n': o += '\n'; break;
            case 'r': o += '\r'; break;
            case 't': o += '\t'; break;
            case 'u': {
                unsigned cp;
                if (!hex4(cp)) return bad("bad \\u escape");
                if (cp >= 0xD800 && cp < 0xDC00) {
                    unsigned lo;
                    if (!lit("\\u") || !hex4(lo) || lo < 0xDC00 || lo >= 0xE000) return bad("unpaired surrogate in a \\u escape");
                    cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                }
                if (cp == 0) return bad("\\u0000 in a string (it would cut a pattern short)");
                put(o, cp);
                break;
            }
            default: --i_; return bad("bad escape in a string (a backslash in JSON is written \\\\)");
            }
        }
    }
    bool value(JVal& v, int depth)
    {
        if (depth > 32) return bad("nested too deep");
        skip();
        if (i_ >= t_.size()) return bad("unexpected end of the text");
        char c = t_[i_];
        if (c == '{') {
            v.kind = JVal::Obj; ++i_; skip();
            if (i_ < t_.size() && t_[i_] == '}') { ++i_; return true; }
            for (;;) {
                skip();
                if (i_ >= t_.size() || t_[i_] != '"') return bad("expected a key in quotes");
                std::string k;
                if (!str(k)) return false;
                for (auto& kv : v.o) if (kv.first == k) return bad("duplicate key \"" + k + "\"");
                skip();
                if (i_ >= t_.size() || t_[i_] != ':') return bad("expected ':'");
                ++i_;
                JVal x;
                if (!value(x, depth + 1)) return false;
                v.o.emplace_back(k, std::move(x));
                skip();
                if (i_ < t_.size() && t_[i_] == ',') { ++i_; continue; }
                if (i_ < t_.size() && t_[i_] == '}') { ++i_; return true; }
                return bad("expected ',' or '}'");
            }
        }
        if (c == '[') {
            v.kind = JVal::Arr; ++i_; skip();
            if (i_ < t_.size() && t_[i_] == ']') { ++i_; return true; }
            for (;;) {
                JVal x;
                if (!value(x, depth + 1)) return false;
                v.a.push_back(std::move(x));
                skip();
                if (i_ < t_.size() && t_[i_] == ',') { ++i_; continue; }
                if (i_ < t_.size() && t_[i_] == ']') { ++i_; return true; }
                return bad("expected ',' or ']'");
            }
        }
        if (c == '"') { v.kind = JVal::Str; return str(v.s); }
        if (lit("true")) { v.kind = JVal::Bool; v.b = true; return true; }
        if (lit("false")) { v.kind = JVal::Bool; v.b = false; return true; }
        if (lit("null")) { v.kind = JVal::Null; return true; }
        if (c == '-' || (c >= '0' && c <= '9')) {
            size_t s = i_;
            if (t_[i_] == '-') ++i_;
            while (i_ < t_.size() && (isdigit((unsigned char)t_[i_]) || t_[i_] == '.' || t_[i_] == 'e' || t_[i_] == 'E' || t_[i_] == '+' || t_[i_] == '-')) ++i_;
            std::string num = t_.substr(s, i_ - s);
            char* end = nullptr;
            v.kind = JVal::Num; v.n = strtod(num.c_str(), &end);
            if (!end || *end) { i_ = s; return bad("bad number"); }
            return true;
        }
        return bad("unexpected character");
    }
};

// ---- text helpers ---------------------------------------------------------------------------------------------------
inline std::wstring policyLower(std::wstring s)
{
    for (auto& c : s) c = (wchar_t)towlower(c);
    return s;
}

inline std::wstring policyBaseName(const std::wstring& path)
{
    size_t s = path.find_last_of(L"\\/");
    return s == std::wstring::npos ? path : path.substr(s + 1);
}

inline std::wstring policyWide(const std::string& s)
{
    if (s.empty()) return L"";
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0);
    std::wstring w(n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), w.data(), n);
    return w;
}

inline std::string policyNarrow(const std::wstring& w)
{
    if (w.empty()) return "";
    int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), nullptr, 0, nullptr, nullptr);
    std::string s(n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), s.data(), n, nullptr, nullptr);
    return s;
}

// * = any run of characters (path separators included), ? = one character; both sides already lower case
inline bool policyGlob(const wchar_t* p, const wchar_t* s)
{
    const wchar_t* star = nullptr;
    const wchar_t* mark = nullptr;
    while (*s) {
        if (*p == L'*') { star = p++; mark = s; continue; }
        if (*p && (*p == L'?' || *p == *s)) { ++p; ++s; continue; }
        if (star) { p = star + 1; s = ++mark; continue; }
        return false;
    }
    while (*p == L'*') ++p;
    return *p == 0;
}

// ---- the policy -----------------------------------------------------------------------------------------------------
struct PolicyPattern {
    std::string text;                    // as written
    std::wstring glob;                   // lower case, backslashes
    std::shared_ptr<std::wregex> re;     // "re:" patterns
    bool matches(const std::wstring& subject) const   // subject: lower case, backslashes. May throw (std::regex_error: complexity / stack)
    {
        if (re) return std::regex_search(subject, *re);
        return policyGlob(glob.c_str(), subject.c_str());
    }
};

struct PolicyRule {
    bool allow = false;
    std::vector<PolicyPattern> exe, path;
    std::string reason;
};

struct PolicyName {
    PolicyPattern name;
    std::string exe;                     // template: {NAME} / {name}
    std::string about;
};

struct Policy {
    bool present = false;                // false: no policy file (every program allowed but an unreadable image)
    std::string source;                  // where it came from (a path), for messages
    bool defaultAllow = true;
    std::vector<PolicyRule> rules;
    std::vector<PolicyName> names;
    std::vector<std::string> keepOff;    // monitors.keep_off as written, plus the layer under's (policyAddUnder)
    std::shared_ptr<const Policy> under; // a policy that applies as well (the per-user file under a given one): a program must pass both
};

// under applies beneath top as well: top's verdict first, then under's; under's keep_off entries join top's; names: top's, then under's.
inline void policyAddUnder(Policy& top, Policy under)
{
    for (auto& k : under.keepOff) {
        bool have = false;
        for (auto& t : top.keepOff) if (t == k) have = true;
        if (!have) top.keepOff.push_back(k);
    }
    top.under = std::make_shared<const Policy>(std::move(under));
}

inline bool policyPattern(const std::string& text, PolicyPattern& p, std::string& err)
{
    p.text = text;
    if (text.empty()) { err = "an empty pattern"; return false; }
    if (text.rfind("re:", 0) == 0) {
        try {
            p.re = std::make_shared<std::wregex>(policyWide(text.substr(3)), std::regex::ECMAScript | std::regex::icase);
        } catch (const std::regex_error& e) {
            err = "bad regular expression \"" + text.substr(3) + "\" (" + e.what() + ")";
            return false;
        }
        return true;
    }
    p.glob = policyLower(policyWide(text));
    for (auto& c : p.glob) if (c == L'/') c = L'\\';
    return true;
}

inline bool policyPatterns(const JVal& v, const std::string& where, std::vector<PolicyPattern>& out, std::string& err)
{
    std::vector<const JVal*> items;
    if (v.kind == JVal::Str) items.push_back(&v);
    else if (v.kind == JVal::Arr) for (auto& x : v.a) items.push_back(&x);
    if (items.empty()) { err = where + ": a pattern or a non-empty list of patterns"; return false; }
    for (auto* x : items) {
        if (x->kind != JVal::Str) { err = where + ": patterns are strings"; return false; }
        PolicyPattern p;
        if (!policyPattern(x->s, p, err)) { err = where + ": " + err; return false; }
        out.push_back(std::move(p));
    }
    return true;
}

inline bool policyKeysKnown(const JVal& v, std::initializer_list<const char*> known, const std::string& where, std::string& err)
{
    for (auto& kv : v.o) {
        if (kv.first == "_comment") continue;   // the one comment key; any other key is checked (a typo such as "_exe" must not widen a rule)
        bool ok = false;
        for (auto k : known) if (kv.first == k) ok = true;
        if (!ok) { err = where + ": unknown key \"" + kv.first + "\""; return false; }
    }
    return true;
}

// The policy file's text (UTF-8) -> p. false: err says what is wrong (the caller refuses to run with a broken policy).
inline bool parsePolicy(const std::string& text, Policy& p, std::string& err)
{
    p = Policy{};
    JVal root;
    if (!JReader(text).parse(root, err)) { err = "not valid JSON: " + err; return false; }
    if (root.kind != JVal::Obj) { err = "the policy is a JSON object"; return false; }
    if (!policyKeysKnown(root, { "vcursor_policy", "default", "rules", "targets", "monitors" }, "policy", err)) return false;
    const JVal* ver = root.get("vcursor_policy");
    if (!ver || ver->kind != JVal::Num || ver->n != 1) { err = "\"vcursor_policy\": 1 is required (the format version)"; return false; }
    if (const JVal* d = root.get("default")) {
        if (d->kind != JVal::Str || (d->s != "allow" && d->s != "deny")) { err = "\"default\" is \"allow\" or \"deny\""; return false; }
        p.defaultAllow = d->s == "allow";
    }
    if (const JVal* rs = root.get("rules")) {
        if (rs->kind != JVal::Arr) { err = "\"rules\" is a list"; return false; }
        for (size_t i = 0; i < rs->a.size(); ++i) {
            const JVal& r = rs->a[i];
            std::string where = "rules[" + std::to_string(i) + "]";
            if (r.kind != JVal::Obj) { err = where + ": a rule is an object"; return false; }
            if (!policyKeysKnown(r, { "action", "exe", "path", "reason" }, where, err)) return false;
            PolicyRule rule;
            const JVal* a = r.get("action");
            if (!a || a->kind != JVal::Str || (a->s != "allow" && a->s != "deny")) { err = where + ": \"action\" is \"allow\" or \"deny\""; return false; }
            rule.allow = a->s == "allow";
            const JVal* e = r.get("exe");
            const JVal* pa = r.get("path");
            if (!e && !pa) { err = where + ": give \"exe\" or \"path\" (or both)"; return false; }
            if (e && !policyPatterns(*e, where + ".exe", rule.exe, err)) return false;
            if (pa && !policyPatterns(*pa, where + ".path", rule.path, err)) return false;
            if (const JVal* why = r.get("reason")) {
                if (why->kind != JVal::Str) { err = where + ": \"reason\" is a string"; return false; }
                rule.reason = why->s;
            }
            p.rules.push_back(std::move(rule));
        }
    }
    if (const JVal* ts = root.get("targets")) {
        if (ts->kind != JVal::Arr) { err = "\"targets\" is a list"; return false; }
        for (size_t i = 0; i < ts->a.size(); ++i) {
            const JVal& t = ts->a[i];
            std::string where = "targets[" + std::to_string(i) + "]";
            if (t.kind != JVal::Obj) { err = where + ": a target is an object"; return false; }
            if (!policyKeysKnown(t, { "name", "exe", "about" }, where, err)) return false;
            PolicyName n;
            const JVal* nm = t.get("name");
            const JVal* ex = t.get("exe");
            if (!nm || nm->kind != JVal::Str || !policyPattern(nm->s, n.name, err)) { err = where + ": \"name\" is a pattern" + (err.empty() ? "" : " (" + err + ")"); return false; }
            if (!ex || ex->kind != JVal::Str || ex->s.empty() || ex->s.find_first_of("*?\\/") != std::string::npos) {
                err = where + ": \"exe\" is a file name (no wildcards, no folder), {NAME} / {name} stand for the name";
                return false;
            }
            n.exe = ex->s;
            if (const JVal* ab = t.get("about")) {
                if (ab->kind != JVal::Str) { err = where + ": \"about\" is a string"; return false; }
                n.about = ab->s;
            }
            p.names.push_back(std::move(n));
        }
    }
    if (const JVal* m = root.get("monitors")) {
        if (m->kind != JVal::Obj) { err = "\"monitors\" is an object"; return false; }
        if (!policyKeysKnown(*m, { "keep_off" }, "monitors", err)) return false;
        if (const JVal* k = m->get("keep_off")) {
            if (k->kind != JVal::Arr) { err = "monitors.keep_off is a list"; return false; }
            for (auto& x : k->a) {
                if (x.kind != JVal::Str || x.s.empty()) { err = "monitors.keep_off: \"primary\" or a monitor device name such as \\\\.\\DISPLAY2"; return false; }
                p.keepOff.push_back(x.s);
            }
        }
    }
    p.present = true;
    return true;
}

struct PolicyVerdict {
    bool allowed = true;
    int rule = -1;          // the matching rule's index; -1 the default, -2 the built-in refusal of an unreadable image, -3 a judge error
    int layer = 0;          // which policy decided a refusal: 0 the top one, 1 the one under it (the per-user file under a given one)
    std::string reason;     // for a refusal: "is ..." text to put after the program's name
};

inline PolicyVerdict judgeLayerText(const Policy& p, const std::wstring& imagePath)
{
    PolicyVerdict v;
    std::wstring base = policyBaseName(imagePath);
    if (base.empty()) { v.allowed = false; v.rule = -2; v.reason = "cannot be identified (its image name could not be read)"; return v; }
    if (!p.present) return v;
    std::wstring path = policyLower(imagePath), exe = policyLower(base);
    for (auto& c : path) if (c == L'/') c = L'\\';
    for (size_t i = 0; i < p.rules.size(); ++i) {
        const PolicyRule& r = p.rules[i];
        bool m = true;
        if (!r.exe.empty()) { bool any = false; for (auto& x : r.exe) if (x.matches(exe)) any = true; m = m && any; }
        if (!r.path.empty()) { bool any = false; for (auto& x : r.path) if (x.matches(path)) any = true; m = m && any; }
        if (!m) continue;
        v.allowed = r.allow;
        v.rule = (int)i;
        if (!r.allow) v.reason = r.reason.empty() ? "is protected by the target policy (rule " + std::to_string(i + 1) + ")" : r.reason;
        return v;
    }
    v.allowed = p.defaultAllow;
    if (!v.allowed) v.reason = "is not allowed by the target policy (no rule allows it; \"default\": \"deny\")";
    return v;
}

// Every layer must allow the program: the first refusal (top first) is the verdict; when all allow, the top layer's verdict.
inline PolicyVerdict judgeImageText(const Policy& p, const std::wstring& imagePath)
{
    PolicyVerdict v = judgeLayerText(p, imagePath);
    if (!v.allowed || !p.under) return v;
    PolicyVerdict u = judgeImageText(*p.under, imagePath);
    if (u.allowed) return v;
    u.layer += 1;
    return u;
}

// The judge never throws: a pattern that throws while matching (std::regex: complexity / stack limits) means deny (rule -3). In the DLL it
// runs on the target's init thread, where an exception would end the app.
inline PolicyVerdict judgeImage(const Policy& p, const std::wstring& imagePath)
{
    PolicyVerdict v;
    try { return judgeImageText(p, imagePath); }
    catch (const std::exception& e) { v.reason = std::string("cannot be judged: a pattern of the target policy failed while matching (") + e.what() + ")"; }
    catch (...) { v.reason = "cannot be judged: a pattern of the target policy failed while matching"; }
    v.allowed = false;
    v.rule = -3;
    return v;
}

// The long form of a path (8.3 short names expanded: "C:\PROGRA~1\VENDOR~1\APP~1.EXE"), unchanged when it cannot be expanded.
inline std::wstring policyLongPath(const std::wstring& path)
{
    if (path.empty()) return path;
    DWORD n = GetLongPathNameW(path.c_str(), nullptr, 0);
    if (!n) return path;
    std::wstring out(n, L'\0');
    DWORD got = GetLongPathNameW(path.c_str(), out.data(), n);
    if (!got || got >= n) return path;
    out.resize(got);
    return out;
}

// A running program's image path, judged by its long form and by the form it was started with: refused when either is refused (a short
// name must not slip past a rule written for the long one).
inline PolicyVerdict judgeImageFile(const Policy& p, const std::wstring& imagePath)
{
    std::wstring longPath = policyLongPath(imagePath);
    PolicyVerdict v = judgeImage(p, longPath);
    if (!v.allowed || longPath == imagePath) return v;
    PolicyVerdict s = judgeImage(p, imagePath);
    return s.allowed ? v : s;
}

// ---- where the policy files are --------------------------------------------------------------------------------------
// The given policy: --policy <file>, else VCURSOR_POLICY, else vcursor-policy.json in besideDir (the folder of vcursor.exe), else none.
// The per-user file %USERPROFILE%\.vcursor\policy.json (the account's profile folder as the shell knows it, whatever the environment
// says) applies whenever it exists, under the given one (or alone); when the profile folder cannot be found, nothing runs. A file counts
// as there unless the system says it does not exist: one that exists but cannot be read is found, and then stops the caller.
struct PolicyLocation {
    std::wstring path;      // empty: none given
    const char* via = "";   // "--policy" | "VCURSOR_POLICY" | "beside-exe" | "per-user" (no spaces: a key=value token)
};

// "" when the account's profile folder cannot be found (the caller then refuses to run: the per-user layer cannot be checked).
inline std::wstring policyUserFile()
{
    PWSTR prof = nullptr;
    std::wstring out;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Profile, KF_FLAG_DONT_VERIFY, nullptr, &prof)) && prof && *prof)
        out = std::wstring(prof) + L"\\.vcursor\\policy.json";
    if (prof) CoTaskMemFree(prof);
    return out;
}

inline bool policyFileThere(const std::wstring& path)
{
    if (path.empty()) return false;
    if (GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES) return true;
    DWORD e = GetLastError();
    return e != ERROR_FILE_NOT_FOUND && e != ERROR_PATH_NOT_FOUND && e != ERROR_INVALID_NAME && e != ERROR_BAD_NETPATH;
}

inline PolicyLocation policyLocate(const std::wstring& given, const std::wstring& besideDir)
{
    PolicyLocation l;
    if (!given.empty()) { l.path = given; l.via = "--policy"; return l; }
    DWORD n = GetEnvironmentVariableW(L"VCURSOR_POLICY", nullptr, 0);   // any length
    if (n > 1) {
        std::wstring env(n, L'\0');
        DWORD got = GetEnvironmentVariableW(L"VCURSOR_POLICY", env.data(), n);
        if (got && got < n) { env.resize(got); l.path = env; l.via = "VCURSOR_POLICY"; return l; }
    }
    std::wstring beside = besideDir.empty() ? L"" : besideDir + L"\\vcursor-policy.json";
    if (policyFileThere(beside)) { l.path = beside; l.via = "beside-exe"; return l; }
    return l;
}

inline std::wstring policyFullPath(const std::wstring& path)
{
    DWORD n = GetFullPathNameW(path.c_str(), 0, nullptr, nullptr);
    if (!n) return path;
    std::wstring full(n, L'\0');
    DWORD got = GetFullPathNameW(path.c_str(), n, full.data(), nullptr);
    if (!got || got >= n) return path;
    full.resize(got);
    return full;
}

// A policy file's text (at most 200 KB). false: err.
inline bool policyReadFile(const std::wstring& path, std::string& text, std::string& err)
{
    text.clear();
    HANDLE f = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr);
    if (f == INVALID_HANDLE_VALUE) { err = "cannot read the target policy file (error " + std::to_string(GetLastError()) + ")"; return false; }
    char buf[8192];
    DWORD n = 0;
    bool ok = true;
    while ((ok = ReadFile(f, buf, sizeof buf, &n, nullptr) != FALSE) && n) {
        text.append(buf, n);
        if (text.size() > 200 * 1024) { CloseHandle(f); err = "the target policy file is larger than 200 KB"; return false; }
    }
    CloseHandle(f);
    if (!ok) { err = "cannot read the target policy file"; return false; }
    return true;
}

// One policy file in effect: where, how it was found, its text.
struct PolicyLayer {
    std::wstring path;
    std::string via, text;
};

// Every policy in effect, top first: the given one (policyLocate), then the per-user file userFile when it exists and is another file.
// -> p (the top layer with the others under it; "no policy" when there is none) and the layers (for the DLL hand-over). false: err names
// the file that cannot be read or parsed, or says the profile folder is unknown (userFile ""): the caller must not run, a broken or
// unknown file never means "no protection". Callers pass policyUserFile() (policyLoad); the unit tests pass a path of their own.
inline bool policyLoadFrom(const std::wstring& given, const std::wstring& besideDir, const std::wstring& userFile, Policy& p,
                           std::vector<PolicyLayer>& layers, std::string& err)
{
    p = Policy{};
    layers.clear();
    if (userFile.empty()) {
        err = "cannot find this account's profile folder, so the per-user policy (%USERPROFILE%\\.vcursor\\policy.json) cannot be checked; nothing runs";
        return false;
    }
    PolicyLocation g = policyLocate(given, besideDir);
    if (!g.path.empty()) layers.push_back({ policyFullPath(g.path), g.via, "" });
    std::wstring user = userFile;
    if (policyFileThere(user)) {
        user = policyFullPath(user);
        if (layers.empty() || _wcsicmp(layers[0].path.c_str(), user.c_str()) != 0) layers.push_back({ user, "per-user", "" });
        else layers[0].via = "per-user";   // the given file is the per-user file: one layer, and it is the per-user one (the DLL checks that)
    }
    std::vector<Policy> parsed(layers.size());
    for (size_t i = 0; i < layers.size(); ++i) {
        std::string where = policyNarrow(layers[i].path) + " (" + layers[i].via + ")", e;
        if (!policyReadFile(layers[i].path, layers[i].text, e)) { err = e + ": " + where + "; nothing runs without it"; return false; }
        if (!parsePolicy(layers[i].text, parsed[i], e)) { err = where + ": " + e + "; nothing runs until it is fixed"; return false; }
        parsed[i].source = policyNarrow(layers[i].path);
    }
    for (size_t i = parsed.size(); i-- > 1;) policyAddUnder(parsed[i - 1], std::move(parsed[i]));
    if (!parsed.empty()) p = std::move(parsed[0]);
    return true;
}

inline bool policyLoad(const std::wstring& given, const std::wstring& besideDir, Policy& p, std::vector<PolicyLayer>& layers, std::string& err)
{
    return policyLoadFrom(given, besideDir, policyUserFile(), p, layers, err);
}

// Every target name the policies in effect define: the top layer's first, then the ones under it.
inline std::vector<const PolicyName*> policyAllNames(const Policy& p)
{
    std::vector<const PolicyName*> out;
    for (const Policy* l = &p; l; l = l->under.get())
        for (auto& t : l->names) out.push_back(&t);
    return out;
}

// --target <name>: the program file name the policy gives that name (the top layer's names first). false: err (no policy, no such name).
inline bool resolvePolicyNameText(const Policy& p, const std::string& name, std::wstring& exe, std::string& err)
{
    if (!p.present) { err = "--target " + name + ": no policy file defines target names (use --pid or --title, or see docs/policy.md)"; return false; }
    std::wstring n = policyLower(policyWide(name));
    std::vector<const PolicyName*> all = policyAllNames(p);
    for (auto* tp : all) {
        const PolicyName& t = *tp;
        if (!t.name.matches(n)) continue;
        std::string up = name, out;
        for (auto& ch : up) ch = (char)toupper((unsigned char)ch);
        for (size_t i = 0; i < t.exe.size();) {
            if (t.exe.compare(i, 6, "{NAME}") == 0) { out += up; i += 6; }
            else if (t.exe.compare(i, 6, "{name}") == 0) { out += name; i += 6; }
            else out += t.exe[i++];
        }
        exe = policyWide(out);
        return true;
    }
    err = "--target " + name + ": the policy defines no such name";
    if (!all.empty()) {
        err += " (names:";
        for (auto* t : all) err += " " + (t->about.empty() ? t->name.text : t->about) + ";";
        err.back() = ')';
    }
    return false;
}

inline bool resolvePolicyName(const Policy& p, const std::string& name, std::wstring& exe, std::string& err)
{
    try { return resolvePolicyNameText(p, name, exe, err); }
    catch (...) { err = "--target " + name + ": a name pattern of the target policy failed while matching"; return false; }
}

// What the injector hands to the DLL: a named file mapping Local\vcursor-policy-<pid> holding "vcursor-policy 2\n" and then, per layer, top
// first: "<source>\n<byte count>\n<policy text>" (no layer: no policy file). The DLL refuses itself when there is none (it was not loaded by
// vcursor.exe).
inline std::wstring policyMappingName(DWORD pid) { return L"Local\\vcursor-policy-" + std::to_wstring(pid); }
constexpr size_t kPolicyMappingBytes = 512 * 1024;

inline std::string policyHandover(const std::vector<PolicyLayer>& layers)
{
    std::string h = "vcursor-policy 2\n";
    for (auto& l : layers) h += policyNarrow(l.path) + " (" + l.via + ")\n" + std::to_string(l.text.size()) + "\n" + l.text;
    return h;
}

// One layer as it arrived: its source line ("<path> (<via>)") and its text.
struct HandoverLayer {
    std::string source, text;
};

// The hand-over's text -> p (layers as policyLoad builds them), sources ("a (via), b (via)", "" for none) and the layers as they arrived.
// false: err.
inline bool policyFromHandover(const std::string& h, Policy& p, std::string& sources, std::vector<HandoverLayer>& got, std::string& err)
{
    p = Policy{};
    sources.clear();
    got.clear();
    const std::string head = "vcursor-policy 2\n";
    if (h.rfind(head, 0) != 0) { err = "a malformed policy hand-over"; return false; }
    std::vector<Policy> parsed;
    for (size_t at = head.size(); at < h.size();) {
        size_t a = h.find('\n', at), b = a == std::string::npos ? a : h.find('\n', a + 1);
        if (b == std::string::npos) { err = "a malformed policy hand-over"; return false; }
        std::string source = h.substr(at, a - at), count = h.substr(a + 1, b - a - 1);
        if (count.empty() || count.size() > 7 || count.find_first_not_of("0123456789") != std::string::npos) { err = "a malformed policy hand-over"; return false; }
        size_t n = (size_t)std::stoul(count);
        if (n > h.size() - (b + 1)) { err = "a malformed policy hand-over"; return false; }
        parsed.emplace_back();
        std::string e;
        if (!parsePolicy(h.substr(b + 1, n), parsed.back(), e)) { err = "a policy it cannot parse (" + source + ": " + e + ")"; return false; }
        parsed.back().source = source;
        got.push_back({ source, h.substr(b + 1, n) });
        sources += (sources.empty() ? "" : ", ") + source;
        at = b + 1 + n;
    }
    for (size_t i = parsed.size(); i-- > 1;) policyAddUnder(parsed[i - 1], std::move(parsed[i]));
    if (!parsed.empty()) p = std::move(parsed[0]);
    return true;
}

// Why a hand-over that parsed is still refused in the target, "" when it may be used. The per-user file userFile (policyUserFile()) applies
// whenever it exists, so the hand-over must carry it as vcursor.exe does: a layer "<its full path> (per-user)" whose text is the file's text
// now. A hand-over without it (a hand-made injection) is refused, and so is any when the account's profile folder is unknown.
inline std::string policyHandoverGap(const std::vector<HandoverLayer>& got, const std::wstring& userFile)
{
    if (userFile.empty()) return "cannot find this account's profile folder (the per-user policy cannot be checked)";
    if (!policyFileThere(userFile)) return "";
    std::string want = policyNarrow(policyFullPath(userFile)) + " (per-user)", text, e;
    for (auto& l : got) {
        if (_stricmp(l.source.c_str(), want.c_str()) != 0) continue;
        if (!policyReadFile(userFile, text, e)) return "the per-user policy cannot be read here (" + e + ")";
        if (l.text != text) return "the per-user policy in the hand-over is not the text of " + policyNarrow(userFile);
        return "";
    }
    return "a policy hand-over without this account's per-user policy (" + policyNarrow(userFile) + " exists)";
}

} // namespace vcursor
