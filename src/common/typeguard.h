// SPDX-License-Identifier: GPL-3.0-only
// see LICENSE (additional term on the name)
// Whether a `type` step may be sent: the keys go to the virtual focus (or, with no usable focus, to the foreground top-level, where they become key
// commands of the app). Pure functions (no Win32 calls), so every case is unit-tested: `vcursor.exe _selftest typeguard` (src/exe/main.cpp,
// run by tools/test-batch2.ps1 section typeguard). The Win32 side that gathers the facts is typeGuard() in src/exe/main.cpp, and the text is sent one code
// point at a time with the check before each (a field recreated after every character drops the focus in the middle of a string).
// Allowed only when ALL hold: the DLL reports a virtual focus that is alive and the target's; it is under the top-level the DLL routes keys into;
// no native popup menu (#32768) of the target is open (keys would go to the menu); and the focus is a text input: class Edit or RichEdit*
// (any case), or it owns its thread's caret (a custom-drawn field that shows one). `type-raw` / `type --any-focus` skips all of this.
#pragma once
#include <cctype>
#include <string>
#include <vector>

namespace vcursor {

struct TypeFacts {
    bool focusSet = false;      // status focus= names a window
    bool focusAlive = false;    // ... which still exists
    bool focusOwned = false;    // ... and belongs to the target
    bool underRoot = false;     // GetAncestor(focus, GA_ROOT) is the top-level keys are routed into
    bool popupOpen = false;     // a visible #32768 of the target
    bool ownsCaret = false;     // GetGUIThreadInfo(thread of focus).hwndCaret == focus
    bool syncTimedOut = false;  // the target had not worked through earlier input within the bound
    std::string focusHex, rootHex, focusClass, focusText;
};

inline std::string typeLower(std::string s)
{
    for (auto& c : s) c = (char)tolower((unsigned char)c);
    return s;
}

inline bool isTextClass(const std::string& cls)
{
    std::string c = typeLower(cls);
    return c == "edit" || c.rfind("richedit", 0) == 0;
}

// Why the keys must not go, "" when they may.
inline std::string typeWhy(const TypeFacts& f)
{
    std::string why;
    if (!f.focusSet) why = "the target has no virtual focus (the keys would go to the foreground window " + f.rootHex + " as key commands)";
    else if (!f.focusAlive || !f.focusOwned) why = "the virtual focus " + f.focusHex + " is gone or not a window of the target";
    else if (f.popupOpen) why = "a popup menu is open (the keys would go to the menu)";
    else if (!f.underRoot) why = "the focus " + f.focusHex + " is not under the foreground window " + f.rootHex + " (the keys go to that window)";
    else if (!isTextClass(f.focusClass) && !f.ownsCaret) {
        std::string t;
        for (char c : f.focusText) { if (t.size() >= 40) { t += "..."; break; } t += (c == '"' || c == '\n' || c == '\r') ? ' ' : c; }
        why = "the focus " + f.focusHex + " class=" + f.focusClass + " text=\"" + t + "\" is not a text field";
    }
    if (!why.empty() && f.syncTimedOut) why += "; the target was still busy (its earlier input may not be processed yet, so the focus may be stale)";
    return why;
}

// One line: before the first character `type refused (nothing typed): ...`, later `type stopped (<k> of <n> characters typed): ...` (code points).
inline std::string typeLine(const std::string& why, size_t typed, size_t total)
{
    std::string head = typed == 0 ? "type refused (nothing typed): " : "type stopped (" + std::to_string(typed) + " of " + std::to_string(total) + " characters typed): ";
    return head + why + ". Click into the text field and retry" + (typed == 0 ? "" : " with the rest") + " (`windows` shows focus-class), or use a `type-raw` step (CLI: `type --any-focus`) to send the keys to whatever has the focus";
}

// "" when the next character may go, else the whole line; `typed` characters of `total` are already sent.
inline std::string typeVerdict(const TypeFacts& f, size_t typed = 0, size_t total = 0)
{
    std::string why = typeWhy(f);
    return why.empty() ? "" : typeLine(why, typed, total);
}

inline std::string typeRefusal(const TypeFacts& f) { return typeVerdict(f); }

// The target did not drain its input within the step's total wait (kTypeBusyBudgetMs): the focus cannot be told per character any more.
static const int kTypeBusyBudgetMs = 10000;
inline std::string typeBusyLine(size_t typed, size_t total)
{
    return typeLine("the target stayed busy (its input did not drain within " + std::to_string(kTypeBusyBudgetMs / 1000) + " s in total), so the focus cannot be checked", typed, total);
}

// The text as code points (UTF-8 sequences kept whole, so a surrogate pair of UTF-16 is one piece); a broken sequence is cut at what is there.
inline std::vector<std::string> typeCodePoints(const std::string& u8)
{
    std::vector<std::string> v;
    for (size_t i = 0; i < u8.size();) {
        unsigned char b = (unsigned char)u8[i];
        size_t n = b >= 0xF0 ? 4 : b >= 0xE0 ? 3 : b >= 0xC0 ? 2 : 1, j = i + 1;
        while (j < u8.size() && j < i + n && ((unsigned char)u8[j] & 0xC0) == 0x80) ++j;
        v.push_back(u8.substr(i, j - i));
        i = j;
    }
    return v;
}

} // namespace vcursor
