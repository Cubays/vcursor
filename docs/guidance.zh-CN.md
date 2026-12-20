[English](guidance.md) | 简体中文 | [繁體中文](guidance.zh-TW.md) | [日本語](guidance.ja.md)

# 指南

## 让你的 agent 远离真实输入

只有 agent 真的使用 vcursor，它才有用。一个同时拥有 shell 的 agent，仍然可以用一行脚本移动你的真实鼠标或按下真实按键（SendInput、`SetCursorPos`、SendKeys、pyautogui、AutoHotkey、`SetForegroundWindow` 等），或者调用内置的 computer-use 工具。请在你的 AI 客户端里堵上这扇门，而不是在 vcursor 里：

* **不要给 agent computer-use 工具**，用于 vcursor 所操作的那些应用（在你自己工作的机器上，则完全不要给）。
* **添加 pre-tool hook。** 大多数 agent 客户端可以在每次工具调用之前运行你的脚本，并根据它的退出码或回答阻止这次调用（见你的客户端关于 hook 的文档）。一个有用的 hook：
  * 检查 shell 和脚本命令（以及它们所运行的脚本文件）里有没有真实输入 API 和工具的名称：`SendInput`、`mouse_event`、`keybd_event`、`SetCursorPos`、`SetForegroundWindow`、`SendKeys`、`AppActivate`、`pyautogui`、`pynput`、AutoHotkey 等；
  * 放行对这些名称的读取和搜索（一个 grep vcursor 源码的 agent 并不是在你的桌面上打字）；
  * 在完全无法运行时失败即关闭（缺少 hook 脚本应当阻止，而不是放行），并告诉 agent 阻止的原因，使它改用 vcursor 而不是重试。

  hook 是防范无心之失的护栏，不是沙箱：经过混淆的代码能绕过任何文本匹配器。请照此看待它。
* **把规则写进 agent 的指令里**：`USAGE.md` 以这些规则开头；MCP server 会在它自己的说明中重复它们。

## 针对你自己屏幕的显示器规则

如果你在自己工作的机器上运行测试或测试目标，请在策略中列出你工作用的屏幕：

```json
"monitors": { "keep_off": ["primary"] }
```

或使用设备名（`"\\\\.\\DISPLAY2"`；`tools\monitor-guard.ps1` 用 `Get-Monitors` 输出这些名称）。这样测试窗口会在其他显示器上打开，并且测试会在某个窗口将要盖住你的屏幕之前停止。如果只有一台显示器，就不要写 `keep_off`：测试需要地方放它们的窗口。`docs/policy.md`，“Monitors”。

## 提升权限的目标

Windows 不允许普通进程打开、注入或向以提升权限（以管理员身份）或更高完整性级别运行的进程发送输入：`attach` 会以 `cannot inject`（退出码 3）失败，或者输入不会送达。让 vcursor 本身以提升权限运行来操作这样的应用，在技术上可行，但这样 agent 就是以你的完整权限在操作一个管理员进程：请避免这样做，如果确实需要，请使用只允许那一个程序的策略（`"default": "deny"` 加上一条 `allow` 规则）和 `--require-policy`。

不支持 32 位目标（vcursor 只有 64 位），也不支持运行在应用容器中的 UWP / 打包应用。

## 杀毒软件和未签名的二进制文件

vcursor 把 DLL 注入另一个进程并在其中挂钩 API 函数，一些恶意软件也这样做。发布的二进制文件没有代码签名，所以：

* 你第一次运行下载的 zip 里的 `vcursor.exe` 时，Windows SmartScreen 可能会发出警告。请在解除阻止之前，对照已发布的 `.sha256` 检查 zip。
* 杀毒软件或终端防护可能会标记或隔离 `vcursor.dll`，或阻止注入（此时 `attach` 会以 `cannot inject` 失败）。如果你愿意，可以从源码构建；只有在你的安全策略允许时，才为 vcursor 文件夹添加排除项。在受管理的机器上，请先询问管理它的人。
* 有些应用会保护自己不被注入（反作弊、DRM、某些安全软件）；vcursor 对它们不起作用，你也不应该试图让它起作用。

## 与 agent 共用机器

* 你点击进入 agent 所操作的应用的那一刻，agent 的会话就结束了（`auto-detached`）；它必须先询问，才能再次附加。
* 要不点击就拿回应用，请运行 `vcursor detach --pid <pid>`。
* 绘制出来的光标（覆盖层）显示 agent 所在的位置；`attach --name` 和 `--color` 为它加标签。
* `vcursor status --pid <pid>` 显示会话状态；DLL 把日志写到 `%TEMP%\vcursor-dll-<pid>.log`。
