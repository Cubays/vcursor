[English](README.md) | [简体中文](README.zh-CN.md) | 繁體中文 | [日本語](README.ja.md)

# vcursor

一次針對一個 Windows 應用程式的虛擬滑鼠游標和鍵盤，讓 AI agent 可以操作桌面程式，而你可以在同一台電腦上繼續工作。

## 為什麼需要 vcursor

內建的「computer use」類控制方式有兩個代價：

* **成本高。** 每一步都是整個桌面的完整螢幕截圖，以圖片形式傳給模型，而且 agent 幾乎在每個動作之後都會再看一次。
* **會接管整台電腦。** 它會移動真正的滑鼠、用真正的鍵盤輸入、把視窗帶到最前面。它執行時你就不能使用電腦，你做的任何事也都會妨礙它。

vcursor 透過**自己的虛擬游標**操作**一個應用程式**：

* 真正的游標、真正的鍵盤和前景視窗仍然屬於你。應用程式可以放在你其他視窗的後面，你照常工作。
* agent 以低成本觀察，先看文字：
  * `windows` 以簡短文字列出應用程式的視窗、虛擬焦點，以及已開啟的彈出選單中的項目，因此 agent 不需要圖片就能選中右鍵選單中的項目；
  * 帶 `compare` 的 `shot` 是以文字回答的像素差異比對（0 個圖片 token）：回答 `unchanged`，或 `changed` 並附上變動的方框，以及開啟或關閉的視窗；
  * 先看小範圍裁切圖（`around_cursor`：400 x 300 像素，約 160 個圖片 token；或只含變動區域），再看整個視窗的圖片（1920 x 1080 的視窗，原尺寸約 2,800 個圖片 token，預設的一半尺寸約 700 個）。

  （token 數字是常見的視覺估算法，寬 x 高 / 每個 token 750 像素，套用在上述尺寸上；這些數字就是 `mcp/server.py` 中的工具說明提供給 agent 的數字。）
* 一次 `act` 呼叫可以執行一整批步驟（點擊、按鍵、輸入、等待），並能以一張小圖結尾，因此「做完這些步驟，再看一眼」只需一次往返。

## 它絕不會做的事

這些是內建的，沒有任何設定可以關閉：

* 絕不移動真正的游標，絕不在桌面上產生真正的輸入。
* 絕不取得前景。如果應用程式還是搶走了前景（某條沒人能掛鉤的路徑），vcursor 會把前景還回去。
* 當你自己點擊應用程式時，agent 的工作階段會立刻結束（`auto-detached`）；除非明確執行 `attach`，否則不會重新附加。
* 被附加的應用程式有它自己的剪貼簿；你的剪貼簿不受影響。

可以操作哪些程式，以及測試視窗要避開哪些螢幕，由你決定：**目標原則**，一個 JSON 檔案（`docs/policy.md`）。必須始終成立的規則，請放進你的使用者專屬原則 `%USERPROFILE%\.vcursor\policy.json`：它適用於你帳號下的每一個 vcursor，而以 `--policy`（或 `VCURSOR_POLICY`，或放在 `vcursor.exe` 旁）指定的原則，只能在它之上再增加限制，不能解除任何一項。沒有任何原則檔案時，vcursor 能開啟的每個程式都可以成為目標。

## 內容物

```
vcursor.exe               控制器 CLI、疊加層（畫出來的游標）以及 MCP 伺服器的 worker
vcursor.dll               注入目標：掛鉤讀取輸入的 API，把虛擬輸入導向應用程式的視窗
vcursor-testtarget.exe    一個小型 Win32 應用程式，記錄每一則輸入訊息（供測試使用，也可用來試用 vcursor）
mcp/server.py             MCP 伺服器（stdio），vcursor.exe 之上的一層薄薄的封裝
```

## 系統需求

* Windows 10 或 11，x64。目標必須是 64 位元處理程序，且與 vcursor 的完整性層級相同（見 `docs/guidance.md`，提高權限的目標）。
* Python 3.13，以及 `mcp/requirements.txt` 中的套件（`pip install --user -r mcp/requirements.txt`）。
* 若要建置：Visual Studio 2022 或更新版本（或其 Build Tools），並安裝「使用 C++ 的桌面開發」工作負載，以及 CMake（Visual Studio 隨附的即可）。

## 安裝

**從發行版安裝：** 把 `vcursor-<version>-win-x64.zip` 解壓縮到你可以寫入的資料夾（vcursor 在 `bin\loaded\` 中為每個組建保留一份 DLL 副本），再執行 `pip install --user -r mcp\requirements.txt`。目錄結構：

```
bin\vcursor.exe, bin\vcursor.dll, bin\vcursor-testtarget.exe
mcp\server.py, mcp\cli.py, mcp\requirements.txt
docs\, examples\, README.md, USAGE.md, LICENSE, THIRD-PARTY-NOTICES.md, CONTRIBUTING.md
```

二進位檔沒有程式碼簽章；見 `docs/guidance.md`（防毒軟體）。

**從原始碼安裝：**

```
powershell -NoProfile -ExecutionPolicy Bypass -File build.ps1 [-Config Release] [-Clean]
```

`build.ps1` 使用它所在的開發人員命令提示字元，或以 `vswhere` 找到 Visual Studio（`VCURSOR_VS` = 改用的 Visual Studio 資料夾）。輸出：`build\vcursor.exe`、`build\vcursor.dll`、`build\vcursor-testtarget.exe`。MinHook 從 `third_party\minhook` 編譯。不需要這個資料夾以外的任何東西。

**發行版 zip：** `powershell -NoProfile -ExecutionPolicy Bypass -File tools\make-release.ps1 -Out <folder>` 會建置乾淨的 Release，並寫出 `vcursor-<version>-win-x64.zip`（上述目錄結構，版本取自 `VERSION`）和它的 `.sha256`。

## 從 AI 用戶端使用（MCP）

vcursor 是一個透過 stdio 的 MCP 伺服器。啟動方式為

```
python <vcursor folder>\mcp\server.py [--policy <your policy file>] [--require-policy]
```

請依你的 AI 用戶端文件所述，把這條命令登錄到用戶端的 MCP 設定中。多數用戶端接受下列這種常見形式的 JSON 項目（僅為範例；鍵名以及它要放進的檔案取決於用戶端）：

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

`--policy` 指定原則檔案（否則用 `VCURSOR_POLICY`，再否則用 `vcursor.exe` 旁的 `vcursor-policy.json`）；只要存在，使用者專屬檔案 `%USERPROFILE%\.vcursor\policy.json` 也一併生效（`docs/policy.md`）。`--require-policy` 讓「完全沒有原則」時，伺服器在提供任何工具之前就停止；原則檔案無法讀取或解析時，則一律停止。伺服器會在 `mcp\` 旁的 `build\` 或 `bin\` 中尋找 `vcursor.exe`（`VCURSOR_EXE` 可覆寫）。工具有：`attach`、`status`、`windows`、`act`、`shot`、`clipboard`、`detach`。agent 如何使用它們：`USAGE.md`。把該檔案交給你的 agent，或讓它讀取伺服器自己的說明。

## CLI

```
vcursor <command> (--pid P | --target <name> | --title <substring of the window title>) [options]

attach [--name agent] [--color rrggbb] [--no-overlay] [--hwnd H] [--idle sec] [--handback] [--experimental-park]   注入、啟動疊加層
click|dblclick|rclick|move x y            座標 = 同一個視窗的 `shot` 圖片的像素；move [--steps n]（分 n 步，如同拖曳）
drag x0 y0 x1 y1 [--steps n] [--hold alt,ctrl] [--press-mid alt]       wheel x y 120 [--count n] [--hold ctrl] [--h]
key ctrl+z | type "text" [--any-focus] | menu "File>Save"   （依文字找原生功能表列項目） | down|up [x y] [--btn r]   （跨命令按住一個按鍵）
keydown alt | keyup alt                   跨命令按住／放開一個按鍵（status: keys=alt）
shot [--out f.png] [--region x y w h | --around-cursor [WxH] | --changed [margin]] [--scale n] [--no-cursor] [--compare prev|<path>] [--tolerance N] [--settle [ms]] [--ignore x,y,w,h ...]
windows | popup-menu [--hwnd H] [--screen]      status | calls | hit x y
wait <ms> | wait-idle [--timeout ms] | clipboard get | clipboard set <text> | run <file|->
detach            恢復直通（DLL 留在目標中、閒置：絕不卸載），疊加層消失

vcursor policy                       目前生效的是哪個原則、它的目標名稱和螢幕規則
vcursor policy test <image path>...  原則對每個程式路徑的判定（allow | deny、所依規則與原因）
每個命令的選項：--policy <file>、--require-policy（見 docs/policy.md）
```

* **目標。** 以下三者擇一：`--pid`（十進位）、`--target`（你的原則定義的名稱，例如 `notepad` -> `notepad.exe`；見 `docs/policy.md`）或 `--title`（可見視窗標題的子字串；若有多個處理程序符合，則是錯誤並列出它們）。哪個程式可以成為目標，取決於它的映像路徑，在每一種指稱它的方式之後才判定：pid、標題或名稱若導向被拒絕的程式，就會被拒絕（`refused: ...` 並附上原則給的理由，結束碼 2），映像名稱無法讀取的處理程序同樣被拒絕。原則在關鍵之處會再次套用：寫入處理程序之前（仍在執行、建立時間與選擇時相同、映像仍被允許：在此發現的拒絕以結束碼 3 結束），以及由 DLL 在目標中啟動時（被拒絕的 DLL 不安裝任何東西、不開啟管道，並自行卸載；結束碼 3）。`run` 的每一步都會檢查 pid 仍屬於所選的處理程序（建立時間相同），因此在長時間的 `run` 期間被別的程式重用的 pid 什麼也得不到。`vcursor resolve` 會印出目標解析出的 pid。除了 `shot`、`windows`、`status`、`hit`、`calls` 之外，每個命令在目標尚未附加時都會自動附加（stderr 上有一行 `note:` 說明這一點）；在你用過該應用程式之後（`auto-detached`）就不會：此時只有明確執行 `attach` 才能恢復。
* **座標就是 shot 的像素。** 在 (x, y) 的點擊，會落在 `shot` 對同一個視窗所產生圖片的像素 (x, y) 上，無論螢幕的縮放比例或應用程式的 DPI 感知方式為何（已在 150 % 和 125 % 的螢幕上，以每螢幕感知、系統感知和不感知的應用程式量測過）。視窗是 `windows` 標為 `MAIN` 的那一個（`--hwnd H` 為該次命令挑選目標的另一個頂層視窗；已最小化的主視窗仍是 `MAIN`，標為 `iconic`，而 shot／點擊會說明需要先還原）。`shot` 印出一行：`ok method=wgc size=WxH origin=X,Y [region=x,y,w,h scale=s out=WxH] [cursor=x,y]`（size 和 origin 是整個視窗圖片的，origin = DWM 框架的左上角，以螢幕像素計）。`--screen` 改用實體螢幕座標。
* **`shot --region x y w h [--scale n]`**、**`shot --around-cursor [WxH]`**、**`shot --changed [margin]`**：`--region` 和 `--around-cursor`（預設 `400x300`，以虛擬游標為中心，未附加時以視窗中心為中心）以縮放比例 `n` 裁切成固定大小的方框。`--changed [margin]`（預設 24 px）與前一個基準比對（先穩定，並遵守 `--tolerance` 和 `--ignore`），以 1 倍裁切成所有變動區域的外框加上邊距；如果變動太分散（2 個以上的區域超過視窗的 30 %，但填滿率低於 25 %）或太大（超過視窗的 50 %），或遇到 `no-prev` / `size-mismatch` / `unchanged`，就退回到一半尺寸的整個視窗（`scale=0.5`）並說出 `changed=fallback(...)`。區域圖片的像素 p 就是視窗像素 `x + p / n`。
* **`shot --compare prev|<path>`**：純文字的像素差異比對（除非同時給了 `--out`，否則不產生 PNG）。`prev` 與同一個視窗的前一張 shot 比對（不含游標圖示；以壓縮形式存放在 `%TEMP%\vcursor-prev\`，並附上目標的可見頂層視窗，每個執行中的處理程序最多 8 個視窗；完整的 shot 會取代基準，裁切的 shot 只修補它裁切到的部分，因此裁切之外的變動絕不會被吞掉；第一次呼叫會儲存基準並回答 `compare=no-prev`）。`<path>` 與磁碟上的 PNG 比對（1 倍或 0.5 倍的參考圖都能對上）。每個 `shot --out` 的 PNG 都在 `tEXt` 區塊（`vcursor-wins`）中帶著目標的額外頂層視窗，因此與它比對時，也會回報開啟或關閉的視窗（`window+` / `window-`：它們會強制 `compare=changed`）；沒有該區塊的 PNG，會把任何開啟中的額外視窗算作變動。回答包括：`compare=unchanged|changed`、方框（`box=x,y,w,h`，以整個視窗的像素表示，不論縮放比例或裁切）、各區域的統計（`changed_px`、`%`、`mean_diff`、`max_diff`）以及穩定狀態：`settle=settled(...)`，或 `settle=timeout(...) still_changing=<boxes|ui-busy>`。穩定就是 `wait-idle` 的屏障（見下），`--compare` / `--changed` 預設 1500 ms，一般的 `shot` 為關閉；`--settle 0` 可關閉它。`--ignore x,y,w,h`（可重複）讓即時的音量表、時鐘和插入點不參與穩定、比對和 `--changed`。`--tolerance N`（0-255）是允許的每個色彩通道的差異。`unchanged` 和部分的 shot 只用來引導下一步；要判定通過，需要整個視窗的 shot，或與參考圖片的比對。
* **`run <file|->`**：每行一個命令（不寫 `vcursor`，也不寫目標：使用給 `run` 的那個目標；`#` 為註解；「雙引號」用於分組，其中的 `\"` 和 `\\` 為跳脫）外加 `wait <ms>` 和 `wait-idle`。遇到第一個錯誤就停止，並輸出 `err step <n> <command>: <reason>`，同時放開這一批所按下的按鍵和按鈕（`; released what the batch had pressed: ...`）。整批只有一個處理程序和一次目標查詢。
* **`serve`**（無目標）：MCP 伺服器長駐的 worker。它從 stdin 讀取有框架的請求，並完全按照 `vcursor <args>` 的方式執行每一個（每個請求都會重新選擇並檢查目標）。伺服器（`mcp/cli.py`，`WorkerPool`）從暫存的影子副本執行 worker，因此重新建置時 `vcursor.exe` 仍是自由的（`VCURSOR_BUILD_DIR` 讓 `vcursor.dll`、`loaded\` 和疊加層留在真正的資料夾），在具名目標的處理程序仍帶著視窗執行期間快取它的 pid，並在 worker 無法啟動或一直當掉時（或 `VCURSOR_ONESHOT=1`）退回為每個命令一個處理程序。框架格式：`src/exe/main.cpp`，`serve`。
* **`wait-idle [--timeout ms]`**（預設 10 秒；`--quiet ms`，預設 300）：當應用程式的 UI 執行緒在 100 ms 內回應 `WM_NULL`、DLL 的 `sync` 標記（在它之前投遞的一切都已被取走）在 100 ms 內回來，且視窗的像素 300 ms 內沒有變動時返回。一直在變動的視窗（音量表、閃爍的插入點）永遠不會穩定：`err wait-idle: timeout ...`。
* **`clipboard get | set <text>`**：被附加的處理程序有它自己的剪貼簿（剪貼簿函式已被掛鉤，包括 OLE 剪貼簿）；每次附加時它都從空的開始，而你的剪貼簿（序號和內容）不受影響。
* **`windows`** 和 **`popup-menu [--hwnd H] [--screen]`**：文字，沒有圖片。`windows` 列出目標的頂層視窗，包括 `MAIN`、`visible|hidden|iconic`、類別、螢幕矩形、`zoomed= show=`（應用程式自己的 `IsZoomed` / `GetWindowPlacement` 的回答）、虛擬前景上的 `VFG`、標題；已附加時還有一行 `state= virtual-foreground= virtual-focus= focus-class= focus-text=`；而每當有原生彈出選單（`#32768`）開啟時，會透過 MSAA 讀出它的項目（文字、`accel="..."`、`enabled` / `disabled`、`checked`、`submenu`、`offscreen`、`rect=x,y,w,h`，以及以點擊座標表示的點擊中心 `at=cx,cy`；捲出可視範圍的項目沒有 `at=`）。`popup-menu` 只讀取開啟中的彈出選單。
* **可以在中途介入的拖曳**：`drag` 是一個命令，執行期間什麼都插不進去。改用分步方式組合：`keydown alt`、`down x0 y0`、`move x1 y1 --steps 10`，然後在中間做你需要的事（`key esc`、`keyup alt`、`down --btn r` / `up --btn r`、一次 `shot`），`up`，`keyup alt`。按鍵會一直按著，直到 `keyup`、`detach` 或閒置釋放。以 `keydown` 按住的按鍵，在其他命令之間仍然按著：`click --hold`、`drag --hold`、`key shift+x` 和 `type` 只會按下並放開尚未按下的按鍵。從一開始就按住的修飾鍵（`drag --hold alt`，或在 `down` 之前 `keydown alt`）在按下時就已按著，就像真正的鍵盤一樣：在許多應用程式中，這與在拖曳過程中才按下同一個修飾鍵是不同的手勢。
* **標題列和邊框**：最小化／最大化／關閉按鈕如同真正的點擊（在同一個按鈕上放開）。附加之前確實已最大化的視窗，會由它的按鈕或對標題列的按兩下，不經啟動而還原。點擊標題列或按下邊框會以虛擬方式啟動（應用程式收到它的 `SC_MOVE` / `SC_SIZE`）；按兩下會最大化。從標題列或邊框開始的 `drag`，以及對說明（?）按鈕的點擊，會在送出任何東西之前被拒絕並說明原因（系統的移動／調整大小與說明迴圈會讀取真正的滑鼠）。
* **`--client`**（或 `VCURSOR_COORDS=client`）：用戶端區域座標，為舊的測試指令碼保留。新的指令碼和 agent 使用 shot 像素。

結束碼 0 為成功，1 為被目標拒絕／未附加，2 為用法錯誤、原則損壞或在選擇時被原則拒絕，3 為無法注入（包括在注入時或由目標中的 DLL 發現的拒絕）；stderr 上有一行原因。每次呼叫都會啟動一個處理程序並重新連線到目標：請用 `run` 批次執行步驟。

## 運作方式

* **掛鉤**（MinHook inline，因此 ole32 / comctl32 的呼叫端也涵蓋在內）。user32 的輸入匯出函式大多只是通往 win32u 的空殼，而 user32 自己的控制項直接呼叫 win32u，因此，凡是經驗證確實是這種空殼的匯出函式，掛鉤就放在 win32u 的函式上（`vcursor calls` 會顯示是哪些：「N at win32u [...], M at user32」）；當另一個 inline 掛鉤已經涵蓋該匯出函式時，則改在 user32.dll 乾淨的映像檢視中檢查這個空殼（「read as shipped past another hook [...]」）。真正的 user32 函式（`GetKeyState`、`GetAsyncKeyState`、`GetForegroundWindow`、`GetFocus`、`GetActiveWindow`、`TranslateMessage`、`CreateWindowEx`）就掛在那裡；`DefWindowProc` 掛在 user32 自己的實作上。附加期間，`GetCursorPos GetCursorInfo GetMessagePos GetAsyncKeyState GetKeyState GetKeyboardState GetForegroundWindow GetFocus GetActiveWindow WindowFromPoint TrackMouseEvent` 從虛擬狀態回答（游標位置以呼叫執行緒的 DPI 檢視表示）；`SetCursorPos ClipCursor SetForegroundWindow SetActiveWindow` 絕不會到達真正的桌面，`SetFocus` 只移動虛擬焦點，`ShowWindow` / `SetWindowPos` 會被加上不啟動旗標；那些會對真正的滑鼠或鍵盤執行核心迴圈的系統命令（以鍵盤進行的 `SC_MOVE` / `SC_SIZE`、`SC_NEXTWINDOW`、`SC_CONTEXTHELP`）會在 `DefWindowProc` 中被吞掉；應用程式自己的 `SendInput` / `mouse_event` / `keybd_event` 會變成虛擬輸入，絕不會到達桌面。其他函式（`GetRawInputData SetCapture GetCapture ...`）只計次：`vcursor calls --pid P [--callers 1]` 會顯示目標讀取了什麼，以及哪個模組呼叫它。
* **路由**：在目標自己的視窗（錨點視窗、它擁有的視窗、原生選單）中，依系統的規則找出該點之下的視窗：先是滑鼠擷取，然後 `WM_NCHITTEST`（`HTTRANSPARENT`），停用的視窗會丟棄輸入。用戶端訊息帶有 `MK_*` 旗標；非用戶端區域的命中會變成 `WM_NC*`。
* **按鍵**：虛擬按鍵表供給 `GetKeyState` / `GetAsyncKeyState` / `GetKeyboardState`；按鍵訊息送往虛擬焦點視窗（如果它在虛擬前景頂層視窗之下），否則送往為該視窗記住的焦點，再否則送往視窗本身。
* **疊加層**：一個分層、點擊穿透、不啟動的視窗，直接保持在目標最上層視窗的上方，目標最小化時隱藏。它存在於 `vcursor.exe _overlay` 處理程序中（由 `attach` 啟動），並在目標被分離時結束。
* **應用程式屬於誰**：被附加的處理程序屬於 agent；要自己使用它，請點擊它（工作階段結束）或執行 `vcursor detach --pid P`。工作階段是一個不可分割的字 `{state, reason, generation}`；`status` 會顯示它：

  | state | 意義 |
  |---|---|
  | `detached`（reason `cmd` / `idle`） | 直通；命令以 `detached` / `idle-released` 被拒絕 |
  | `attached` | agent 操作中；掛鉤從虛擬狀態回答 |
  | `contested` | 仍是虛擬的，但應用程式一直取走真正的前景（3 秒內歸還超過 25 次）：命令被拒絕 |
  | `draining` | 釋放輸入（放開按鈕、依相反順序放開按鍵、`WM_MOUSELEAVE`、`WM_KILLFOCUS`、`WM_CANCELMODE`） |
  | `auto-detached`（reason `human`） | 有人使用了應用程式；當它擁有真正的前景或真正的輸入不到 30 秒前發生時，attach 被拒絕 |

  每則輸入訊息都經過一道檢查 generation 的閘門；當工作階段離開 `attached` 時，執行中的命令會在一步之內中止；`detach`、閒置逾時（`--idle`，預設 600 秒）和自動分離都以同一次排空結束。排空會看到應用程式執行緒透過該執行緒的 `WH_GETMESSAGE` 篩選器取走了什麼，因此它是失敗即關閉的：當應用程式的某個 GUI 執行緒沒有篩選器時，`attach` 被拒絕，而失去篩選器的執行緒會結束工作階段。真正的前景由 WinEvent 監看；當它在附加期間仍然變成應用程式的某個視窗時，會還給之前擁有它的視窗（否則是最上層的合格視窗，再否則是殼層），並把結果讀回來。有人點擊進入應用程式（前景事件時有真正的按鈕按下、應用程式執行緒取走了真正的按鈕按下訊息、Alt+Tab、Win 鍵、切換之前剛點擊工作列或工作列縮圖）會使它自動分離（`reason=human`）。當應用程式處於虛擬狀態時，到達它的真正滑鼠和按鍵訊息會被丟棄。DLL 絕不卸載，因此在工作階段中途死掉的控制器或疊加層，留下的只是一個閒置的目標，並會自行排空。
* **虛擬最大化**：附加期間，最大化請求會讓視窗不經啟動就調整成它所在螢幕的工作區大小；`IsZoomed` / `GetWindowPlacement` 回答「已最大化」；分離時視窗會回到它先前的矩形。
* **停放**（`attach --experimental-park`，實驗性，預設關閉；見下）：附加期間把應用程式的視窗移出所有螢幕，分離時再移回。

## 已知問題（停放）

停放（`attach --experimental-park`）是實驗性的，預設關閉：單純的 `attach --park` 會被 CLI 和 DLL 拒絕。已知問題，尚未修正：

* 非同步的停放移動只有在視窗的執行緒處理訊息時才會生效；`detach` 只還原已經到達的視窗，因此忙碌執行緒上仍在佇列中的移動（正在載入文件的應用程式）會稍後才生效，使該視窗留在螢幕之外。
* 應用程式在停放期間最小化的視窗，會保留它停放時的還原位置；從工作列還原它會把它放到螢幕之外。
* 當執行緒忙碌時，同一個移動會在每個 tick 重新排入佇列；過時的排隊移動可能蓋掉應用程式自己稍後的移動。
* 在 800 ms 內沒有切換視窗的工作列點擊（系統匣、時鐘、開始、搜尋），或 600 ms 內單獨的 Win 鍵，加上應用程式自己的啟動，可能被當成有人操作；worker 在排空期間會暫停，因此有人快速切換可能被漏掉並被搶回去。
* 應用程式在取消停放與最後狀態變更之間把視窗最大化，可能把停放的矩形記錄為它的一般矩形。
* 在停放期間結束的應用程式，或自行處理 `WM_CLOSE`（不經 `DefWindowProc`）的應用程式，可能會儲存停放的位置：請先分離。
* 依每個螢幕的 DPI 自行排版的應用程式，當停放位置的 DPI 不同時，在分離時可能無法取回它精確的最大化矩形（在一個主視窗已最大化的大型應用程式上偶爾出現）。

## 已知問題（shot / compare）

* 當原生彈出選單執行在與虛擬焦點不同的 GUI 執行緒（外掛程式編輯器執行緒）上時，`key enter` / `key esc` 之後不等待就立刻 `type`，可能把按鍵放開或最初幾個字元送給選單的擁有者。
* 兩個獨立的 CLI 處理程序或兩個 MCP 伺服器同時對同一個視窗的基準比對，是最後寫入者勝（一個伺服器會依目標把自己的呼叫序列化）。
* `window+` / `window-` 只涵蓋目標處理程序中可見、未最小化、未被遮蔽的頂層視窗：另一個處理程序的視窗（處理程序外的外掛程式主機）或以最小化狀態開啟的視窗不會列出，而工具提示可能成為雜訊。
* 穩定會等待投遞的輸入處理完畢，且圖片安靜 300 ms；由計時器或 worker 執行緒稍後才開啟的視窗，會被回報為 `unchanged`。如果屏障逾時（`ui-busy`），也請讀 `settle=` 欄位。
* 儲存在參考 PNG 中的視窗清單是依控制代碼比對視窗的：在目標重新啟動之前儲存的參考圖，會回報 `windows=+N/-N`。
* 單純的 `shot --out` 也會列出目標的視窗並寫入基準；`--changed` 退回時，會以 0.5 覆蓋明確指定的 `--scale`（輸出行會說明）。

## 已知限制

* **功能表列**：原生彈出選單可以用虛擬滑鼠操作（當 `#32768` 選單開啟時，DLL 會以選單迴圈期待的方式投遞滑鼠訊息）。功能表*列*不會因點擊、Alt 或 F10 而開啟：它的核心迴圈只為該執行緒的作用中視窗執行，而附加從不啟動應用程式。請使用 `menu "File>Save"`，它會在視窗的功能表中找出項目並投遞它的 `WM_COMMAND`。
* 以標題列或邊框移動或調整大小（對真正滑鼠的核心迴圈）無法達成；系統選單也不會從視窗圖示開啟。非用戶端區域的捲軸可以運作。
* Raw Input / DirectInput 的讀取者看不到虛擬輸入。32 位元、提高權限（相對於未提高權限的 vcursor）和 UWP 的目標不在範圍內。
* **剪貼簿**：分離時，應用程式的私有剪貼簿擁有者會被告知它的資料已經消失，而它在附加期間新增的格式接聽者會被真正登錄。附加期間 `SetClipboardData` 絕不會到達真正的剪貼簿，因此應用程式在附加之前設定好的延遲轉譯，在附加期間不會被轉譯。`clipboard get` 每個格式最多等待 3 秒。
* **`WM_ACTIVATEAPP`**：`attach` 會對應用程式的主 GUI 執行緒投遞 `WM_ACTIVATEAPP(TRUE)`（在附加期間出現任何真正的 `FALSE` 之後會再投遞一次），讓應用程式在沒有真正前景的情況下，於強制回應的檔案對話方塊期間仍保持它的「作用中」狀態；當應用程式沒有真正的前景時，分離會投遞 `FALSE`。因此重新附加會依序經歷 `FALSE` -> `TRUE`，這在某些應用程式中會關閉開啟的工具提示和彈出視窗。
* **以 GPU 繪製的子視窗**（例如音訊應用程式中的某些外掛程式編輯器，`WS_EX_NOREDIRECTIONBITMAP`）：在視窗被調整過一次大小（16 px 再回來）之前，該區域的圖片可能是空白的；點擊仍然能到達它。
* 應用程式內部（OLE）的**拖放**可以運作：它自己的 `DoDragDrop` 迴圈會針對虛擬游標執行。跨處理程序則不行。
* **文字輸入**：`type` 送出 `WM_CHAR`（中文、代理對和 ASCII 都能完整送達）；它不是 IME 組字。它一次送一個字元，並在每個字元之前檢查虛擬焦點是文字欄位（類別 `Edit` / `RichEdit*`，或擁有其執行緒插入點的視窗）且沒有彈出選單開啟；否則會是 `type refused` / `type stopped (k of n characters typed)`。`--any-focus`（MCP：`type-raw`）一次送出全部，不做檢查。
* **哪個視窗是 MAIN**：一個可見、無擁有者、有標題列、有功能表列的視窗，其面積至少是此類視窗中最大者的四分之一，然後是標題含有執行檔名稱中 4 個以上字母的單字者，再然後是最大者（`src/common/mainwin.h`）。`--hwnd` 可覆寫它。
* **DPI**：游標和訊息位置的 API 以呼叫執行緒的檢視回答，依系統回報的螢幕矩形和 DPI 計算。shot 像素座標已在 150 % 和 125 % 的螢幕上量測過（對標記中心的點擊在 2 px 之內送達），也以不感知 DPI 的視窗量測過；100 % 的螢幕沒有量測。
* 無法掛鉤的核心啟動，仍可能在幾毫秒內改變真正的前景；防護會把它還回去（`status` 中的 `fg-restored`），在那個時間窗內到達的真正按鍵會被丟棄。

## 測試

所有測試都在 `vcursor-testtarget.exe` 上執行；沒有任何一個會產生真正的輸入。它們以 `tools\monitor-guard.ps1` 放置測試視窗，該指令碼讓視窗遠離你的原則在 `monitors.keep_off` 中列出的螢幕（`docs/policy.md`），並在視窗將要碰到其中一個之前停止測試（結束碼 4）。

* `build\vcursor.exe _selftest policy` 和 `_selftest typeguard`：純函式的表格。
* `python mcp\test_steps.py`：MCP 伺服器的步驟剖析器和配接器，不啟動 exe。
* `python mcp\test_client.py --out <dir>`：透過 MCP stdio 用戶端對 MCP 伺服器做端對端測試，使用它自己寫出的測試原則。
* `tools\test-generic.ps1 -Out <dir>`：整套測試，在每個階段前後都有真正游標／前景的快照（`tools\realstate.ps1`）和事件驅動的前景監看器（`tools\fgwatch.ps1`）。
* `tools\test-batch2.ps1 -Out <dir> [-Only targets,policy,...]`：目標選擇與原則（區段 `targets`、`policy`、`inject-check`）、剪貼簿、忙碌執行緒、DPI、shot 與比對、`run`、`wait-idle`、標題列與邊框、保持開啟的拖曳。
* `tools\test-contract.ps1 -Out <dir> [-Only abort,fg-guard,...]`：在以 `VCURSOR_TEST=1` 啟動的目標上測試工作階段的不變式（此時 DLL 會接受替防護偽造真正桌面的測試命令）。
* `tools\test-maximize.ps1`、`tools\test-activation.ps1`、`tools\test-syscommand.ps1`、`tools\menubar-probe.ps1`、`tools\test-park.ps1`、`tools\check-no-clip-posts.ps1 [-SelfTest]`（沒有任何指令碼在 vcursor 之外對應用程式投遞剪貼簿命令）、`tools\overlay-check.ps1 -TargetPid P`（檢查執行中的疊加層）。
* `tools\test-decoy.ps1 -Out <dir>` 會改變**真正的**前景約 20 秒（它檢查防護是否把它還回去）：請在你沒有工作的時候自己執行。

結果寫入 `<dir>\results.txt`（PASS / FAIL / INFO）；結束碼是 FAIL 的數量。

## 授權、名稱、貢獻

GPL 第 3 版（`LICENSE`）。MinHook 保留它自己的授權（`THIRD-PARTY-NOTICES.md`）。關於名稱的附加條款（GPL 第 7 節 (c) 和 (e)，在 `LICENSE` 中）：你轉交給他人的修改版，不得自稱是官方的 vcursor，也不得自己使用「vcursor」這個名稱；未修改的副本，以及為了把變更貢獻回來而建立的 fork，可以保留該名稱。貢獻：`CONTRIBUTING.md`。
