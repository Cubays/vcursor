[English](guidance.md) | [简体中文](guidance.zh-CN.md) | 繁體中文 | [日本語](guidance.ja.md)

# 指引

## 不要讓你的 agent 使用真正的輸入

只有在 agent 真的使用 vcursor 時，vcursor 才有幫助。一個同時擁有 shell 的 agent，仍然可以用一行指令碼移動你真正的滑鼠或按下真正的按鍵（SendInput、`SetCursorPos`、SendKeys、pyautogui、AutoHotkey、`SetForegroundWindow`……），或呼叫內建的 computer-use 工具。請在你的 AI 用戶端中關上這扇門，而不是在 vcursor 中：

* **不要給 agent computer-use 工具**，凡是 vcursor 所操作的應用程式都不要（在你自己工作的電腦上，則是完全不要）。
* **加上工具呼叫前的 hook。** 多數 agent 用戶端可以在每次工具呼叫之前執行你的指令碼，並以它的結束碼或回答來阻擋該呼叫（請見你的用戶端關於 hook 的文件）。一個有用的 hook：
  * 檢查 shell 和指令碼命令（以及它們所執行的指令碼檔案）中是否有真正輸入的 API 和工具名稱：`SendInput`、`mouse_event`、`keybd_event`、`SetCursorPos`、`SetForegroundWindow`、`SendKeys`、`AppActivate`、`pyautogui`、`pynput`、AutoHotkey 等；
  * 讓讀取和搜尋這些名稱通過（搜尋 vcursor 原始碼的 agent，並不是在你的桌面上打字）；
  * 在完全無法執行時失敗即關閉（缺少 hook 指令碼應該阻擋，而不是放行），並告訴 agent 為什麼被阻擋，讓它改用 vcursor，而不是重試。

  hook 是防範誠實失誤的護欄，不是沙箱：經過混淆的程式碼能通過任何文字比對。請這樣看待它。
* **把規則寫進 agent 的指示中**：`USAGE.md` 開頭就是這些規則；MCP 伺服器也在它自己的說明中重複一次。

## 為你自己的螢幕設定螢幕規則

如果你在自己工作的電腦上執行測試或測試目標，請在你的原則中列出你工作用的那個螢幕：

```json
"monitors": { "keep_off": ["primary"] }
```

或以裝置名稱列出（`"\\\\.\\DISPLAY2"`；`tools\monitor-guard.ps1` 會以 `Get-Monitors` 印出名稱）。這樣測試視窗就會開在其他螢幕上，而測試會在視窗將要蓋住你的螢幕之前停止。如果只有一個螢幕，請省略 `keep_off`：測試需要地方放它們的視窗。`docs/policy.md`，「Monitors」。

## 提高權限的目標

Windows 不允許一般處理程序對以系統管理員身分或更高完整性層級執行的處理程序進行開啟、注入或投遞輸入：`attach` 會失敗並出現 `cannot inject`（結束碼 3），或輸入沒有送達。讓 vcursor 本身提高權限來連到這樣的應用程式，技術上可行，但那樣 agent 就是以你完整的權限在操作一個系統管理員處理程序：請避免這樣做，如果確實需要，請使用只允許那一個程式的原則（`"default": "deny"` 加上一條 `allow` 規則）和 `--require-policy`。

不支援 32 位元的目標（vcursor 只有 64 位元），也不支援在應用程式容器中執行的 UWP／封裝應用程式。

## 防毒軟體與未簽章的二進位檔

vcursor 會把 DLL 注入另一個處理程序，並在其中掛鉤 API 函式，這也是某些惡意程式的做法。發行版的二進位檔沒有程式碼簽章，因此：

* 第一次從下載的 zip 執行 `vcursor.exe` 時，Windows SmartScreen 可能會發出警告。請在解除封鎖之前，用發布的 `.sha256` 檢查這個 zip。
* 防毒軟體或端點防護可能會標記或隔離 `vcursor.dll`，或阻擋注入（此時 `attach` 會失敗並出現 `cannot inject`）。如果你偏好，可以從原始碼建置；只有在你的安全原則允許時，才為 vcursor 資料夾加入排除。在受管理的電腦上，請先詢問管理者。
* 有些應用程式會保護自己不被注入（反作弊、DRM、某些安全軟體）；vcursor 在它們上面無法運作，你也不應該試圖讓它運作。

## 與 agent 共用電腦

* 你一點擊它所操作的應用程式，agent 的工作階段就結束了（`auto-detached`）；再次附加之前，它必須先詢問。
* 要不點擊就取回應用程式，請執行 `vcursor detach --pid <pid>`。
* 畫出來的游標（疊加層）顯示 agent 在哪裡；`attach --name` 和 `--color` 為它加上標示。
* `vcursor status --pid <pid>` 顯示工作階段狀態；DLL 會把記錄寫到 `%TEMP%\vcursor-dll-<pid>.log`。
