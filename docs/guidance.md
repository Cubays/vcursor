English | [简体中文](guidance.zh-CN.md) | [繁體中文](guidance.zh-TW.md) | [日本語](guidance.ja.md)

# Guidance

## Keep your agents off the real input

vcursor only helps if the agent uses it. An agent that also has a shell can still move your real mouse or press real keys with a
one-line script (SendInput, `SetCursorPos`, SendKeys, pyautogui, AutoHotkey, `SetForegroundWindow`, ...), or call a built-in
computer-use tool. Close that door in your AI client, not in vcursor:

* **Do not give the agent a computer-use tool** for the apps vcursor drives (or at all, on a machine you work on).
* **Add a pre-tool hook.** Most agent clients can run a script of yours before every tool call and block the call by its exit code or
  its answer (see your client's documentation on hooks). A useful hook:
  * looks at shell and script commands (and the script files they run) for the names of real-input APIs and tools: `SendInput`,
    `mouse_event`, `keybd_event`, `SetCursorPos`, `SetForegroundWindow`, `SendKeys`, `AppActivate`, `pyautogui`, `pynput`, AutoHotkey,
    and the like;
  * lets reading and searching for those names through (an agent that greps the source of vcursor is not typing on your desktop);
  * fails closed when it cannot run at all (a missing hook script should block, not allow), and tells the agent why it blocked so it
    switches to vcursor instead of retrying.

  A hook is a guard rail against honest mistakes, not a sandbox: obfuscated code gets through any text matcher. Treat it that way.
* **Put the rules in the agent's instructions**: `USAGE.md` begins with them; the MCP server repeats them in its own instructions.

## Monitor rules for your own screens

If you run the tests or the test target on the machine you work on, list the screen you work on in your policy:

```json
"monitors": { "keep_off": ["primary"] }
```

or by device name (`"\\\\.\\DISPLAY2"`; `tools\monitor-guard.ps1` prints the names with `Get-Monitors`). Test windows then open on the
other monitors and a test stops before a window would cover your screen. With one monitor only, leave `keep_off` out: the tests need
somewhere to put their windows. `docs/policy.md`, "Monitors".

## Elevated targets

Windows does not let a normal process open, inject into or post input to a process that runs elevated (as administrator) or at a higher
integrity level: `attach` fails with `cannot inject` (exit 3) or the input does not arrive. Running vcursor itself elevated to reach such
an app works technically, but then the agent drives an administrator process with your full rights: avoid it, and if you need it, use a
policy that allows only that one program (`"default": "deny"` plus an `allow` rule) and `--require-policy`.

32-bit targets are not supported (vcursor is 64-bit only), and neither are UWP / packaged apps that run in an app container.

## Antivirus and unsigned binaries

vcursor injects a DLL into another process and hooks API functions in it, which is what some malware does too. The release binaries are
not code-signed, so:

* Windows SmartScreen may warn when you first run `vcursor.exe` from a downloaded zip. Check the zip against its published `.sha256`
  before you unblock it.
* Antivirus or endpoint protection may flag or quarantine `vcursor.dll`, or block the injection (`attach` then fails with `cannot
  inject`). Build from source if you prefer, and add an exclusion for the vcursor folder only if your security policy allows it. On a
  managed machine, ask whoever runs it first.
* Some apps protect themselves against injection (anti-cheat, DRM, some security software); vcursor will not work on them, and you
  should not try to make it.

## Sharing the machine with an agent

* The agent's session ends the moment you click into the app it drives (`auto-detached`); it has to ask before it attaches again.
* To take an app back without clicking, run `vcursor detach --pid <pid>`.
* The drawn cursor (the overlay) shows where the agent is; `attach --name` and `--color` label it.
* `vcursor status --pid <pid>` shows the session state; the DLL writes a log to `%TEMP%\vcursor-dll-<pid>.log`.
