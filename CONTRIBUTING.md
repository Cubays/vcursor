English | [简体中文](CONTRIBUTING.zh-CN.md) | [繁體中文](CONTRIBUTING.zh-TW.md) | [日本語](CONTRIBUTING.ja.md)

# Contributing

The official repository is https://github.com/Cubays/vcursor. Bug reports, questions and pull requests go there.

## Pull requests

* One change per pull request, with a description of what it changes and why. For behaviour changes, say how you checked them.
* Build with `build.ps1 -Clean`: no new compiler warnings.
* Run the tests that cover what you changed (`README.md`, "Tests"); at least `build\vcursor.exe _selftest policy`,
  `python mcp\test_steps.py` and `tools\test-batch2.ps1 -Out <dir>`. Put the results in the pull request.
* Tests never generate real input and never take the foreground: they drive `vcursor-testtarget.exe` through vcursor. A test that needs
  the real foreground (like `tools\test-decoy.ps1`) says so in its first lines and is not run by default.
* Match the style of the code around your change: comments say why, not what; no new dependencies without a reason.
* The core promises (never move the real cursor, never generate real desktop input, never take the foreground) are not up for
  configuration. Changes that weaken them will not be merged.

## Two rules in the DLL

The code cites these by what they say:

* **No wait for an app thread under a lock.** No vcursor lock (park, session, post, keyboard, command) is held across a call that can
  wait for an app thread: a cross-thread `SetWindowPos` / `SetWindowPlacement` / `ShowWindow`, `SendMessage` / `SendMessageTimeout`, a wait
  on the drain. Take a snapshot under the lock, release it, then act; cross-thread window moves use `SWP_ASYNCWINDOWPOS`. The one exception
  is the command lock, which a command may hold across its waits: no app thread or hook ever takes it, and the worker only try-locks it.
* **A hook never blocks.** Code in a hook on an app thread takes only locks that no thread holds while it can wait for an app thread;
  otherwise it try-locks and skips or defers the work.

The lock stress test (`tools\test-contract.ps1`, section `park-busy`, with the test target's stress window) checks both: an app thread shows a window while parked,
stays busy longer than a park tick and then closes it through `SendMessage(WM_CLOSE)`, while park ticks, detach and attach run; nothing
hangs.

## License of contributions

vcursor is GPL version 3 (`LICENSE`). By sending a pull request you agree that your contribution is licensed under the same terms.
Third-party code needs a GPL-compatible license and an entry in `THIRD-PARTY-NOTICES.md`.

## Forks

You are welcome to fork vcursor under the GPL. A fork made to contribute changes back (the copy a pull request comes from) and
unmodified copies keep the name. A modified version you convey to others as software of its own must not present itself as the
official vcursor or use the name "vcursor" for itself: give it another name ("based on vcursor" is fine). These are additional terms
under GPL section 7(c) and 7(e); the text is in `LICENSE`, "The name \"vcursor\"".
