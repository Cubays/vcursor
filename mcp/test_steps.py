# SPDX-License-Identifier: GPL-3.0-only
# see LICENSE (additional term on the name)
"""Unit checks of the step parser and of the `vcursor run` script lines the adapter writes (no exe, no target).
  python mcp/test_steps.py
"""
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import cli

fails = []


def check(name, got, want):
    ok = got == want
    print(("PASS " if ok else "FAIL ") + name + ("" if ok else f"  got {got!r} want {want!r}"))
    if not ok:
        fails.append(name)


def line(step, out=None):
    return cli.parse_step(1, step).script_line(out)


check("click with a modifier", line("click 100 50 --hold ctrl"), "click 100 50 --hold ctrl")
check("drag", line("drag 1 2 3 4 --steps 5 --press-mid alt"), "drag 1 2 3 4 --steps 5 --press-mid alt")
check("wheel with a flag", line("wheel 10 20 -120 --count 2 --h"), "wheel 10 20 -120 --count 2 --h")
check("key", line("key ctrl+s"), "key ctrl+s")
check("type goes through --text and quotes", line('type a "b" \\ c'), 'type --text "a \\"b\\" \\\\ c"')
check("type text that starts with --", line("type --foo"), 'type --text "--foo"')
check("type-raw skips the focus check (--any-focus)", line('type-raw a "b" \\ c'), 'type --any-focus --text "a \\"b\\" \\\\ c"')
check("type-raw text that starts with --", line("type-raw --foo"), 'type --any-focus --text "--foo"')
check("type-raw is case-insensitive like the other verbs", line("TYPE-RAW hi there"), 'type --any-focus --text "hi there"')
check("type has no --any-focus", "--any-focus" in line("type hello"), False)
check("menu is quoted", line("menu File>Save"), 'menu "File>Save"')
check("wait is capped at 60 s", line("wait 999999"), "wait 60000")
check("wait-idle", line("wait-idle --timeout 900"), "wait-idle --timeout 900")
check("shot step gets its --out, region and scale", line("shot --region 5 6 70 80 --scale 2", "C:\\t\\1.png"),
      'shot --out "C:\\\\t\\\\1.png" --region 5 6 70 80 --scale 2')
check("shot without cursor", line("shot --no-cursor", "x.png"), 'shot --out "x.png" --no-cursor')
check("shot around-cursor default 400x300", line("shot --around-cursor", "x.png"), 'shot --out "x.png" --around-cursor 400x300')
check("shot around-cursor custom size", line("shot --around-cursor 500x350", "x.png"), 'shot --out "x.png" --around-cursor 500x350')
check("shot compare prev (no --out)", line("shot --compare prev"), "shot --compare prev")
check("shot compare prev with tolerance and region", line("shot --compare prev --tolerance 8 --region 10 20 100 80"),
      "shot --compare prev --tolerance 8 --region 10 20 100 80")
check("shot compare quoted path with spaces", line('shot --compare "C:\\my dir\\ref.png" --tolerance 4'),
      'shot --compare "C:\\\\my dir\\\\ref.png" --tolerance 4')
check("shot compare with settle default and repeatable ignore", line("shot --compare prev --settle --ignore 10,20,30,40 --ignore 50 60 70 80"),
      "shot --compare prev --settle 1500 --ignore 10,20,30,40 --ignore 50,60,70,80")
check("shot compare with settle=0", line("shot --compare prev --settle 0"), "shot --compare prev --settle 0")
check("shot changed default margin 24", line("shot --changed", "x.png"), 'shot --out "x.png" --changed 24')
check("shot changed custom margin, ignore, settle, tolerance", line("shot --changed 40 --ignore 10,20,30,40 --settle 800 --tolerance 3", "x.png"),
      'shot --out "x.png" --tolerance 3 --settle 800 --ignore 10,20,30,40 --changed 40')
check("click on another top-level window", line("click 5 6 --hwnd 0x5146E"), "click 5 6 --hwnd 0x5146E")
check("shot of another window", line("shot --hwnd 0x5146E", "x.png"), 'shot --out "x.png" --hwnd 0x5146E')
check("down without a point", line("down --btn r"), "down --btn r")
check("down with a point", line("down 3 4"), "down 3 4")
check("keydown holds a key", line("keydown alt"), "keydown alt")
check("keyup lets go", line("keyup alt"), "keyup alt")
check("move in steps (a drag held open by down)", line("move 30 40 --steps 12 --delay 20"), "move 30 40 --steps 12 --delay 20")

for bad, why in (("flick 1 2", "unknown step"), ("click 1", "needs 2 numbers"), ("key a b", "one combo"), ("click 1 2 --nosuch", "no option"),
                 ("wait", "milliseconds"), ("type", "needs an argument"), ("type a\nb", "one line"), ("type-raw", "needs an argument"), ("type-raw a\nb", "one line"), ("shot 5", "only --region"),
                 ("shot --region 0 0 10 10 --around-cursor", "cannot combine"), ("shot --changed --compare prev", "cannot combine"),
                 ("shot --changed --region 0 0 10 10", "cannot combine"), ("shot --changed --around-cursor", "cannot combine"),
                 ("shot --tolerance 5", "requires --compare"), ("shot --ignore 10,20,30,40", "requires --compare"),
                 ("shot --compare prev --ignore 10,20,0,40", "w and h must be > 0"),
                 ("shot --compare prev --settle 99999", "0..30000"), ("shot --changed 5000", "0..4096"),
                 ("shot --compare prev --tolerance 300", "0..255"), ("shot --around-cursor 0x100", "WxH"),
                 ("wheel 1 2", "delta"), ("move 1 2 --hold alt", "no option"), ("keydown alt shift", "one combo"),
                 ("keyup", "needs an argument")):
    try:
        cli.parse_step(2, bad)
        check(f"refused: {bad!r}", "accepted", why)
    except cli.VcursorError as e:
        check(f"refused: {bad!r}", why in str(e) and "step 2" in str(e), True)

t = cli.Target(target="b")
check("target name", (t.args, str(t)), (["--target", "b"], "target B"))
try:
    cli.Target(pid=1, title="x")
    check("two targets refused", "accepted", "refused")
except cli.VcursorError as e:
    check("two targets refused", "exactly one" in str(e), True)
try:
    cli.Target()
    check("no target refused", "accepted", "refused")
except cli.VcursorError as e:
    check("no target refused", "exactly one" in str(e), True)

# wait-idle --timeout is bounded (the CLI refuses more as well)
check("wait-idle at the bound", line(f"wait-idle --timeout {cli.MAX_WAIT_IDLE_MS}"), f"wait-idle --timeout {cli.MAX_WAIT_IDLE_MS}")
for bad in (f"wait-idle --timeout {cli.MAX_WAIT_IDLE_MS + 1}", "wait-idle --timeout 99999999999", "wait-idle --timeout -5"):
    try:
        cli.parse_step(2, bad)
        check(f"refused: {bad!r}", "accepted", "refused")
    except cli.VcursorError as e:
        check(f"refused: {bad!r}", "--timeout must be" in str(e) and "step 2" in str(e), True)

# one lock per target, none for read-only calls (the server's _run); a stub stands in for the CLI, no exe is started
import asyncio
import threading
import time

locks = cli.TargetLocks()
a, b = locks.get(("pid", 1)), locks.get(("pid", 2))
check("TargetLocks: same target, same lock", locks.get(("pid", 1)) is a, True)
check("TargetLocks: another target, another lock", b is not a, True)
a.acquire()
got = []
t = threading.Thread(target=lambda: got.append((b.acquire(timeout=1), a.acquire(timeout=0.2))))
t.start(); t.join()
a.release()
check("a held lock of target 1 does not delay target 2 but does hold target 1", got[0][0] and not got[0][1], True)

try:
    import server

    class StubCli:   # resolve(): what `vcursor resolve` answers; target C and the title "x" are the same process as pid 7, the title "gone" is nothing
        calls = []

        def resolve(self, key):
            StubCli.calls.append(key)
            return {("pid", 7): 7, ("target", "C"): 7, ("title", "x"): 7, ("pid", 8): 8, ("target", "D"): 8}.get(key)

        def pinned(self, pid):
            StubCli.pinned_with.append(pid)
            return self
        pinned_with = []
    server._cli = StubCli()

    def timed(keys):
        async def many():
            return await asyncio.gather(*[server._run(lambda c: time.sleep(0.4), k) for k in keys])
        t0 = time.time()
        asyncio.run(many())
        return time.time() - t0
    same = timed([("pid", 7), ("pid", 7)])
    other = timed([("pid", 7), ("pid", 8)])
    readonly = timed([None, None, None])
    # the lock is per process, whatever name the call used
    byname = timed([("pid", 7), ("title", "x")])
    byinst = timed([("target", "C"), ("pid", 7), ("title", "x")])
    mixed = timed([("title", "x"), ("target", "D")])
    unresolved = timed([("title", "gone"), ("title", "gone")])
    unresolved_other = timed([("title", "gone"), ("title", "gone2")])
    check("_run: two calls on one target run one after the other", same >= 0.75, True)
    check("_run: calls on two targets run together", other < 0.7, True)
    check("_run: read-only calls (no key) run together", readonly < 0.7, True)
    check("one process named by pid and by title: one lock, the two calls run one after the other", byname >= 0.75, True)
    check("one process named by pid, target name and title: all three one after the other", byinst >= 1.15, True)
    check("two different processes (a title of one, a target name of the other) run together", mixed < 0.7, True)
    check("a name that resolves to nothing keeps the name as the key (same name serialised, another name not) and does not fail", (unresolved >= 0.75, unresolved_other < 0.7), (True, True))
    check("Cli.resolve of a pid key is the pid (no process is started)", cli.Cli.resolve(None, ("pid", "5")), 5)
    # after the lock, the command is given the locked pid, not the name (the name could resolve to another process a moment later)
    StubCli.pinned_with.clear()
    timed([("title", "x"), ("target", "D"), ("title", "gone"), None])
    check("_run hands the resolved pid to the CLI view (7, 8; none for a name that resolves to nothing and for read-only calls)", sorted(p for p in StubCli.pinned_with if p), [7, 8])
    check("...and None for a name that resolves to nothing", None in StubCli.pinned_with, True)

    class RecCli(cli.Cli):   # the real Cli with the process start replaced by a recorder
        def __init__(self):
            self.pin = None
            self.tmp = Path(tempfile.gettempdir())
            self.log = None
            self.sent = []

        def call(self, args, timeout=40, stdin=None):
            self.sent.append([str(a) for a in args])
            return 0, "ok", ""
    rec = RecCli()
    pt = cli.Target(None, "C", None)
    p7 = rec.pinned(7)
    p7.status(pt); p7.windows(pt); p7.detach(pt); p7.attach(pt); p7.clipboard(pt, "get"); p7.clipboard(pt, "set", "x")
    try:
        p7.act(pt, ["wait 1"])
    except Exception:
        pass
    sent = rec.sent   # the pinned view is a shallow copy: it records into the same list
    check("a pinned CLI view sends --pid 7 and never the name (status, windows, detach, attach, clipboard get / set, run)",
          all(["--pid", "7"] == a[a.index("--pid"):a.index("--pid") + 2] and "--target" not in a for a in sent) and len(sent) >= 7, True)
    check("the unpinned CLI still sends what the caller named", (lambda r: (r.status(pt), r.sent[-1])[1])(RecCli()), ["status", "--target", "C"])
    check("_key: pid / target (case folded) / title", (server._key(5, None, None), server._key(None, "c", None), server._key(None, None, "x")),
          (("pid", 5), ("target", "C"), ("title", "x")))

    # concurrent startup calls construct Cli once under _cli_lock
    orig_cli, orig_cls = server._cli, cli.Cli
    made = []

    class SlowCli:
        def __init__(self):
            time.sleep(0.15)
            made.append(self)

        def resolve(self, key):
            return None

        def pinned(self, pid):
            return self

    server._cli = None
    cli.Cli = SlowCli
    try:
        async def gather_init():
            return await asyncio.gather(*[server._run(lambda c: id(c)) for _ in range(4)])

        got_ids = asyncio.run(gather_init())
        check("concurrent _run calls at startup construct Cli once", (len(made), len(set(got_ids))), (1, 1))
    finally:
        cli.Cli, server._cli = orig_cls, orig_cli

    # _run evicts the cached target resolve entry when pinned call fails (VcursorError or CallToolResult.isError)
    class EvictCli:
        def __init__(self):
            self.evicted = []

        def resolve(self, key):
            return 7

        def pinned(self, pid):
            return self

        def invalidate(self, key, pid=None):
            self.evicted.append((key, pid))

    ec = EvictCli()
    server._cli = ec
    try:
        asyncio.run(server._run(lambda c: server.CallToolResult(content=[], isError=False), ("target", "D")))
        asyncio.run(server._run(lambda c: server.CallToolResult(content=[server.TextContent(type="text", text="unknown key combo")], isError=True), ("target", "D")))
        asyncio.run(server._run(lambda c: server.CallToolResult(content=[server.TextContent(type="text", text="no visible top-level window found")], isError=True), ("title", "x")))
        check("non-stale error, success, or non-target key does not evict", ec.evicted, [])
        asyncio.run(server._run(lambda c: server.CallToolResult(content=[server.TextContent(type="text", text="no visible top-level window found for pid 7")], isError=True), ("target", "D")))
        try:
            asyncio.run(server._run(lambda c: (_ for _ in ()).throw(cli.VcursorError("attach: no process 7")), ("target", "D")))
        except RuntimeError:
            pass
        check("stale-target CallToolResult(isError) and VcursorError both evict the cached target pid", ec.evicted,
              [(("target", "D"), 7), (("target", "D"), 7)])
    finally:
        server._cli = StubCli()
except ImportError as e:
    print(f"INFO server lock checks skipped: {e}")

# the worker pool: what a dead / missing `serve` worker turns into (a fake Worker stands in, no exe is started)
class FakeWorker:
    mode = "ok"      # ok | gone-sent | gone-unsent | timeout | no-serve | early-crash
    started = 0

    def __init__(self, exe):
        FakeWorker.started += 1
        if FakeWorker.mode == "no-serve":
            raise cli.NoServe("no `serve` in this vcursor.exe (an older build?)")
        if FakeWorker.mode == "early-crash":
            raise cli.WorkerGone("the worker exited before ready (code 1)")
        self.dead = False
        self.killed = False

    def alive(self):
        return not self.dead

    def request(self, args, stdin, timeout):
        if FakeWorker.mode == "timeout":
            raise TimeoutError
        if FakeWorker.mode.startswith("gone"):
            self.dead = True
            raise cli.WorkerGone(FakeWorker.mode == "gone-sent")
        return 0, ("ok " + " ".join(args)).encode(), b""

    def close(self):
        self.dead = True

    def kill(self):
        self.dead = True
        self.killed = True


real_worker = cli.Worker
cli.Worker = FakeWorker
try:
    pool = cli.WorkerPool("x.exe")
    check("pool: a command runs on a worker", pool.call(["windows", "--pid", "1"], None, 5), (0, b"ok windows --pid 1", b""))
    pool.call(["status", "--pid", "1"], None, 5)
    check("pool: the idle worker is reused (one started for two commands)", FakeWorker.started, 1)
    FakeWorker.mode = "gone-sent"
    check("pool: a worker that dies during a read-only command -> None (run it as its own process)", pool.call(["windows", "--pid", "1"], None, 5), None)
    r = pool.call(["run", "--pid", "1", "-"], "click 1 1\n", 5)
    check("pool: a worker that dies during a command that drives the app -> an error, not repeated", (r[0], b"not repeated" in r[2]), (1, True))
    r_clip = pool.call(["clipboard", "get", "--pid", "1"], None, 5)
    check("clipboard get is NOT repeated after mid-request death (auto-attaches)", (r_clip[0], b"not repeated" in r_clip[2]), (1, True))
    FakeWorker.mode = "gone-unsent"
    check("pool: 3 deaths in a row switch serving off", (pool.call(["run", "--pid", "1", "-"], "", 5), pool.off), (None, "3 workers in a row ended unexpectedly"))
    FakeWorker.mode = "gone-sent"
    pool_pm = cli.WorkerPool("x.exe")
    check("pool: popup-menu is read-only / repeatable on mid-request death", pool_pm.call(["popup-menu", "--pid", "1"], None, 5), None)
    FakeWorker.mode = "ok"
    check("pool: once off, every command runs as its own process", pool.call(["windows", "--pid", "1"], None, 5), None)
    pool = cli.WorkerPool("x.exe")
    FakeWorker.mode = "early-crash"
    check("1 early crash does not disable pooling", (pool.call(["windows", "--pid", "1"], None, 5), pool.off, pool._deaths), (None, None, 1))
    FakeWorker.mode = "ok"
    check("next healthy worker succeeds and clears death streak", (pool.call(["windows", "--pid", "1"], None, 5), pool._deaths), ((0, b"ok windows --pid 1", b""), 0))
    # dead idle workers in _idle are killed and skipped by _take()
    dead_w = pool._idle[0]
    dead_w.dead = True
    check("dead idle worker is discarded and killed", (pool.call(["status", "--pid", "1"], None, 5), dead_w.killed), ((0, b"ok status --pid 1", b""), True))
    # close() marks pool closed, kills active workers, and rejects late _give()
    inflight = FakeWorker("x.exe")
    pool._active.add(inflight)
    pool.close()
    pool._give(inflight)
    check("close() kills active worker and prevents late _give into _idle", (inflight.killed, pool._idle, pool._closed), (True, [], True))
    pool = cli.WorkerPool("x.exe")
    FakeWorker.mode = "timeout"
    r = pool.call(["run", "--pid", "1", "-"], "wait 1\n", 7)
    check("pool: no reply within the timeout -> exit 124 like a killed process", (r[0], b"within 7 s" in r[2], pool.off), (124, True, None))
    FakeWorker.mode = "no-serve"
    check("pool: an exe without `serve` switches serving off at once", (pool.call(["windows", "--pid", "1"], None, 5), "serve" in (pool.off or "")), (None, True))
finally:
    cli.Worker = real_worker
    FakeWorker.mode = "ok"

# against the real Worker class using lightweight Python subprocesses
real_popen = cli.subprocess.Popen
scripts = [
    "import sys; sys.exit(1)",   # transient crash before HELLO
    "import sys; sys.stdout.write('vcursor-serve 1\\n0 2 0\\nok'); sys.stdout.flush(); sys.stdin.read()",   # healthy worker
    "import sys; sys.exit(2)",   # old exe without serve (exit 2)
]
idx = {"i": 0}


def fake_popen(cmd, **kw):
    sc = scripts[idx["i"]]
    idx["i"] += 1
    return real_popen([sys.executable, "-c", sc], **kw)


cli.subprocess.Popen = fake_popen
try:
    p_real = cli.WorkerPool("nonexistent-test.exe")
    check("(real Worker) exit 1 before HELLO is transient (pool stays on)",
          (p_real.call(["status", "--pid", "1"], None, 5), p_real.off, p_real._deaths), (None, None, 1))
    r_ok = p_real.call(["status", "--pid", "1"], None, 5)
    check("(real Worker) subsequent healthy worker succeeds and resets deaths", (r_ok, p_real._deaths), ((0, b"ok", b""), 0))
    w_live = p_real._idle[0]
    w_live._gone = True
    check("(real Worker) alive() is False once _gone is set", w_live.alive(), False)
    w_live.kill()
    check("(real Worker) kill() waits and closes pipes", (w_live.p.returncode is not None, w_live.p.stdin.closed, w_live.p.stdout.closed), (True, True, True))
    p_real.close()

    p_old = cli.WorkerPool("nonexistent-test.exe")
    check("(real Worker) exit 2 before HELLO sets pool.off (no serve)",
          (p_old.call(["status", "--pid", "1"], None, 5), "serve" in (p_old.off or "")), (None, True))
    p_old.close()
finally:
    cli.subprocess.Popen = real_popen

# the resolve cache: a named target is resolved once while its process runs, a title every time
class ResCli(cli.Cli):
    def __init__(self):
        self.pin, self.log, self.resolved, self.sent = None, None, {}, []
        self._res_lock = threading.Lock()

    def call(self, args, timeout=40, stdin=None):
        self.sent.append([str(a) for a in args])
        return 0, "ok pid=42 exe=App D.exe", ""


ident = {"v": 1000}
has_win = {"v": True}
real_identity = cli.process_identity
real_has_win = cli.process_has_window
cli.process_identity = lambda pid: ident["v"] if pid == 42 else None
cli.process_has_window = lambda pid: has_win["v"] if pid == 42 else False
try:
    rc = ResCli()
    got = [rc.resolve(("target", "D")), rc.pinned(42).resolve(("target", "D")), rc.resolve(("target", "D"))]
    check("resolve cache: a named target is resolved once while its process runs (pinned views share the cache)", (got, len(rc.sent)), ([42, 42, 42], 1))
    has_win["v"] = False   # process still alive (ident unchanged) but closed its windows
    check("cached pid without a window -> resolved again", (rc.resolve(("target", "D")), len(rc.sent)), (42, 2))
    has_win["v"] = True
    rc.invalidate(("target", "D"), 999)
    check("invalidate ignores non-matching pid", ("target", "D") in rc.resolved, True)
    rc.invalidate(("target", "D"), 42)
    check("invalidate drops matching pid", ("target", "D") in rc.resolved, False)
    rc.resolve(("target", "D"))   # re-populate (len(rc.sent) == 3)
    ident["v"] = 2000   # the target was restarted and its pid reused: another creation time
    check("resolve cache: another creation time -> resolved again", (rc.resolve(("target", "D")), len(rc.sent)), (42, 4))
    ident["v"] = None   # the process is gone
    rc.resolve(("target", "D"))
    check("resolve cache: a process that is gone -> resolved again, nothing cached", (len(rc.sent), ("target", "D") in rc.resolved), (5, False))
    ident["v"] = 1000
    rc.resolve(("title", "x")); rc.resolve(("title", "x"))
    check("resolve cache: a title is resolved every time", len(rc.sent), 7)
finally:
    cli.process_identity = real_identity
    cli.process_has_window = real_has_win

# act's screenshot_after: true / false / around_cursor / changed / a region
check("screenshot_after: false / true -> no region", (cli.final_shot_region(False), cli.final_shot_region(True)), (None, None))
check("screenshot_after: a region", cli.final_shot_region([1, 2, 30, 40]), (1, 2, 30, 40))
check("screenshot_after: around_cursor default and custom", (cli.final_shot_spec("around_cursor"), cli.final_shot_spec("around_cursor:500x350")),
      (("around_cursor", "400x300"), ("around_cursor", "500x350")))
check("screenshot_after: changed default and custom", (cli.final_shot_spec("changed"), cli.final_shot_spec("changed:48")),
      (("changed", 24), ("changed", 48)))
for bad in ([1, 2, 3], [1, 2, 0, 4], ["a", 1, 2, 3], "bogus", "around_cursor:0x100", "changed:5000", "changed:abc"):
    try:
        cli.final_shot_region(bad)
        check(f"screenshot_after refused: {bad!r}", "accepted", "refused")
    except cli.VcursorError as e:
        check(f"screenshot_after refused: {bad!r}", "screenshot_after" in str(e), True)

class ActRec(cli.Cli):   # the real act() with the process replaced: the script line of the final shot
    def __init__(self):
        self.pin, self.log, self.tmp = None, None, Path(tempfile.gettempdir())
        self.stdin = None

    def call(self, args, timeout=40, stdin=None):
        self.stdin = stdin
        return 1, "", "boom"
ar = ActRec()
for fs, suffix in ((True, ""), ((5, 6, 70, 80), " --region 5 6 70 80"), ("around_cursor", " --around-cursor 400x300"),
                   ("around_cursor:500x350", " --around-cursor 500x350"), ("changed", " --changed 24"), ("changed:32", " --changed 32")):
    try:
        ar.act(cli.Target(pid=1), ["wait 1"], final_shot=fs)
    except cli.VcursorError:
        pass
    last = ar.stdin.strip().splitlines()[-1]
    check(f"act: the final shot line for {fs!r}", (last.startswith("shot --out "), last.endswith(suffix) if suffix else ("--region" not in last and "--around-cursor" not in last and "--changed" not in last)), (True, True))

try:
    ar.act(cli.Target(pid=1), ["shot --compare prev --tolerance 5 --settle 800 --ignore 1,2,3,4"])
except cli.VcursorError:
    pass
check("act: mid-batch shot --compare omits --out and passes settle/ignore", ar.stdin.strip(), "shot --compare prev --tolerance 5 --settle 800 --ignore 1,2,3,4")

# shot_info / describe_shot preserves settle, still_changing, changed, windows, and extra window lines
fake_png = b"\x89PNG\r\n\x1a\n" + b"\0" * 8 + (350).to_bytes(4, "big") + (210).to_bytes(4, "big")
si = cli.shot_info('ok method=wgc size=700x420 origin=1300,450 scale=0.5 out=350x210 settle=timeout(1500ms,10f) still_changing=130,266,92,16 changed=fallback(scattered,bbox=580x360,71.0%,regions=2) windows=+1/-0 |   window+ 0x1A2B class=VCTestDlg rect=1,2,3,4 composited=0 title="modeless"', fake_png, None)
ds = cli.describe_shot(si)
check("shot_info + describe_shot preserve settle, still_changing, changed, windows, and extra lines",
      ("scale=0.5" in ds and "settle=timeout(1500ms,10f)" in ds and "still_changing=130,266,92,16" in ds
       and "changed=fallback(scattered" in ds and "windows=+1/-0" in ds and 'window+ 0x1A2B class=VCTestDlg' in ds), True)

# the shot tool's default scale, around_cursor, changed, settle, ignore, and compare routing
try:
    import server

    class ShotRec:
        def resolve(self, key):
            return 42 if key == ("target", "D") else None

        def pinned(self, pid):
            return self

        def shot(self, t, region=None, scale=1.0, cursor=True, hwnd=None, around_cursor=None, changed=None, settle=None, ignore=None, tolerance=0):
            ShotRec.got.append(("shot", region, around_cursor, changed, scale, cursor, settle, ignore, tolerance))
            return b"\x89PNG\r\n\x1a\n" + b"\0" * 16, {"scale": scale or 1.0}

        def shot_compare(self, t, compare, region=None, around_cursor=None, tolerance=0, scale=None, cursor=False, hwnd=None, save_to=None, settle=None, ignore=None):
            ShotRec.got.append(("compare", compare, region, around_cursor, tolerance, scale, cursor, settle, ignore))
            return "ok compare=unchanged changed_px=0/100 (0.00%) max_diff=0 tol=0 settle=settled(155ms,2f)"
        got = []
    server._cli = ShotRec()
    for kw in ({}, {"region": [0, 0, 10, 10]}, {"scale": 1}, {"region": [0, 0, 10, 10], "scale": 2},
               {"around_cursor": True}, {"around_cursor": "320x240"},
               {"changed": True}, {"changed": 32, "settle": 800, "ignore": [[1, 2, 3, 4]], "tolerance": 2}):
        asyncio.run(server.shot(target="D", **kw))
    cmp_res = asyncio.run(server.shot(target="D", compare="prev", tolerance=3, settle=False, ignore=[10, 20, 30, 40]))
    cmp_png_res = asyncio.run(server.shot(target="D", compare="ref.png"))
    cmp_png_cur = asyncio.run(server.shot(target="D", compare="ref.png", scale=1, cursor="true"))
    with tempfile.NamedTemporaryFile(suffix=".png", delete=False) as tf:
        tmp_save = Path(tf.name)
    try:
        asyncio.run(server.shot(target="D", save_to=str(tmp_save)))
        asyncio.run(server.shot(target="D", save_to=str(tmp_save), cursor=True))
    finally:
        tmp_save.unlink(missing_ok=True)
    check("shot tool: default scale, cursor-free compare & save_to, auto-match compare=<png>, settle/ignore routed, compare returns text only",
          (ShotRec.got, len(cmp_res), isinstance(cmp_res[0], str), "compare=unchanged" in cmp_res[0], len(cmp_png_res), len(cmp_png_cur)),
          ([("shot", None, None, None, 0.5, True, None, [], 0),
            ("shot", (0, 0, 10, 10), None, None, 1.0, True, None, [], 0),
            ("shot", None, None, None, 1, True, None, [], 0),
            ("shot", (0, 0, 10, 10), None, None, 2, True, None, [], 0),
            ("shot", None, "400x300", None, 1.0, True, None, [], 0),
            ("shot", None, "320x240", None, 1.0, True, None, [], 0),
            ("shot", None, None, 24, None, True, None, [], 0),
            ("shot", None, None, 32, None, True, 800, [(1, 2, 3, 4)], 2),
            ("compare", "prev", None, None, 3, 1.0, False, 0, [(10, 20, 30, 40)]),
            ("compare", "ref.png", None, None, 0, None, False, None, []),
            ("compare", "ref.png", None, None, 0, 1, True, None, []),
            ("shot", None, None, None, 0.5, False, None, [], 0),
            ("shot", None, None, None, 0.5, True, None, [], 0)], 1, True, True, 1, 1))

    # string booleans accepted in final_shot_spec, parse_around_cursor, parse_changed, parse_settle, parse_bool & MCP tools
    check("final_shot_spec accepts string booleans 'true'/'false'/'1'/'0'",
          (cli.final_shot_spec("false"), cli.final_shot_spec("FALSE"), cli.final_shot_spec("0"),
           cli.final_shot_spec("true"), cli.final_shot_spec("True"), cli.final_shot_spec("1")),
          (("none", None), ("none", None), ("none", None), ("full", None), ("full", None), ("full", None)))
    check("parse_around_cursor accepts string booleans 'true'/'false'/'1'/'0'",
          (cli.parse_around_cursor("false"), cli.parse_around_cursor("0"),
           cli.parse_around_cursor("true"), cli.parse_around_cursor("1")),
          (None, None, "400x300", "400x300"))
    check("parse_changed / parse_settle / parse_bool accept string booleans",
          (cli.parse_changed("true"), cli.parse_changed("false"), cli.parse_changed("0"),
           cli.parse_settle("true"), cli.parse_settle("false"), cli.parse_settle("0"),
           cli.parse_bool("true"), cli.parse_bool("false"), cli.parse_bool("1"), cli.parse_bool("0")),
          (24, None, 0, 1500, 0, 0, True, False, True, False))
    ShotRec.got.clear()
    asyncio.run(server.shot(target="D", around_cursor="true", cursor="false", settle="false"))
    asyncio.run(server.shot(target="D", around_cursor="false", changed="true", settle="true"))
    check("server.shot accepts stringified booleans via MCP parameters",
          ShotRec.got,
          [("shot", None, "400x300", None, 1.0, False, 0, [], 0),
           ("shot", None, None, 24, None, True, 1500, [], 0)])

    # server.shot takes the per-target lock so it serializes with act on the same target
    class SlowShotActCli:
        def resolve(self, key):
            return 77

        def pinned(self, pid):
            return self

        def act(self, t, steps, final_shot=False):
            time.sleep(0.35)
            return [("1 wait 1: ok", None)]

        def shot_compare(self, t, compare, *a, **kw):
            time.sleep(0.35)
            return "ok compare=unchanged"

    server._cli = SlowShotActCli()
    t_lock0 = time.time()
    async def run_both():
        return await asyncio.gather(
            server.act(steps=["wait 1"], target="D", screenshot_after="false"),
            server.shot(target="D", compare="prev"),
        )
    asyncio.run(run_both())
    dt_lock = time.time() - t_lock0
    check("server.shot serializes with server.act on the same target (and act accepts screenshot_after='false')",
          dt_lock >= 0.65, True)
    server._cli = ShotRec()

    for bad_kw, why in (({"region": [0, 0, 10, 10], "around_cursor": True}, "at most one"),
                        ({"changed": True, "around_cursor": True}, "at most one"),
                        ({"changed": True, "compare": "prev"}, "cannot combine"),
                        ({"ignore": [[0, 0, 0, 10]]}, "w and h must be > 0")):
        try:
            asyncio.run(server.shot(target="D", **bad_kw))
            check(f"shot tool refused: {bad_kw!r}", "accepted", why)
        except RuntimeError as e:
            check(f"shot tool refused: {bad_kw!r}", why in str(e), True)
except ImportError as e:
    print(f"INFO server shot checks skipped: {e}")

print("\n" + ("all passed" if not fails else f"{len(fails)} failed"))
sys.exit(1 if fails else 0)
