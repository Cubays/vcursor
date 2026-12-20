# vcursor: how an agent drives an app

vcursor gives one target process its own virtual mouse cursor and keyboard. You click, type and take screenshots; the user's real
mouse, keyboard and foreground window are never touched, and the app can sit behind other windows. Design and limits: `README.md`.

## Rules

* Never generate real desktop input on the machine: no computer-use tool on the app, no SendInput / mouse_event / keybd_event /
  SetCursorPos / SendKeys / pyautogui / AutoHotkey, no SetForegroundWindow / AppActivate. The user is working on the same machine.
* The target policy decides which programs you may drive. A `refused: ...` error is final: do not try another way of naming the same
  program, and do not try to get round it.
* The user may click into the app at any time. That ends your session (`auto-detached`, `reason=human`): stop and ask; do not
  re-attach in a loop. A command never re-attaches by itself after that; only an explicit `attach` resumes, and only after the user agreed.
* Leave the app as you found it unless the task says otherwise, and detach when you are done (`detach`).

## Order of preference: text first, a picture last

Each step is cheaper than the next. Take the first one that answers your question.

1. **Read text state.** `windows` returns the target's top-level windows (handle, `MAIN`, `VFG` = virtual foreground, visible / iconic,
   class, rect, zoomed, title) and the virtual focus control (class and text): which dialog is open, whether a window appeared or closed,
   where it is, as short text. When a native right-click / context popup menu (`#32768`) is open, `windows` also lists every item
   (`popup-menu 0x... origin=0x...`, item text, `enabled` / `disabled`, `checked`, `submenu`, `offscreen`, `accel="..."`,
   `rect=x,y,w,h`, and the click centre `at=cx,cy` in click coordinates; items scrolled out of view have no `at=`): after `rclick`, call
   `windows` and pick the item instead of taking a screenshot (hover a `submenu` item's `at=` and call `windows` again for the cascade).
2. **No-image pixel diff (`shot` with `compare`).** `shot(compare="prev")` (or `compare="<path>"` against a reference PNG on disk, with
   optional `tolerance=0..255`) returns **text only** (0 image tokens): `unchanged`, or `changed` with bounding boxes (`box=x,y,w,h`,
   always in full-window shot pixels) and per-region pixel stats.
   - **Settle:** by default `compare` (and the `changed` crop) first waits until the app has handled the posted input and the picture is
     quiet for 300 ms, up to 1500 ms (`settle=settled(...)`, or `settle=timeout(...) still_changing=<boxes|ui-busy>`). `settle=0` takes one
     frame at once (after an `act`, end it with `wait-idle` or `wait` then); `settle=<ms>` sets the limit (0-30000).
   - **Ignore regions:** `ignore=[[x,y,w,h], ...]` leaves live meters, clocks or blinking carets out of settle and diff (copy the
     `still_changing=` boxes into it).
   - **New and closed windows:** both compares track the target's visible top-level windows; a window that appeared (`window+ ...`) or
     disappeared (`window- ...`) makes the answer `changed` even outside the compared area, so a dialog or popup opened by the click is
     caught. One that a timer or worker thread opens later can be missed: add `wait-idle` or a `wait` for those.
   - **References:** compares and `shot(save_to=...)` leave the cursor sprite out by default; `compare="<path>"` accepts 1x and 0.5x
     references. A cropped shot updates the `prev` baseline only inside its crop.
3. **A small picture.**
   - `act(..., screenshot_after="changed")` (or `"changed:M"` for a margin of M px, default 24; standalone `shot(changed=True)`): crops at 1x
     to what changed since the previous baseline plus the margin. Scattered or large changes, or no baseline, fall back to the half-size
     full window, and the text says why (`changed=fallback(...)`).
   - `screenshot_after="around_cursor"` (400 x 300 around the last pointer position, about 160 image tokens; or `"around_cursor:WxH"`),
     `screenshot_after=[x,y,w,h]`, `shot(around_cursor=True)`, `shot(region=[x,y,w,h])` (`scale=2` zooms into small controls).
4. **A full-window shot** last: to find your way in an unknown window, after a big layout change, or for the final check. Without
   `scale` it comes at half size (about 700 image tokens for a 1920 x 1080 window); `scale=1` (about 2,800) only when you check pixels
   of the whole window.

**Verification rule:** `unchanged` and partial shots (`changed`, `around_cursor`, `region`) steer the next step only. Claiming a **pass**
needs a full-window shot or a compare with a reference picture (`compare="<path>"`).

Read `windows` before any shot. Do not take a shot after every click: batch the steps you are sure of in one `act` and check once at the
end: `shot(compare="prev")`, `screenshot_after="changed"`, `"around_cursor"` or a region, rather than `screenshot_after=true` (the whole
window at full size).

## The MCP tools

Tools: `attach`, `status`, `windows`, `act`, `shot`, `clipboard`, `detach`. The server runs the commands on long-lived `vcursor.exe serve`
workers; a worker that keeps dying falls back to one process per command (same results, slower).

**Pick the target.** Every tool takes exactly one of:

| parameter | meaning |
|---|---|
| `pid` | process id |
| `title` | substring of a visible window title; several matching processes is an error that lists them |
| `target` | a name the target policy defines (e.g. a policy may map `notepad` to `notepad.exe`); `vcursor policy` lists them |

The server resolves a `target` name to its process once and reuses it while that process runs with a window (a restarted program is
resolved again); a `title` is resolved on every call, and the policy is checked on every command. The first `act` / `clipboard` call
attaches by itself (`shot`, `windows`, `status` do not). Call `attach` only to set a label, colour (`name`, `color`) or the idle timeout
(`idle`, seconds, default 600: the session lets go by itself when no command comes).

**Coordinates.** What you see at (412, 88) in a full-window shot is what `click 412 88` hits: same origin, same scale, DPI included, no
conversion. A region or scaled shot says in its text line how to map the picture back (image pixel p is window pixel x + p / scale);
click coordinates always stay in full-window pixels.

**Other top-level windows (editors, dialogs, tool windows).** Clicks and shots go to the `MAIN` window by default. A window that opens
as its own top-level window on top of it is not part of it for clicks: take its handle from `windows` and address it with `--hwnd 0x...`
on the click / drag / wheel / `wait-idle` / `shot` steps (or the `hwnd` parameter of the `shot` tool): its own picture, its own
coordinates. `--hwnd` is for that one step only.

**Batches.** `act` takes a list of steps and runs them in order in one call; it stops at the first failure. What the batch pressed and
still holds then (`keydown`, `down`) is released, and the error says so.

```
click 160 86 | type hello vcursor | key enter | wait-idle | shot --region 0 0 400 200 --scale 2 | rclick 90 170 | key down | key enter
```

Steps (one string each): `click|dblclick|rclick|move X Y` (`--hold alt,ctrl,shift`; `click` also `--count n`), `drag X0 Y0 X1 Y1
[--steps n] [--hold ctrl] [--press-mid alt]`, `wheel X Y DELTA [--count n] [--hold ctrl] [--h]` (120 = one notch away from you),
`key ctrl+s` (one combo per step), `type text` (the rest of the line, verbatim, one line: use `key enter` for Enter; sent one character
at a time, each only while the virtual focus is a text field: click into it first, `windows` shows `focus-class`; refused before the
first character or stopped after k of n, it fails the step), `type-raw text` (the same without the check: the keys go to whatever has
the focus, and without a text field they are the app's shortcuts), `menu File>Save` (native menu-bar item by text: a click on the menu
bar does not open it), `wait MS`, `wait-idle [--timeout ms]` (the UI threads idle and the picture stable for 300 ms: use it after
anything that opens a dialog or loads; a window with meters or a blinking caret never settles, so give it a short timeout or use `wait`),
`shot [--region X Y W H | --around-cursor [WxH] | --changed [margin]] [--scale N] [--no-cursor] [--settle [ms]] [--ignore x,y,w,h ...]
[--tolerance N]`, `shot --compare prev|<path> [...]`, `down|up [X Y] [--btn r]` (hold a button across steps), `keydown alt` /
`keyup alt` (hold a key across steps), `move X Y --steps n`.

**A drag you need to act on midway** (Esc to cancel, a modifier released, a right click, a picture of the drag in progress): a `drag`
step runs to its end before anything else gets in, so build it from steps instead:

```
keydown alt | down 400 120 | move 460 120 --steps 10 | shot --region 300 80 300 120 | key esc | up | keyup alt
```

A modifier held before `down` (or `drag --hold alt`) is down at the press, as on a real keyboard; in many apps that is another gesture
than the modifier pressed during the drag. Keys stay down until `keyup` or `detach`; `status` shows them (`keys=alt`).

**End with a small picture in the same call.** `act` with `screenshot_after="changed"`, `"around_cursor"` or `[x,y,w,h]` appends a
picture of the end state: one round trip for "do the steps, then look". Default: no picture (pair it with `shot(compare="prev")`). If a
step fails, the error result still carries the picture of where it stopped.

**Errors** name the step and the reason: ``step 3 `key nosuch+combo` failed: unknown key combo (...); step 2 and earlier were done``.
A malformed step is refused before anything runs. Common reasons: `not attached`; `idle-released` (no command for the idle timeout:
the next `act` attaches again); `auto-detached: the owner used the app at HH:MM:SS` (the user took the app: stop); `contested` (the app
keeps taking the real foreground: report it, do not loop); `target has the real foreground` (attach waits for the user to switch away:
wait or ask); `target runs another build of vcursor.dll` (the app must be restarted to load the current build); `refused: ...` (the
target policy: not yours to drive).

**Concurrency.** Calls that drive the same process (`act`, `shot`, `attach`, `detach`, `clipboard`) run one after the other, however
the process is named; calls for different targets, and `windows` / `status`, do not wait for each other. `wait-idle --timeout` is at
most 120000 ms. A minimised main window is still `MAIN` in `windows` (marked `iconic`); shots and clicks need it restored.

**Clipboard.** An attached app has its own clipboard; the user's real clipboard is untouched. `clipboard` with `action=set`,
`text=...`, then the step `key ctrl+v` pastes it; `action=get` reads what the app copied (after `key ctrl+c`).

## The CLI (scripts)

`vcursor.exe <command> (--pid P | --target <name> | --title S) [options]`; the steps above are the commands (`click x y`, `drag ...`,
`key ...`, `type ... [--any-focus]` (= `type-raw`), `shot [--out f.png] ...`, `wait-idle`, `windows`, `popup-menu`, `clipboard get|set`,
`status`, `detach`), and `run <file|->` executes one command per line and stops at the first failure with `err step <n> <command>: <reason>`.
Exit code 0 ok, 1 refused by the target / not attached, 2 usage, a broken policy or refused by the policy at the selection, 3 cannot
inject (including a refusal found while injecting or by the DLL in the target); a one-line reason on stderr. Each call starts a process
and reconnects to the target: batch steps with `run`. Full reference: `README.md`.

## Known limits

* The native menu bar does not open from a click or a key (the app is never activated); use the `menu "File>Save"` step. Context
  (popup) menus work with the mouse.
* The title-bar minimise / maximise / close buttons work like a real click. Moving or resizing by the title bar or a border does not: a
  `drag` from there and a click on a help (?) button are refused with a reason, nothing is sent. Maximise is virtual (the window is sized
  to the work area). The system menu does not open from the window icon.
* Raw Input / DirectInput readers do not see virtual input. 32-bit, elevated and UWP targets are out of scope.
* Keys go to the virtual focus window under the virtual foreground; a modal dialog takes them (Esc / Enter work on a message box).
* A text box that is neither an `Edit` / `RichEdit` nor owns a caret (a custom-drawn field) needs `type-raw`.
* GPU-drawn child windows (some plug-in editors) can come out blank in a shot until the window is resized once; the clicks still reach
  them. If such a picture is blank, ask for the resize rather than clicking blind.
* Drag and drop inside the app works; between two processes it does not. `type` sends characters (Chinese works); an IME composition
  window was not tested.
* Parking the windows off-screen (`attach --experimental-park`) is experimental and off; do not use it.
