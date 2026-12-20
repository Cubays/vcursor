# SPDX-License-Identifier: GPL-3.0-only
# see LICENSE (additional term on the name)
"""End-to-end check of the vcursor MCP server against vcursor-testtarget.exe, through the MCP stdio client.
  python mcp/test_client.py --out <dir> [--exe path\\to\\vcursor.exe]

The test target is copied to "vctest T.exe", and the server runs under a test policy this script writes (--policy, --require-policy):
target names are "vctest <name>.exe", so `target T` resolves to the copy, and "vctest A.exe" is protected (target A is checked for refusal
only). The test policy copies the deny rules and monitors.keep_off of a policy given when the script starts (VCURSOR_POLICY / beside vcursor.exe); the per-user policy file applies under it anyway. Only the MCP tools drive the target.
Exit code 0 when every check passes; the transcript is <out>\\mcp-session.txt.
"""
import argparse
import asyncio
import ctypes
import json
import os
import re
import shutil
import subprocess
import sys
import tempfile
import time
from pathlib import Path

from mcp import ClientSession, StdioServerParameters
from mcp.client.stdio import stdio_client

HERE = Path(__file__).resolve().parent
GUARD = HERE.parent / "tools" / "monitor-guard.ps1"
TARGET_POS = None   # the test target's main window (700 x 420): monitor-guard.ps1 Get-TestPos, set in __main__
results = []
transcript = []


def say(s=""):
    print(s)
    transcript.append(s)


def check(name, ok, detail=""):
    results.append(ok)
    say(f"{'PASS' if ok else 'FAIL'} {name}" + (f"  [{detail}]" if detail else ""))


def primary_guard(check):
    """One check of tools/monitor-guard.ps1, dot-sourced (it reads the monitor layout and the policy's monitors.keep_off now): exit 4 and a
    STOP line when a test window would touch a monitor test windows stay off. -> (exit code, output)."""
    r = subprocess.run(["powershell", "-NoProfile", "-ExecutionPolicy", "Bypass", "-Command", f". '{GUARD}'; {check}"],
                       capture_output=True, text=True, timeout=60)
    return r.returncode, (r.stdout + r.stderr).strip()


def kill_workers(exe):
    """Kills the `vcursor.exe serve` workers started from this test's exe (or its shadow copy, never another checkout's). -> how many."""
    sys.path.insert(0, str(HERE))
    import cli as _cli
    ps = ("$n = 0; Get-CimInstance Win32_Process -Filter \"Name='vcursor.exe'\" | Where-Object { $_.ExecutablePath -and "
          "($_.ExecutablePath -eq $env:VC_EXE -or $_.ExecutablePath.StartsWith($env:VC_SHADOW, [StringComparison]::OrdinalIgnoreCase)) -and "
          "$_.CommandLine -match ' serve$' } | ForEach-Object { Stop-Process -Id $_.ProcessId -Force; $n++ }; $n")
    r = subprocess.run(["powershell", "-NoProfile", "-Command", ps], capture_output=True, text=True, timeout=60,
                       env={**os.environ, "VC_EXE": str(Path(exe).resolve()), "VC_SHADOW": str(_cli.shadow_root(exe).resolve()) + "\\"})
    try:
        return int(r.stdout.strip().splitlines()[-1])
    except Exception:
        return 0


def text_of(res):
    return "\n".join(c.text for c in res.content if c.type == "text")


def images_of(res):
    return [c for c in res.content if c.type == "image"]


async def main(out: Path, exe: Path):
    out.mkdir(parents=True, exist_ok=True)
    tlog = out / "target.log"
    clilog = out / "cli.jsonl"
    for f in (tlog, clilog):
        f.unlink(missing_ok=True)
    work = Path(tempfile.mkdtemp(prefix="vcursor-mcp-test-"))
    tt = work / "vctest T.exe"   # image name that target T resolves to under the test policy
    shutil.copy(exe.parent / "vcursor-testtarget.exe", tt)
    code, msg = primary_guard(f"Assert-NewWindowOffAvoided {TARGET_POS[0]} {TARGET_POS[1]} 700 420 'MCP test target main window'")
    if code:   # checked before the window exists
        say(msg or f"STOP: primary guard exit {code}")
        return 4
    proc = subprocess.Popen([str(tt), "--log", str(tlog), "--pos", str(TARGET_POS[0]), str(TARGET_POS[1])])
    m = None
    for _ in range(100):   # up to 10 s: a busy machine starts it in well over a second
        time.sleep(0.1)
        m = re.search(r"main hwnd=(\w+)", tlog.read_text(encoding="utf-8", errors="replace") if tlog.exists() else "")
        if m:
            break
    main_hwnd = int(m.group(1), 16) if m else 0
    code, msg = primary_guard(f"Assert-WindowOffAvoided ([IntPtr][int64]0x{m.group(1)}) 'MCP test target main window' {proc.pid}" if m else "exit 4")
    if code:   # where it really is now (the guard kills it when it touches an avoided monitor)
        say(msg or "STOP: the test target's main window was not found in its log")
        proc.kill()
        shutil.rmtree(work, ignore_errors=True)
        return 4
    # the server refuses to start when its required policy file is missing (it exits before any tool exists)
    try:
        async with stdio_client(StdioServerParameters(command=sys.executable, args=[str(HERE / "server.py"), "--policy", str(work / "no-such-policy.json"), "--require-policy"],
                                                      env={**os.environ, "VCURSOR_EXE": str(exe)})) as (r0, w0):
            async with ClientSession(r0, w0) as s0:
                await asyncio.wait_for(s0.initialize(), 20)
        check("the server does not start with a missing policy file (--require-policy)", False, "it started")
    except BaseException as e:   # the stdio pipe closes when the server exits
        check("the server does not start with a missing policy file (--require-policy)", True, type(e).__name__)
    params = StdioServerParameters(command=sys.executable, args=[str(HERE / "server.py"), "--policy", os.environ["VCURSOR_POLICY"], "--require-policy"],
                                   env={**os.environ, "VCURSOR_EXE": str(exe), "VCURSOR_MCP_LOG": str(clilog)})
    proc2 = None
    try:
        async with stdio_client(params) as (r, w):
            async with ClientSession(r, w) as s:
                await s.initialize()
                names = sorted(t.name for t in (await s.list_tools()).tools)
                check("tools listed", names == ["act", "attach", "clipboard", "detach", "shot", "status", "windows"], ",".join(names))

                # parallel startup calls share one Cli / WorkerPool (only one worker started)
                r_win, r_st = await asyncio.gather(s.call_tool("windows", {"target": "T"}), s.call_tool("status", {"target": "T"}))
                check("(e2e) concurrent startup calls succeed cleanly", not r_win.isError and not r_st.isError)

                res = await s.call_tool("status", {"target": "T"})
                check("status before attach: the CLI resolves target T and says it is not attached",
                      not res.isError and "target T" in text_of(res) and "not attached" in text_of(res), text_of(res).replace("\n", " | "))

                res = await s.call_tool("windows", {"target": "T"})
                wtxt = text_of(res)
                check("windows (not attached): the main window is marked and has class, rect and title, no virtual line yet",
                      not res.isError and re.search(r"0x[0-9A-F]+ MAIN visible class=VCTestMain rect=\S+ .*title=\"vcursor test target", wtxt) is not None
                      and "virtual-foreground" not in wtxt, wtxt.replace("\n", " | "))

                res = await s.call_tool("shot", {"target": "T"})
                check("shot works without attaching and returns an image + origin line",
                      not res.isError and len(images_of(res)) == 1 and "origin=" in text_of(res), text_of(res))
                if images_of(res):
                    import base64
                    (out / "shot-1-initial.png").write_bytes(base64.b64decode(images_of(res)[0].data))
                    check("image is PNG", images_of(res)[0].mimeType == "image/png")
                    m = re.search(r"size=(\d+)x(\d+) image=(\d+)x(\d+)", text_of(res))
                    check("a shot without region / scale comes at scale 0.5 and says so",
                          m is not None and abs(int(m.group(3)) - int(m.group(1)) / 2) <= 1 and abs(int(m.group(4)) - int(m.group(2)) / 2) <= 1
                          and "scale=0.5" in text_of(res), text_of(res))
                res = await s.call_tool("shot", {"target": "T", "scale": 1})
                m = re.search(r"size=(\d+)x(\d+) image=(\d+)x(\d+)", text_of(res))
                check("shot with scale=1: the full-size picture", m is not None and m.group(1, 2) == m.group(3, 4), text_of(res))
                res = await s.call_tool("status", {"target": "T"})
                check("a shot does not attach", "not attached" in text_of(res), text_of(res).splitlines()[-1][:100])


                steps = ["click 160 86", "type hello vcursor", "click 370 85", "wait 200", "dblclick 90 170", "rclick 90 170", "wait 300",
                         "key down", "key down", "key enter", "wheel 400 170 120", "drag 60 280 60 250 --steps 6",
                         "shot --region 0 0 342 206 --scale 0.5", "wait-idle --timeout 4000"]
                t0 = time.time()
                res = await s.call_tool("act", {"target": "T", "steps": steps, "screenshot_after": True})
                dt = time.time() - t0
                say(text_of(res))
                check("batch of 14 steps ok (one `vcursor run` process)", not res.isError and "final shot" in text_of(res), f"{dt:.1f} s")
                check("batch returned the mid-batch shot and the final shot", len(images_of(res)) == 2, f"{len(images_of(res))} images")
                for i, im in enumerate(images_of(res)):
                    import base64
                    (out / f"shot-act-{i + 1}.png").write_bytes(base64.b64decode(im.data))

                time.sleep(0.5)
                log = tlog.read_text(encoding="utf-8", errors="replace")
                check("target log: the edit ended up with the typed text", 'edit text now "hello vcursor"' in log, f"{log.count('WM_CHAR')} WM_CHAR lines")
                check("target log: double click on the track", "WM_LBUTTONDBLCLK" in log)
                check("target log: context menu item picked (key down, down, enter)", "MENU context item picked" in log)
                check("target log: wheel", "WM_MOUSEWHEEL delta=120" in log)
                check("target log: knob drag", "knob WM_LBUTTONDOWN" in log and "knob WM_LBUTTONUP" in log)

                res = await s.call_tool("status", {"title": "vcursor test target"})   # another test target may be running: then the title is ambiguous
                m = text_of(res)
                check("title target resolves to this target, or is refused as ambiguous with the pids listed",
                      (not res.isError and "title 'vcursor test target'" in m) or (res.isError and "matches several" in m and f"pid {proc.pid}" in m), m.splitlines()[0][:160])
                res = await s.call_tool("act", {"pid": proc.pid, "steps": ["click 10 10", "key nosuch+combo", "click 20 20"]})
                msg = text_of(res)
                check("runtime failure is an error naming step 2 and the reason", res.isError and "step 2" in msg and "key nosuch+combo" in msg and "unknown key" in msg, msg)
                res = await s.call_tool("act", {"pid": proc.pid, "steps": ["keydown shift", "wait 50", "key nosuch+combo"]})
                msg = text_of(res)
                res2 = await s.call_tool("status", {"pid": proc.pid})
                check("a batch that fails after a keydown releases that key and says so; status keys=- afterwards",
                      res.isError and "step 3" in msg and "released what the batch had pressed: shift" in msg and " keys=- " in text_of(res2),
                      msg.replace("\n", " | ")[:300])
                res = await s.call_tool("act", {"pid": proc.pid, "steps": ["click 10 10", "flick 1 2"]})
                check("malformed step is refused before anything runs, naming the step", res.isError and "step 2" in text_of(res) and "flick" in text_of(res), text_of(res))
                res = await s.call_tool("act", {"pid": proc.pid, "title": "x", "steps": ["wait 1"]})
                check("two target parameters are refused", res.isError and "exactly one" in text_of(res), text_of(res))
                res = await s.call_tool("act", {"target": "A", "steps": ["click 1 1"]})
                check("target A (protected by the policy) is refused", res.isError and "refused: target A" in text_of(res) and "protected" in text_of(res), text_of(res))
                res = await s.call_tool("shot", {"target": "a"})
                check("target a (lower case) is refused", res.isError and "refused: target A" in text_of(res), text_of(res))
                res = await s.call_tool("clipboard", {"action": "get", "pid": proc.pid})
                say("clipboard get (before set) -> " + text_of(res).replace("\n", " | "))
                res = await s.call_tool("clipboard", {"action": "set", "text": "--zh 中文 \"q\" \\ end", "pid": proc.pid})
                check("clipboard set ok (a text that starts with -- stays text)", not res.isError, text_of(res))
                res = await s.call_tool("clipboard", {"action": "get", "pid": proc.pid})
                check("clipboard get returns what was set", not res.isError and text_of(res).strip() == "--zh 中文 \"q\" \\ end", text_of(res))

                res = await s.call_tool("windows", {"target": "T"})
                wtxt = text_of(res)
                check("windows (attached): VFG mark on the main window and the virtual focus line",
                      re.search(r"MAIN visible .* VFG title=", wtxt) is not None and "virtual-foreground=0x" in wtxt and "state=attached" in wtxt, wtxt.replace("\n", " | "))

                # popup menu reader: open right-click context menu on track, read via windows + CLI popup-menu, click by read rect, test cascaded submenu
                res_closed = subprocess.run([str(exe), "popup-menu", "--pid", str(proc.pid)], capture_output=True, text=True, timeout=15)
                check("CLI popup-menu with no menu open says so", res_closed.returncode == 0 and "no open popup menu" in res_closed.stdout, res_closed.stdout.strip())
                res = await s.call_tool("act", {"target": "T", "steps": ["rclick 90 170", "wait 250"]})
                res_w = await s.call_tool("windows", {"target": "T"})
                mtxt = text_of(res_w)
                check("windows with popup open lists popup-menu items (enabled, submenu, separator, disabled, checked, accel, origin) with rect and click center",
                      not res.isError and not res_w.isError and "popup-menu 0x" in mtxt
                      and f"origin=0x{main_hwnd:X}" in mtxt
                      and '"Context item A"' in mtxt and '"Submenu"' in mtxt and " submenu" in mtxt
                      and "---" in mtxt and '"Disabled item"' in mtxt and " disabled" in mtxt
                      and '"Checked item"' in mtxt and ' enabled checked accel="Ctrl+K"' in mtxt,
                      mtxt.replace("\n", " | ")[-420:])
                res_cli = subprocess.run([str(exe), "popup-menu", "--pid", str(proc.pid)], capture_output=True, text=True, timeout=15)
                check("CLI popup-menu lists the same open popup menu",
                      res_cli.returncode == 0 and '"Context item A"' in res_cli.stdout and '"Checked item"' in res_cli.stdout,
                      res_cli.stdout.replace("\n", " | ")[:260])
                m_sub = re.search(r'"Submenu" rect=\S+ at=(-?\d+),(-?\d+) enabled submenu', mtxt)
                if m_sub:
                    sx, sy = m_sub.group(1), m_sub.group(2)
                    await s.call_tool("act", {"target": "T", "steps": [f"move {sx} {sy}", "wait 450"]})
                    res_sub = await s.call_tool("windows", {"target": "T"})
                    stxt = text_of(res_sub)
                    check("hovering Submenu opens cascade and windows reads both popup menus including Submenu item",
                          stxt.count("popup-menu 0x") >= 2 and '"Submenu item"' in stxt, stxt.replace("\n", " | ")[-400:])
                else:
                    check("hovering Submenu opens cascade and windows reads both popup menus including Submenu item", False, "Submenu rect not found")
                m_chk = re.search(r'"Checked item" rect=\S+ at=(-?\d+),(-?\d+) enabled checked', mtxt)
                if m_chk:
                    cx, cy = m_chk.group(1), m_chk.group(2)
                    await s.call_tool("act", {"target": "T", "steps": [f"click {cx} {cy}", "wait 250"]})
                    time.sleep(0.2)
                    log_chk = tlog.read_text(encoding="utf-8", errors="replace")
                    check("clicking Checked item using the rect read from windows picks it (ID_CTX_CHECKED=304)",
                          "MENU context item picked: 304" in log_chk, log_chk.strip().splitlines()[-2:] if log_chk.strip() else "")
                else:
                    check("clicking Checked item using the rect read from windows picks it (ID_CTX_CHECKED=304)", False, "Checked item rect not found")
                    await s.call_tool("act", {"target": "T", "steps": ["key esc", "key esc", "wait 150"]})

                # when status main= differs from chooseMainWindow (MAIN), windows must compute popup-menu at= against status main= (same as click)
                await s.call_tool("act", {"target": "T", "steps": ["menu File>Modeless dialog show", "wait 200"]})
                w_mod = text_of(await s.call_tool("windows", {"target": "T"}))
                m_mod = re.search(r"(0x[0-9A-F]+) visible class=VCTestDlg .*title=\"modeless\"", w_mod)
                if m_mod:
                    mod_hwnd = m_mod.group(1)
                    subprocess.run([str(exe), "attach", "--pid", str(proc.pid), "--hwnd", mod_hwnd, "--no-overlay"], capture_output=True, text=True, timeout=15)
                    before_304 = tlog.read_text(encoding="utf-8", errors="replace").count("MENU context item picked: 304")
                    await s.call_tool("act", {"target": "T", "steps": [f"rclick 90 170 --hwnd 0x{main_hwnd:X}", "wait 250"]})
                    w_diff = text_of(await s.call_tool("windows", {"target": "T"}))
                    m_chk2 = re.search(r'"Checked item" rect=\S+ at=(-?\d+),(-?\d+) enabled checked', w_diff)
                    orig_ok = f"origin={mod_hwnd}" in w_diff
                    clicked_ok = False
                    if m_chk2:
                        await s.call_tool("act", {"target": "T", "steps": [f"click {m_chk2.group(1)} {m_chk2.group(2)}", "wait 250"]})
                        time.sleep(0.2)
                        after_304 = tlog.read_text(encoding="utf-8", errors="replace").count("MENU context item picked: 304")
                        clicked_ok = after_304 == before_304 + 1
                    else:
                        await s.call_tool("act", {"target": "T", "steps": ["key esc", "wait 150"]})
                    check("popup-menu origin in windows follows status main= (matches click when status main != MAIN)",
                          orig_ok and clicked_ok, f"mod={mod_hwnd} orig_ok={orig_ok} clicked_ok={clicked_ok} hdr={[ln for ln in w_diff.splitlines() if ln.startswith('popup-menu')]}")
                    subprocess.run([str(exe), "attach", "--pid", str(proc.pid), "--hwnd", f"0x{main_hwnd:X}", "--no-overlay"], capture_output=True, text=True, timeout=15)
                    await s.call_tool("act", {"target": "T", "steps": ["menu File>Modeless dialog hide", "wait 150"]})
                else:
                    check("popup-menu origin in windows follows status main= (matches click when status main != MAIN)", False, "modeless dialog not found")

                # synchronous OS WM_ACTIVATEAPP(FALSE) while attached triggers WH_CALLWNDPROCRET -> virtual WM_ACTIVATEAPP(TRUE) posted AFTER it
                log_before_deact = len(tlog.read_text(encoding="utf-8", errors="replace"))
                await s.call_tool("act", {"target": "T", "steps": ["menu File>Simulate app deactivate", "wait 250"]})
                time.sleep(0.15)
                deact_tail = tlog.read_text(encoding="utf-8", errors="replace")[log_before_deact:]
                i_false = deact_tail.find("main WM_ACTIVATEAPP 0")
                i_true = deact_tail.find("main WM_ACTIVATEAPP 1", i_false + 1) if i_false >= 0 else -1
                check("real WM_ACTIVATEAPP(FALSE) while attached is followed by virtual WM_ACTIVATEAPP(TRUE)",
                      i_false >= 0 and i_true > i_false, deact_tail.strip().replace("\n", " | ")[:260])

                # regression 1: stale kernel VK_LBUTTON down in thread afKeyState must not make TrackPopupMenu swallow keys
                before_302 = tlog.read_text(encoding="utf-8", errors="replace").count("MENU context item picked: 302")
                res_st_menu = await s.call_tool("act", {"target": "T", "steps": [
                    "menu File>Stale kernel LButton down", "wait 50",
                    "rclick 90 170", "wait 150", "key down", "key down", "key enter", "wait 100",
                ]})
                w_after_stale = text_of(await s.call_tool("windows", {"target": "T"}))
                st_after_stale = text_of(await s.call_tool("status", {"target": "T"}))
                after_302 = tlog.read_text(encoding="utf-8", errors="replace").count("MENU context item picked: 302")
                check("foreground: popup menu receives keys even when kernel VK_LBUTTON was stale-down before TrackPopupMenu",
                      not res_st_menu.isError and after_302 == before_302 + 1 and "popup-menu 0x" not in w_after_stale
                      and "state=attached" in st_after_stale and "fg-restored=0" in st_after_stale and "fg-failed=0" in st_after_stale,
                      f"picked={after_302 - before_302} st={st_after_stale.splitlines()[-1][:140]}")

                # regression 2: 5 back-to-back popup menu keyboard selections in one batch, 0 foreground steals
                before_rep = tlog.read_text(encoding="utf-8", errors="replace").count("MENU context item picked: 302")
                rep_steps = []
                for _ in range(5):
                    rep_steps.extend(["rclick 90 170", "wait 120", "key down", "key down", "key enter", "wait 40"])
                res_rep = await s.call_tool("act", {"target": "T", "steps": rep_steps})
                w_after_rep = text_of(await s.call_tool("windows", {"target": "T"}))
                st_after_rep = text_of(await s.call_tool("status", {"target": "T"}))
                after_rep = tlog.read_text(encoding="utf-8", errors="replace").count("MENU context item picked: 302")
                check("foreground: 5 back-to-back popup menu keyboard selections all pick item 2 with 0 foreground steals",
                      not res_rep.isError and after_rep == before_rep + 5 and "popup-menu 0x" not in w_after_rep
                      and "state=attached" in st_after_rep and "fg-restored=0" in st_after_rep and "fg-failed=0" in st_after_rep,
                      f"picked={after_rep - before_rep}/5 st={st_after_rep.splitlines()[-1][:140]}")

                # regression: NO wait between `key enter`/`key esc` and following `type` -> must land on virtual focus (g_edit), not menu owner (g_track)
                # type-raw: `type` first syncs (focus guard), which would hide the race this checks
                before_301 = tlog.read_text(encoding="utf-8", errors="replace").count("MENU context item picked: 301")
                res_med1 = await s.call_tool("act", {"target": "T", "steps": [
                    "click 160 86", "key home", "key shift+end", "key backspace",
                    "rclick 90 170", "wait 150",
                    "key down", "key enter", "type-raw AFTERMENU",
                    "rclick 90 170", "wait 150",
                    "key esc", "type-raw _ESC",
                ]})
                time.sleep(0.25)
                log_med1 = tlog.read_text(encoding="utf-8", errors="replace")
                after_301 = log_med1.count("MENU context item picked: 301")
                check("type immediately after key enter / key esc (no wait) lands in virtual focus g_edit",
                      not res_med1.isError and after_301 == before_301 + 1 and 'edit text now "AFTERMENU_ESC"' in log_med1,
                      f"picked={after_301 - before_301} tail={log_med1.strip().splitlines()[-2:] if log_med1.strip() else ''}")
                # restore edit text to "hello vcursor" for downstream checks
                await s.call_tool("act", {"target": "T", "steps": ["click 160 86", "key home", "key shift+end", "key backspace", "type hello vcursor"]})

                # real-timing branch tests: transient realFg=0 during cross-thread give-back
                tlog_sim = out / "target-sim.log"
                tlog_sim.unlink(missing_ok=True)
                sim_env = {**os.environ, "VCURSOR_TEST": "1"}
                proc_sim = subprocess.Popen([str(exe.parent / "vcursor-testtarget.exe"), "--log", str(tlog_sim),
                                             "--pos", str(TARGET_POS[0] + 40), str(TARGET_POS[1] + 40)], env=sim_env)
                try:
                    ms = None
                    for _ in range(80):
                        time.sleep(0.1)
                        ms = re.search(r"main hwnd=(\w+)", tlog_sim.read_text(encoding="utf-8", errors="replace") if tlog_sim.exists() else "")
                        if ms:
                            break
                    sim_hwnd = int(ms.group(1), 16) if ms else 0
                    c_sim, m_sim = primary_guard(f"Assert-WindowOffAvoided ([IntPtr][int64]0x{ms.group(1)}) 'MCP sim target' {proc_sim.pid}" if ms else "exit 4")
                    if c_sim:
                        check("foreground: transient realFg=0 give-back succeeds on candidate 1 without contested", False, m_sim or "primary guard failed")
                    else:
                        def raw_sim(*a):
                            return subprocess.run([str(exe), *a], capture_output=True, text=True, timeout=15, env=sim_env)
                        raw_sim("attach", "--pid", str(proc_sim.pid), "--no-overlay")
                        u_res = raw_sim("raw", "--pid", str(proc_sim.pid), "_unit")
                        mu = re.search(r"unit (\d+)/(\d+)$", u_res.stdout.strip())
                        check("foreground: guard unit tests pass (including z-top before older history)",
                              u_res.returncode == 0 and mu is not None and mu.group(1) == mu.group(2), u_res.stdout.strip())
                        raw_sim("raw", "--pid", str(proc_sim.pid), "_sim", "clear=1", f"fg=0x{main_hwnd:X}", "fire=1")
                        raw_sim("raw", "--pid", str(proc_sim.pid), "_sim", "fgdelay=4")
                        g_res = raw_sim("raw", "--pid", str(proc_sim.pid), "_sim", f"fg=0x{sim_hwnd:X}", "fire=1")
                        st_sim = raw_sim("status", "--pid", str(proc_sim.pid))
                        fg_hex = f"{main_hwnd:X}"
                        check("foreground: transient realFg=0 give-back succeeds on candidate 1 without contested",
                              g_res.returncode == 0 and "giveback-calls=1" in g_res.stdout
                              and re.search(rf"fg=0*{fg_hex}\b", g_res.stdout, re.I) is not None
                              and "state=attached" in st_sim.stdout and "fg-restored=1" in st_sim.stdout and "fg-failed=0" in st_sim.stdout,
                              f"{g_res.stdout.strip()} | {st_sim.stdout.strip()[:160]}")

                        # real-timing branch 1: settles within primary 400 ms deadline via GetTickCount64 + Sleep(10)
                        raw_sim("raw", "--pid", str(proc_sim.pid), "_sim", "clear=1", f"fg=0x{main_hwnd:X}", "fire=1")
                        raw_sim("raw", "--pid", str(proc_sim.pid), "_sim", "fgdelayms=60")
                        t_m1 = time.monotonic()
                        g_m1 = raw_sim("raw", "--pid", str(proc_sim.pid), "_sim", f"fg=0x{sim_hwnd:X}", "fire=1")
                        dt_m1 = (time.monotonic() - t_m1) * 1000
                        st_m1 = raw_sim("status", "--pid", str(proc_sim.pid))
                        check("(real clock) 60 ms NULL settles on cand 1 within deadline",
                              g_m1.returncode == 0 and dt_m1 >= 45 and "giveback-calls=1" in g_m1.stdout
                              and re.search(rf"fg=0*{fg_hex}\b", g_m1.stdout, re.I) is not None
                              and "state=attached" in st_m1.stdout and "fg-restored=2" in st_m1.stdout and "fg-failed=0" in st_m1.stdout,
                              f"{dt_m1:.0f}ms {g_m1.stdout.strip()} | {st_m1.stdout.strip()[:140]}")

                        # real-timing branch 2: NULL past 400 ms primary deadline settles during grace wait without trying cand 2
                        raw_sim("raw", "--pid", str(proc_sim.pid), "_sim", "clear=1", f"fg=0x{main_hwnd:X}", "fire=1")
                        raw_sim("raw", "--pid", str(proc_sim.pid), "_sim", "fgdelayms=500")
                        t_m2 = time.monotonic()
                        g_m2 = raw_sim("raw", "--pid", str(proc_sim.pid), "_sim", f"fg=0x{sim_hwnd:X}", "fire=1")
                        dt_m2 = (time.monotonic() - t_m2) * 1000
                        st_m2 = raw_sim("status", "--pid", str(proc_sim.pid))
                        check("(real clock) 500 ms NULL settles during grace wait without trying cand 2",
                              g_m2.returncode == 0 and dt_m2 >= 450 and "giveback-calls=1" in g_m2.stdout
                              and re.search(rf"fg=0*{fg_hex}\b", g_m2.stdout, re.I) is not None
                              and "state=attached" in st_m2.stdout and "fg-restored=3" in st_m2.stdout and "fg-failed=0" in st_m2.stdout,
                              f"{dt_m2:.0f}ms {g_m2.stdout.strip()} | {st_m2.stdout.strip()[:140]}")

                        # real-timing branch 3: stays NULL past primary + grace (~800 ms) -> does NOT try cand 2 / shell or enter contested, reports fg-unresolved=1 (not fg-restored)
                        raw_sim("raw", "--pid", str(proc_sim.pid), "_sim", "clear=1", f"fg=0x{main_hwnd:X}", "fire=1")
                        raw_sim("raw", "--pid", str(proc_sim.pid), "_sim", "fgdelayms=-1")
                        t_m3 = time.monotonic()
                        g_m3 = raw_sim("raw", "--pid", str(proc_sim.pid), "_sim", f"fg=0x{sim_hwnd:X}", "fire=1")
                        dt_m3 = (time.monotonic() - t_m3) * 1000
                        st_m3 = raw_sim("status", "--pid", str(proc_sim.pid))
                        check("persistent NULL past deadline does not try cand 2 or enter contested and counts fg-unresolved=1 (not fg-restored)",
                              g_m3.returncode == 0 and dt_m3 >= 700 and "giveback-calls=1" in g_m3.stdout
                              and "state=attached" in st_m3.stdout and "fg-restored=3" in st_m3.stdout
                              and "fg-unresolved=1" in st_m3.stdout and "fg-failed=0" in st_m3.stdout,
                              f"{dt_m3:.0f}ms {g_m3.stdout.strip()} | {st_m3.stdout.strip()[:160]}")

                        # cand 1 stays own past budget -> FAILED, then late NULL starts right before cand 2 -> waits without calling cand 2
                        raw_sim("raw", "--pid", str(proc_sim.pid), "_sim", "clear=1", f"fg=0x{main_hwnd:X}", "fire=1")
                        raw_sim("raw", "--pid", str(proc_sim.pid), "_sim", f"fail=0x{main_hwnd:X}", "fglatenull=24", f"fglatenullto=0x{main_hwnd:X}")
                        g_l2a = raw_sim("raw", "--pid", str(proc_sim.pid), "_sim", f"fg=0x{sim_hwnd:X}", "fire=1")
                        st_l2a = raw_sim("status", "--pid", str(proc_sim.pid))
                        raw_sim("detach", "--pid", str(proc_sim.pid))
                        check("late NULL before cand 2 waits for cand 1 instead of calling cand 2",
                              g_l2a.returncode == 0 and "giveback-calls=1" in g_l2a.stdout
                              and re.search(rf"fg=0*{fg_hex}\b", g_l2a.stdout, re.I) is not None
                              and "state=attached" in st_l2a.stdout and "fg-restored=4" in st_l2a.stdout
                              and "fg-unresolved=1" in st_l2a.stdout and "fg-failed=0" in st_l2a.stdout,
                              f"{g_l2a.stdout.strip()} | {st_l2a.stdout.strip()[:160]}")
                finally:
                    proc_sim.terminate()
                    try:
                        proc_sim.wait(3)
                    except Exception:
                        pass

                res = await s.call_tool("act", {"target": "T", "steps": ["click 160 86", "type 你好, \"quoted\" and \\back\\slash: ok", "key nosuch+combo"], "screenshot_after": True})
                check("a failing batch with screenshot_after returns the error AND the picture of where it stopped",
                      res.isError and "step 3" in text_of(res) and "after the failure" in text_of(res) and len(images_of(res)) == 1, text_of(res).replace("\n", " | "))
                time.sleep(0.3)
                log = tlog.read_text(encoding="utf-8", errors="replace")
                check("Chinese, quotes and backslashes in a type step arrive in the Edit unchanged (the target log writes non-ASCII as <U+xxxx>)",
                      'edit text now "hello vcursor<U+4F60><U+597D>, \"quoted\" and \\back\\slash: ok"' in log,
                      log.strip().splitlines()[-1][:160] if log.strip() else "")
                res = await s.call_tool("act", {"target": "T", "steps": ["type line one\nline two"]})
                check("a line break inside a type step is refused before anything runs", res.isError and "key enter" in text_of(res), text_of(res))

                res = await s.call_tool("shot", {"pid": proc.pid, "region": [0, 0, 200, 100], "scale": 2})
                check("region shot returns an image and says how to map it", not res.isError and len(images_of(res)) == 1 and "region=0,0,200,100" in text_of(res), text_of(res))
                res = await s.call_tool("act", {"target": "T", "steps": ["move 50 50"], "screenshot_after": [10, 20, 300, 150]})
                check("act with screenshot_after = a region: one 300x150 picture of that region",
                      not res.isError and len(images_of(res)) == 1 and "final shot" in text_of(res) and "region=10,20,300,150" in text_of(res)
                      and "image=300x150" in text_of(res), text_of(res).replace("\n", " | "))
                res = await s.call_tool("act", {"target": "T", "steps": ["move 50 50", "key nosuch+combo"], "screenshot_after": [10, 20, 300, 150]})
                check("a failing batch with screenshot_after = a region: the error and the region picture",
                      res.isError and "after the failure" in text_of(res) and "region=10,20,300,150" in text_of(res) and len(images_of(res)) == 1, text_of(res).replace("\n", " | "))
                res = await s.call_tool("act", {"target": "T", "steps": ["move 50 50"], "screenshot_after": [10, 20, 0, 150]})
                check("screenshot_after with an empty region is refused", res.isError and "screenshot_after" in text_of(res), text_of(res))

                # Part B: fewer image tokens — compare=prev / reference PNG (0 images) and around_cursor
                # Move focus off g_edit (button click stops the 1x16 Edit caret blink) and park cursor on empty background area
                await s.call_tool("act", {"target": "T", "steps": ["click 370 85", "move 220 280", "wait 100"]})
                await s.call_tool("shot", {"target": "T", "compare": "prev"})   # refresh clean baseline
                res_c0 = await s.call_tool("shot", {"target": "T", "compare": "prev"})
                check("Part B: shot(compare='prev') after previous shot returns text-only (0 images) and unchanged",
                      not res_c0.isError and len(images_of(res_c0)) == 0 and "compare=unchanged" in text_of(res_c0), text_of(res_c0)[:180])
                # Move virtual cursor on empty background area (no hover change) -> prev comparison is cursor-free, still unchanged
                await s.call_tool("act", {"target": "T", "steps": ["move 260 280", "wait 60"]})
                res_cmv = await s.call_tool("shot", {"target": "T", "compare": "prev"})
                check("Part B: moving cursor without UI change stays compare=unchanged (cursor-free prev)",
                      not res_cmv.isError and len(images_of(res_cmv)) == 0 and "compare=unchanged" in text_of(res_cmv), text_of(res_cmv)[:180])
                # Change edit text (then click button to stop caret blink) -> compare=prev detects changed box and stats, 0 images; next compare=prev is unchanged
                await s.call_tool("act", {"target": "T", "steps": ["click 160 86", "key home", "key shift+end", "key backspace", "type DIFFTEST", "click 370 85", "wait 80"]})
                res_c1 = await s.call_tool("shot", {"target": "T", "compare": "prev"})
                t_c1 = text_of(res_c1)
                check("Part B: shot(compare='prev') after edit change reports changed + box + stats with 0 images",
                      not res_c1.isError and len(images_of(res_c1)) == 0 and "compare=changed" in t_c1
                      and "region[0] box=" in t_c1 and "mean_diff=" in t_c1 and "max_diff=" in t_c1, t_c1.replace("\n", " | ")[:260])
                res_c2 = await s.call_tool("shot", {"target": "T", "compare": "prev"})
                check("Part B: second shot(compare='prev') with no further change returns unchanged (0 images)",
                      not res_c2.isError and len(images_of(res_c2)) == 0 and "compare=unchanged" in text_of(res_c2), text_of(res_c2)[:180])
                # Reference PNG on disk + tolerance
                ref_png = out / "ref-base.png"
                res_ref = await s.call_tool("shot", {"target": "T", "scale": 1, "cursor": False, "save_to": str(ref_png)})
                res_rc0 = await s.call_tool("shot", {"target": "T", "compare": str(ref_png), "cursor": False})
                await s.call_tool("act", {"target": "T", "steps": ["click 160 86", "key home", "key shift+end", "key backspace", "type REFCHANGED", "click 370 85", "wait 80"]})
                res_rc1 = await s.call_tool("shot", {"target": "T", "compare": str(ref_png), "cursor": False, "tolerance": 4})
                check("Part B: shot(compare=<ref.png>) detects unchanged then changed with tolerance (0 images)",
                      not res_ref.isError and not res_rc0.isError and not res_rc1.isError
                      and len(images_of(res_rc0)) == 0 and len(images_of(res_rc1)) == 0
                      and "compare=unchanged" in text_of(res_rc0) and "compare=changed" in text_of(res_rc1) and "tol=4" in text_of(res_rc1),
                      f"same={text_of(res_rc0)[:80]} | diff={text_of(res_rc1).splitlines()[0][:120]}")
                # Mid-batch `shot --compare prev` inside act returns text only (0 images)
                res_bc = await s.call_tool("act", {"target": "T", "steps": ["click 160 86", "key home", "key shift+end", "key backspace", "type BATCHCMP", "click 370 85", "wait 80", "shot --compare prev"]})
                check("Part B: act step `shot --compare prev` returns text-only diff (0 images)",
                      not res_bc.isError and len(images_of(res_bc)) == 0 and "compare=changed" in text_of(res_bc) and "region[0] box=" in text_of(res_bc),
                      text_of(res_bc).replace("\n", " | ")[:260])
                # around_cursor in act screenshot_after (centered, edge-clamped, on failure) and standalone shot
                res_ac1 = await s.call_tool("act", {"target": "T", "steps": ["move 350 210"], "screenshot_after": "around_cursor"})
                check("Part B: act screenshot_after='around_cursor' returns 400x300 around cursor",
                      not res_ac1.isError and len(images_of(res_ac1)) == 1 and "image=400x300" in text_of(res_ac1) and "region=150,60,400,300" in text_of(res_ac1),
                      text_of(res_ac1).replace("\n", " | "))
                res_ac2 = await s.call_tool("act", {"target": "T", "steps": ["move 10 10"], "screenshot_after": "around_cursor"})
                check("Part B: act screenshot_after='around_cursor' clamps cleanly at window edge (0,0,400,300)",
                      not res_ac2.isError and len(images_of(res_ac2)) == 1 and "image=400x300" in text_of(res_ac2) and "region=0,0,400,300" in text_of(res_ac2),
                      text_of(res_ac2).replace("\n", " | "))
                res_acf = await s.call_tool("act", {"target": "T", "steps": ["move 10 10", "key nosuch+combo"], "screenshot_after": "around_cursor"})
                check("Part B: failing act with screenshot_after='around_cursor' returns error + 400x300 image",
                      res_acf.isError and "after the failure" in text_of(res_acf) and len(images_of(res_acf)) == 1 and "image=400x300" in text_of(res_acf),
                      text_of(res_acf).replace("\n", " | "))
                res_acs = await s.call_tool("shot", {"target": "T", "around_cursor": "320x240"})
                check("Part B: standalone shot(around_cursor='320x240') returns 320x240 at scale 1",
                      not res_acs.isError and len(images_of(res_acs)) == 1 and "image=320x240" in text_of(res_acs) and "scale=1" in text_of(res_acs),
                      text_of(res_acs))

                # settle (hit & timeout), ignore regions, new/closed top-level windows, changed-area crop + fallback
                await s.call_tool("act", {"target": "T", "steps": ["click 370 85", "move 220 280", "wait 100"]})
                res_s_hit = await s.call_tool("shot", {"target": "T", "compare": "prev"})
                check("settle hit: static window settles cleanly in compare=prev",
                      not res_s_hit.isError and len(images_of(res_s_hit)) == 0 and "settle=settled(" in text_of(res_s_hit),
                      text_of(res_s_hit)[:200])

                # Turn on Animate toggle (30 ms timer redrawing anim=%d): settle times out and reports still_changing box
                await s.call_tool("act", {"target": "T", "steps": ["menu File>Animate toggle", "wait 60"]})
                res_s_to = await s.call_tool("shot", {"target": "T", "compare": "prev", "settle": 500})
                t_to = text_of(res_s_to)
                m_still = re.search(r"still_changing=(\S+)", t_to)
                still_boxes = []
                if m_still:
                    for part in m_still.group(1).split(";"):
                        mb = re.fullmatch(r"(\d+),(\d+),(\d+),(\d+)", part)
                        if mb:
                            still_boxes.append([int(mb.group(1)), int(mb.group(2)), int(mb.group(3)), int(mb.group(4))])
                check("settle timeout: live animation times out and reports still_changing box (0 images)",
                      not res_s_to.isError and len(images_of(res_s_to)) == 0 and "settle=timeout(" in t_to and len(still_boxes) >= 1,
                      t_to.replace("\n", " | ")[:260])

                # Pass slightly padded boxes around still_changing (tens/hundreds digits sit left/right of changing ones digit) to ignore -> settles & unchanged
                if still_boxes:
                    ig_boxes = [[max(0, bx[0] - 16), max(0, bx[1] - 8), bx[2] + 56, bx[3] + 24] for bx in still_boxes]
                    await s.call_tool("shot", {"target": "T", "compare": "prev", "settle": 800, "ignore": ig_boxes})
                    res_s_ig = await s.call_tool("shot", {"target": "T", "compare": "prev", "settle": 800, "ignore": ig_boxes})
                    t_ig = text_of(res_s_ig)
                    check("ignore region: ignoring moving anim box makes settle hit and compare=unchanged",
                          not res_s_ig.isError and len(images_of(res_s_ig)) == 0
                          and "settle=settled(" in t_ig and "compare=unchanged" in t_ig and "ignored_px=" in t_ig,
                          t_ig.replace("\n", " | ")[:260])
                else:
                    check("ignore region: ignoring moving anim box makes settle hit and compare=unchanged", False, "no still_changing box")
                await s.call_tool("act", {"target": "T", "steps": ["menu File>Animate toggle", "wait 80"]})

                # New / closed top-level windows: composited popup menu (#32768) reported once (no +window: duplicate), then closed (window-)
                await s.call_tool("shot", {"target": "T", "compare": "prev"})   # refresh clean baseline
                await s.call_tool("act", {"target": "T", "steps": ["rclick 90 170", "wait 200"]})
                res_pop_add = await s.call_tool("shot", {"target": "T", "compare": "prev"})
                t_pa = text_of(res_pop_add)
                pop_hwnds = re.findall(r"window\+ (0x[0-9A-F]+) class=#32768 rect=\S+ composited=1", t_pa)
                check("new window (composited popup): compare=prev lists #32768 once with composited=1 and no +window: duplicate",
                      not res_pop_add.isError and len(images_of(res_pop_add)) == 0
                      and "compare=changed" in t_pa and "windows=+1/-0" in t_pa
                      and len(pop_hwnds) == 1 and "+window:" not in t_pa,
                      t_pa.replace("\n", " | ")[:300])
                await s.call_tool("act", {"target": "T", "steps": ["key esc", "wait 150"]})
                res_pop_rem = await s.call_tool("shot", {"target": "T", "compare": "prev"})
                t_pr = text_of(res_pop_rem)
                check("closed window (popup dismissed): compare=prev lists window- for #32768",
                      not res_pop_rem.isError and len(images_of(res_pop_rem)) == 0
                      and "compare=changed" in t_pr and "windows=+0/-1" in t_pr and "window- 0x" in t_pr and "class=#32768" in t_pr,
                      t_pr.replace("\n", " | ")[:280])

                # New / closed separate dialog with narrow --region that has 0 changed pixels: must NOT say unchanged
                await s.call_tool("shot", {"target": "T", "compare": "prev"})
                await s.call_tool("act", {"target": "T", "steps": ["menu File>Modeless dialog show", "wait 200"]})
                res_dlg_add = await s.call_tool("shot", {"target": "T", "compare": "prev", "region": [500, 120, 40, 40]})
                t_da = text_of(res_dlg_add)
                check("new dialog outside compare region (0 changed pixels) still reports compare=changed + window+ (title, class, rect)",
                      not res_dlg_add.isError and len(images_of(res_dlg_add)) == 0
                      and "compare=changed" in t_da and "changed_px=0/1600" in t_da and "windows=+1/-0" in t_da
                      and 'class=VCTestDlg' in t_da and 'title="modeless"' in t_da and "rect=" in t_da,
                      t_da.replace("\n", " | ")[:280])
                await s.call_tool("act", {"target": "T", "steps": ["menu File>Modeless dialog hide", "wait 150"]})
                res_dlg_rem = await s.call_tool("shot", {"target": "T", "compare": "prev", "region": [500, 120, 40, 40]})
                t_dr = text_of(res_dlg_rem)
                check("closed dialog outside compare region (0 changed pixels) reports compare=changed + window-",
                      not res_dlg_rem.isError and len(images_of(res_dlg_rem)) == 0
                      and "compare=changed" in t_dr and "changed_px=0/1600" in t_dr and "windows=+0/-1" in t_dr and "window- 0x" in t_dr and 'class=VCTestDlg' in t_dr,
                      t_dr.replace("\n", " | ")[:280])

                # Changed-area crop: compact change via act(screenshot_after="changed") -> 1x tight crop smaller than full window
                await s.call_tool("act", {"target": "T", "steps": ["click 370 85", "move 220 280", "wait 80"]})
                await s.call_tool("shot", {"target": "T", "compare": "prev"})   # fresh baseline
                res_cc = await s.call_tool("act", {
                    "target": "T",
                    "steps": ["click 160 86", "key home", "key shift+end", "key backspace", "type CHANGEDCROP", "click 370 85", "wait 80"],
                    "screenshot_after": "changed",
                })
                t_cc = text_of(res_cc)
                m_cc = re.search(r"size=(\d+)x(\d+) image=(\d+)x(\d+)", t_cc)
                check("changed crop: act(screenshot_after='changed') returns tight 1x crop smaller than full window",
                      not res_cc.isError and len(images_of(res_cc)) == 1
                      and "changed=cropped(" in t_cc and "region=" in t_cc and "scale=1" in t_cc
                      and m_cc is not None and int(m_cc.group(3)) * int(m_cc.group(4)) < int(m_cc.group(1)) * int(m_cc.group(2)) // 2,
                      t_cc.replace("\n", " | ")[:260])

                # Changed-area crop fallback when unchanged -> half-size full window
                res_cu = await s.call_tool("shot", {"target": "T", "changed": True})
                t_cu = text_of(res_cu)
                m_cu = re.search(r"size=(\d+)x(\d+) image=(\d+)x(\d+)", t_cu)
                check("changed fallback (unchanged): falls back to 0.5x full window and says so",
                      not res_cu.isError and len(images_of(res_cu)) == 1
                      and "changed=fallback(unchanged)" in t_cu and "scale=0.5" in t_cu
                      and m_cu is not None and abs(int(m_cu.group(3)) - int(m_cu.group(1)) / 2) <= 1,
                      t_cu.replace("\n", " | ")[:240])

                # Changed-area crop fallback when scattered/large (edit top-left + listbox bottom-right) -> half-size full window
                await s.call_tool("act", {
                    "target": "T",
                    "steps": ["click 160 86", "key home", "key shift+end", "key backspace", "type SCATTERED_CORNERS",
                              "click 500 320", "wheel 500 320 -360 --count 3", "click 370 85", "wait 80"],
                })
                res_cs = await s.call_tool("shot", {"target": "T", "changed": True})
                t_cs = text_of(res_cs)
                m_cs = re.search(r"size=(\d+)x(\d+) image=(\d+)x(\d+)", t_cs)
                check("changed fallback (scattered/too-large): falls back to 0.5x full window and says so",
                      not res_cs.isError and len(images_of(res_cs)) == 1
                      and ("changed=fallback(scattered" in t_cs or "changed=fallback(too-large" in t_cs)
                      and "scale=0.5" in t_cs
                      and m_cs is not None and abs(int(m_cs.group(3)) - int(m_cs.group(1)) / 2) <= 1,
                      t_cs.replace("\n", " | ")[:260])

                # ---- baselines, scaled compares, cursor-free compares, string booleans, baseline files ----
                # MCP default save_to is directly comparable with MCP default compare, and boxes at scale=0.5 / region+scale=2 are full-window pixels
                await s.call_tool("act", {"target": "T", "steps": ["click 370 85", "move 220 280", "wait 80"]})
                ref_def = out / "r4-ref-default.png"
                res_r4_save = await s.call_tool("shot", {"target": "T", "save_to": str(ref_def)})
                res_r4_cmp0 = await s.call_tool("shot", {"target": "T", "compare": str(ref_def)})
                t_r4_cmp0 = text_of(res_r4_cmp0)
                check("MCP default shot(save_to=...) is comparable with MCP default shot(compare=...) -> unchanged (0.5x auto-match)",
                      not res_r4_save.isError and not res_r4_cmp0.isError and len(images_of(res_r4_cmp0)) == 0
                      and "compare=unchanged" in t_r4_cmp0 and "ref_scale=0.5" in t_r4_cmp0,
                      t_r4_cmp0.splitlines()[0][:200])

                await s.call_tool("act", {"target": "T", "steps": ["click 160 86", "key home", "key shift+end", "key backspace", "type WINDOW_BOX_TEXT", "click 370 85", "wait 80"]})
                res_r4_cmp1 = await s.call_tool("shot", {"target": "T", "compare": str(ref_def)})
                t_r4_cmp1 = text_of(res_r4_cmp1)
                m_box05 = re.search(r"region\[0\] box=(\d+),(\d+),(\d+),(\d+)", t_r4_cmp1)
                check("(0.5x) compare against 0.5x ref maps boxes back to full-window shot pixels (y in edit band >= 65)",
                      not res_r4_cmp1.isError and "compare=changed" in t_r4_cmp1 and m_box05 is not None
                      and 65 <= int(m_box05.group(2)) <= 115,
                      t_r4_cmp1.replace("\n", " | ")[:260])

                ref_reg2 = out / "r4-ref-reg2x.png"
                await s.call_tool("shot", {"target": "T", "region": [8, 50, 260, 70], "scale": 2, "save_to": str(ref_reg2)})
                await s.call_tool("act", {"target": "T", "steps": ["click 160 86", "key home", "key shift+end", "key backspace", "type REG2X_BOX", "click 370 85", "wait 80"]})
                res_r4_reg2 = await s.call_tool("shot", {"target": "T", "compare": str(ref_reg2), "region": [8, 50, 260, 70], "scale": 2})
                t_r4_reg2 = text_of(res_r4_reg2)
                m_box2 = re.search(r"region\[0\] box=(\d+),(\d+),(\d+),(\d+)", t_r4_reg2)
                check("(region + scale=2) compare maps scaled crop boxes back to full-window pixels (origin preserved)",
                      not res_r4_reg2.isError and "compare=changed" in t_r4_reg2 and m_box2 is not None
                      and int(m_box2.group(1)) >= 8 and 65 <= int(m_box2.group(2)) <= 115
                      and int(m_box2.group(1)) + int(m_box2.group(3)) <= 268 and int(m_box2.group(2)) + int(m_box2.group(4)) <= 120,
                      t_r4_reg2.replace("\n", " | ")[:260])

                # cropped / partial shots never replace full-window baseline (around_cursor, cropped compare=prev, cropped plain shot + dialog)
                await s.call_tool("shot", {"target": "T", "compare": "prev"})   # full baseline
                await s.call_tool("act", {
                    "target": "T",
                    "steps": ["click 160 86", "key home", "key shift+end", "key backspace", "type FAR_CHANGE_TEXT", "click 370 85", "move 550 320", "wait 80"],
                    "screenshot_after": "around_cursor:200x150",
                })
                res_r4_m2a = await s.call_tool("shot", {"target": "T", "compare": "prev"})
                check("(around_cursor) partial screenshot_after does not hide far-side change from later compare=prev",
                      not res_r4_m2a.isError and "compare=changed" in text_of(res_r4_m2a) and "region[0] box=" in text_of(res_r4_m2a),
                      text_of(res_r4_m2a).replace("\n", " | ")[:240])

                await s.call_tool("act", {"target": "T", "steps": ["click 160 86", "key home", "key shift+end", "key backspace", "type CROP_CMP_TEXT", "click 370 85", "wait 80"]})
                res_r4_m2b_crop = await s.call_tool("shot", {"target": "T", "compare": "prev", "region": [500, 120, 40, 40]})
                res_r4_m2b_full = await s.call_tool("shot", {"target": "T", "compare": "prev"})
                check("(cropped compare=prev) unchanged inside crop still surfaces outside change on later full compare=prev",
                      "compare=unchanged" in text_of(res_r4_m2b_crop) and "compare=changed" in text_of(res_r4_m2b_full),
                      f"crop={text_of(res_r4_m2b_crop).splitlines()[0][:80]} | full={text_of(res_r4_m2b_full).splitlines()[0][:100]}")

                await s.call_tool("act", {"target": "T", "steps": ["menu File>Modeless dialog show", "wait 200"]})
                await s.call_tool("shot", {"target": "T", "region": [500, 120, 40, 40]})   # cropped plain shot must preserve prevWins
                res_r4_m2c = await s.call_tool("shot", {"target": "T", "compare": "prev"})
                await s.call_tool("act", {"target": "T", "steps": ["menu File>Modeless dialog hide", "wait 150"]})
                await s.call_tool("shot", {"target": "T", "compare": "prev"})
                check("(cropped plain shot + dialog) cropped shot preserves baseline window list so compare=prev still lists window+",
                      "compare=changed" in text_of(res_r4_m2c) and "windows=+1/-0" in text_of(res_r4_m2c) and "class=VCTestDlg" in text_of(res_r4_m2c),
                      text_of(res_r4_m2c).replace("\n", " | ")[:260])

                # compare=<png> is cursor-free by default (cursor movement does not diff; change under cursor is detected)
                ref_l6 = out / "r4-ref-l6.png"
                await s.call_tool("act", {"target": "T", "steps": ["move 120 86", "wait 60"]})
                await s.call_tool("shot", {"target": "T", "scale": 1, "save_to": str(ref_l6)})
                await s.call_tool("act", {"target": "T", "steps": ["move 260 280", "wait 60"]})
                res_l6_mv = await s.call_tool("shot", {"target": "T", "compare": str(ref_l6)})
                await s.call_tool("act", {"target": "T", "steps": ["click 160 86", "key home", "key shift+end", "key backspace", "type UNDER_CURSOR", "click 370 85", "move 120 86", "wait 80"]})
                res_l6_chg = await s.call_tool("shot", {"target": "T", "compare": str(ref_l6)})
                check("compare=<png> is cursor-free by default (moving cursor -> unchanged, edit under cursor -> changed)",
                      "compare=unchanged" in text_of(res_l6_mv) and "compare=changed" in text_of(res_l6_chg),
                      f"mv={text_of(res_l6_mv).splitlines()[0][:80]} | chg={text_of(res_l6_chg).splitlines()[0][:100]}")

                # shot(compare=<png>, save_to=...) refreshes the prev baseline
                await s.call_tool("shot", {"target": "T", "compare": "prev"})
                await s.call_tool("act", {"target": "T", "steps": ["click 160 86", "key home", "key shift+end", "key backspace", "type SUGG2_REFRESH", "click 370 85", "wait 80"]})
                res_s2_cmp = await s.call_tool("shot", {"target": "T", "compare": str(ref_l6), "save_to": str(out / "r4-sugg2.png")})
                res_s2_prev = await s.call_tool("shot", {"target": "T", "compare": "prev"})
                check("shot(compare=<png>, save_to=...) refreshes prev baseline so following compare=prev is unchanged",
                      not res_s2_cmp.isError and "compare=unchanged" in text_of(res_s2_prev),
                      text_of(res_s2_prev).splitlines()[0][:160])

                # stringified booleans through real MCP stdio client
                res_l8_act = await s.call_tool("act", {"target": "T", "steps": ["wait 10"], "screenshot_after": "false"})
                res_l8_shot = await s.call_tool("shot", {"target": "T", "around_cursor": "true", "cursor": "false"})
                check("MCP stdio accepts string booleans (screenshot_after='false', around_cursor='true', cursor='false')",
                      not res_l8_act.isError and len(images_of(res_l8_act)) == 0
                      and not res_l8_shot.isError and len(images_of(res_l8_shot)) == 1 and "image=400x300" in text_of(res_l8_shot),
                      f"act={text_of(res_l8_act).splitlines()[-1][:60]} | shot={text_of(res_l8_shot)[:100]}")

                # compressed VCBGRA03 baseline + orphan .tmp sweep + per-PID cap
                cache_dir = Path(tempfile.gettempdir()) / "vcursor-prev"
                cpath = cache_dir / f"prev-{proc.pid}-{main_hwnd:016x}.vcbgra"
                raw_bytes = 684 * 412 * 4
                c_magic = cpath.read_bytes()[:8] if cpath.exists() else b""
                c_size = cpath.stat().st_size if cpath.exists() else 0
                check("(compression) prev baseline uses lossless VCBGRA03 compression (< 50% of raw BGRA)",
                      c_magic == b"VCBGRA03" and 0 < c_size < raw_bytes // 2,
                      f"magic={c_magic!r} size={c_size} raw={raw_bytes}")

                orphan_tmp = cache_dir / f"prev-999999-0000000000000001.vcbgra.999999.1.tmp"
                orphan_tmp.write_bytes(b"stale")
                dummy_files = []
                old_t = time.time() - 3600
                for idx_d in range(10):
                    df = cache_dir / f"prev-{proc.pid}-{0xdead0000 + idx_d:016x}.vcbgra"
                    df.write_bytes(b"VCBGRA03dummy")
                    os.utime(df, (old_t - idx_d * 10, old_t - idx_d * 10))
                    dummy_files.append(df)
                # Run one-shot vcursor.exe so sweepStalePrevCache runs immediately (fresh process)
                subprocess.run([str(exe), "shot", "--pid", str(proc.pid), "--compare", "prev", "--settle", "0"],
                               capture_output=True, text=True, timeout=15)
                live_after = list(cache_dir.glob(f"prev-{proc.pid}-*.vcbgra"))
                check("(sweep) orphan .tmp deleted and live-PID cache capped to <= 8 files",
                      not orphan_tmp.exists() and len(live_after) <= 8 and cpath.exists(),
                      f"orphan_exists={orphan_tmp.exists()} live_count={len(live_after)}")
                for df in dummy_files:
                    df.unlink(missing_ok=True)
                orphan_tmp.unlink(missing_ok=True)

                # FILE_SHARE_DELETE allows concurrent replace while reader holds handle, and blocked write reports saved-baseline=0
                k32 = ctypes.windll.kernel32
                k32.CreateFileW.restype = ctypes.c_void_p
                h_rd = k32.CreateFileW(str(cpath), 0x80000000, 1 | 2 | 4, None, 3, 0x80, None)  # GENERIC_READ, SHARE R|W|D, OPEN_EXISTING
                try:
                    r_conc = subprocess.run([str(exe), "shot", "--pid", str(proc.pid), "--compare", "prev", "--settle", "0"],
                                            capture_output=True, text=True, timeout=15)
                finally:
                    if h_rd and h_rd != ctypes.c_void_p(-1).value:
                        k32.CloseHandle(ctypes.c_void_p(h_rd))
                cpath.unlink(missing_ok=True)
                cpath.mkdir(exist_ok=True)   # directory at exact cache path forces MoveFileExW failure -> saved-baseline=0
                try:
                    r_fail = subprocess.run([str(exe), "shot", "--pid", str(proc.pid), "--compare", "prev", "--settle", "0"],
                                            capture_output=True, text=True, timeout=15)
                finally:
                    try:
                        cpath.rmdir()
                    except Exception:
                        pass
                check("(concurrency & error reporting) FILE_SHARE_DELETE allows replace; failed save reports saved-baseline=0",
                      r_conc.returncode == 0 and "saved-baseline=0" not in r_conc.stdout
                      and r_fail.returncode == 0 and "compare=no-prev saved-baseline=0" in r_fail.stdout,
                      f"conc={r_conc.stdout.strip()[:90]} | fail={r_fail.stdout.strip()[:100]}")

                # ---- the settle idle barrier, the window verdict of a PNG compare ----
                # (1) 800 ms slow dialog + immediate mid-batch `shot --compare prev` must NOT settle early or say unchanged
                await s.call_tool("act", {"target": "T", "steps": ["menu File>Modeless dialog hide", "wait 100"]})
                await s.call_tool("shot", {"target": "T", "compare": "prev"})
                res_r5_m1a = await s.call_tool("act", {"target": "T", "steps": ["menu File>Slow modeless dialog", "shot --compare prev"]})
                t_r5_m1a = text_of(res_r5_m1a)
                await s.call_tool("act", {"target": "T", "steps": ["menu File>Modeless dialog hide", "wait 100"]})
                check("(slow 800ms menu + compare prev) idle barrier waits for slow dialog and reports changed + window+",
                      not res_r5_m1a.isError and "compare=changed" in t_r5_m1a and "windows=+1/-0" in t_r5_m1a
                      and "class=VCTestDlg" in t_r5_m1a and "settle=settled(" in t_r5_m1a,
                      t_r5_m1a.replace("\n", " | ")[:280])

                # (2) 800 ms slow dialog + `screenshot_after="changed"` must crop to the dialog (not fallback(unchanged))
                await s.call_tool("shot", {"target": "T", "compare": "prev"})
                res_r5_m1b = await s.call_tool("act", {"target": "T", "steps": ["menu File>Slow modeless dialog"], "screenshot_after": "changed"})
                t_r5_m1b = text_of(res_r5_m1b)
                await s.call_tool("act", {"target": "T", "steps": ["menu File>Modeless dialog hide", "wait 100"]})
                check("(slow 800ms + screenshot_after='changed') crops to opened dialog with windows=+1/-0 (not fallback(unchanged))",
                      not res_r5_m1b.isError and len(images_of(res_r5_m1b)) == 1
                      and "changed=cropped(" in t_r5_m1b and "windows=+1/-0" in t_r5_m1b and "class=VCTestDlg" in t_r5_m1b,
                      t_r5_m1b.replace("\n", " | ")[:280])

                # (3) posted click (`click 370 85 --hold shift` -> 800 ms handler) + immediate `shot --compare prev`
                await s.call_tool("shot", {"target": "T", "compare": "prev"})
                res_r5_m1c = await s.call_tool("act", {"target": "T", "steps": ["click 370 85 --hold shift", "shot --compare prev"]})
                t_r5_m1c = text_of(res_r5_m1c)
                await s.call_tool("act", {"target": "T", "steps": ["menu File>Modeless dialog hide", "wait 100"]})
                check("(posted click 800ms + compare prev) barrier waits for click handler and lists window+",
                      not res_r5_m1c.isError and "compare=changed" in t_r5_m1c and "windows=+1/-0" in t_r5_m1c
                      and "class=VCTestDlg" in t_r5_m1c,
                      t_r5_m1c.replace("\n", " | ")[:280])

                # (1) vcursor-saved PNG carries embedded vcursor-wins; new dialog outside crop forces compare=changed,
                # while an already-open window in the reference stays compare=unchanged and closing it reports window-
                ref_w = out / "r5-ref-nowins.png"
                await s.call_tool("shot", {"target": "T", "save_to": str(ref_w)})
                await s.call_tool("act", {"target": "T", "steps": ["menu File>Modeless dialog show", "wait 200"]})
                res_r5_l2a = await s.call_tool("shot", {"target": "T", "compare": str(ref_w), "region": [500, 120, 40, 40]})
                t_r5_l2a = text_of(res_r5_l2a)
                ref_w2 = out / "r5-ref-withwin.png"
                await s.call_tool("shot", {"target": "T", "save_to": str(ref_w2)})
                res_r5_l2b = await s.call_tool("shot", {"target": "T", "compare": str(ref_w2), "region": [500, 120, 40, 40]})
                await s.call_tool("act", {"target": "T", "steps": ["menu File>Modeless dialog hide", "wait 150"]})
                res_r5_l2c = await s.call_tool("shot", {"target": "T", "compare": str(ref_w2), "region": [500, 120, 40, 40]})
                check("(vcursor PNG) new dialog outside crop forces compare=changed + window+; already-open stays unchanged; closing reports window-",
                      "compare=changed" in t_r5_l2a and "changed_px=0/" in t_r5_l2a and "windows=+1/-0" in t_r5_l2a and "class=VCTestDlg" in t_r5_l2a
                      and "compare=unchanged" in text_of(res_r5_l2b)
                      and "compare=changed" in text_of(res_r5_l2c) and "windows=+0/-1" in text_of(res_r5_l2c) and "window- 0x" in text_of(res_r5_l2c),
                      f"add={t_r5_l2a.splitlines()[0][:100]} | same={text_of(res_r5_l2b).splitlines()[0][:70]} | rem={text_of(res_r5_l2c).splitlines()[0][:90]}")

                # (2) external/legacy PNG without vcursor-wins metadata still counts any open extra window as compare=changed
                raw_png = ref_w.read_bytes()
                stripped = bytearray(raw_png[:8])
                pos = 8
                while pos + 12 <= len(raw_png):
                    clen = int.from_bytes(raw_png[pos:pos + 4], "big")
                    ctype = raw_png[pos + 4:pos + 8]
                    cend = pos + 12 + clen
                    if ctype != b"tEXt":
                        stripped.extend(raw_png[pos:cend])
                    pos = cend
                ref_ext = out / "r5-ref-external.png"
                ref_ext.write_bytes(bytes(stripped))
                await s.call_tool("act", {"target": "T", "steps": ["menu File>Modeless dialog show", "wait 200"]})
                res_r5_l2ext = await s.call_tool("shot", {"target": "T", "compare": str(ref_ext), "region": [500, 120, 40, 40]})
                t_r5_l2ext = text_of(res_r5_l2ext)
                await s.call_tool("act", {"target": "T", "steps": ["menu File>Modeless dialog hide", "wait 150"]})
                check("(external PNG without vcursor-wins) open dialog outside crop forces compare=changed + open_windows=1",
                      "compare=changed" in t_r5_l2ext and "changed_px=0/" in t_r5_l2ext
                      and "open_windows=1" in t_r5_l2ext and "window= 0x" in t_r5_l2ext and "class=VCTestDlg" in t_r5_l2ext,
                      t_r5_l2ext.replace("\n", " | ")[:260])

                # vcursor-canvas: child canvas hosted inside two HTTRANSPARENT wrappers (mimicking a DAW's no-mouse-handling wrapper -> plug-in wrapper -> custom canvas)
                log_before_canvas = len(tlog.read_text(encoding="utf-8", errors="replace"))
                res_ch = await s.call_tool("act", {"target": "T", "steps": ["menu File>Canvas host (HTTRANSPARENT wrapper)", "wait 150"]})
                time.sleep(0.1)
                ch_tail = tlog.read_text(encoding="utf-8", errors="replace")[log_before_canvas:]
                m_ch = re.search(r"canvas-host outer=\w+ inner=\w+ canvas=(\w+) canvas_center=(-?\d+),(-?\d+) passthrough=(-?\d+),(-?\d+)", ch_tail)
                res_sh_org = await s.call_tool("shot", {"target": "T", "scale": 1})
                m_org = re.search(r"origin=(-?\d+),(-?\d+)", text_of(res_sh_org))
                if m_ch and m_org:
                    ox, oy = int(m_org.group(1)), int(m_org.group(2))
                    ccx, ccy = int(m_ch.group(2)) - ox, int(m_ch.group(3)) - oy
                    ptx, pty = int(m_ch.group(4)) - ox, int(m_ch.group(5)) - oy
                    log_before_cc = len(tlog.read_text(encoding="utf-8", errors="replace"))
                    res_cc = await s.call_tool("act", {"target": "T", "steps": [f"click {ccx} {ccy}", "wait 100", f"click {ptx} {pty}", "wait 100"]})
                    time.sleep(0.15)
                    cc_tail = tlog.read_text(encoding="utf-8", errors="replace")[log_before_cc:]
                    cc_txt = text_of(res_cc)
                    st_cc = text_of(await s.call_tool("status", {"target": "T"}))
                    check("vcursor-canvas: click over child hosted inside HTTRANSPARENT wrappers hits VCTestCanvas (down+up)",
                          not res_ch.isError and not res_cc.isError
                          and "class=VCTestCanvas" in cc_txt
                          and "WM_LBUTTONDOWN" in cc_tail and "WM_LBUTTONUP" in cc_tail and "clicks=1" in cc_tail
                          and "fg-restored=0" in st_cc and "fg-failed=0" in st_cc,
                          f"act={cc_txt.replace(chr(10), ' | ')[:220]} log={cc_tail.strip().replace(chr(10), ' | ')[:220]}")
                    check("vcursor-canvas: click inside HTTRANSPARENT wrapper outside leaf child passes through to VCTestMain",
                          not res_cc.isError and "class=VCTestMain" in cc_txt and "main mouse msg=0x201" in cc_tail,
                          f"act={cc_txt.replace(chr(10), ' | ')[:220]} log={cc_tail.strip().replace(chr(10), ' | ')[:220]}")
                else:
                    check("vcursor-canvas: click over child hosted inside HTTRANSPARENT wrappers hits VCTestCanvas (down+up)", False, f"setup failed: {ch_tail.strip()[:160]}")
                    check("vcursor-canvas: click inside HTTRANSPARENT wrapper outside leaf child passes through to VCTestMain", False, "setup failed")

                log_before_detach = len(tlog.read_text(encoding="utf-8", errors="replace"))
                res = await s.call_tool("detach", {"target": "T"})
                check("detach", not res.isError and "ok" in text_of(res), text_of(res).splitlines()[-1])
                time.sleep(0.15)
                detach_tail = tlog.read_text(encoding="utf-8", errors="replace")[log_before_detach:]
                check("detach posts virtual WM_ACTIVATEAPP(FALSE) when target does not hold real foreground",
                      "main WM_ACTIVATEAPP 0" in detach_tail, detach_tail.strip().replace("\n", " | ")[:200])
                res = await s.call_tool("status", {"pid": proc.pid})
                check("status after detach is not attached", "state=attached" not in text_of(res), text_of(res).splitlines()[-1][:120])

                # one process named by pid, target name and title is ONE lock: the three 800 ms batches run one after the other
                async def timed(*calls):
                    t0 = time.time()
                    rs = await asyncio.gather(*[s.call_tool("act", {"steps": ["wait 800"], **a}) for a in calls])
                    return time.time() - t0, rs
                same_ms, rs = await timed({"pid": proc.pid}, {"target": "T"}, {"title": "vcursor test target"})
                check("act by pid, by target name and by title on the same process are serialised (3 x 800 ms take >= 2.2 s)", same_ms >= 2.2 and not any(r.isError for r in rs), f"{same_ms:.2f} s")
                one_ms, rs = await timed({"pid": proc.pid})
                check("control: one 800 ms batch takes about 0.8 s", 0.7 <= one_ms < 1.6 and not rs[0].isError, f"{one_ms:.2f} s")

                # serve workers: every command so far went to a worker, and target T was resolved once
                log = [json.loads(ln) for ln in clilog.read_text(encoding="utf-8").splitlines() if ln.strip()]
                vias = {e.get("via") for e in log}
                check("every CLI command of this session ran on a serve worker (no process per call)", vias == {"serve"}, f"{len(log)} commands, via {vias}")
                res_t = [e for e in log if e["args"][:3] == ["resolve", "--target", "T"]]
                acts_t = [e for e in log if e["args"][:1] == ["run"]]
                check("target T resolved once for all the calls that drive it (cached while the process runs)", len(res_t) == 1, f"{len(res_t)} resolves, {len(acts_t)} runs")

                # a worker killed while it runs a batch: the call is an error (not repeated), the next call gets a new worker
                task = asyncio.create_task(s.call_tool("act", {"target": "T", "steps": ["wait 2500"]}))
                await asyncio.sleep(0.8)
                killed = kill_workers(exe)
                res = await task
                check("a worker killed during an act: error saying it may have partly run, nothing repeated",
                      killed >= 1 and res.isError and "not repeated" in text_of(res), f"killed {killed}: {text_of(res)}")
                res = await s.call_tool("act", {"target": "T", "steps": ["wait 1"]})
                res2 = await s.call_tool("windows", {"target": "T"})
                check("after that the next calls work (a new worker)", not res.isError and not res2.isError, text_of(res)[:100])
                await s.call_tool("detach", {"target": "T"})

                # an old process hangs without a window while a restarted one runs -> resolve cache does not stay pinned to old pid
                tlog2 = out / "target2.log"
                tlog2.unlink(missing_ok=True)
                ctypes.windll.user32.ShowWindow(main_hwnd, 0)   # SW_HIDE: proc remains alive (STILL_ACTIVE) with no visible window
                proc2 = subprocess.Popen([str(tt), "--log", str(tlog2), "--pos", str(TARGET_POS[0]), str(TARGET_POS[1])])
                m2 = None
                for _ in range(100):
                    time.sleep(0.1)
                    m2 = re.search(r"main hwnd=(\w+)", tlog2.read_text(encoding="utf-8", errors="replace") if tlog2.exists() else "")
                    if m2:
                        break
                code2, msg2 = primary_guard(f"Assert-WindowOffAvoided ([IntPtr][int64]0x{m2.group(1)}) 'MCP test target 2 main window' {proc2.pid}" if m2 else "exit 4")
                if code2:
                    say(msg2 or "STOP: the restarted test target's main window failed primary guard")
                    return 4
                res = await s.call_tool("act", {"target": "T", "steps": ["move 50 50"]})
                log_after = [json.loads(ln) for ln in clilog.read_text(encoding="utf-8").splitlines() if ln.strip()]
                res_after = [e for e in log_after if e["args"][:3] == ["resolve", "--target", "T"]]
                check("hung windowless process does not pin the target resolve cache; new process is resolved and driven",
                      not res.isError and f"pid {proc2.pid}" in text_of(res) and len(res_after) >= 2, text_of(res)[:160])
                await s.call_tool("detach", {"target": "T"})

        # idle serve worker uses a shadow copy -> build_copy\vcursor.exe is unlocked after detach, hashed DLL stays in build_copy\loaded
        bdir = work / "build_copy"
        bdir.mkdir()
        b_exe = bdir / "vcursor.exe"
        b_dll = bdir / "vcursor.dll"
        shutil.copy2(exe, b_exe)
        shutil.copy2(exe.parent / "vcursor.dll", b_dll)
        shutil_log = out / "cli-shadow.jsonl"
        shutil_log.unlink(missing_ok=True)
        shadow_env = {**params.env, "VCURSOR_EXE": str(b_exe), "VCURSOR_MCP_LOG": str(shutil_log)}
        async with stdio_client(StdioServerParameters(command=sys.executable, args=[str(HERE / "server.py")], env=shadow_env)) as (r, w):
            async with ClientSession(r, w) as s:
                await s.initialize()
                res = await s.call_tool("act", {"target": "T", "steps": ["move 40 40"]})
                loaded_dlls = list((bdir / "loaded").glob("vcursor-*.dll")) if (bdir / "loaded").is_dir() else []
                res_det = await s.call_tool("detach", {"target": "T"})
                unlocked = False
                for _ in range(40):
                    try:
                        with open(b_exe, "r+b"):
                            unlocked = True
                        break
                    except PermissionError:
                        time.sleep(0.05)
                # simulate rebuild: touch mtime/re-copy vcursor.exe while idle serve worker is alive
                st = b_exe.stat()
                os.utime(b_exe, ns=(st.st_atime_ns, st.st_mtime_ns + 5_000_000_000))
                res_win = await s.call_tool("windows", {"target": "T"})
                slog = [json.loads(ln) for ln in shutil_log.read_text(encoding="utf-8").splitlines() if ln.strip()]
                check("hashed DLL lands in build dir, build exe is unlocked after detach with idle worker running, and rebuild still serves",
                      not res.isError and len(loaded_dlls) == 1 and not res_det.isError and unlocked and not res_win.isError and all(e.get("via") == "serve" for e in slog),
                      f"dlls={len(loaded_dlls)} unlocked={unlocked} cmds={len(slog)}")

        # VCURSOR_ONESHOT=1: the old way, one process per command, same results
        clilog.unlink(missing_ok=True)
        async with stdio_client(StdioServerParameters(command=sys.executable, args=[str(HERE / "server.py")],
                                                      env={**params.env, "VCURSOR_ONESHOT": "1"})) as (r, w):
            async with ClientSession(r, w) as s:
                await s.initialize()
                res = await s.call_tool("windows", {"target": "T"})
                res2 = await s.call_tool("act", {"target": "T", "steps": ["move 60 60"], "screenshot_after": [0, 0, 100, 50]})
                await s.call_tool("detach", {"target": "T"})
                log = [json.loads(ln) for ln in clilog.read_text(encoding="utf-8").splitlines() if ln.strip()]
                check("VCURSOR_ONESHOT=1: windows and act work, every command as its own process",
                      not res.isError and " MAIN " in text_of(res) and not res2.isError and len(images_of(res2)) == 1 and {e.get("via") for e in log} == {"spawn"},
                      f"{len(log)} commands, via {({e.get('via') for e in log})}")
    finally:
        proc.terminate()
        if proc2 is not None:
            proc2.terminate()
        for p in (proc, proc2):
            if p is not None:
                try:
                    p.wait(3)
                except Exception:
                    pass
        shutil.rmtree(work, ignore_errors=True)
    say(f"\n{sum(results)}/{len(results)} checks passed")
    (out / "mcp-session.txt").write_text("\n".join(transcript), encoding="utf-8")
    return 0 if all(results) else 1


if __name__ == "__main__":
    ap = argparse.ArgumentParser()
    ap.add_argument("--out", required=True)
    ap.add_argument("--exe", default=None)
    ap.add_argument("--guard-selftest", action="store_true", help="only check the monitor guard's verdicts (no window is started)")
    a = ap.parse_args()
    code, pos = primary_guard("$p = Get-TestPos; \"$($p[0]) $($p[1])\"")
    if code:
        sys.exit(f"monitor guard: {pos}")
    TARGET_POS = tuple(int(v) for v in pos.split()[-2:])
    if a.guard_selftest:
        on = primary_guard("Assert-NewWindowOffAvoided 100 100 700 420 'selftest window at 100,100'")
        off = primary_guard(f"Assert-NewWindowOffAvoided {TARGET_POS[0]} {TARGET_POS[1]} 700 420 'selftest window at the test position'")
        print(f"at 100,100: exit {on[0]} {on[1]}")
        print(f"at {TARGET_POS}: exit {off[0]} {off[1]}")
        sys.exit(0 if on[0] == 4 and off[0] == 0 else 1)
    sys.path.insert(0, str(HERE))
    import cli
    exe = Path(a.exe) if a.exe else cli.find_exe()
    # the test policy (see the docstring), with the caller's monitors.keep_off; everything this script starts runs under it
    # The per-user policy file, when there is one, applies under the test policy anyway (vcursor.exe and the test target layer it). A caller's
    # given policy (VCURSOR_POLICY / beside vcursor.exe) is replaced by the test policy, so its deny rules go first and its keep_off stays.
    keep, deny = [], []
    for caller, via in cli.policy_layers(exe):
        if via == "per-user":
            continue
        cp = json.loads(Path(caller).read_text(encoding="utf-8-sig"))
        keep = (cp.get("monitors") or {}).get("keep_off", [])
        deny = [r for r in cp.get("rules", []) if r.get("action") == "deny"]
    out_dir = Path(a.out)
    out_dir.mkdir(parents=True, exist_ok=True)
    pol = out_dir / "test-policy.json"
    pol.write_text(json.dumps({"vcursor_policy": 1, "rules": deny + [{"action": "deny", "exe": "vctest A.exe", "reason": "is protected by the test policy"}],
                               "targets": [{"name": "re:^[a-z0-9]{1,8}$", "exe": "vctest {NAME}.exe", "about": "a test name, e.g. T"}],
                               "monitors": {"keep_off": keep}}, indent=1), encoding="utf-8")
    os.environ["VCURSOR_POLICY"] = str(pol)
    os.environ["VCURSOR_REQUIRE_POLICY"] = "1"
    sys.exit(asyncio.run(main(out_dir, exe)))
