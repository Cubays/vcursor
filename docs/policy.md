# The target policy

The target policy is a JSON file you write. It says:

* which programs vcursor may drive (`rules`, `default`),
* short names for targets (`targets`: `--target <name>`, the MCP `target` parameter),
* which monitors test windows stay off (`monitors.keep_off`).

What the policy cannot change: vcursor never moves the real cursor, never generates real desktop input and never takes the foreground,
with or without a policy (`README.md`, "What it never does").

## Where vcursor finds it

There are two places, and both can be in effect at once:

* **The given policy**, the first of
  1. `--policy <file>` on the command line (the MCP server's `--policy` reaches `vcursor.exe` as `VCURSOR_POLICY`),
  2. the environment variable `VCURSOR_POLICY`,
  3. `vcursor-policy.json` in the folder of `vcursor.exe`.
* **The per-user policy**, `%USERPROFILE%\.vcursor\policy.json`. When this file exists it always applies, whatever policy is also given.
  It belongs to the Windows account: the profile folder is the account's (as Windows reports it, whatever the `USERPROFILE` variable
  says), so a program started under another account (a service, a scheduled task, `runas`) does not see yours. When the profile folder
  cannot be found at all, every command stops with exit code 2: the per-user layer is never skipped.

When both are in effect, the given policy can only add restrictions, never lift one:

* a program may be targeted only when **every** policy in effect allows it; the first refusal (the given policy's, then the per-user
  one's) is the answer, with that policy's reason;
* `monitors.keep_off` is the union of both lists;
* target names: the given policy's entries first, then the per-user policy's.

So the per-user file is the place for what must hold for every program on your account that starts vcursor (an agent, a script, an
MCP client): an agent that passes its own permissive `--policy` still cannot reach what the per-user file denies. The same layers reach
`vcursor.dll` (below), the MCP server, `vcursor-testtarget.exe` and the test scripts.

A policy file that is found but cannot be read, and any file that is not a valid policy, stop every command with exit code 2 and the
reason (`policy: cannot read the target policy file ...`, `policy: <file> (via): unknown key "reson" ...`). A broken policy never falls
back to "no policy", and a broken per-user file is never skipped because another policy is given.

**Require mode.** With `--require-policy` (or `VCURSOR_REQUIRE_POLICY=1`), "no policy at all" is an error too: every command stops with
exit 2 and `policy: no target policy file, and one is required`, and the MCP server does not start. Use it in every setup where the
policy protects something: a lost or misspelt path then stops vcursor instead of quietly driving everything.

`vcursor policy` shows what is in effect. With the example policy below saved as `C:\tools\vcursor\my-policy.json` and no per-user file
(the output of this build, copied as printed):

```
> vcursor policy --policy C:\tools\vcursor\my-policy.json
ok policy=C:\tools\vcursor\my-policy.json rules=4 targets=2 default=allow via=--policy
target notepad -> notepad.exe  (Notepad)
target re:^[a-z]$ -> MyApp {NAME}.exe  (a test copy of MyApp, e.g. B)
keep-off primary
```

`via=` says where the file was found: `--policy`, `VCURSOR_POLICY`, `beside-exe` or `per-user`. With a per-user file as well, a line
`also policy=<per-user file> ... via=per-user` follows the first one, the target lines list both policies' names and the `keep-off` lines
the union.

`vcursor policy test <image path>...` gives the verdict for program paths without touching any process:

```
> vcursor policy --policy C:\tools\vcursor\my-policy.json test "C:\Program Files\KeePass\KeePass.exe" "C:\Apps\MyApp B.exe" "C:\Apps\MyApp.exe" "C:\Windows\notepad.exe"
deny C:\Program Files\KeePass\KeePass.exe: is a password manager; agents do not drive it [rule 1]
allow C:\Apps\MyApp B.exe [rule 3]
deny C:\Apps\MyApp.exe: is my own copy of MyApp; only the test copies may be driven [rule 4]
allow C:\Windows\notepad.exe [default]
```

A refusal by the per-user policy under a given one is marked `[per-user rule N]` (or `[per-user default]`).

## Without a policy file

Without any policy file (none given, no per-user file, and no require mode) every program vcursor can open may be targeted, except a process whose program file
cannot be identified (that one is always refused). `vcursor policy` says `policy=none`, `--target` names are not available (use `--pid`
or `--title`), and no monitor is kept free of test windows. Reasons:

* The target is always named explicitly (a pid, a window title, a name). vcursor never goes looking for programs to drive.
* The promises that protect the person at the machine (real cursor, real keyboard, foreground, clipboard, the session ending when they
  click into the app) are built in and hold without a policy.
* What deserves protection is different on every machine: which apps hold your work, which copies are for testing, which screen is
  yours. A built-in list would be wrong for most people, and a "deny everything" default would only make every new user write
  `"default": "allow"` before vcursor does anything.

If an agent must not reach some programs, write a policy with `deny` rules for them and run vcursor with `--require-policy`.

## The format

```json
{
  "vcursor_policy": 1,
  "default": "allow",
  "rules": [
    { "action": "deny", "exe": ["keepass*.exe", "1password.exe"], "reason": "is a password manager; agents do not drive it" },
    { "action": "deny", "path": "C:\\Users\\*\\Documents\\Private\\*", "reason": "is under the private folder" },
    { "action": "allow", "exe": "re:^myapp [a-z]\\.exe$" },
    { "action": "deny", "exe": "myapp*.exe", "reason": "is my own copy of MyApp; only the test copies may be driven" }
  ],
  "targets": [
    { "name": "notepad", "exe": "notepad.exe", "about": "Notepad" },
    { "name": "re:^[a-z]$", "exe": "MyApp {NAME}.exe", "about": "a test copy of MyApp, e.g. B" }
  ],
  "monitors": { "keep_off": ["primary"] }
}
```

(`examples/vcursor-policy.example.json` is this file with one more rule, for shells, and a comment.)

| key | meaning |
|---|---|
| `vcursor_policy` | required, `1` (the format version) |
| `default` | `"allow"` (default) or `"deny"`: what a program gets that no rule matches |
| `rules` | a list; the **first** rule that matches decides |
| `rules[].action` | `"allow"` or `"deny"` |
| `rules[].exe` | a pattern or a list of patterns for the program's file name (`notepad.exe`); any of them matches |
| `rules[].path` | a pattern or a list for the program's full path (backslashes; `/` is read as `\`); any of them matches. With both `exe` and `path`, both must match |
| `rules[].reason` | shown in the refusal: `refused: pid 1234 (KeePass.exe) is a password manager; agents do not drive it` |
| `targets` | names for `--target`; the first entry whose `name` matches is used |
| `targets[].name` | a pattern for the name the caller gives |
| `targets[].exe` | the program file name the name stands for (no folder, no wildcards); `{NAME}` is replaced by the name in upper case, `{name}` by the name as given |
| `targets[].about` | a description (shown by `vcursor policy`) |
| `monitors.keep_off` | monitors test windows stay off: `"primary"`, or a device name such as `"\\\\.\\DISPLAY2"` (`vcursor policy` and the test scripts print the names) |

**Patterns** are case-insensitive. A plain pattern is a wildcard pattern over the whole text (`*` any run of characters, `?` one
character). A pattern that starts with `re:` is an ECMAScript regular expression that is searched in the text, so anchor it with `^` and
`$` when you mean the whole name.

**Comments.** A `"_comment"` key (in the policy object, a rule, a target or `monitors`) is ignored. Any other unknown key is an error, also
one that starts with `_`: a typo such as `"reson"`, `"exes"` or `"_exe"` must not silently drop or widen a rule. A string may not contain
`\u0000`.

**Target names.** `--target b` with the entry `{"name": "re:^[a-z]$", "exe": "MyApp {NAME}.exe"}` looks for a running `MyApp B.exe` with
a window. The program a name leads to is judged by the rules before any process is looked at: a name that leads to a denied program is
refused with that rule's reason. A name no entry matches is an error (`the policy defines no such name`).

## Where the policy is applied

* When the target is selected, whichever way it is named (`--pid`, `--title`, `--target`). A `--title` that matches only denied programs
  is refused.
* Again just before vcursor writes into the process: still running, the same process (creation time) and the program still allowed.
* In the target itself: `vcursor.exe` hands every policy in effect (the given one and the per-user one) to `vcursor.dll` through a named
  shared-memory section (`Local\vcursor-policy-<pid>`) while it loads the DLL. The DLL judges its own process with them; if it is denied,
  or if no hand-over is there (the DLL loaded by something other than `vcursor.exe`), or if the per-user file exists and the hand-over
  does not carry it (its path and its current text), it installs nothing, opens no pipe and unloads itself. Two `vcursor.exe` injecting into the same process at the same moment: the second one stops (`another vcursor is injecting ...`;
  retry).
* A program is judged by its full path in long form (an 8.3 short path such as `C:\PROGRA~1\...` is expanded first) and by the path it
  was started with; either one refused means refused. A pattern whose matching fails (a regular expression too complex to evaluate)
  refuses the program (`[judge error]`).
* The steps of a `run` all go to the process that was selected: before each step vcursor checks that the pid still belongs to it (same
  creation time), so a pid reused by another program during a long `run` gets nothing.

Each `vcursor.exe` command reads the policy files when it starts. The MCP server's workers (`vcursor.exe serve`) read them again for every
request, so an edited policy applies to the next tool call; the MCP server itself checks them only when it starts.

## Monitors

`monitors.keep_off` is for people who run the test scripts or `vcursor-testtarget.exe` on the machine they work on: the test target opens
its windows only on monitors that are not listed (a window headed for a listed monitor, including a message box or popup menu the system
would centre there, is moved before it is first shown), and the test scripts place their windows with `tools\monitor-guard.ps1` and stop
(exit 4) before a window would touch a listed monitor. vcursor itself never moves an app's windows to another monitor; this option does
not affect the apps an agent drives. Without `keep_off` there is no such rule.
