# SPDX-License-Identifier: GPL-3.0-only
# see LICENSE (additional term on the name)
"""Adapter between the MCP tools and vcursor.exe.

The target is named with --pid | --target | --title (the CLI resolves it and applies the target policy), commands attach by themselves,
coordinates are pixels of the `shot` picture, `shot --region x y w h --scale n`, `wait-idle`, `clipboard get|set`, and `run -` executes a
batch of steps in one process and stops at the first error (`err step <n> <command>: <reason>`). The exe: VCURSOR_EXE, else build\\vcursor.exe
or bin\\vcursor.exe of this tree (a source checkout / a release folder), else the same in the main checkout of a git worktree.
Commands go to long-lived `vcursor.exe serve` workers (WorkerPool) instead of one process each; an exe without `serve`, a worker that
cannot start or keeps dying, or VCURSOR_ONESHOT=1 falls back to one process per command, with the same results.
"""
import atexit
import copy
import ctypes
import hashlib
import json
import os
import queue
import re
import shutil
import struct
import subprocess
import tempfile
import threading
import time
from ctypes import wintypes
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]   # the vcursor folder: mcp\, build\ (source) or bin\ (release)
EXE_DIRS = ("build", "bin")
CREATE_NO_WINDOW = 0x08000000


class VcursorError(Exception):
    pass


class StepError(VcursorError):
    def __init__(self, n, step, reason):
        super().__init__(f"step {n} `{step}` failed: {reason}")
        self.n, self.step, self.reason = n, step, reason


def user_policy_file() -> Path:
    """The per-user policy file, %USERPROFILE%\\.vcursor\\policy.json, with the account's profile folder as the shell knows it
    (SHGetKnownFolderPath, like vcursor.exe: src/common/targetpolicy.h, policyUserFile), never from the environment (USERPROFILE,
    Path.home()). A profile folder that cannot be found raises VcursorError, as it stops vcursor.exe."""
    class GUID(ctypes.Structure):
        _fields_ = [("d1", wintypes.DWORD), ("d2", wintypes.WORD), ("d3", wintypes.WORD), ("d4", ctypes.c_ubyte * 8)]
    prof = GUID(0x5E6C858F, 0x0E22, 0x4760, (ctypes.c_ubyte * 8)(0x9A, 0xFE, 0xEA, 0x33, 0x17, 0xB6, 0x71, 0x73))   # FOLDERID_Profile
    out = ctypes.c_wchar_p()
    try:
        if ctypes.windll.shell32.SHGetKnownFolderPath(ctypes.byref(prof), 0x4000, None, ctypes.byref(out)) == 0 and out.value:   # KF_FLAG_DONT_VERIFY
            return Path(out.value) / ".vcursor" / "policy.json"
    finally:
        if out:
            ctypes.windll.ole32.CoTaskMemFree(out)
    raise VcursorError("cannot find this account's profile folder, so the per-user policy (%USERPROFILE%\\.vcursor\\policy.json) "
                       "cannot be checked; nothing runs")


def policy_layers(exe=None) -> list:
    """[(path, via), ...] of the policy files vcursor.exe applies, top first (src/common/targetpolicy.h, policyLoad): the given one
    (VCURSOR_POLICY, else vcursor-policy.json beside vcursor.exe: VCURSOR_BUILD_DIR, else the exe's folder), then the per-user file
    whenever it exists (a program must be allowed by both; keep_off is the union; the same file given is one layer, the per-user one).
    [] without any. VcursorError when the profile folder cannot be found (user_policy_file)."""
    out = []
    env = os.environ.get("VCURSOR_POLICY")
    folder = os.environ.get("VCURSOR_BUILD_DIR") or (str(Path(exe).parent) if exe else "")
    if env:
        out.append((os.path.abspath(env), "VCURSOR_POLICY"))
    elif folder and (Path(folder) / "vcursor-policy.json").exists():
        out.append((os.path.abspath(Path(folder) / "vcursor-policy.json"), "beside-exe"))
    user = user_policy_file()
    if user.exists():
        if out and os.path.normcase(out[0][0]) == os.path.normcase(os.path.abspath(user)):
            out[0] = (out[0][0], "per-user")
        else:
            out.append((str(user), "per-user"))
    return out


def find_exe() -> Path:
    """VCURSOR_EXE, else <vcursor folder>\\build\\vcursor.exe or bin\\vcursor.exe, else the same path in the main checkout when this is a
    git worktree without a build of its own (`git rev-parse --git-common-dir` points at the main checkout's .git)."""
    tried = []
    env = os.environ.get("VCURSOR_EXE")
    if env:
        tried.append(env)
        if Path(env).is_file():
            return Path(env)
    for d in EXE_DIRS:
        p = ROOT / d / "vcursor.exe"
        tried.append(str(p))
        if p.is_file():
            return p
    try:
        def git(*a):
            return subprocess.run(["git", "-C", str(ROOT), *a], capture_output=True, text=True, timeout=10, stdin=subprocess.DEVNULL,
                                  creationflags=CREATE_NO_WINDOW).stdout.strip()
        gc, top = git("rev-parse", "--path-format=absolute", "--git-common-dir"), git("rev-parse", "--show-toplevel")
        if gc and top:
            rel = ROOT.relative_to(Path(top).resolve())
            for d in EXE_DIRS:
                p = Path(gc).parent / rel / d / "vcursor.exe"
                tried.append(str(p))
                if p.is_file():
                    return p
    except Exception as e:
        tried.append(f"main checkout via git: {e}")
    raise VcursorError("vcursor.exe not found (tried " + "; ".join(tried) + "). Build it: "
                       "powershell -NoProfile -ExecutionPolicy Bypass -File build.ps1 (in the vcursor folder), or set VCURSOR_EXE")


def png_size(data: bytes):
    if data[:8] == b"\x89PNG\r\n\x1a\n":
        return struct.unpack(">II", data[16:24])
    return None


def first_line(s: str) -> str:
    for ln in s.splitlines():
        if ln.strip():
            return ln.strip()
    return ""


def kv(line: str) -> dict:
    return {m.group(1): m.group(2).strip('"') for m in re.finditer(r'(\w[\w-]*)=("[^"]*"|\S*)', line)}


MAX_WAIT_IDLE_MS = 120000   # the CLI refuses more as well: a window that never settles must not hold a call for ever


class TargetLocks:
    """One lock per target process (the key is ("pid", n); the server resolves an instance / title to its pid first): calls that drive the
    same app run one after the other whatever name they used (the virtual cursor is one state), calls for different apps do not wait for each
    other. Read-only calls take no lock."""

    def __init__(self):
        self._guard = threading.Lock()
        self._locks = {}

    def get(self, key):
        with self._guard:
            return self._locks.setdefault(key, threading.Lock())


class WorkerGone(Exception):
    pass


class NoServe(WorkerGone):
    pass


def _path_tag(exe: Path) -> str:
    return hashlib.sha256(str(Path(exe).resolve()).lower().encode("utf-8")).hexdigest()[:12]


def shadow_root(exe: Path) -> Path:
    """Temp directory holding shadow worker copies of `exe` so idle workers never lock the build output."""
    return Path(tempfile.gettempdir()).resolve() / "vcursor-mcp" / f"serve-{_path_tag(exe)}"


def _shadow_exe(exe: Path) -> Path:
    p = Path(exe)
    if not p.is_file():
        return p
    h = hashlib.sha256()
    with open(p, "rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    root = shadow_root(p)
    dst_dir = root / h.hexdigest()[:16]
    dst = dst_dir / "vcursor.exe"
    if not dst.is_file():
        dst_dir.mkdir(parents=True, exist_ok=True)
        tmp = dst_dir / f"vcursor.{os.getpid()}.{threading.get_ident()}.tmp"
        try:
            shutil.copyfile(p, tmp)
            os.replace(tmp, dst)
        except OSError:
            tmp.unlink(missing_ok=True)
            if not dst.is_file():
                raise
    try:
        for sub in root.iterdir():
            if sub != dst_dir and sub.is_dir():
                shutil.rmtree(sub, ignore_errors=True)
    except OSError:
        pass
    return dst


class Worker:
    """One `vcursor.exe serve` process: one command at a time, each with the exit code, stdout and stderr `vcursor <args>` would give
    (the framing is in main.cpp, serve). A reader thread turns its stdout into replies, so a reply can be waited for with a timeout."""
    HELLO = b"vcursor-serve 1"

    def __init__(self, exe):
        exe_p = Path(exe)
        run_exe = _shadow_exe(exe_p)
        env = {**os.environ, "VCURSOR_BUILD_DIR": str(exe_p.resolve().parent)} if run_exe != exe_p else None
        self._gone = False
        self.p = subprocess.Popen([str(run_exe), "serve"], stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL,
                                  env=env, creationflags=CREATE_NO_WINDOW)
        self.q = queue.Queue()
        self.last = time.monotonic()
        self._reader = threading.Thread(target=self._read, daemon=True)
        self._reader.start()
        try:
            first = self.q.get(timeout=10)
        except queue.Empty:
            first = None
        if first != ("hello",):
            rc = None
            if first is not None:
                try:
                    rc = self.p.wait(1)
                except Exception:
                    pass
            self.kill()
            if first is None:
                raise WorkerGone("the worker did not start within 10 s")
            if rc == 2 or (first[0] == "bad_hello" and first[1].startswith(b"vcursor-serve ")):
                raise NoServe("no `serve` in this vcursor.exe (an older build?)")
            raise WorkerGone(f"the worker exited before ready (code {rc})")

    def _read(self):
        out = self.p.stdout
        end_msg = ("gone",)
        try:
            line = out.readline().rstrip(b"\r\n")
            if line != self.HELLO:
                if line:
                    end_msg = ("bad_hello", line)
                return
            self.q.put(("hello",))
            while True:
                hdr = out.readline()
                code, no, ne = (int(v) for v in hdr.split())   # EOF or a malformed header ends the worker (ValueError)
                body = out.read(no + ne)
                if len(body) != no + ne:
                    break
                self.q.put(("reply", code, body[:no], body[no:]))
        except Exception:
            pass
        finally:
            self._gone = True
            self.q.put(end_msg)

    def alive(self):
        return not self._gone and self.p.poll() is None and self.q.empty()

    def request(self, args, stdin, timeout):
        """-> (code, stdout bytes, stderr bytes). TimeoutError: no reply within timeout (the worker is then useless: kill it).
        WorkerGone(sent): the worker ended; sent=False when it cannot have received the command."""
        ab = [str(a).encode("utf-8") for a in args]
        sb = stdin.encode("utf-8") if stdin is not None else b""
        data = (f"{len(ab)} {len(sb) if stdin is not None else -1}\n".encode() + b"".join(f"{len(a)}\n".encode() + a for a in ab) + sb)
        try:
            self.p.stdin.write(data)
            self.p.stdin.flush()
        except (OSError, ValueError):
            raise WorkerGone(False)
        try:
            item = self.q.get(timeout=timeout)
        except queue.Empty:
            raise TimeoutError
        if item[0] != "reply":
            raise WorkerGone(True)
        self.last = time.monotonic()
        return item[1], item[2], item[3]

    def _finish(self):
        if self._reader.is_alive() and threading.current_thread() is not self._reader:
            self._reader.join(0.5)
        for f in (self.p.stdin, self.p.stdout):
            if f:
                try:
                    f.close()
                except Exception:
                    pass

    def close(self):
        """Ask it to end (stdin closed: it finishes and exits), kill it when it does not."""
        try:
            if self.p.stdin:
                self.p.stdin.close()
            self.p.wait(2)
        except Exception:
            self.kill()
            return
        self._finish()

    def kill(self):
        try:
            self.p.kill()
        except Exception:
            pass
        try:
            self.p.wait(2)
        except Exception:
            pass
        self._finish()


class WorkerPool:
    """Idle `serve` workers, one per command running at a time (calls on different targets and read-only calls still run in parallel).
    call() returns None when the command is to be run as its own process instead: serving is off (VCURSOR_ONESHOT=1, an exe without
    `serve`, 3 workers in a row that died), no worker would start, or the worker died before it got the command. A worker that dies
    while a command runs is not asked again: read-only commands are then repeated as their own process, a command that drives the app
    is reported (it may have partly run). Workers run from a shadow copy in temp and end after IDLE_S or when `exe` is rebuilt."""
    IDLE_S = 300
    MAX_IDLE = 4
    REPEATABLE = {"resolve", "status", "windows", "shot", "popup-menu"}

    def __init__(self, exe):
        self.exe = exe
        self._lock = threading.Lock()
        self._idle = []
        self._active = set()
        self._closed = False
        self._deaths = 0
        self.off = "VCURSOR_ONESHOT=1" if os.environ.get("VCURSOR_ONESHOT") == "1" else None
        self._reaper = None
        self._stop = threading.Event()
        atexit.register(self.close)

    def _exe_sig(self):
        try:
            st = os.stat(self.exe)
            return (st.st_mtime_ns, st.st_size)
        except OSError:
            return None

    def _retire(self, w):
        if w.alive():
            w.close()
        else:
            w.kill()

    def _take(self):
        sig = self._exe_sig()
        discard = []
        picked = None
        with self._lock:
            if self._closed:
                raise WorkerGone("pool is closed")
            while self._idle:
                w = self._idle.pop()
                wsig = getattr(w, "sig", None)
                if w.alive() and (sig is None or wsig is None or wsig == sig):
                    self._active.add(w)
                    picked = w
                    break
                discard.append(w)
        for w in discard:
            self._retire(w)
        if picked is not None:
            return picked
        w = Worker(self.exe)   # WorkerGone when it does not start
        w.sig = sig
        with self._lock:
            if self._closed:
                discard = [w]
            else:
                discard = []
                self._active.add(w)
                if self._reaper is None:
                    self._reaper = threading.Thread(target=self._reap, daemon=True)
                    self._reaper.start()
        if discard:
            w.close()
            raise WorkerGone("pool is closed")
        return w

    def _give(self, w):
        with self._lock:
            self._active.discard(w)
            if not self._closed and len(self._idle) < self.MAX_IDLE and w.alive():
                self._idle.append(w)
                return
        self._retire(w)

    def _reap(self):
        while not self._stop.wait(30):
            with self._lock:
                if self._closed:
                    return
                old = [w for w in self._idle if time.monotonic() - w.last > self.IDLE_S]
                self._idle = [w for w in self._idle if w not in old]
            for w in old:
                w.close()

    def _died(self):
        with self._lock:
            self._deaths += 1
            if self._deaths >= 3 and not self.off:
                self.off = "3 workers in a row ended unexpectedly"

    def call(self, args, stdin, timeout):
        with self._lock:
            if self.off or self._closed:
                return None
        try:
            w = self._take()
        except (WorkerGone, OSError) as e:
            if isinstance(e, NoServe):
                with self._lock:
                    if not self.off:
                        self.off = str(e)
            elif not self._closed:
                self._died()
            return None
        try:
            code, out, err = w.request(args, stdin, timeout)
        except TimeoutError:
            with self._lock:
                self._active.discard(w)
            w.kill()
            return 124, b"", f"vcursor {args[0]} did not return within {timeout} s".encode()
        except WorkerGone as e:
            with self._lock:
                self._active.discard(w)
            w.kill()
            if not self._closed:
                self._died()
            if not e.args[0] or str(args[0]) in self.REPEATABLE:
                return None
            return 1, b"", (f"the vcursor worker ended while running `{args[0]}` (it may have partly run; it was not repeated); "
                            "the next call starts a new worker").encode()
        with self._lock:
            self._deaths = 0
        self._give(w)
        return code, out, err

    def close(self):
        self._stop.set()
        with self._lock:
            self._closed = True
            if not self.off:
                self.off = "pool closed"
            idle, self._idle = self._idle, []
            active = list(self._active)
            self._active.clear()
        for w in idle:
            w.close()
        for w in active:
            w.kill()


# ---- process identity (the resolve cache) -------------------------------------------------------------------------------
_k32 = ctypes.WinDLL("kernel32", use_last_error=True)
_k32.OpenProcess.restype = wintypes.HANDLE
_k32.OpenProcess.argtypes = (wintypes.DWORD, wintypes.BOOL, wintypes.DWORD)
_k32.GetExitCodeProcess.argtypes = (wintypes.HANDLE, ctypes.POINTER(wintypes.DWORD))
_k32.GetProcessTimes.argtypes = (wintypes.HANDLE,) + (ctypes.POINTER(wintypes.FILETIME),) * 4
_k32.CloseHandle.argtypes = (wintypes.HANDLE,)

_u32 = ctypes.WinDLL("user32", use_last_error=True)
_WNDENUMPROC = ctypes.WINFUNCTYPE(wintypes.BOOL, wintypes.HWND, wintypes.LPARAM)
_u32.EnumWindows.argtypes = (_WNDENUMPROC, wintypes.LPARAM)
_u32.EnumWindows.restype = wintypes.BOOL
_u32.GetWindowThreadProcessId.argtypes = (wintypes.HWND, ctypes.POINTER(wintypes.DWORD))
_u32.GetWindowThreadProcessId.restype = wintypes.DWORD
_u32.IsWindowVisible.argtypes = (wintypes.HWND,)
_u32.IsWindowVisible.restype = wintypes.BOOL
_u32.GetWindow.argtypes = (wintypes.HWND, wintypes.UINT)
_u32.GetWindow.restype = wintypes.HWND
_get_long_ptr = getattr(_u32, "GetWindowLongPtrW", _u32.GetWindowLongW)
_get_long_ptr.argtypes = (wintypes.HWND, ctypes.c_int)
_get_long_ptr.restype = ctypes.c_ssize_t
_u32.GetWindowRect.argtypes = (wintypes.HWND, ctypes.POINTER(wintypes.RECT))
_u32.GetWindowRect.restype = wintypes.BOOL


def process_has_window(pid):
    """Whether `pid` currently owns at least one candidate main top-level window (same filter as mainwin.h chooseMainWindow)."""
    target = int(pid)
    found = [False]

    @_WNDENUMPROC
    def cb(hwnd, _):
        wpid = wintypes.DWORD()
        _u32.GetWindowThreadProcessId(hwnd, ctypes.byref(wpid))
        if wpid.value != target:
            return True
        if not _u32.IsWindowVisible(hwnd) or _u32.GetWindow(hwnd, 4):   # GW_OWNER
            return True
        if _get_long_ptr(hwnd, -20) & 0x080000A0:   # GWL_EXSTYLE: WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW | WS_EX_TRANSPARENT
            return True
        r = wintypes.RECT()
        if _u32.GetWindowRect(hwnd, ctypes.byref(r)) and r.right > r.left and r.bottom > r.top:
            found[0] = True
            return False
        return True

    _u32.EnumWindows(cb, 0)
    return found[0]


def process_identity(pid):
    """The creation time of a running process (FILETIME as an int), None when it is not running: the same pid with the same creation time is the
    same process (a reused pid is not)."""
    h = _k32.OpenProcess(0x1000, False, int(pid))   # PROCESS_QUERY_LIMITED_INFORMATION
    if not h:
        return None
    try:
        code = wintypes.DWORD()
        times = [wintypes.FILETIME() for _ in range(4)]
        if not _k32.GetExitCodeProcess(h, ctypes.byref(code)) or code.value != 259:   # STILL_ACTIVE
            return None
        if not _k32.GetProcessTimes(h, *[ctypes.byref(t) for t in times]):
            return None
        return (times[0].dwHighDateTime << 32) | times[0].dwLowDateTime
    finally:
        _k32.CloseHandle(h)


class Target:
    """What the caller named: exactly one of pid | target (a name the policy file defines) | title, passed on to the CLI as is (the CLI
    resolves it)."""

    def __init__(self, pid=None, target=None, title=None):
        given = [n for n, v in (("pid", pid), ("target", target), ("title", title)) if v not in (None, "")]
        if len(given) != 1:
            raise VcursorError("give exactly one of pid | target | title" + (f" (got {', '.join(given)})" if given else ""))
        if pid not in (None, ""):
            self.args, self.label = ["--pid", int(pid)], f"pid {int(pid)}"
        elif target not in (None, ""):
            self.args, self.label = ["--target", str(target).strip()], f"target {str(target).strip().upper()}"
        else:
            self.args, self.label = ["--title", str(title)], f"title {str(title)!r}"

    def __str__(self):
        return self.label


class Cli:
    def __init__(self):
        self.exe = find_exe()
        self.tmp = Path(tempfile.gettempdir()) / "vcursor-mcp"
        self.tmp.mkdir(exist_ok=True)
        self.log = os.environ.get("VCURSOR_MCP_LOG")
        self.pin = None
        self.pool = WorkerPool(self.exe)
        self._res_lock = threading.Lock()
        self.resolved = {}   # ("target", "D") -> (pid, creation time): reused while that very process runs (shared by the pinned views)

    def pinned(self, pid):
        """A view of this Cli that drives the process `pid` whatever name the Target carries: the server locks per resolved pid, so the command
        must go to that very process, not to whatever the name resolves to a moment later (a title can change, a named target can restart)."""
        c = copy.copy(self)
        c.pin = int(pid) if pid else None
        return c

    def targs(self, t):
        """The target arguments of a command: `--pid <n>` when pinned, else what the caller named."""
        return ["--pid", self.pin] if self.pin else t.args

    # ---- process plumbing -------------------------------------------------------------------------------------
    def call(self, args, timeout=40, stdin=None):
        """Run one vcursor.exe command (on a `serve` worker, else as its own process); returns (exit code, stdout, stderr). stdin: text
        fed to the command (`run -`)."""
        t0 = time.time()
        via = "serve"
        r = self.pool.call([str(a) for a in args], stdin, timeout)
        if r is not None:
            code, out, err = r[0], r[1].decode("utf-8", "replace"), r[2].decode("utf-8", "replace")
        else:
            via = "spawn"
            try:
                r = subprocess.run([str(self.exe), *map(str, args)], capture_output=True, timeout=timeout, creationflags=CREATE_NO_WINDOW,
                                   input=stdin.encode("utf-8") if stdin is not None else None, stdin=None if stdin is not None else subprocess.DEVNULL)
                code, out, err = r.returncode, r.stdout.decode("utf-8", "replace"), r.stderr.decode("utf-8", "replace")
            except subprocess.TimeoutExpired:
                code, out, err = 124, "", f"vcursor {args[0]} did not return within {timeout} s"
        if self.log:
            with open(self.log, "a", encoding="utf-8") as f:
                f.write(json.dumps({"t": round(t0, 3), "ms": int((time.time() - t0) * 1000), "args": [str(a) for a in args],
                                    "code": code, "out": out.strip()[:300], "err": err.strip()[:300], "via": via,
                                    **({"off": self.pool.off} if via == "spawn" and self.pool.off else {}),
                                    **({"stdin": stdin[:600]} if stdin is not None else {})}) + "\n")
        return code, out.strip(), err.strip()

    def need(self, args, what, timeout=40):
        code, out, err = self.call(args, timeout)
        if code != 0:
            raise VcursorError(f"{what}: {first_line(err) or first_line(out) or f'exit {code}'}")
        return out

    def resolve(self, key):
        """The process id a target as named, ("pid", n) | ("target", "C") | ("title", "x"), resolves to; None when it names no process the
        CLI would drive (the command itself then fails with the reason). A named target is resolved once and reused while that process runs
        (same pid, same creation time, still owns a window); a title is resolved every time (it can change with the document). The command then goes
        to that pid, and the CLI applies the target policy to it on every command."""
        kind, value = key
        if kind == "pid":
            return int(value)
        lock = getattr(self, "_res_lock", None)
        if kind == "target":
            if lock:
                with lock:
                    hit = self.resolved.get(key)
            else:
                hit = self.resolved.get(key)
            if hit and process_identity(hit[0]) == hit[1] and process_has_window(hit[0]):
                return hit[0]
        code, out, _ = self.call(["resolve", f"--{kind}", str(value)], timeout=15)
        m = re.search(r"\bpid=(\d+)", out)
        pid = int(m.group(1)) if code == 0 and m else None
        if kind == "target":
            ident = process_identity(pid) if pid else None
            def update():
                if ident:
                    self.resolved[key] = (pid, ident)
                else:
                    self.resolved.pop(key, None)
            if lock:
                with lock:
                    update()
            else:
                update()
        return pid

    def invalidate(self, key, pid=None):
        """Drop a cached resolve entry if it still points at `pid` (or unconditionally when pid is None)."""
        lock = getattr(self, "_res_lock", None)
        def drop():
            cur = self.resolved.get(key)
            if cur and (pid is None or cur[0] == pid):
                self.resolved.pop(key, None)
        if lock:
            with lock:
                drop()
        else:
            drop()

    # ---- session ----------------------------------------------------------------------------------------------
    def attach(self, t, name="agent", color=None, idle=None, overlay=True):
        a = ["attach", *self.targs(t), "--name", name]
        if color:
            a += ["--color", color]
        if idle:
            a += ["--idle", idle]
        if not overlay:
            a.append("--no-overlay")
        return self.need(a, "attach")

    def detach(self, t):
        return self.need(["detach", *self.targs(t)], "detach")

    def status(self, t):
        """The DLL's status line, or the reason there is none (never attached / not running / refused target)."""
        code, out, err = self.call(["status", *self.targs(t)], timeout=15)
        return out if code == 0 else f"not attached ({first_line(err)})"

    def windows(self, t, include_hidden=False):
        """Text: the target's top-level windows (MAIN, VFG = virtual foreground, class, rect, zoomed, title), then the virtual
        focus. Hidden windows only when asked: a big app has dozens."""
        out = self.need(["windows", *self.targs(t)], "windows")
        lines = out.splitlines()
        if not include_hidden:
            hidden = [ln for ln in lines if re.match(r"^0x[0-9A-F]+ (MAIN )?hidden", ln)]
            lines = [ln for ln in lines if ln not in hidden]
            if hidden:
                lines.append(f"({len(hidden)} hidden top-level windows not listed; include_hidden=true shows them)")
        return "\n".join(lines)

    # ---- screenshots ------------------------------------------------------------------------------------------
    def shot(self, t, region=None, scale=1.0, cursor=True, hwnd=None, around_cursor=None,
             changed=None, settle=None, ignore=None, tolerance=0):
        """-> (png bytes, info dict: origin=(x,y) screen px of the window picture's top-left, size=(w,h) of the FULL window picture,
        region=(x,y,w,h) as cut (the CLI clamps it to the picture), scale, image=(w,h) of the returned picture, plus optional
        settle / still_changing / changed / windows / extra lines)."""
        ac = parse_around_cursor(around_cursor)
        ch = parse_changed(changed)
        st = parse_settle(settle)
        igs = parse_ignore(ignore)
        try:
            tol = int(tolerance)
        except (TypeError, ValueError):
            raise VcursorError(f"tolerance must be an integer 0..255 (got {tolerance!r})")
        if not 0 <= tol <= 255:
            raise VcursorError(f"tolerance must be 0..255 (got {tol})")
        if sum(1 for x in (region, ac, ch is not None) if x) > 1:
            raise VcursorError("shot: give at most one of region, around_cursor, or changed")
        out_png = self.tmp / f"shot-{os.getpid()}-{time.time_ns()}.png"
        a = ["shot", *self.targs(t), "--out", out_png]
        if region:
            a += ["--region", *region]
        elif ac:
            a += ["--around-cursor", ac]
        elif ch is not None:
            a += ["--changed", ch]
        if scale is not None and abs(scale - 1.0) > 1e-9:
            a += ["--scale", scale]
        if not cursor:
            a.append("--no-cursor")
        if hwnd:
            a += ["--hwnd", hwnd]
        if tol:
            a += ["--tolerance", tol]
        if st is not None:
            a += ["--settle", st]
        for bx in igs:
            a += ["--ignore", f"{bx[0]},{bx[1]},{bx[2]},{bx[3]}"]
        timeout = max(40, int(((st if st is not None else (DEFAULT_SETTLE_MS if ch is not None else 0)) / 1000.0) + 15))
        try:
            out = self.need(a, "shot", timeout=timeout)
            data = out_png.read_bytes()
        finally:
            out_png.unlink(missing_ok=True)
        return data, shot_info(out, data, scale)

    def shot_compare(self, t, compare, region=None, around_cursor=None, tolerance=0, scale=None, cursor=False, hwnd=None,
                     save_to=None, settle=None, ignore=None):
        """No-image pixel diff against the previous shot ("prev", cursor-free) or a PNG file path on disk (cursor-free by default).
        Returns text only (0 image tokens): unchanged / changed, changed bounding boxes in full-window shot pixels, per-region pixel stats,
        settle status, and top-level windows of the target process that appeared or disappeared."""
        if not compare or not str(compare).strip():
            raise VcursorError('shot compare needs "prev" or a PNG file path')
        cmp_str = str(compare).strip()
        ac = parse_around_cursor(around_cursor)
        st = parse_settle(settle)
        igs = parse_ignore(ignore)
        if region and ac:
            raise VcursorError("shot: give at most one of region or around_cursor")
        try:
            tol = int(tolerance)
        except (TypeError, ValueError):
            raise VcursorError(f"tolerance must be an integer 0..255 (got {tolerance!r})")
        if not 0 <= tol <= 255:
            raise VcursorError(f"tolerance must be 0..255 (got {tol})")
        a = ["shot", *self.targs(t), "--compare", cmp_str]
        if tol:
            a += ["--tolerance", tol]
        if st is not None:
            a += ["--settle", st]
        for bx in igs:
            a += ["--ignore", f"{bx[0]},{bx[1]},{bx[2]},{bx[3]}"]
        if region:
            a += ["--region", *region]
        elif ac:
            a += ["--around-cursor", ac]
        if scale is not None:
            if cmp_str != "prev" or abs(scale - 1.0) > 1e-9:
                a += ["--scale", scale]
        if cursor:
            a.append("--cursor")
        else:
            a.append("--no-cursor")
        if hwnd:
            a += ["--hwnd", hwnd]
        if save_to:
            a += ["--out", save_to]
        timeout = max(40, int(((st if st is not None else DEFAULT_SETTLE_MS) / 1000.0) + 15))
        return self.need(a, "shot", timeout=timeout)

    # ---- batch ------------------------------------------------------------------------------------------------
    def act(self, t, steps, final_shot=False):
        """Run the steps in one `vcursor run -` (one command, stops at the first failure: StepError). The steps are checked first, so a
        malformed one is refused before anything runs. -> list of (text line, optional png bytes); the final shot, if asked for, is the last.
        final_shot: False, True (the full window), "around_cursor" / "around_cursor:WxH" (default 400x300 around last pointer),
        "changed" / "changed:M" (crop to changed bounding box + margin vs prev, fallback 0.5x full window), or a region (x, y, w, h)."""
        fs_kind, fs_val = final_shot_spec(final_shot)
        parsed = [parse_step(i + 1, s) for i, s in enumerate(steps)]
        work = Path(tempfile.mkdtemp(prefix="act-", dir=self.tmp))
        lines, shots = [], {}     # shots: step number -> png path (only steps that return an image)
        timeout = 60.0
        for n, p in enumerate(parsed, 1):
            if p.verb == "shot" and p.compare is None:
                shots[n] = work / f"{n}.png"
            lines.append(p.script_line(shots.get(n)))
            extra_ms = 0
            if p.verb == "wait":
                extra_ms = p.ms
            elif p.verb == "wait-idle":
                extra_ms = p.timeout
            elif p.verb == "type":   # the exe checks the focus before every character: up to TYPE_BUSY_MS of waiting for a busy target (kTypeBusyBudgetMs) + ~0.1 s per character
                extra_ms = TYPE_BUSY_MS + 100 * len(p.positional[0])
            elif p.verb == "shot":
                if p.settle is not None:
                    extra_ms = p.settle
                elif p.compare is not None or p.changed is not None:
                    extra_ms = DEFAULT_SETTLE_MS
            timeout += 3 + extra_ms / 1000.0
        if fs_kind != "none":
            shots[len(lines) + 1] = work / "final.png"
            if fs_kind == "around_cursor":
                tail = f" --around-cursor {fs_val}"
            elif fs_kind == "changed":
                tail = f" --changed {fs_val}"
                timeout += DEFAULT_SETTLE_MS / 1000.0
            elif fs_kind == "region":
                tail = " --region " + " ".join(map(str, fs_val))
            else:
                tail = ""
            lines.append(f'shot --out "{shots[len(lines) + 1]}"' + tail)
            timeout += 10
        try:
            code, out, err = self.call(["run", *self.targs(t), "-"], timeout=timeout, stdin="\n".join(lines) + "\n")
            done = {}   # step number -> what the CLI printed for it ("step <n> <line>: <output>")
            for n, shown in enumerate(lines, 1):
                prefix = f"step {n} {shown}: "
                for ln in out.splitlines():
                    if ln.startswith(prefix):
                        done[n] = ln[len(prefix):]
            notes = [ln.strip() for ln in err.splitlines() if ln.strip().startswith("note:")]
            if code != 0:
                m = re.search(r"^err step (\d+) ", err, re.M)
                if not m:
                    raise VcursorError(first_line(err) or first_line(out) or f"vcursor run exited with {code}")
                n = int(m.group(1))
                if n > len(parsed):
                    raise VcursorError(f"the final shot failed: {err.strip().splitlines()[-1]}")
                shown = lines[n - 1]
                prefix = f"err step {n} {shown}: "
                reason = next((ln[len(prefix):] for ln in err.splitlines() if ln.startswith(prefix)), err.strip().splitlines()[-1])
                raise StepError(n, steps[n - 1].strip(), reason)
            results = []
            for n in range(1, len(lines) + 1):
                text = (steps[n - 1].strip() if n <= len(steps) else "final shot")
                if n in shots:
                    data = shots[n].read_bytes()
                    results.append((f"{n} {text}: " + describe_shot(shot_info(done.get(n, ""), data, None)), data))
                elif n <= len(parsed) and parsed[n - 1].verb == "shot" and parsed[n - 1].compare is not None:
                    body = done.get(n, "ok").replace(" | ", "\n")
                    results.append((f"{n} {text}: {body}", None))
                else:
                    results.append((f"{n} {text}: {done.get(n, 'ok')[:200]}", None))
            if notes:
                results.insert(0, ("; ".join(notes), None))
            return results
        finally:
            shutil.rmtree(work, ignore_errors=True)

    # ---- clipboard --------------------------------------------------------------------------------------------
    def clipboard(self, t, action, text=None):
        if action == "get":
            return self.need(["clipboard", "get", *self.targs(t)], "clipboard get")
        if action == "set":
            if text is None:
                raise VcursorError("clipboard set needs text")
            return self.need(["clipboard", "set", "--text", text, *self.targs(t)], "clipboard set")   # --text: a text that starts with "--" stays text
        raise VcursorError("action must be get or set")


DEFAULT_AROUND_CURSOR = "400x300"
DEFAULT_CHANGED_MARGIN = 24
DEFAULT_SETTLE_MS = 1500
TYPE_BUSY_MS = 10000   # kTypeBusyBudgetMs (src/common/typeguard.h): all a guarded `type` step waits for a busy target, in total
MAX_SETTLE_MS = 30000


def parse_bool(val, label="value"):
    """Accepts bool or stringified boolean ('true'/'false'/'1'/'0', case-insensitive)."""
    if isinstance(val, bool):
        return val
    if isinstance(val, str):
        s = val.strip().lower()
        if s in ("true", "1"):
            return True
        if s in ("false", "0"):
            return False
    raise VcursorError(f"{label}: expected true or false (got {val!r})")


def parse_around_cursor(val, label="around_cursor"):
    """False/None/'false'/'0' -> None; True/'true'/'1' -> '400x300'; 'WxH' -> normalized 'WxH' (1..16384)."""
    if val is None or val is False:
        return None
    if val is True:
        return DEFAULT_AROUND_CURSOR
    if isinstance(val, str):
        s = val.strip().lower()
        if s in ("false", "0"):
            return None
        if s in ("true", "1"):
            return DEFAULT_AROUND_CURSOR
        m = re.fullmatch(r"(\d+)x(\d+)", s)
        if m:
            w, h = int(m.group(1)), int(m.group(2))
            if 1 <= w <= 16384 and 1 <= h <= 16384:
                return f"{w}x{h}"
    raise VcursorError(f'{label}: expected true, false, or "WxH" with 1..16384 (got {val!r})')


def parse_changed(val, label="changed"):
    """False/None/'false' -> None; True/'true' -> 24 (default margin px); int/str -> margin 0..4096."""
    if val is None or val is False:
        return None
    if val is True:
        return DEFAULT_CHANGED_MARGIN
    if isinstance(val, str):
        sl = val.strip().lower()
        if sl == "false":
            return None
        if sl == "true":
            return DEFAULT_CHANGED_MARGIN
    if (isinstance(val, int) and not isinstance(val, bool)) or (isinstance(val, str) and re.fullmatch(r"\s*\d+\s*", val)):
        m = int(val)
        if 0 <= m <= 4096:
            return m
    raise VcursorError(f"{label}: expected true, false, or margin integer 0..4096 (got {val!r})")


def parse_settle(val, label="settle"):
    """None -> None (CLI default: 1500 ms for compare/changed, 0 for plain shot); False/'false' -> 0; True/'true' -> 1500; int 0..30000."""
    if val is None:
        return None
    if val is False:
        return 0
    if val is True:
        return DEFAULT_SETTLE_MS
    if isinstance(val, str):
        sl = val.strip().lower()
        if sl == "false":
            return 0
        if sl == "true":
            return DEFAULT_SETTLE_MS
    if (isinstance(val, int) and not isinstance(val, bool)) or (isinstance(val, str) and re.fullmatch(r"\s*\d+\s*", val)):
        ms = int(val)
        if 0 <= ms <= MAX_SETTLE_MS:
            return ms
    raise VcursorError(f"{label}: expected true, false, or milliseconds 0..{MAX_SETTLE_MS} (got {val!r})")


def parse_ignore(val, label="ignore"):
    """None -> []; accepts [x,y,w,h], [[x,y,w,h], ...], or 'x,y,w,h;...' -> list of (x, y, w, h) tuples with w, h > 0."""
    if val is None:
        return []
    boxes = []
    if isinstance(val, str):
        parts = [p.strip() for p in val.split(";") if p.strip()]
        if not parts:
            raise VcursorError(f"{label}: empty ignore specification")
        for p in parts:
            nums = p.split(",")
            if len(nums) != 4:
                raise VcursorError(f"{label}: expected x,y,w,h (got {p!r})")
            try:
                x, y, w, h = (int(v.strip()) for v in nums)
            except ValueError:
                raise VcursorError(f"{label}: expected integer x,y,w,h (got {p!r})")
            if w <= 0 or h <= 0:
                raise VcursorError(f"{label}: w and h must be > 0 (got {p!r})")
            boxes.append((x, y, w, h))
        return boxes
    if isinstance(val, (list, tuple)):
        if not val:
            return []
        if len(val) == 4 and all(isinstance(v, int) and not isinstance(v, bool) for v in val):
            x, y, w, h = val
            if w <= 0 or h <= 0:
                raise VcursorError(f"{label}: w and h must be > 0 (got {val!r})")
            return [(x, y, w, h)]
        for item in val:
            if not isinstance(item, (list, tuple)) or len(item) != 4 or any(not isinstance(v, int) or isinstance(v, bool) for v in item):
                raise VcursorError(f"{label}: each entry must be [x, y, w, h] of integers (got {item!r})")
            x, y, w, h = item
            if w <= 0 or h <= 0:
                raise VcursorError(f"{label}: w and h must be > 0 (got {item!r})")
            boxes.append((x, y, w, h))
        return boxes
    raise VcursorError(f"{label}: expected list of [x, y, w, h] regions (got {val!r})")


def final_shot_spec(final_shot):
    """act's screenshot_after:
    False / None -> ('none', None)
    True -> ('full', None)
    'around_cursor' / 'around_cursor:WxH' -> ('around_cursor', 'WxH')
    'changed' / 'changed:M' -> ('changed', margin_int)
    [x, y, w, h] -> ('region', (x, y, w, h))"""
    if final_shot is None or final_shot is False:
        return ("none", None)
    if final_shot is True:
        return ("full", None)
    if isinstance(final_shot, str):
        s = final_shot.strip()
        sl = s.lower()
        if sl in ("false", "0"):
            return ("none", None)
        if sl in ("true", "1"):
            return ("full", None)
        if sl == "around_cursor":
            return ("around_cursor", DEFAULT_AROUND_CURSOR)
        if sl.startswith("around_cursor:"):
            return ("around_cursor", parse_around_cursor(s[len("around_cursor:"):], label="screenshot_after"))
        if sl == "changed":
            return ("changed", DEFAULT_CHANGED_MARGIN)
        if sl.startswith("changed:"):
            return ("changed", parse_changed(s[len("changed:"):], label="screenshot_after"))
        raise VcursorError(f'screenshot_after: false, true, "around_cursor" (or "around_cursor:WxH"), "changed" (or "changed:M"), or a region [x, y, w, h] with w, h > 0 (got {final_shot!r})')
    try:
        r = tuple(int(v) for v in final_shot)
    except (TypeError, ValueError):
        r = ()
    if len(r) != 4 or r[2] <= 0 or r[3] <= 0:
        raise VcursorError(f'screenshot_after: false, true, "around_cursor" (or "around_cursor:WxH"), "changed" (or "changed:M"), or a region [x, y, w, h] with w, h > 0 (got {final_shot!r})')
    return ("region", r)


def final_shot_region(final_shot):
    """act's screenshot_after: False / True / around_cursor / changed -> None, or a region [x, y, w, h] -> tuple of 4 ints."""
    kind, val = final_shot_spec(final_shot)
    return val if kind == "region" else None


def shot_info(out: str, data: bytes, scale):
    """Fields of the CLI's shot line (`ok method=wgc size=WxH origin=x,y region=x,y,w,h scale=s out=WxH settle=... changed=...`)."""
    raw_lines = out.splitlines() if "\n" in out else out.split(" | ")
    first = raw_lines[0] if raw_lines else ""
    extra = [ln for ln in raw_lines[1:] if ln.strip()]
    f = kv(first)
    info = {"image": png_size(data), "scale": float(f["scale"]) if "scale" in f else (scale or 1.0)}
    if "origin" in f:
        info["origin"] = tuple(int(v) for v in f["origin"].split(","))
    if "size" in f:
        info["size"] = tuple(int(v) for v in f["size"].split("x"))
    if "region" in f:
        info["region"] = tuple(int(v) for v in f["region"].split(","))
    for k in ("settle", "still_changing", "changed", "windows"):
        if k in f:
            info[k] = f[k]
    if extra:
        info["extra"] = extra
    return info


# ---- steps -----------------------------------------------------------------------------------------------------
class Step:
    def __init__(self, verb):
        self.verb = verb
        self.coords = []        # integers that are window pixels, in pairs
        self.positional = []    # other positionals as sent (delta, key combo, text, menu path)
        self.opts = []          # (name, value | None)
        self.ms = 0
        self.timeout = 5000
        self.region = None
        self.around_cursor = None
        self.changed = None
        self.compare = None
        self.tolerance = 0
        self.settle = None
        self.ignore = []
        self.scale = 1.0
        self.scale_explicit = False
        self.cursor = True
        self.cursor_explicit = False
        self.hwnd = None

    def script_line(self, out_png=None) -> str:
        """The line `vcursor run` reads for this step (its tokenizer: spaces separate, "double quotes" group, \\" and \\\\ inside them)."""
        v = self.verb
        if v == "wait":
            return f"wait {self.ms}"
        if v == "wait-idle":
            return f"wait-idle --timeout {self.timeout}" + (f" --hwnd {self.hwnd}" if self.hwnd else "")
        if v == "shot":
            a = ["shot"]
            if out_png is not None:
                a += ["--out", _q(out_png)]
            if self.compare is not None:
                a += ["--compare", "prev" if self.compare == "prev" else _q(self.compare)]
            if self.tolerance:
                a += ["--tolerance", str(self.tolerance)]
            if self.settle is not None:
                a += ["--settle", str(self.settle)]
            for bx in self.ignore:
                a += ["--ignore", f"{bx[0]},{bx[1]},{bx[2]},{bx[3]}"]
            if self.region:
                a += ["--region", *map(str, self.region)]
            elif self.around_cursor:
                a += ["--around-cursor", self.around_cursor]
            elif self.changed is not None:
                a += ["--changed", str(self.changed)]
            if self.scale_explicit or abs(self.scale - 1.0) > 1e-9:
                a += ["--scale", f"{self.scale:g}"]
            if not self.cursor:
                a.append("--no-cursor")
            elif self.cursor_explicit:
                a.append("--cursor")
            if self.hwnd:
                a += ["--hwnd", self.hwnd]
            return " ".join(a)
        if v in ("type", "type-raw"):   # --text: a text that starts with "--" stays text; --any-focus: the exe's focus check is skipped
            return "type " + ("--any-focus " if v == "type-raw" else "") + "--text " + _q(self.positional[0])
        if v == "menu":
            return "menu " + _q(self.positional[0])
        a = [v, *map(str, self.coords), *self.positional]
        for k, val in self.opts:
            a += [f"--{k}"] if val is None else [f"--{k}", val]
        return " ".join(a)


def _q(s) -> str:
    return '"' + str(s).replace("\\", "\\\\").replace('"', '\\"') + '"'


# per verb: options it takes, and how many values each takes (0 = flag)
_OPTS = {
    "click": {"hold": 1, "btn": 1, "count": 1, "delay": 1, "hwnd": 1}, "dblclick": {"hold": 1, "btn": 1, "delay": 1, "hwnd": 1},
    "rclick": {"hold": 1, "delay": 1, "hwnd": 1}, "move": {"steps": 1, "delay": 1, "hwnd": 1},
    "drag": {"hold": 1, "steps": 1, "press-mid": 1, "btn": 1, "delay": 1, "hwnd": 1},
    "wheel": {"hold": 1, "count": 1, "h": 0, "delay": 1, "hwnd": 1},
    "down": {"btn": 1, "hwnd": 1}, "up": {"btn": 1, "hwnd": 1},
    "shot": {"region": 4, "around-cursor": -1, "changed": -1, "compare": 1, "tolerance": 1, "settle": -1, "ignore": -2, "scale": 1, "cursor": 0, "no-cursor": 0, "hwnd": 1}, "wait-idle": {"timeout": 1, "hwnd": 1},
    "key": {}, "keydown": {}, "keyup": {}, "type": {}, "type-raw": {}, "menu": {}, "wait": {},
}
_COORD_COUNT = {"click": 2, "dblclick": 2, "rclick": 2, "move": 2, "drag": 4, "wheel": 2}
_VERBS = set(_OPTS)


def _int(n, s, what):
    try:
        return int(s)
    except ValueError:
        raise VcursorError(f"step {n}: {what} must be a whole number, got {s!r}")


def _split_tokens(n, s, rest):
    """Matches main.cpp's tokenize(): whitespace separates, double quotes group (\\" and \\\\ inside quotes)."""
    if '"' not in rest:
        return rest.split()
    out, cur, have = [], [], False
    i = 0
    while i < len(rest):
        ch = rest[i]
        if ch == '"':
            have = True
            i += 1
            while i < len(rest) and rest[i] != '"':
                if rest[i] == "\\" and i + 1 < len(rest) and rest[i + 1] in ('"', "\\"):
                    i += 1
                cur.append(rest[i])
                i += 1
            if i >= len(rest):
                raise VcursorError(f"step {n} `{s}`: unterminated quote")
            i += 1
        elif ch in (" ", "\t"):
            if have:
                out.append("".join(cur))
                cur.clear()
                have = False
            i += 1
        else:
            cur.append(ch)
            have = True
            i += 1
    if have:
        out.append("".join(cur))
    return out


def parse_step(n, line) -> Step:
    s = line.strip()
    if not s:
        raise VcursorError(f"step {n}: empty step")
    verb, _, rest = s.partition(" ")
    verb = verb.lower()
    if verb not in _VERBS:
        raise VcursorError(f"step {n} `{s}`: unknown step '{verb}' (known: {', '.join(sorted(_VERBS))})")
    p = Step(verb)
    rest = rest.strip()
    if verb in ("type", "type-raw", "menu", "key", "keydown", "keyup"):   # the rest of the line, verbatim (type: spaces and quotes included)
        if not rest:
            raise VcursorError(f"step {n} `{s}`: {verb} needs an argument")
        if verb in ("key", "keydown", "keyup") and " " in rest:
            raise VcursorError(f"step {n} `{s}`: {verb} takes one combo such as {'ctrl+s' if verb == 'key' else 'alt'}; use one step per key")
        if "\n" in rest or "\r" in rest:
            raise VcursorError(f"step {n} `{s[:40]}...`: a step is one line; for a line break in `type` use a `key enter` step")
        p.positional = [rest]
        return p
    toks = _split_tokens(n, s, rest)
    pos, vals = [], {}
    i = 0
    while i < len(toks):
        t = toks[i]
        if not t.startswith("--"):
            pos.append(t)
            i += 1
            continue
        k, arity = t[2:], _OPTS[verb].get(t[2:])
        if arity is None:
            raise VcursorError(f"step {n} `{s}`: {verb} has no option --{k}")
        if arity == -1:   # optional single value (consumed if next token does not start with --)
            if i + 1 < len(toks) and not toks[i + 1].startswith("--"):
                vals[k] = [toks[i + 1]]
                i += 2
            else:
                vals[k] = []
                i += 1
            continue
        if arity == -2:   # repeatable --ignore: x,y,w,h (or ; separated) OR 4 tokens x y w h
            if i + 1 >= len(toks):
                raise VcursorError(f"step {n} `{s}`: --{k} needs x,y,w,h (or 4 numbers)")
            if "," in toks[i + 1] or ";" in toks[i + 1]:
                vals.setdefault(k, []).append(toks[i + 1])
                i += 2
            else:
                if len(toks) < i + 5:
                    raise VcursorError(f"step {n} `{s}`: --{k} needs x,y,w,h (or 4 numbers)")
                vals.setdefault(k, []).append(",".join(toks[i + 1:i + 5]))
                i += 5
            continue
        if len(toks) < i + 1 + arity:
            raise VcursorError(f"step {n} `{s}`: --{k} needs {arity} value(s)")
        vals[k] = toks[i + 1:i + 1 + arity] if arity else []
        i += 1 + arity
    if verb == "wait":
        if len(pos) != 1:
            raise VcursorError(f"step {n} `{s}`: wait needs milliseconds, e.g. wait 500")
        p.ms = min(_int(n, pos[0], "wait"), 60000)
    elif verb == "wait-idle":
        p.timeout = _int(n, vals.get("timeout", ["5000"])[0], "--timeout")
        if not 0 <= p.timeout <= MAX_WAIT_IDLE_MS:
            raise VcursorError(f"step {n} `{s}`: --timeout must be 0..{MAX_WAIT_IDLE_MS} ms")
        if "hwnd" in vals:
            p.hwnd = vals["hwnd"][0]
    elif verb == "shot":
        if pos:
            raise VcursorError(f"step {n} `{s}`: shot takes only --region x y w h, --around-cursor [WxH], --changed [margin], --compare prev|<path>, --tolerance N, --settle [ms], --ignore x,y,w,h, --scale n, --no-cursor, --hwnd H")
        crop_flags = sum(1 for k in ("region", "around-cursor", "changed") if k in vals)
        if crop_flags > 1:
            raise VcursorError(f"step {n} `{s}`: shot cannot combine --region, --around-cursor, and --changed")
        if "changed" in vals and "compare" in vals:
            raise VcursorError(f"step {n} `{s}`: shot cannot combine --changed and --compare")
        if "region" in vals:
            p.region = tuple(_int(n, v, "region value") for v in vals["region"])
        if "around-cursor" in vals:
            spec = vals["around-cursor"][0] if vals["around-cursor"] else True
            try:
                p.around_cursor = parse_around_cursor(spec, label="--around-cursor")
            except VcursorError as e:
                raise VcursorError(f"step {n} `{s}`: {e}") from None
        if "changed" in vals:
            spec = vals["changed"][0] if vals["changed"] else True
            try:
                p.changed = parse_changed(spec, label="--changed")
            except VcursorError as e:
                raise VcursorError(f"step {n} `{s}`: {e}") from None
        if "compare" in vals:
            if not vals["compare"][0].strip():
                raise VcursorError(f"step {n} `{s}`: --compare needs 'prev' or a PNG path")
            p.compare = vals["compare"][0].strip()
        if "settle" in vals:
            spec = vals["settle"][0] if vals["settle"] else True
            try:
                p.settle = parse_settle(spec, label="--settle")
            except VcursorError as e:
                raise VcursorError(f"step {n} `{s}`: {e}") from None
        if "tolerance" in vals:
            if p.compare is None and p.changed is None and not (p.settle and p.settle > 0):
                raise VcursorError(f"step {n} `{s}`: --tolerance requires --compare, --changed, or --settle")
            tol = _int(n, vals["tolerance"][0], "--tolerance")
            if not 0 <= tol <= 255:
                raise VcursorError(f"step {n} `{s}`: --tolerance must be 0..255")
            p.tolerance = tol
        if "ignore" in vals:
            if p.compare is None and p.changed is None and not (p.settle and p.settle > 0):
                raise VcursorError(f"step {n} `{s}`: --ignore requires --compare, --changed, or --settle")
            try:
                for raw in vals["ignore"]:
                    p.ignore.extend(parse_ignore(raw, label="--ignore"))
            except VcursorError as e:
                raise VcursorError(f"step {n} `{s}`: {e}") from None
        if "scale" in vals:
            try:
                p.scale = float(vals["scale"][0])
                p.scale_explicit = True
            except ValueError:
                raise VcursorError(f"step {n} `{s}`: --scale must be a number")
        if "no-cursor" in vals:
            p.cursor = False
            p.cursor_explicit = True
        elif "cursor" in vals:
            p.cursor = True
            p.cursor_explicit = True
        else:
            p.cursor = True
            p.cursor_explicit = False
        if "hwnd" in vals:
            p.hwnd = vals["hwnd"][0]
    else:
        want = _COORD_COUNT.get(verb, 0)
        if verb in ("down", "up"):
            want = 2 if pos else 0
        if len(pos) < want:
            raise VcursorError(f"step {n} `{s}`: {verb} needs {want} numbers" + (" (x0 y0 x1 y1)" if verb == "drag" else " (x y)"))
        p.coords = [_int(n, v, "coordinate") for v in pos[:want]]
        extra = pos[want:]
        if verb == "wheel":
            if len(extra) != 1:
                raise VcursorError(f"step {n} `{s}`: wheel needs x y delta (delta 120 = one notch away from you)")
            p.positional = [str(_int(n, extra[0], "delta"))]
        elif extra:
            raise VcursorError(f"step {n} `{s}`: unexpected '{extra[0]}'")
        p.opts = [(k, v[0] if v else None) for k, v in vals.items()]
    return p


def describe_shot(info) -> str:
    parts = []
    if "origin" in info:
        parts.append(f"origin={info['origin'][0]},{info['origin'][1]}")
    if "size" in info:
        parts.append(f"size={info['size'][0]}x{info['size'][1]}")
    if info.get("image"):
        parts.append(f"image={info['image'][0]}x{info['image'][1]}")
    sc = info.get("scale") or 1.0
    if info.get("region"):
        x, y, w, h = info["region"]
        parts.append(f"region={x},{y},{w},{h} scale={sc:g} (image pixel p is window pixel {x}+p/{sc:g}, {y}+p/{sc:g})")
    elif sc != 1.0:
        parts.append(f"scale={sc:g} (window pixel = image pixel / {sc:g})")
    for k in ("settle", "still_changing", "changed", "windows"):
        if info.get(k):
            parts.append(f"{k}={info[k]}")
    line = " ".join(parts)
    if info.get("extra"):
        line += "\n" + "\n".join(info["extra"])
    return line
