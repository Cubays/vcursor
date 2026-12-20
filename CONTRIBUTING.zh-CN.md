[English](CONTRIBUTING.md) | 简体中文 | [繁體中文](CONTRIBUTING.zh-TW.md) | [日本語](CONTRIBUTING.ja.md)

# 贡献

官方仓库是 https://github.com/Cubays/vcursor。错误报告、问题和 pull request 都请发到那里。

## Pull request

* 每个 pull request 只做一项改动，并说明它改了什么、为什么改。对于行为上的改动，请说明你是怎么检查的。
* 用 `build.ps1 -Clean` 构建：不得出现新的编译器警告。
* 运行覆盖你所改内容的测试（`README.md`，“测试”）；至少运行 `build\vcursor.exe _selftest policy`、`python mcp\test_steps.py` 和 `tools\test-batch2.ps1 -Out <dir>`。把结果写在 pull request 里。
* 测试从不产生真实输入，也从不夺取前台：它们通过 vcursor 操作 `vcursor-testtarget.exe`。需要真实前台的测试（如 `tools\test-decoy.ps1`）会在开头几行说明这一点，且默认不运行。
* 与你所改之处周围的代码风格保持一致：注释说明为什么，而不是做什么；没有理由就不要引入新的依赖。
* 核心承诺（从不移动真实光标、从不产生真实的桌面输入、从不夺取前台）不可配置。削弱它们的改动不会被合并。

## DLL 中的两条规则

代码按它们所说的内容来引用这两条规则：

* **持锁时不等待应用线程。** 任何 vcursor 锁（park、session、post、keyboard、command）都不得在可能等待应用线程的调用期间持有：跨线程的 `SetWindowPos` / `SetWindowPlacement` / `ShowWindow`、`SendMessage` / `SendMessageTimeout`、对排空流程的等待。在锁内取一个快照，释放锁，再行动；跨线程的窗口移动使用 `SWP_ASYNCWINDOWPOS`。唯一的例外是 command 锁，命令可以在等待期间持有它：没有任何应用线程或挂钩会获取它，而 worker 只对它做 try-lock。
* **挂钩从不阻塞。** 应用线程上挂钩中的代码，只获取那些没有线程在可能等待应用线程时持有的锁；否则就 try-lock，并跳过或推迟这项工作。

锁压力测试（`tools\test-contract.ps1`，`park-busy` 一节，使用测试目标的压力窗口）检查这两条：应用线程在停放期间显示一个窗口，忙碌的时间超过一个停放 tick，然后通过 `SendMessage(WM_CLOSE)` 关闭它，与此同时停放 tick、detach 和 attach 都在运行；不会有任何挂起。

## 贡献的许可

vcursor 采用 GPL 第 3 版（`LICENSE`）。发送 pull request，即表示你同意你的贡献按相同条款授权。第三方代码需要 GPL 兼容的许可证，并在 `THIRD-PARTY-NOTICES.md` 中有一个条目。

## Fork

欢迎你按 GPL 对 vcursor 进行 fork。为回馈改动而制作的 fork（pull request 所来自的副本）和未修改的副本可以保留该名称。你作为独立软件向他人转发的修改版，不得自称官方的 vcursor，也不得为自己使用“vcursor”这个名称：请给它另起一个名字（“based on vcursor”是可以的）。这些是 GPL 第 7 节 (c) 和 (e) 之下的附加条款；文本见 `LICENSE`，“The name \"vcursor\"”。
