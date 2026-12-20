English | [简体中文](README.zh-CN.md) | [繁體中文](README.zh-TW.md) | [日本語](README.ja.md)

# vcursor

A virtual mouse cursor and keyboard for one Windows app at a time, so an AI agent can drive a desktop program while you keep
working on the same machine.

## Why vcursor exists

Built-in "computer use" style control has two costs:

* **It is expensive.** Every step is a full screenshot of the desktop, sent to the model as an image, and the agent looks again after
  almost every action.
* **It takes over the machine.** It moves the real mouse, types on the real keyboard and brings windows to the front. While it runs
  you cannot use your computer, and anything you do gets in its way.

vcursor drives **one app** through **its own virtual cursor**:

* The real cursor, the real keyboard and the foreground window stay yours. The app can sit behind your other windows; you keep working.
* The agent looks cheaply, text first:
  * `windows` lists the app's windows, the virtual focus and the items of an open popup menu as short text, so
    the agent picks a right-click menu item without a picture;
  * `shot` with `compare` is a pixel diff that answers in text (0 image tokens): `unchanged`, or `changed` with the boxes that changed
    and the windows that opened or closed;
  * a small crop (`around_cursor`: 400 x 300 pixels, about 160 image tokens; or the changed area only) before a full-window picture
    (about 2,800 image tokens for a 1920 x 1080 window at full size, about 700 at the default half size).

  (The token figures are the usual vision estimate of width x height / 750 pixels per token, applied to those sizes; they are the
  numbers the tool descriptions in `mcp/server.py` give the agent.)
* One `act` call runs a whole batch of steps (clicks, keys, typing, waits) and can end with a small picture, so "do these steps, then
  look" is one round trip.

## What it never does

These are built in and no setting turns them off:

* It never moves the real cursor and never generates real input on the desktop.
* It never takes the foreground. If the app grabs it anyway (a path nobody can hook), vcursor gives it back.
* When you click into the app yourself, the agent's session ends at once (`auto-detached`); nothing re-attaches until an explicit
  `attach`.
* An attached app gets its own clipboard; yours is untouched.

Which programs it may drive, and which monitors test windows stay off, is up to you: the **target policy**, a JSON file
(`docs/policy.md`). Put the rules that must always hold in your per-user policy, `%USERPROFILE%\.vcursor\policy.json`: it applies to every
vcursor on your account, and a policy given with `--policy` (or `VCURSOR_POLICY`, or beside `vcursor.exe`) can only add restrictions on
top of it, never lift one. Without any policy file every program vcursor can open may be targeted.

## What is in it

```
vcursor.exe               controller CLI, overlay (the drawn cursor) and the MCP server's worker
vcursor.dll               injected into the target: hooks the input-reading APIs, routes the virtual input to the app's windows
vcursor-testtarget.exe    a small Win32 app that logs every input message (for the tests and for trying vcursor out)
mcp/server.py             the MCP server (stdio), a thin layer over vcursor.exe
```

## Requirements

* Windows 10 or 11, x64. The target must be a 64-bit process at the same integrity level as vcursor (see `docs/guidance.md`, elevated
  targets).
* Python 3.13 with the packages in `mcp/requirements.txt` (`pip install --user -r mcp/requirements.txt`).
* To build: Visual Studio 2022 or later (or its Build Tools) with the "Desktop development with C++" workload, and CMake (the one that
  comes with Visual Studio is fine).

## Install

**From a release:** unpack `vcursor-<version>-win-x64.zip` into a folder you can write to (vcursor keeps a copy of its DLL per build in
`bin\loaded\`), then `pip install --user -r mcp\requirements.txt`. The layout:

```
bin\vcursor.exe, bin\vcursor.dll, bin\vcursor-testtarget.exe
mcp\server.py, mcp\cli.py, mcp\requirements.txt
docs\, examples\, README.md, USAGE.md, LICENSE, THIRD-PARTY-NOTICES.md, CONTRIBUTING.md, CHANGELOG.md, VERSION
README.<lang>.md, CONTRIBUTING.<lang>.md, CHANGELOG.<lang>.md (zh-CN, zh-TW, ja)
```

The binaries are not code-signed; see `docs/guidance.md` (antivirus).

**From source:**

```
powershell -NoProfile -ExecutionPolicy Bypass -File build.ps1 [-Config Release] [-Clean]
```

`build.ps1` uses the developer prompt it runs in, or finds Visual Studio with `vswhere` (`VCURSOR_VS` = the Visual Studio folder to
use instead). Output: `build\vcursor.exe`, `build\vcursor.dll`, `build\vcursor-testtarget.exe`. MinHook is compiled from
`third_party\minhook`. Nothing outside this folder is needed.

**A release zip:** `powershell -NoProfile -ExecutionPolicy Bypass -File tools\make-release.ps1 -Out <folder>` builds a clean Release and
writes `vcursor-<version>-win-x64.zip` (the layout above, version from `VERSION`) and its `.sha256`.

## Use it from an AI client (MCP)

vcursor is an MCP server over stdio. It is started as

```
python <vcursor folder>\mcp\server.py [--policy <your policy file>] [--require-policy]
```

Register that command in your AI client's MCP settings, as described in that client's documentation. Most clients take a JSON entry
of this common shape (an example only; the key names and the file it goes in depend on the client):

```json
{
  "mcpServers": {
    "vcursor": {
      "command": "python",
      "args": ["C:\\tools\\vcursor\\mcp\\server.py", "--policy", "C:\\tools\\vcursor\\my-policy.json", "--require-policy"]
    }
  }
}
```

`--policy` names the policy file (otherwise `VCURSOR_POLICY`, otherwise `vcursor-policy.json` beside `vcursor.exe`); the per-user file
`%USERPROFILE%\.vcursor\policy.json` applies as well whenever it exists (`docs/policy.md`). `--require-policy` makes "no policy at all" stop
the server before it offers any tool; a policy file that cannot be read or parsed always does. The server finds `vcursor.exe` in
`build\` or `bin\` beside `mcp\` (`VCURSOR_EXE` overrides). The tools: `attach`, `status`, `windows`, `act`, `shot`, `clipboard`,
`detach`. How an agent uses them: `USAGE.md`. Give your agent that file, or let it read the server's own instructions.

## The CLI

```
vcursor <command> (--pid P | --target <name> | --title <substring of the window title>) [options]

attach [--name agent] [--color rrggbb] [--no-overlay] [--hwnd H] [--idle sec] [--handback] [--experimental-park]   inject, start overlay
click|dblclick|rclick|move x y            coordinates = pixels of the `shot` picture of the same window; move [--steps n] (in n steps, like a drag)
drag x0 y0 x1 y1 [--steps n] [--hold alt,ctrl] [--press-mid alt]       wheel x y 120 [--count n] [--hold ctrl] [--h]
key ctrl+z | type "text" [--any-focus] | menu "File>Save"   (native menu-bar item by text) | down|up [x y] [--btn r]   (hold a button across commands)
keydown alt | keyup alt                   hold / release a key across commands (status: keys=alt)
shot [--out f.png] [--region x y w h | --around-cursor [WxH] | --changed [margin]] [--scale n] [--no-cursor] [--compare prev|<path>] [--tolerance N] [--settle [ms]] [--ignore x,y,w,h ...]
windows | popup-menu [--hwnd H] [--screen]      status | calls | hit x y
wait <ms> | wait-idle [--timeout ms] | clipboard get | clipboard set <text> | run <file|->
detach            pass-through again (the DLL stays in the target, idle: it is never unloaded), overlay gone

vcursor policy                       which policy is in effect, its target names and monitor rules
vcursor policy test <image path>...  the policy's verdict for each program path (allow | deny, the rule and the reason)
Options of every command: --policy <file>, --require-policy (see docs/policy.md)
```

* **Target.** Exactly one of `--pid` (decimal), `--target` (a name your policy defines, e.g. `notepad` -> `notepad.exe`; see
  `docs/policy.md`) or `--title` (substring of a visible window title; several processes matching is an error that lists them).
  Which program may be targeted is decided by its image path, after every way of naming it: a pid, a title or a name that leads to a
  refused program is refused (`refused: ...` with the policy's reason, exit 2), and so is a process whose image name cannot be read.
  The policy is applied again where it matters: before writing into the process (still running, same creation time as at the selection,
  image still allowed: a refusal found there exits 3), and by the DLL at its start in the target (a refused DLL installs nothing, opens
  no pipe and unloads itself; exit 3). Every step of `run` checks that the pid still belongs to the selected process (same creation
  time), so a pid reused by another program during a long `run` gets nothing. `vcursor resolve` prints the pid a target
  resolves to. Every command except `shot`, `windows`, `status`, `hit`, `calls` attaches by itself when the target is not attached
  (a one-line `note:` on stderr says it did); it does not after you used the app (`auto-detached`): then only an explicit `attach` resumes.
* **Coordinates are shot pixels.** A click at (x, y) lands on the pixel (x, y) of the picture `shot` makes of the same window, whatever the
  monitor's scaling or the app's DPI awareness (measured on 150 % and 125 % monitors with the app per-monitor-aware, system-aware and
  unaware). The window is the one `windows` marks `MAIN` (`--hwnd H` picks another top-level window of the target for that one command;
  a minimised main window is still `MAIN`, marked `iconic`, and shots / clicks say it must be restored). `shot` prints one line:
  `ok method=wgc size=WxH origin=X,Y [region=x,y,w,h scale=s out=WxH] [cursor=x,y]` (size and origin are those of the whole window picture,
  origin = the DWM frame's top-left in screen pixels). `--screen` takes physical screen coordinates instead.
* **`shot --region x y w h [--scale n]`**, **`shot --around-cursor [WxH]`**, **`shot --changed [margin]`**: `--region` and `--around-cursor`
  (default `400x300` centred on the virtual cursor, window centre if not attached) crop to a fixed box at scale `n`. `--changed [margin]`
  (default 24 px) diffs against the previous baseline (settling first, respecting `--tolerance` and `--ignore`) and crops at 1x to the
  bounding box of all changed regions plus the margin; if the changes are too scattered (2 or more regions over 30 % of the window with
  under 25 % fill) or too large (over 50 % of the window), or on `no-prev` / `size-mismatch` / `unchanged`, it falls back to the half-size
  full window (`scale=0.5`) and says `changed=fallback(...)`. Image pixel p of a region shot is window pixel `x + p / n`.
* **`shot --compare prev|<path>`**: text-only pixel diff (no PNG unless `--out` is given too). `prev` compares, without the cursor
  sprite, against the previous shot of the same window (kept compressed in `%TEMP%\vcursor-prev\` with the target's visible top-level
  windows, at most 8 windows per live process; a full shot replaces the baseline, a cropped shot patches only its crop, so changes outside
  a crop are never swallowed; the first call saves a baseline and answers `compare=no-prev`). `<path>` compares against a PNG on disk
  (1x or 0.5x references are both matched). Every `shot --out` PNG carries the target's extra top-level windows in a `tEXt` chunk
  (`vcursor-wins`), so a compare against it also reports windows that opened or closed (`window+` / `window-`: they force
  `compare=changed`); a PNG without that chunk counts any open extra window as a change. The answer: `compare=unchanged|changed`, boxes
  (`box=x,y,w,h` in full-window pixels at any scale or crop), per-region stats (`changed_px`, `%`, `mean_diff`, `max_diff`) and the settle
  status: `settle=settled(...)`, or `settle=timeout(...) still_changing=<boxes|ui-busy>`. Settling is the `wait-idle` barrier (below), default
  1500 ms for `--compare` / `--changed`, off for a plain `shot`; `--settle 0` turns it off. `--ignore x,y,w,h` (repeatable) leaves live
  meters, clocks and carets out of settle, compare and `--changed`. `--tolerance N` (0-255) is a per-channel difference allowed.
  `unchanged` and partial shots steer the next step only; a pass needs a full-window shot or a compare with a reference picture.
* **`run <file|->`**: one command per line (no `vcursor`, no target: the one given to `run` is used; `#` comments; "double quotes" group,
  `\"` and `\\` inside them) plus `wait <ms>` and `wait-idle`. It stops at the first error with `err step <n> <command>: <reason>` and
  releases the keys and buttons the batch had pressed (`; released what the batch had pressed: ...`). One process and one target lookup
  for the whole batch.
* **`serve`** (no target): the MCP server's long-lived worker. It reads framed requests on stdin and runs each exactly as
  `vcursor <args>` would (target selected and checked again per request). The server (`mcp/cli.py`, `WorkerPool`) runs workers from a temp
  shadow copy, so `vcursor.exe` stays free for a rebuild (`VCURSOR_BUILD_DIR` keeps `vcursor.dll`, `loaded\` and the overlay on the real
  folder), caches a named target's pid while that process runs with a window, and falls back to one process per command when a worker cannot
  start or keeps dying (or `VCURSOR_ONESHOT=1`). Framing: `src/exe/main.cpp`, `serve`.
* **`wait-idle [--timeout ms]`** (default 10 s; `--quiet ms`, default 300): returns when the app's UI threads answer a `WM_NULL` within
  100 ms, the DLL's `sync` marker (everything posted before it was retrieved) comes back within 100 ms, and the window's pixels have not
  changed for 300 ms. A window that keeps changing (meters, a blinking caret) never settles: `err wait-idle: timeout ...`.
* **`clipboard get | set <text>`**: an attached process has its own clipboard (the clipboard functions are hooked, OLE clipboard included);
  it starts empty at each attach, and your clipboard (sequence number and contents) is not touched.
* **`windows`** and **`popup-menu [--hwnd H] [--screen]`**: text, no picture. `windows` lists the target's top-level windows with `MAIN`,
  `visible|hidden|iconic`, class, screen rect, `zoomed= show=` (what the app's own `IsZoomed` / `GetWindowPlacement` answer), `VFG` on the
  virtual foreground, the title; when attached a line `state= virtual-foreground= virtual-focus= focus-class= focus-text=`; and whenever a
  native popup menu (`#32768`) is open, its items read via MSAA (text, `accel="..."`, `enabled` / `disabled`, `checked`, `submenu`,
  `offscreen`, `rect=x,y,w,h` and the click centre `at=cx,cy` in click coordinates; scrolled-out items have no `at=`). `popup-menu` reads
  only the open popup menus.
* **A drag you can act on midway**: `drag` is one command and nothing gets in while it runs. Build it from steps instead: `keydown alt`,
  `down x0 y0`, `move x1 y1 --steps 10`, then whatever you need in the middle (`key esc`, `keyup alt`, `down --btn r` / `up --btn r`, a
  `shot`), `up`, `keyup alt`. Keys stay down until `keyup`, `detach` or the idle release. A key held by `keydown` stays down through other
  commands: `click --hold`, `drag --hold`, `key shift+x` and `type` press and release only keys that are not down yet. A modifier held from
  the start (`drag --hold alt`, or `keydown alt` before `down`) is down at the press, as with a real keyboard: in many apps that is a
  different gesture from the same modifier pressed during the drag.
* **Title bar and borders**: the minimise / maximise / close buttons work like a real click (released over the same button). A window that
  was really maximised before the attach is restored by its button or a caption double click without activation. A click on the title bar
  or a press on a border activates virtually (the app gets its `SC_MOVE` / `SC_SIZE`); a double click maximises. A `drag` from the title bar
  or a border, and a click on the help (?) button, are refused with a reason before anything is sent (the system's move / size and help
  loops read the real mouse).
* **`--client`** (or `VCURSOR_COORDS=client`): client-area coordinates, kept for old test scripts. New scripts and agents use shot pixels.

Exit code 0 ok, 1 refused by the target / not attached, 2 usage, a broken policy or refused by the policy at the selection, 3 cannot inject
(including a refusal found while injecting or by the DLL in the target); one-line reason on stderr. Each call starts a process and
reconnects to the target: batch steps with `run`.

## How it works

* **Hooks** (MinHook inline, so ole32 / comctl32 callers are covered). user32's input exports are mostly bare thunks into win32u, and
  user32's own controls call win32u directly, so where an export is verified to be such a thunk the hook sits on the win32u function
  (`vcursor calls` shows which: "N at win32u [...], M at user32"); when another inline hook already covers the export, the thunk is checked
  in a clean image view of user32.dll instead ("read as shipped past another hook [...]"). Real user32 functions (`GetKeyState`,
  `GetAsyncKeyState`, `GetForegroundWindow`, `GetFocus`, `GetActiveWindow`, `TranslateMessage`, `CreateWindowEx`) are hooked there;
  `DefWindowProc` at user32's own implementation. While attached, `GetCursorPos GetCursorInfo GetMessagePos GetAsyncKeyState GetKeyState
  GetKeyboardState GetForegroundWindow GetFocus GetActiveWindow WindowFromPoint TrackMouseEvent` answer from the virtual state (cursor
  positions in the calling thread's DPI view); `SetCursorPos ClipCursor SetForegroundWindow SetActiveWindow` never reach the real desktop,
  `SetFocus` only moves a virtual focus, `ShowWindow` / `SetWindowPos` get no-activate flags; the system commands that would run a kernel
  loop on the real mouse or keyboard (`SC_MOVE` / `SC_SIZE` by keyboard, `SC_NEXTWINDOW`, `SC_CONTEXTHELP`) are swallowed in
  `DefWindowProc`; `SendInput` / `mouse_event` / `keybd_event` from the app itself become virtual input and never reach the desktop.
  Others (`GetRawInputData SetCapture GetCapture ...`) are only counted: `vcursor calls --pid P [--callers 1]` shows what a target reads
  and which module calls it.
* **Routing**: the window under the point is found among the target's own windows (anchor window, its owned windows, native menus) with
  the system's rules: mouse capture first, `WM_NCHITTEST` (`HTTRANSPARENT`), disabled windows drop the input. Client messages carry `MK_*`
  flags; non-client hits become `WM_NC*`.
* **Keys**: the virtual key table feeds `GetKeyState` / `GetAsyncKeyState` / `GetKeyboardState`; key messages go to the virtual focus
  window if it is under the virtual foreground top-level window, else the focus remembered for that window, else the window itself.
* **Overlay**: a layered, click-through, no-activate window kept directly above the target's topmost window, hidden while the target is
  minimised. It lives in the `vcursor.exe _overlay` process (started by `attach`) and exits when the target is detached.
* **Who owns the app**: an attached process belongs to the agent; to use it yourself, click into it (the session ends) or run
  `vcursor detach --pid P`. The session is one atomic word `{state, reason, generation}`; `status` shows it:

  | state | meaning |
  |---|---|
  | `detached` (reason `cmd` / `idle`) | pass-through; commands are refused with `detached` / `idle-released` |
  | `attached` | the agent drives; hooks answer from the virtual state |
  | `contested` | still virtual, but the app keeps taking the real foreground (over 25 give-backs in 3 s): commands refused |
  | `draining` | releasing input (buttons up, keys up in reverse order, `WM_MOUSELEAVE`, `WM_KILLFOCUS`, `WM_CANCELMODE`) |
  | `auto-detached` (reason `human`) | a person used the app; attach is refused while it has the real foreground or real input is < 30 s old |

  Every input message goes through one gate that checks the generation; a running command is aborted within one step when the session
  leaves `attached`; `detach`, the idle timeout (`--idle`, default 600 s) and the auto-detach all end in the same drain. The drain sees what
  an app thread retrieved through that thread's `WH_GETMESSAGE` filter, so it fails closed: `attach` is refused while a GUI thread of the
  app has no filter, and a thread that loses it ends the session. The real foreground is watched by WinEvent; when it still turns into one
  of the app's windows while attached, it is handed back to the window that had it before (else the topmost eligible one, else the shell)
  and the result is read back. A person clicking into the app (a real button down at the foreground event, a real button-down message
  retrieved by an app thread, Alt+Tab, the Win key, a click on the taskbar or a taskbar thumbnail just before the switch) auto-detaches
  it (`reason=human`). Real mouse and key messages that reach the app while it is virtual are discarded. The DLL is never unloaded, so a
  controller or overlay that dies mid-session leaves a target that is simply idle and drains by itself.
* **Virtual maximise**: while attached, a maximise request sizes the window to its monitor's work area without activation;
  `IsZoomed` / `GetWindowPlacement` answer "maximised"; detach puts the window back to the rectangle it had before.
* **Parking** (`attach --experimental-park`, experimental, off; see below): moves the app's windows off every monitor while attached and back
  at detach.

## Known issues (parking)

Parking (`attach --experimental-park`) is experimental and off by default: a plain `attach --park` is refused by the CLI and by the DLL.
Known issues, not fixed:

* The asynchronous park moves land only when the window's thread pumps messages; `detach` restores only the windows that have arrived, so a
  move still queued on a busy thread (an app loading a document) lands later and leaves that window off-screen.
* A window the app minimises while parked keeps its parked restore position; restoring it from the taskbar puts it off-screen.
* While a thread is busy the same move is queued again on every tick; a stale queued move can override a later move by the app itself.
* A click on the taskbar that does not switch windows (tray, clock, Start, search) within 800 ms, or a lone Win key within 600 ms, plus an
  activation by the app itself, can be taken for a person; the worker pauses during a drain, so a quick switch by a person can be missed
  and taken back.
* An app maximising a window between the un-park and the final state change can record the parked rectangle as its normal rectangle.
* An app that exits while parked, or that handles `WM_CLOSE` itself (not through `DefWindowProc`), may save the parked position: detach
  first.
* An app that lays itself out per monitor DPI may not get its exact maximised rectangle back at detach when the parking place has another
  DPI (seen intermittently on a large app with a maximised main window).

## Known issues (shot / compare)

* When a native popup menu runs on another GUI thread than the virtual focus (a plug-in editor thread), `key enter` / `key esc` followed at
  once by `type` with no wait can deliver the key-up or the first characters to the menu owner.
* Two independent CLI processes or two MCP servers comparing against the same window's baseline at the same time are last-writer-wins
  (one server serialises its own calls per target).
* `window+` / `window-` cover visible, non-iconic, non-cloaked top-level windows of the target process only: windows of another process
  (out-of-process plug-in hosts) or windows that open minimised are not listed, and tooltips can show up as noise.
* Settle waits for the posted input to be handled and the picture to be quiet for 300 ms; a window a timer or worker thread opens later is
  reported as `unchanged`. If the barrier times out (`ui-busy`), read the `settle=` field too.
* The window list stored in a reference PNG matches windows by handle: a reference saved before the target restarted reports
  `windows=+N/-N`.
* A plain `shot --out` also lists the target's windows and writes a baseline; `--changed` falling back overrides an explicit `--scale`
  with 0.5 (the output line says so).

## Known limits

* **Menu bar**: native popup menus work with the virtual mouse (while a `#32768` menu is open the DLL posts mouse messages the way the
  menu loop expects). The menu *bar* does not open from a click, Alt or F10: its kernel loop only runs for the thread's active window, and
  attaching never activates the app. Use `menu "File>Save"`, which finds the item in the window's menu and posts its `WM_COMMAND`.
* Moving or resizing by the title bar or a border (a kernel loop on the real mouse) is not reachable; the system menu does not open from
  the window icon. Non-client scroll bars work.
* Raw Input / DirectInput readers do not see virtual input. 32-bit, elevated (from a non-elevated vcursor) and UWP targets are out of scope.
* **Clipboard**: at detach the app's private clipboard owner is told its data is gone, and the format listeners it added while attached
  are registered for real. `SetClipboardData` never reaches the real clipboard while attached, so delayed rendering the app set up before
  the attach is not rendered while attached. `clipboard get` waits at most 3 s per format.
* **`WM_ACTIVATEAPP`**: `attach` posts `WM_ACTIVATEAPP(TRUE)` to the app's main GUI thread (and again after any real `FALSE` while
  attached), so apps keep their "active" state across modal file dialogs without the real foreground; detach posts `FALSE` when the app
  does not hold the real foreground. A re-attach therefore cycles `FALSE` -> `TRUE`, which in some apps closes open tooltips and popups.
* **GPU-drawn child windows** (e.g. some plug-in editors in audio apps, `WS_EX_NOREDIRECTIONBITMAP`): the picture of that area can be
  blank until the window has been resized once (16 px and back); clicks still reach it.
* **Drag and drop** inside the app (OLE) works: its own `DoDragDrop` loop runs against the virtual cursor. Between processes it does not.
* **Text entry**: `type` sends `WM_CHAR` (Chinese, surrogate pairs and ASCII arrive intact); it is not an IME composition. It sends one
  character at a time and checks before each that the virtual focus is a text field (class `Edit` / `RichEdit*`, or a window that owns its
  thread's caret) with no popup menu open; otherwise `type refused` / `type stopped (k of n characters typed)`. `--any-focus` (MCP:
  `type-raw`) sends everything at once with no check.
* **Which window is MAIN**: a visible, unowned, captioned window with a menu bar whose area is at least a quarter of the biggest such
  window, then the one whose title contains a word of 4+ letters of the exe name, then the biggest (`src/common/mainwin.h`). `--hwnd`
  overrides it.
* **DPI**: cursor and message-position APIs answer in the calling thread's view, computed from the monitor rectangles and DPIs the system
  reports. Shot-pixel coordinates were measured on 150 % and 125 % monitors (a click on a marker's centre arrives within 2 px) and with a
  DPI-unaware window; a 100 % monitor was not measured.
* Kernel activation that cannot be hooked can still change the real foreground for a few milliseconds; the guard gives it back
  (`fg-restored` in `status`), and real keys that arrive in that window are dropped.

## Tests

All tests run on `vcursor-testtarget.exe`; none generates real input. They place their test windows with `tools\monitor-guard.ps1`, which
keeps them off the monitors your policy lists in `monitors.keep_off` (`docs/policy.md`) and stops a test (exit 4) before a window would
touch one.

* `build\vcursor.exe _selftest policy` and `_selftest typeguard`: pure-function tables.
* `python mcp\test_steps.py`: the MCP server's step parser and adapter, no exe started.
* `python mcp\test_client.py --out <dir>`: the MCP server end to end through the MCP stdio client, under a test policy it writes.
* `tools\test-generic.ps1 -Out <dir>`: the whole set with real-cursor / foreground snapshots around every phase (`tools\realstate.ps1`)
  and an event-driven foreground watcher (`tools\fgwatch.ps1`).
* `tools\test-batch2.ps1 -Out <dir> [-Only targets,policy,...]`: target selection and the policy (sections `targets`, `policy`,
  `inject-check`), clipboard, busy threads, DPI,
  shots and compares, `run`, `wait-idle`, title bar and border, drags held open.
* `tools\test-contract.ps1 -Out <dir> [-Only abort,fg-guard,...]`: the session invariants on targets started with `VCURSOR_TEST=1` (the DLL then accepts test
  commands that fake the real desktop for the guard).
* `tools\test-maximize.ps1`, `tools\test-activation.ps1`, `tools\test-syscommand.ps1`, `tools\menubar-probe.ps1`, `tools\test-park.ps1`,
  `tools\check-no-clip-posts.ps1 [-SelfTest]` (no script posts a clipboard command to an app outside vcursor),
  `tools\overlay-check.ps1 -TargetPid P` (inspects the live overlay).
* `tools\test-decoy.ps1 -Out <dir>` changes the **real** foreground for about 20 s (it checks that the guard gives it back): run it yourself,
  when you are not working.

Results go to `<dir>\results.txt` (PASS / FAIL / INFO); the exit code is the number of FAILs.

## License, name, contributing

GPL version 3 (`LICENSE`). MinHook keeps its own license (`THIRD-PARTY-NOTICES.md`). Additional terms on the name (GPL
section 7(c) and 7(e), in `LICENSE`): a modified version you convey to others must not present itself as the official vcursor or use the
name "vcursor" for itself; unmodified copies and forks made to contribute changes back keep it. Contributions: `CONTRIBUTING.md`.
