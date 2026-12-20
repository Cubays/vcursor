[English](README.md) | 简体中文 | [繁體中文](README.zh-TW.md) | [日本語](README.ja.md)

# vcursor

一次为一个 Windows 应用提供虚拟鼠标光标和虚拟键盘，让 AI agent 可以操作桌面程序，而你同时可以在同一台机器上继续工作。

## 为什么需要 vcursor

内置的“computer use”类控制有两个代价：

* **它很贵。** 每一步都是整个桌面的完整截图，以图片形式发给模型，而且 agent 几乎在每个动作之后都要再看一次。
* **它会接管机器。** 它移动真实的鼠标，在真实的键盘上输入，并把窗口带到最前面。它运行期间你无法使用自己的电脑，你做的任何事都会妨碍它。

vcursor 通过**自己的虚拟光标**操作**一个应用**：

* 真实的光标、真实的键盘和前台窗口始终归你。应用可以位于你其他窗口的后面，你照常工作。
* agent 以低成本观察，文字优先：
  * `windows` 以简短文字列出应用的窗口、虚拟焦点以及已打开的弹出菜单的各项，所以 agent 不用图片就能选中右键菜单中的某一项；
  * 带 `compare` 的 `shot` 是以文字作答的像素差异比较（0 个图像 token）：`unchanged`，或 `changed` 并附上发生变化的区域框，以及打开或关闭的窗口；
  * 先看小范围裁剪（`around_cursor`：400 x 300 像素，约 160 个图像 token；或只看变化的区域），再看整窗图片（1920 x 1080 的窗口按原始大小约 2,800 个图像 token，按默认的一半大小约 700 个）。

  （token 数字是常用的视觉估算，即 宽 x 高 / 750 像素每 token，套用到这些尺寸上；它们也是 `mcp/server.py` 中的工具说明告诉 agent 的数字。）
* 一次 `act` 调用就能执行一整批步骤（点击、按键、输入、等待），并可以用一张小图收尾，所以“做完这些步骤，然后看一眼”只需一次往返。

## 它绝不会做的事

这些都是内置的，没有任何设置可以关闭：

* 它从不移动真实的光标，也从不在桌面上产生真实的输入。
* 它从不夺取前台。如果应用还是抢到了前台（某条没人能挂钩的路径），vcursor 会把前台还回去。
* 当你自己点击进入该应用时，agent 的会话立即结束（`auto-detached`）；在显式的 `attach` 之前不会重新附加。
* 被附加的应用使用它自己的剪贴板；你的剪贴板不受影响。

它可以操作哪些程序，以及测试窗口要避开哪些显示器，由你决定：这就是**目标策略**，一个 JSON 文件（`docs/policy.md`）。必须始终成立的规则请写进你的用户级策略 `%USERPROFILE%\.vcursor\policy.json`：它对你账户下的每个 vcursor 都生效，而通过 `--policy`（或 `VCURSOR_POLICY`，或放在 `vcursor.exe` 旁边）给出的策略只能在它之上增加限制，不能解除任何一条。没有任何策略文件时，vcursor 能打开的每个程序都可以成为目标。

## 内容

```
vcursor.exe               controller CLI, overlay (the drawn cursor) and the MCP server's worker
vcursor.dll               injected into the target: hooks the input-reading APIs, routes the virtual input to the app's windows
vcursor-testtarget.exe    a small Win32 app that logs every input message (for the tests and for trying vcursor out)
mcp/server.py             the MCP server (stdio), a thin layer over vcursor.exe
```

## 要求

* Windows 10 或 11，x64。目标必须是与 vcursor 处于相同完整性级别的 64 位进程（见 `docs/guidance.md` 中的“提升权限的目标”）。
* Python 3.13，以及 `mcp/requirements.txt` 中的软件包（`pip install --user -r mcp/requirements.txt`）。
* 若要构建：Visual Studio 2022 或更高版本（或其 Build Tools），并带有“使用 C++ 的桌面开发”工作负载，以及 CMake（Visual Studio 自带的即可）。

## 安装

**从发布版安装：** 把 `vcursor-<version>-win-x64.zip` 解压到一个你有写入权限的文件夹（vcursor 在 `bin\loaded\` 中为每个构建保留一份 DLL 副本），然后运行 `pip install --user -r mcp\requirements.txt`。目录结构：

```
bin\vcursor.exe, bin\vcursor.dll, bin\vcursor-testtarget.exe
mcp\server.py, mcp\cli.py, mcp\requirements.txt
docs\, examples\, README.md, USAGE.md, LICENSE, THIRD-PARTY-NOTICES.md, CONTRIBUTING.md
```

二进制文件没有代码签名；见 `docs/guidance.md`（杀毒软件）。

**从源码构建：**

```
powershell -NoProfile -ExecutionPolicy Bypass -File build.ps1 [-Config Release] [-Clean]
```

`build.ps1` 使用它所在的开发者命令提示符，或用 `vswhere` 找到 Visual Studio（`VCURSOR_VS` = 要改用的 Visual Studio 文件夹）。输出：`build\vcursor.exe`、`build\vcursor.dll`、`build\vcursor-testtarget.exe`。MinHook 由 `third_party\minhook` 编译。除此文件夹之外不需要别的东西。

**发布用 zip：** `powershell -NoProfile -ExecutionPolicy Bypass -File tools\make-release.ps1 -Out <folder>` 会构建一个干净的 Release，并写出 `vcursor-<version>-win-x64.zip`（上面的目录结构，版本号取自 `VERSION`）及其 `.sha256`。

## 在 AI 客户端中使用（MCP）

vcursor 是基于 stdio 的 MCP server。启动方式为

```
python <vcursor folder>\mcp\server.py [--policy <your policy file>] [--require-policy]
```

按你的 AI 客户端文档所述，在其 MCP 设置中注册这条命令。大多数客户端接受如下常见形式的 JSON 条目（仅为示例；键名和它所在的文件取决于客户端）：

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

`--policy` 指定策略文件（否则取 `VCURSOR_POLICY`，再否则取 `vcursor.exe` 旁边的 `vcursor-policy.json`）；只要用户级文件 `%USERPROFILE%\.vcursor\policy.json` 存在，它同样生效（`docs/policy.md`）。`--require-policy` 让“完全没有策略”这种情况在 server 提供任何工具之前就使其停止；无法读取或解析的策略文件则总是如此。server 在 `mcp\` 旁边的 `build\` 或 `bin\` 中查找 `vcursor.exe`（可用 `VCURSOR_EXE` 覆盖）。工具有：`attach`、`status`、`windows`、`act`、`shot`、`clipboard`、`detach`。agent 如何使用它们：见 `USAGE.md`。把这个文件交给你的 agent，或让它读取 server 自带的说明。

## CLI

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

* **目标。** `--pid`（十进制）、`--target`（由你的策略定义的名称，例如 `notepad` -> `notepad.exe`；见 `docs/policy.md`）或 `--title`（可见窗口标题的子串；多个进程匹配时是错误，并列出它们）三者恰好给一个。哪个程序可以成为目标，由它的映像路径决定，且在所有指称方式之后判断：经由 pid、标题或名称找到一个被拒绝的程序，同样被拒绝（`refused: ...`，附策略给出的原因，退出码 2），映像名称无法读取的进程也一样。策略会在关键处再次应用：在写入进程之前（该进程仍在运行，创建时间与选择时相同，映像仍被允许：在这里发现的拒绝以退出码 3 退出），以及由 DLL 在目标中启动时应用（被拒绝的 DLL 什么也不安装，不打开管道，并自行卸载；退出码 3）。`run` 的每一步都会检查该 pid 仍属于所选进程（创建时间相同），因此在长时间的 `run` 期间被另一个程序复用的 pid 什么也得不到。`vcursor resolve` 输出一个目标解析到的 pid。除 `shot`、`windows`、`status`、`hit`、`calls` 之外的每个命令，在目标尚未附加时都会自行附加（stderr 上有一行 `note:` 说明这一点）；在你使用过该应用之后（`auto-detached`）则不会：此时只有显式的 `attach` 才能恢复。
* **坐标是 shot 像素。** 在 (x, y) 处点击，落在 `shot` 为同一窗口所作图片的像素 (x, y) 上，无论显示器的缩放比例或应用的 DPI 感知方式如何（已在 150 % 和 125 % 的显示器上、应用分别为每显示器感知、系统感知和不感知的情况下测量）。这里的窗口是 `windows` 标为 `MAIN` 的那个（`--hwnd H` 为这一条命令选目标的另一个顶层窗口；已最小化的主窗口仍是 `MAIN`，标为 `iconic`，此时 shot / 点击会提示需要先还原）。`shot` 输出一行：`ok method=wgc size=WxH origin=X,Y [region=x,y,w,h scale=s out=WxH] [cursor=x,y]`（size 和 origin 指整个窗口图片的，origin = DWM 边框左上角的屏幕像素坐标）。`--screen` 改为使用物理屏幕坐标。
* **`shot --region x y w h [--scale n]`**、**`shot --around-cursor [WxH]`**、**`shot --changed [margin]`**：`--region` 和 `--around-cursor`（默认 `400x300`，以虚拟光标为中心，未附加时以窗口中心为中心）按缩放 `n` 裁剪出固定的区域。`--changed [margin]`（默认 24 像素）与上一个基线作差异比较（先等待稳定，遵循 `--tolerance` 和 `--ignore`），并以 1 倍裁剪到所有变化区域的包围框加上边距；如果变化太分散（2 个或更多区域，覆盖窗口的 30 % 以上，但填充率不到 25 %）或太大（超过窗口的 50 %），或是 `no-prev` / `size-mismatch` / `unchanged`，则退回到一半大小的整窗图片（`scale=0.5`），并输出 `changed=fallback(...)`。区域 shot 图片中的像素 p 对应窗口像素 `x + p / n`。
* **`shot --compare prev|<path>`**：纯文字的像素差异比较（除非同时给出 `--out`，否则不生成 PNG）。`prev` 与同一窗口的上一次 shot 比较（不含光标图标；它连同目标可见的顶层窗口一起压缩保存在 `%TEMP%\vcursor-prev\` 中，每个存活的进程最多 8 个窗口；完整的 shot 会替换基线，裁剪的 shot 只修补它所裁剪的部分，所以裁剪之外的变化绝不会被吞掉；第一次调用保存一个基线并回答 `compare=no-prev`）。`<path>` 与磁盘上的一张 PNG 比较（1 倍或 0.5 倍的参考图都能匹配）。每个 `shot --out` 生成的 PNG 都在一个 `tEXt` 块（`vcursor-wins`）中带有目标额外的顶层窗口，所以与它比较时也会报告打开或关闭的窗口（`window+` / `window-`：它们会强制 `compare=changed`）；没有该块的 PNG 会把任何打开着的额外窗口算作变化。回答内容：`compare=unchanged|changed`、区域框（`box=x,y,w,h`，无论缩放或裁剪，都以整窗像素计）、每个区域的统计（`changed_px`、`%`、`mean_diff`、`max_diff`）以及稳定状态：`settle=settled(...)`，或 `settle=timeout(...) still_changing=<boxes|ui-busy>`。等待稳定就是 `wait-idle` 屏障（见下文），`--compare` / `--changed` 默认 1500 毫秒，普通 `shot` 关闭；`--settle 0` 将其关闭。`--ignore x,y,w,h`（可重复）让实时电平表、时钟和插入符不参与稳定判断、比较和 `--changed`。`--tolerance N`（0-255）是允许的每通道差值。`unchanged` 和局部 shot 只用于指导下一步；要判定通过，需要整窗 shot 或与参考图片的比较。
* **`run <file|->`**：每行一条命令（没有 `vcursor`，没有目标：使用给 `run` 的那个目标；`#` 注释；“双引号”用于分组，其中的 `\"` 和 `\\` 为转义）外加 `wait <ms>` 和 `wait-idle`。它在遇到第一个错误时停止，输出 `err step <n> <command>: <reason>`，并释放这一批命令按下的按键和按钮（`; released what the batch had pressed: ...`）。整批命令只用一个进程、一次目标查找。
* **`serve`**（无目标）：MCP server 的长驻 worker。它在 stdin 上读取带帧的请求，并对每个请求的执行方式与 `vcursor <args>` 完全相同（每个请求都会重新选择并检查目标）。server（`mcp/cli.py`，`WorkerPool`）从临时的影子副本运行 worker，所以 `vcursor.exe` 可以随时重新构建（`VCURSOR_BUILD_DIR` 让 `vcursor.dll`、`loaded\` 和覆盖层仍在真实文件夹中），在该进程带着窗口运行期间缓存命名目标的 pid，并在某个 worker 无法启动或不断退出时（或设置了 `VCURSOR_ONESHOT=1` 时）退回到每条命令一个进程。帧格式：`src/exe/main.cpp`，`serve`。
* **`wait-idle [--timeout ms]`**（默认 10 秒；`--quiet ms`，默认 300）：当应用的 UI 线程在 100 毫秒内响应了 `WM_NULL`，DLL 的 `sync` 标记（在它之前投递的所有内容都已被取走）在 100 毫秒内返回，并且窗口的像素 300 毫秒内没有变化时返回。持续变化的窗口（电平表、闪烁的插入符）永远不会稳定：`err wait-idle: timeout ...`。
* **`clipboard get | set <text>`**：被附加的进程有它自己的剪贴板（剪贴板函数已被挂钩，包括 OLE 剪贴板）；每次附加时它都从空开始，你的剪贴板（序列号和内容）不受影响。
* **`windows`** 和 **`popup-menu [--hwnd H] [--screen]`**：文字，没有图片。`windows` 列出目标的顶层窗口，包括 `MAIN`、`visible|hidden|iconic`、类名、屏幕矩形、`zoomed= show=`（应用自己的 `IsZoomed` / `GetWindowPlacement` 的回答）、虚拟前台窗口上的 `VFG`、标题；附加时还有一行 `state= virtual-foreground= virtual-focus= focus-class= focus-text=`；并且只要有原生弹出菜单（`#32768`）打开，就通过 MSAA 读出它的各项（文本、`accel="..."`、`enabled` / `disabled`、`checked`、`submenu`、`offscreen`、`rect=x,y,w,h`，以及以点击坐标表示的点击中心 `at=cx,cy`；已滚出视野的项没有 `at=`）。`popup-menu` 只读取已打开的弹出菜单。
* **可在中途介入的拖动**：`drag` 是一条命令，运行期间什么也插不进去。改用分步的方式构造：`keydown alt`、`down x0 y0`、`move x1 y1 --steps 10`，然后在中间做你需要的事（`key esc`、`keyup alt`、`down --btn r` / `up --btn r`、一次 `shot`），`up`，`keyup alt`。按键会一直按下，直到 `keyup`、`detach` 或空闲释放。由 `keydown` 按住的键会在其他命令期间保持按下：`click --hold`、`drag --hold`、`key shift+x` 和 `type` 只按下并释放尚未按下的键。从一开始就按住的修饰键（`drag --hold alt`，或在 `down` 之前 `keydown alt`）在按下时就是按下状态，与真实键盘一样：在许多应用里，这与拖动过程中才按下的同一个修饰键是不同的手势。
* **标题栏和边框**：最小化 / 最大化 / 关闭按钮的效果与真实点击相同（在同一个按钮上释放）。附加之前确实处于最大化的窗口，会通过它的按钮或双击标题栏被还原，且不激活。点击标题栏或在边框上按下，会以虚拟方式激活（应用收到它的 `SC_MOVE` / `SC_SIZE`）；双击则最大化。从标题栏或边框开始的 `drag`，以及对帮助（?）按钮的点击，会在发送任何东西之前被拒绝并给出原因（系统的移动 / 调整大小和帮助循环读取的是真实鼠标）。
* **`--client`**（或 `VCURSOR_COORDS=client`）：客户区坐标，为旧的测试脚本保留。新脚本和 agent 使用 shot 像素。

退出码：0 成功，1 被目标拒绝 / 未附加，2 用法错误、策略损坏或选择时被策略拒绝，3 无法注入（包括注入时或由目标中的 DLL 发现的拒绝）；原因以一行写在 stderr。每次调用都会启动一个进程并重新连接目标：用 `run` 批量执行步骤。

## 工作原理

* **挂钩**（MinHook 内联，所以 ole32 / comctl32 的调用方也被覆盖）。user32 的输入导出大多只是通向 win32u 的空桩，而 user32 自己的控件直接调用 win32u，所以在某个导出被验证为这样的桩时，挂钩就设在 win32u 函数上（`vcursor calls` 会显示具体情况：“N at win32u [...], M at user32”）；当另一个内联挂钩已经覆盖了该导出时，则改在 user32.dll 的干净映像视图中检查这个桩（“read as shipped past another hook [...]”）。真正的 user32 函数（`GetKeyState`、`GetAsyncKeyState`、`GetForegroundWindow`、`GetFocus`、`GetActiveWindow`、`TranslateMessage`、`CreateWindowEx`）直接在那里挂钩；`DefWindowProc` 挂在 user32 自己的实现上。附加期间，`GetCursorPos GetCursorInfo GetMessagePos GetAsyncKeyState GetKeyState GetKeyboardState GetForegroundWindow GetFocus GetActiveWindow WindowFromPoint TrackMouseEvent` 根据虚拟状态作答（光标位置按调用线程的 DPI 视角给出）；`SetCursorPos ClipCursor SetForegroundWindow SetActiveWindow` 绝不会到达真实桌面，`SetFocus` 只移动虚拟焦点，`ShowWindow` / `SetWindowPos` 会被加上不激活标志；会在真实鼠标或键盘上运行内核循环的系统命令（键盘触发的 `SC_MOVE` / `SC_SIZE`、`SC_NEXTWINDOW`、`SC_CONTEXTHELP`）在 `DefWindowProc` 中被吞掉；应用自己发出的 `SendInput` / `mouse_event` / `keybd_event` 变成虚拟输入，绝不会到达桌面。其他函数（`GetRawInputData SetCapture GetCapture ...`）只做计数：`vcursor calls --pid P [--callers 1]` 显示目标读取了什么以及由哪个模块调用。
* **路由**：鼠标点下的窗口，在目标自己的窗口（锚点窗口、它的从属窗口、原生菜单）中按系统规则查找：先看鼠标捕获，再看 `WM_NCHITTEST`（`HTTRANSPARENT`），被禁用的窗口丢弃输入。客户区消息带有 `MK_*` 标志；非客户区命中会变成 `WM_NC*`。
* **按键**：虚拟按键表为 `GetKeyState` / `GetAsyncKeyState` / `GetKeyboardState` 提供数据；按键消息发往虚拟焦点窗口（前提是它位于虚拟前台顶层窗口之下），否则发往为该窗口记住的焦点，再否则发往窗口本身。
* **覆盖层**：一个分层的、点击穿透的、不激活的窗口，始终紧贴在目标最上层窗口的上方，目标最小化时隐藏。它存在于 `vcursor.exe _overlay` 进程中（由 `attach` 启动），目标被分离时退出。
* **谁拥有该应用**：被附加的进程属于 agent；要自己使用它，点击进入它（会话结束）或运行 `vcursor detach --pid P`。会话是一个原子字 `{state, reason, generation}`；`status` 会显示它：

  | 状态 | 含义 |
  |---|---|
  | `detached`（reason 为 `cmd` / `idle`） | 直通；命令被拒绝，并返回 `detached` / `idle-released` |
  | `attached` | agent 在操作；挂钩根据虚拟状态作答 |
  | `contested` | 仍是虚拟的，但应用不断夺取真实前台（3 秒内归还超过 25 次）：命令被拒绝 |
  | `draining` | 正在释放输入（按钮抬起，按键按相反顺序抬起，`WM_MOUSELEAVE`、`WM_KILLFOCUS`、`WM_CANCELMODE`） |
  | `auto-detached`（reason 为 `human`） | 有人使用了该应用；当它拥有真实前台，或真实输入不足 30 秒前发生时，attach 被拒绝 |

  每条输入消息都经过一个检查 generation 的闸门；当会话离开 `attached` 时，正在运行的命令在一步之内中止；`detach`、空闲超时（`--idle`，默认 600 秒）和自动分离都以同一个排空流程收尾。排空流程能看到应用线程通过该线程的 `WH_GETMESSAGE` 过滤器取走的内容，所以它在失败时是关闭的：只要应用有一个 GUI 线程没有过滤器，`attach` 就被拒绝，丢失过滤器的线程会结束会话。真实前台由 WinEvent 监视；当它在附加期间仍变成应用的某个窗口时，会交还给此前拥有它的窗口（否则交给最上层的合格窗口，再否则交给 shell），并读回结果。有人点击进入该应用（在前台事件时有真实的按钮按下，应用线程取走了真实的按钮按下消息，Alt+Tab，Win 键，切换前不久点击了任务栏或任务栏缩略图）会使它自动分离（`reason=human`）。应用处于虚拟状态时到达它的真实鼠标和按键消息会被丢弃。DLL 从不卸载，所以中途死掉的控制器或覆盖层只会留下一个空闲的目标，它自己完成排空。
* **虚拟最大化**：附加期间，最大化请求会让窗口在不激活的情况下调整为其显示器的工作区大小；`IsZoomed` / `GetWindowPlacement` 回答“已最大化”；分离时窗口恢复到它此前的矩形。
* **停放**（`attach --experimental-park`，实验性，默认关闭；见下文）：附加期间把应用的窗口移出所有显示器，分离时移回。

## 已知问题（停放）

停放（`attach --experimental-park`）是实验性的，默认关闭：单独的 `attach --park` 会被 CLI 和 DLL 拒绝。已知问题，尚未修复：

* 异步停放移动只有在窗口的线程处理消息时才会生效；`detach` 只恢复已经到达的窗口，所以仍在繁忙线程上排队的移动（应用正在加载文档）会在之后才落地，使该窗口留在屏幕之外。
* 应用在停放期间最小化的窗口会保留其停放的还原位置；从任务栏还原它会把它放到屏幕之外。
* 线程繁忙时，同一个移动在每个 tick 都被重新排队；过期的排队移动可能覆盖应用自己稍后的移动。
* 在 800 毫秒内没有切换窗口的任务栏点击（托盘、时钟、开始、搜索），或 600 毫秒内单独的 Win 键，加上应用自己的激活，可能被当作有人操作；worker 在排空期间暂停，所以有人快速的切换可能被漏掉并被收回。
* 应用在取消停放和最终状态变化之间最大化窗口，可能把停放的矩形记录为它的正常矩形。
* 在停放期间退出的应用，或自己处理 `WM_CLOSE`（不经过 `DefWindowProc`）的应用，可能保存停放的位置：请先分离。
* 按每个显示器的 DPI 自行布局的应用，在停放位置的 DPI 不同时，分离时可能无法取回它精确的最大化矩形（在一个主窗口为最大化的大型应用上偶尔见到）。

## 已知问题（shot / compare）

* 当原生弹出菜单运行在与虚拟焦点不同的 GUI 线程上（插件编辑器线程）时，`key enter` / `key esc` 之后不等待就立即 `type`，可能把按键抬起或最初的几个字符送给菜单的所有者。
* 两个相互独立的 CLI 进程或两个 MCP server 同时对同一窗口的基线作比较时，以最后写入者为准（一个 server 会对每个目标串行化自己的调用）。
* `window+` / `window-` 只涵盖目标进程的可见、未最小化、未被遮蔽（cloaked）的顶层窗口：另一个进程的窗口（进程外的插件宿主）或以最小化状态打开的窗口不会列出，工具提示也可能成为噪声。
* 等待稳定是等待已投递的输入被处理，并且画面安静 300 毫秒；由定时器或 worker 线程稍后才打开的窗口会被报告为 `unchanged`。如果屏障超时（`ui-busy`），请同时读取 `settle=` 字段。
* 保存在参考 PNG 中的窗口列表按句柄匹配窗口：在目标重启之前保存的参考图会报告 `windows=+N/-N`。
* 普通的 `shot --out` 也会列出目标的窗口并写入一个基线；`--changed` 退回时会用 0.5 覆盖显式给出的 `--scale`（输出行会说明）。

## 已知限制

* **菜单栏**：原生弹出菜单可以用虚拟鼠标操作（`#32768` 菜单打开期间，DLL 按菜单循环期望的方式投递鼠标消息）。菜单*栏*不能通过点击、Alt 或 F10 打开：它的内核循环只对线程的活动窗口运行，而附加从不激活应用。请使用 `menu "File>Save"`，它在窗口的菜单中找到该项并投递它的 `WM_COMMAND`。
* 通过标题栏或边框移动或调整大小（真实鼠标上的内核循环）无法做到；系统菜单不能从窗口图标打开。非客户区滚动条可用。
* Raw Input / DirectInput 的读取方看不到虚拟输入。32 位、提升权限的（来自未提升权限的 vcursor）和 UWP 目标不在支持范围内。
* **剪贴板**：分离时，应用私有的剪贴板所有者会被告知它的数据已经消失，它在附加期间添加的格式监听器会被真正注册。附加期间 `SetClipboardData` 绝不会到达真实的剪贴板，所以应用在附加之前设置的延迟渲染，在附加期间不会被渲染。`clipboard get` 对每种格式最多等待 3 秒。
* **`WM_ACTIVATEAPP`**：`attach` 向应用的主 GUI 线程投递 `WM_ACTIVATEAPP(TRUE)`（附加期间每次出现真实的 `FALSE` 之后再投递一次），这样应用在没有真实前台的情况下，也能在模态文件对话框期间保持“活动”状态；分离时，如果应用没有真实前台，则投递 `FALSE`。因此重新附加会循环 `FALSE` -> `TRUE`，在某些应用里这会关闭已打开的工具提示和弹出窗口。
* **GPU 绘制的子窗口**（例如音频应用中的某些插件编辑器，`WS_EX_NOREDIRECTIONBITMAP`）：在窗口被调整过一次大小（16 像素再改回来）之前，该区域的图片可能是空白；点击仍能到达。
* 应用内部的**拖放**（OLE）可用：它自己的 `DoDragDrop` 循环针对虚拟光标运行。进程之间则不行。
* **文本输入**：`type` 发送 `WM_CHAR`（中文、代理对和 ASCII 都能原样送达）；它不是 IME 组合输入。它一次发送一个字符，并在每个字符之前检查虚拟焦点是不是文本字段（类名为 `Edit` / `RichEdit*`，或拥有其线程插入符的窗口）且没有打开的弹出菜单；否则是 `type refused` / `type stopped (k of n characters typed)`。`--any-focus`（MCP：`type-raw`）一次发送全部内容，不做检查。
* **哪个窗口是 MAIN**：可见的、无所有者的、带标题栏且有菜单栏的窗口，其面积至少为此类窗口中最大者的四分之一；然后是标题包含 exe 名称中某个 4 个以上字母的单词的窗口；然后是最大的窗口（`src/common/mainwin.h`）。`--hwnd` 可覆盖它。
* **DPI**：光标和消息位置 API 以调用线程的视角作答，由系统报告的显示器矩形和 DPI 计算得出。shot 像素坐标已在 150 % 和 125 % 的显示器上（在标记中心点击，到达位置误差在 2 像素内）以及对不感知 DPI 的窗口测量过；100 % 的显示器未测量。
* 无法被挂钩的内核激活仍可能在几毫秒内改变真实前台；守卫会把它还回去（`status` 中的 `fg-restored`），在那个窗口内到达的真实按键会被丢弃。

## 测试

所有测试都在 `vcursor-testtarget.exe` 上运行；没有一个会产生真实输入。它们用 `tools\monitor-guard.ps1` 放置测试窗口，该脚本让窗口避开你的策略在 `monitors.keep_off` 中列出的显示器（`docs/policy.md`），并在某个窗口将要碰到其中一个之前停止测试（退出码 4）。

* `build\vcursor.exe _selftest policy` 和 `_selftest typeguard`：纯函数表。
* `python mcp\test_steps.py`：MCP server 的步骤解析器和适配器，不启动 exe。
* `python mcp\test_client.py --out <dir>`：通过 MCP stdio 客户端端到端测试 MCP server，使用它自己写出的测试策略。
* `tools\test-generic.ps1 -Out <dir>`：整套测试，在每个阶段前后都对真实光标 / 前台拍快照（`tools\realstate.ps1`），并带有事件驱动的前台监视器（`tools\fgwatch.ps1`）。
* `tools\test-batch2.ps1 -Out <dir> [-Only targets,policy,...]`：目标选择和策略（`targets`、`policy`、`inject-check` 各节）、剪贴板、繁忙线程、DPI、shot 和比较、`run`、`wait-idle`、标题栏和边框、保持打开的拖动。
* `tools\test-contract.ps1 -Out <dir> [-Only abort,fg-guard,...]`：在以 `VCURSOR_TEST=1` 启动的目标上测试会话不变式（此时 DLL 接受测试命令，为守卫伪造真实桌面）。
* `tools\test-maximize.ps1`、`tools\test-activation.ps1`、`tools\test-syscommand.ps1`、`tools\menubar-probe.ps1`、`tools\test-park.ps1`、`tools\check-no-clip-posts.ps1 [-SelfTest]`（没有脚本向 vcursor 之外的应用投递剪贴板命令）、`tools\overlay-check.ps1 -TargetPid P`（检查运行中的覆盖层）。
* `tools\test-decoy.ps1 -Out <dir>` 会把**真实**前台改变约 20 秒（它检查守卫是否把前台还回去）：请在你不工作的时候自己运行。

结果写入 `<dir>\results.txt`（PASS / FAIL / INFO）；退出码是 FAIL 的数量。

## 许可证、名称、贡献

GPL 第 3 版（`LICENSE`）。MinHook 保留它自己的许可证（`THIRD-PARTY-NOTICES.md`）。关于名称的附加条款（GPL 第 7 节 (c) 和 (e)，见 `LICENSE`）：你向他人转发的修改版不得自称官方的 vcursor，也不得为自己使用“vcursor”这个名称；未修改的副本和为回馈改动而制作的 fork 可以保留该名称。贡献：`CONTRIBUTING.md`。
