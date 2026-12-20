# SPDX-License-Identifier: GPL-3.0-only
# see LICENSE (additional term on the name)
"""vcursor MCP server (stdio): drive one Win32 app with its own virtual cursor and keyboard, without touching the real mouse, keyboard
or foreground window. Wraps vcursor.exe; the agents' guide is USAGE.md, the target policy docs/policy.md.

  python mcp/server.py [--policy <file>] [--require-policy]

--policy names the target policy file (else VCURSOR_POLICY, else vcursor-policy.json beside vcursor.exe); the per-user file
%USERPROFILE%\\.vcursor\\policy.json applies as well whenever it exists, and a given policy can only add restrictions to it (docs/policy.md).
Without any policy every program may be targeted. --require-policy (or VCURSOR_REQUIRE_POLICY=1) makes "no policy at all" an error. The
server checks the policies when it starts and does not start with a policy file that is missing, unreadable or broken.
"""
import argparse
import asyncio
import json
import os
import re
import subprocess
import sys
import threading
from pathlib import Path
from typing import Annotated, Literal, Optional, Union

from mcp.server.fastmcp import FastMCP, Image
from mcp.types import CallToolResult, TextContent
from pydantic import Field

import cli as vc

INSTRUCTIONS = (
    "Drive one Win32 app through its own virtual cursor and keyboard: the real mouse, keyboard and foreground window stay with the user, "
    "and the app may sit behind other windows. Name the target with exactly one of pid | title (substring of the window title) | target "
    "(a name the policy file defines). The first act call attaches by itself. Cheapest first (every returned image stays in context for later turns): "
    "1) `windows` (text: top-level windows, virtual foreground/focus, and open #32768 popup menu items with `at=x,y` click centers — read after `rclick` instead of screenshotting). "
    "2) `shot(compare=\"prev\"|<path>)` (text-only pixel diff, 0 image tokens: settles asynchronously by default up to 1500 ms, accepts `ignore=[[x,y,w,h], ...]` for live meters/carets, "
    "and lists target top-level windows that appeared/disappeared so popups and dialogs opened by the click are caught; one a timer or worker thread opens later can still be missed: add `wait-idle` or a `wait` for those). "
    "3) Small crop: `act(..., screenshot_after=\"changed\")` (crops to changed bounding box + margin vs prev, or falls back to half-size full window if scattered/large), "
    "`screenshot_after=\"around_cursor\"` (400x300 around last pointer, ~160 tokens), `screenshot_after=[x,y,w,h]`, or `shot(changed=True)` / `shot(around_cursor=True)` / `shot(region=...)`. "
    "4) Full-window `shot` last (defaults to scale=0.5; pass scale=1 or screenshot_after=true only when full-window pixels are needed). "
    "Important: `unchanged` and partial shots (`around_cursor`, `changed`, `region`) steer the next step only — a pass / final verification requires a full-window shot or a reference-image (`compare=<path>`) compare. "
    "Coordinates are pixels of the full-window shot at scale 1 (same origin); a scaled or region shot says how to map back. "
    "Batch every step you are sure of in one `act` call and look once at the end. Never use real desktop input (a computer-use tool, SendInput, SendKeys ...) on the same app: "
    "it moves the user's cursor, and a real click into the app ends the session (auto-detached). A `refused:` error means the target policy protects that program: do not try to get round it.")

_TOOLS = []   # the tools, registered on the server main() builds once the policy is checked (its target names go into the instructions)


def _tool(fn):
    _TOOLS.append(fn)
    return fn

_locks = vc.TargetLocks()   # one command at a time PER TARGET (virtual cursor + shot baseline are per process); status/windows take none
_cli = None
_cli_lock = threading.Lock()

Pid = Annotated[Optional[int], Field(description="process id of the target")]
TargetName = Annotated[Optional[str], Field(description="a target name defined by the policy file (`vcursor policy` lists them); use pid or title otherwise")]
Title = Annotated[Optional[str], Field(description="substring of the target window's title (case-insensitive)")]


def _get():
    global _cli
    if _cli is None:
        with _cli_lock:
            if _cli is None:
                _cli = vc.Cli()
    return _cli


_STALE_TARGET_RE = re.compile(
    r"no visible top-level window|no process \d+|has exited|not the process that was selected|"
    r"cannot open process|no pipe |pipe closed|did not open its pipe|no window to capture|"
    r"pipe write failed|timeout waiting for the target|did not answer",
    re.I,
)


def _run(fn, key=None):
    """Blocking work off the event loop; every failure becomes one error text. key: the target as named (pid / target / title) when the
    call drives the app. The lock is per PROCESS: the name is resolved to its pid first, so the same app named by pid and by title is one
    lock, and the CLI is then told that pid (the name is not resolved a second time). Calls on one process run one after the other, others (and read-only
    calls, key None) do not wait."""
    def go():
        c = None
        pid = None
        try:
            if key is None:
                return fn(_get())
            c = _get()
            pid = c.resolve(key)   # None: the name resolves to nothing, the call fails by itself; the name is the key then
            with _locks.get(("pid", pid) if pid else key):
                res = fn(c.pinned(pid))   # the command goes to the process that is locked (--pid), not to the name resolved again
            if pid and key[0] == "target" and isinstance(res, CallToolResult) and res.isError:
                err_txt = "\n".join(getattr(x, "text", "") for x in res.content)
                if _STALE_TARGET_RE.search(err_txt) and hasattr(c, "invalidate"):
                    c.invalidate(key, pid)
            return res
        except vc.VcursorError as e:
            if c is not None and pid and key is not None and key[0] == "target" and _STALE_TARGET_RE.search(str(e)) and hasattr(c, "invalidate"):
                c.invalidate(key, pid)
            raise RuntimeError(str(e)) from None
    return asyncio.to_thread(go)


def _key(pid, target, title):
    if pid not in (None, ""):
        return ("pid", pid)
    if target not in (None, ""):
        return ("target", str(target).strip().upper())
    return ("title", str(title))


def _img(png):
    return Image(data=png, format="png").to_image_content()


@_tool
async def attach(pid: Pid = None, target: TargetName = None, title: Title = None,
                 name: Annotated[str, Field(description="label shown on the virtual cursor")] = "agent",
                 color: Annotated[Optional[str], Field(description="cursor colour rrggbb")] = None,
                 idle: Annotated[Optional[int], Field(description="seconds without commands before it lets go (default 600)")] = None,
                 overlay: Annotated[bool, Field(description="draw the virtual cursor on screen")] = True) -> str:
    """Inject vcursor into the target and start its virtual cursor. act / clipboard attach by themselves; use this to
    choose the label, colour or idle timeout. The real mouse and foreground are never touched."""
    def f(c):
        t = vc.Target(pid, target, title)
        return f"{t}\n{c.attach(t, name, color, idle, overlay)}"
    return await _run(f, _key(pid, target, title))


@_tool
async def status(pid: Pid = None, target: TargetName = None, title: Title = None) -> str:
    """Session state of the target (state=attached | detached | auto-detached ... and the virtual cursor position)."""
    def f(c):
        t = vc.Target(pid, target, title)
        return f"{t}\n{c.status(t)}"
    return await _run(f)


@_tool
async def windows(pid: Pid = None, target: TargetName = None, title: Title = None,
                  include_hidden: Annotated[bool, Field(description="also list the hidden top-level windows")] = False) -> str:
    """The window structure as text, no picture: the target's top-level windows (handle, MAIN = the one shots and clicks use, VFG =
    virtual foreground, visible / iconic, class, screen rect, zoomed / show state, title) and the virtual focus (control class
    and text). When any native right-click / context popup menu (#32768) is open, this also reads every menu item via MSAA
    (text, enabled/disabled, checked, submenu, offscreen, accel="...", rect, click center `at=x,y` relative to `origin=0x...`
    matching click coordinates; scrolled-out items omit `at=`). Read this before any shot, and after `rclick` to inspect and
    pick popup menu items without screenshotting the menu."""
    def f(c):
        t = vc.Target(pid, target, title)
        return f"{t}\n{c.windows(t, include_hidden)}"
    return await _run(f)


@_tool
async def detach(pid: Pid = None, target: TargetName = None, title: Title = None) -> str:
    """Give the app back: pass-through again, overlay gone. Do it when the work on the target is finished."""
    def f(c):
        t = vc.Target(pid, target, title)
        return f"{t}\n{c.detach(t)}"
    return await _run(f, _key(pid, target, title))


@_tool
async def act(steps: Annotated[list[str], Field(description=(
                   "One step per string, run in order, stopping at the first failure. Coordinates are window-shot pixels. "
                   "click X Y | dblclick X Y | rclick X Y | move X Y; options for the clicks: --hold alt,ctrl,shift. "
                   "After `rclick` opens a native popup menu (#32768), call `windows` to read every item's text, state and `at=x,y` click point instead of taking a screenshot. "
                   "drag X0 Y0 X1 Y1 [--steps n] [--hold ctrl] [--press-mid alt]. wheel X Y DELTA [--count n] [--hold ctrl] [--h] "
                   "(120 = one notch away from you). key ctrl+s (one combo). type any text (rest of the line, verbatim, one line; sent one character at a time, each only while the virtual focus is a text field: click into it first, `windows` shows focus-class; the step fails with `type refused` / `type stopped (k of n characters typed)`). type-raw any text (same, no focus check: sends the whole text at once to whatever has the focus, they may be key commands of the app). "
                   "menu File>Save (native menu bar item by text). wait MS. wait-idle [--timeout ms] [--hwnd 0x...]. "
                   "shot [--region X Y W H | --around-cursor [WxH] | --changed [margin]] [--scale N] [--no-cursor] [--settle [ms]] [--ignore x,y,w,h ...] [--tolerance N] (returns a picture in the middle of the batch); "
                   "shot --compare prev|<path> [--tolerance N] [--settle [ms]] [--ignore x,y,w,h ...] [--region X Y W H | --around-cursor [WxH]] (text-only pixel diff + new/closed windows, 0 image tokens). "
                   "Every step that takes coordinates and shot also take --hwnd 0x... : another top-level window of the target (an editor window, "
                   "handle from `windows`); its picture and its coordinates, not the main window's. "
                   "down/up [X Y] [--btn r] hold a button across steps; keydown alt / keyup alt hold a key across steps; move X Y --steps n "
                   "moves in n steps. A drag you can act on midway: keydown alt, down X0 Y0, move X1 Y1 --steps 10, key esc (or keyup alt, or "
                   "down --btn r / up --btn r), up, keyup alt. A drag from a title bar or window border and a click on a title bar's help button "
                   "are refused (system loops on the real mouse); the title-bar minimise / maximise / close buttons work."))],
              pid: Pid = None, target: TargetName = None, title: Title = None,
              screenshot_after: Annotated[Union[bool, str, Annotated[list[int], Field(min_length=4, max_length=4)]], Field(description=(
                  "end with a picture of the end state in the same call (also when a step fails: shows where it stopped). "
                  'Prefer "changed" (crops to the changed bounding box + 24 px margin vs the previous baseline, falling back to a half-size full window if scattered/large; or "changed:M" for custom margin M), '
                  '"around_cursor" (400x300 around the last pointer position, clamped to the window, ~160 image tokens; or "around_cursor:WxH"), '
                  "or an explicit region [x, y, w, h] in window-shot pixels. Avoid true (the whole window at scale 1, ~2,800 tokens on 1080p) unless the whole layout matters. "
                  'Default false: no picture (pair with `shot(compare="prev")` for a 0-image check). Partial shots steer intermediate steps only; '
                  "a final pass requires a full-window shot or a reference-image compare. For a zoomed shot end steps with `shot --region ... --scale 2`."))] = False
              ) -> CallToolResult:
    """Run a batch of input steps on the target's virtual cursor / keyboard in one call. Returns one line per step (and the
    pictures of any non-compare shot steps). A failure names the step and the reason; earlier steps have already happened. Batch the steps you are
    sure of in one call and verify cheaply at the end: `shot(compare="prev")` (0 image tokens), `screenshot_after="changed"`,
    `screenshot_after="around_cursor"` (400x300), or `screenshot_after=[x, y, w, h]` — not a full-window shot after every step.
    Note: `unchanged` and partial shots steer the next step only; a pass requires a full-window shot or a reference-image compare."""
    if not steps:
        raise RuntimeError("steps is empty")
    if len(steps) > 200:
        raise RuntimeError("at most 200 steps per call")

    def f(c):
        t = vc.Target(pid, target, title)
        fs_kind, fs_val = vc.final_shot_spec(screenshot_after)
        try:
            res = c.act(t, steps, final_shot=screenshot_after)
        except vc.StepError as e:
            msg = f"{e} (target {t})" + (f"; step {e.n - 1} and earlier were done" if e.n > 1 else "")
            content = [TextContent(type="text", text=msg)]
            if fs_kind != "none":
                try:
                    if fs_kind == "around_cursor":
                        png, info = c.shot(t, around_cursor=fs_val)
                    elif fs_kind == "changed":
                        png, info = c.shot(t, changed=fs_val, scale=None)
                    elif fs_kind == "region":
                        png, info = c.shot(t, region=fs_val)
                    else:
                        png, info = c.shot(t)
                    content[0].text += "\nthe picture is the window after the failure: " + vc.describe_shot(info)
                    content.append(_img(png))
                except vc.VcursorError as e2:
                    content[0].text += f"\n(no picture: {e2})"
            return CallToolResult(content=content, isError=True)
        head = str(t) if str(t).startswith("target ") else f"target {t}"   # "target pid 5", "target title 'x'", "target T"
        text = "\n".join([head, *[ln for ln, _ in res]])
        return CallToolResult(content=[TextContent(type="text", text=text), *[_img(png) for _, png in res if png]])
    return await _run(f, _key(pid, target, title))


@_tool
async def shot(pid: Pid = None, target: TargetName = None, title: Title = None,
               region: Annotated[Optional[list[int]], Field(description="[x, y, w, h] in window-shot pixels: only that part, enlarged by scale", min_length=4, max_length=4)] = None,
               around_cursor: Annotated[Union[bool, str], Field(description=(
                   'crop to a small box around the virtual cursor (clamped to the window): true = 400x300 (~160 image tokens), or "WxH" e.g. "500x400". '
                   "Default scale is 1. Mutually exclusive with region and changed. Cheaper than a full-window shot. "
                   "Partial shots only patch the visible crop into the prev baseline so later full-window compare='prev' never misses unseen changes."))] = False,
               changed: Annotated[Union[bool, int, str], Field(description=(
                   "crop to the bounding box of pixels that changed vs the previous baseline + margin (true = 24 px margin, or integer 0..4096 px). "
                   "Falls back to a half-size full window (scale=0.5) and says so in text if changes are too scattered/large, unchanged, resized, or no baseline exists. "
                   "Mutually exclusive with region, around_cursor, and compare. Updates the previous baseline (crop-only when cropped, full on fallback)."))] = False,
               scale: Annotated[Optional[float], Field(description=(
                   "1 = real size; >1 enlarges a region, <1 shrinks. Default: 0.5 for a full-window image, 1 with region / around_cursor / compare='prev', "
                   "auto-match 1x or 0.5x for compare=<path> (so references saved with default save_to are directly comparable), and 1 for changed crop / 0.5 on fallback. "
                   "Pass scale=1 for a full-window picture you check pixel by pixel"), gt=0)] = None,
               cursor: Annotated[Optional[Union[bool, str]], Field(description=(
                   "draw the virtual cursor into the picture (default: false when compare or save_to is set so saved references and diffs are cursor-free; "
                   "true for normal shots; ignored by compare='prev', which is always cursor-free)"))] = None,
               hwnd: Annotated[Optional[str], Field(description="hex handle of another top-level window of the target (from `windows`), e.g. an editor window: its own picture and coordinates")] = None,
               save_to: Annotated[Optional[str], Field(description="also write the PNG to this path (defaults to cursor=false so the saved PNG works directly as a compare reference)")] = None,
               compare: Annotated[Optional[str], Field(description=(
                   'no-image pixel diff (returns text only, 0 image tokens): "prev" compares against the previous shot of this window (cursor-free, '
                   'updates baseline — crop-only when cropped; returns no-prev on first call while saving baseline) and lists top-level windows of the target process that appeared (window+) '
                   'or disappeared (window-); or a PNG file path on disk (cursor-free by default, auto-matches 1x or default 0.5x references, also diffs embedded PNG window metadata so new/closed '
                   'top-level windows count as compare=changed; external PNGs without metadata treat any open extra window as changed). '
                   "Reports unchanged / changed, changed bounding boxes ALWAYS in full-window shot pixels at any scale or crop ready for a follow-up region shot, per-region pixel stats, and settle status. "
                   "If disabling settle (settle=0) right after an act, end the act with wait-idle or wait so the app finishes repainting first."))] = None,
               tolerance: Annotated[int, Field(description="per-channel RGB tolerance (0..255, default 0) for compare, changed, and settle", ge=0, le=255)] = 0,
               settle: Annotated[Optional[Union[bool, int, str]], Field(description=(
                   "wait for GUI threads to drain posted input (DLL sync when attached + all-thread WM_NULL probe) and stay quiet for 300 ms (two consecutive 150 ms matching intervals within tolerance, "
                   "excluding ignore) before comparing/cropping, up to timeout ms (0..30000). Default: 1500 ms when compare or changed is set, 0 (off) for plain shot. "
                   "Pass false or 0 to disable (if disabling after act, end the act with wait-idle); true = 1500 ms. "
                   "Reports settle=settled(...) or settle=timeout(...) still_changing=<boxes|ui-busy>."))] = None,
               ignore: Annotated[Optional[Union[list[list[int]], list[int]]], Field(description=(
                   "one [x, y, w, h] box or list of [[x, y, w, h], ...] boxes in window-shot pixels to exclude from settle, compare, and changed crop "
                   "(e.g. level meters, transport clock, blinking caret)."))] = None) -> list:
    """Screenshot or text-only pixel diff of the target window (works while covered or in the background).
    With compare="prev" or a PNG path, returns TEXT ONLY (0 image tokens: unchanged / changed + bounding boxes, pixel stats, settle status,
    and appeared/disappeared top-level windows). With changed=True, crops to the changed bounding box + margin vs the previous baseline (falling
    back to half-size full window when scattered/large). Without compare, returns one text line (origin, size, coordinate mapping, settle/changed notes)
    and one PNG image. Cheapest first: `windows` -> `shot(compare="prev")` -> `changed=True` / `around_cursor=True` / `region=[...]` -> full-window shot.
    Note: `unchanged` and partial shots steer the next step only; a pass requires a full-window shot or a reference-image compare."""
    try:
        ac = vc.parse_around_cursor(around_cursor)
        ch = vc.parse_changed(changed)
        st = vc.parse_settle(settle)
        igs = vc.parse_ignore(ignore)
        use_cursor = (False if (compare is not None or save_to is not None) else True) if cursor is None else vc.parse_bool(cursor, label="cursor")
    except vc.VcursorError as e:
        raise RuntimeError(str(e)) from None
    if sum(1 for x in (region, ac, ch is not None) if x) > 1:
        raise RuntimeError("shot: give at most one of region, around_cursor, or changed")
    if ch is not None and compare is not None:
        raise RuntimeError("shot: cannot combine changed and compare")
    if scale is not None:
        sc = scale
    elif ch is not None or (compare is not None and str(compare).strip() != "prev"):
        sc = None
    elif region or ac or compare == "prev":
        sc = 1.0
    else:
        sc = 0.5

    def f(c):
        t = vc.Target(pid, target, title)
        if compare is not None:
            out = c.shot_compare(t, compare, tuple(region) if region else None, ac, tolerance, sc, use_cursor, hwnd, save_to, settle=st, ignore=igs)
            return [f"{t}: {out}"]
        png, info = c.shot(t, tuple(region) if region else None, sc, use_cursor, hwnd, around_cursor=ac, changed=ch, settle=st, ignore=igs, tolerance=tolerance)
        if save_to:
            with open(save_to, "wb") as fh:
                fh.write(png)
        return [f"{t}: " + vc.describe_shot(info) + (f" saved={save_to}" if save_to else ""), Image(data=png, format="png")]
    return await _run(f, _key(pid, target, title))


@_tool
async def clipboard(action: Annotated[Literal["get", "set"], Field(description="get the target's clipboard text, or set it")],
                    text: Annotated[Optional[str], Field(description="text for set")] = None,
                    pid: Pid = None, target: TargetName = None, title: Title = None) -> str:
    """Read or write the target's own clipboard (the attached app has a private one; the user's real clipboard is untouched).
    Use it for copy / paste: set the text, then key ctrl+v."""
    def f(c):
        t = vc.Target(pid, target, title)
        return c.clipboard(t, action, text)
    return await _run(f, _key(pid, target, title))


def _check_policy(argv=None) -> str:
    """--policy / --require-policy -> the environment of every vcursor.exe this server starts; then `vcursor.exe policy` must accept the
    policy (found in vcursor.exe's order: docs/policy.md). Exits (the server does not start) when it does not, or when a required policy is
    missing. -> what the instructions add: the policy's target names."""
    ap = argparse.ArgumentParser(description="vcursor MCP server (stdio)")
    ap.add_argument("--policy", help="target policy file (JSON, docs/policy.md)")
    ap.add_argument("--require-policy", action="store_true", help="refuse to start without a policy file")
    a = ap.parse_args(argv)
    if a.policy:
        os.environ["VCURSOR_POLICY"] = str(Path(a.policy).resolve())
    if a.require_policy:
        os.environ["VCURSOR_REQUIRE_POLICY"] = "1"
    required = os.environ.get("VCURSOR_REQUIRE_POLICY", "0") not in ("", "0")
    try:
        exe = vc.find_exe()
    except vc.VcursorError as e:
        exe, missing = None, e
    try:
        layers = vc.policy_layers(exe)
    except vc.VcursorError as e:
        sys.exit(f"vcursor MCP server: {e}; not starting")
    for path, via in layers:   # readable JSON, checked here as well: also when vcursor.exe is not built yet
        try:
            json.loads(Path(path).read_text(encoding="utf-8-sig"))
        except Exception as e:
            sys.exit(f"vcursor MCP server: the target policy file {path} ({via}) cannot be used ({e}); not starting")
    if exe is None:
        if required and not layers:
            sys.exit(f"vcursor MCP server: a target policy is required and none is given; not starting ({missing})")
        print(f"vcursor MCP server: {missing}", file=sys.stderr)
        return ""
    r = subprocess.run([str(exe), "policy"], capture_output=True, encoding="utf-8", errors="replace", timeout=30,
                       stdin=subprocess.DEVNULL, creationflags=vc.CREATE_NO_WINDOW)
    if r.returncode != 0:
        sys.exit(f"vcursor MCP server: {(r.stderr or r.stdout).strip()}; not starting")
    for ln in [x for x in r.stdout.splitlines() if x.startswith(("ok ", "also "))] or ["policy ok"]:   # one line per policy file in effect
        print(f"vcursor MCP server: {ln}", file=sys.stderr)
    # the policy's target names go into the instructions, so the agent knows what `target` may be ("target <pattern> -> <exe>  (<about>)")
    names = list(dict.fromkeys(ln[len("target "):].strip() for ln in r.stdout.splitlines() if ln.startswith("target ")))
    return (" Target names this policy defines: " + "; ".join(names) + ".") if names else ""


def build_server(extra: str = "") -> FastMCP:
    """The FastMCP server with every tool, its instructions plus `extra` (the policy's target names)."""
    server = FastMCP("vcursor", instructions=INSTRUCTIONS + extra)
    for fn in _TOOLS:
        server.add_tool(fn)
    return server


if __name__ == "__main__":
    build_server(_check_policy()).run()
