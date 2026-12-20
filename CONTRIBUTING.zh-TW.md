[English](CONTRIBUTING.md) | [简体中文](CONTRIBUTING.zh-CN.md) | 繁體中文 | [日本語](CONTRIBUTING.ja.md)

# 貢獻

官方儲存庫是 https://github.com/Cubays/vcursor。錯誤回報、問題和 pull request 都請送到那裡。

## Pull request

* 每個 pull request 只做一項變更，並說明它改了什麼、為什麼改。若是行為上的變更，請說明你如何檢查。
* 以 `build.ps1 -Clean` 建置：不得新增編譯器警告。
* 執行涵蓋你所改動部分的測試（`README.md`，「測試」）；至少要執行 `build\vcursor.exe _selftest policy`、`python mcp\test_steps.py` 和 `tools\test-batch2.ps1 -Out <dir>`。請把結果放進 pull request。
* 測試絕不產生真正的輸入，也絕不取得前景：它們透過 vcursor 操作 `vcursor-testtarget.exe`。需要真正前景的測試（如 `tools\test-decoy.ps1`）會在開頭幾行說明這一點，預設不會執行。
* 配合你所改動處周圍程式碼的風格：註解說明為什麼，而不是做什麼；沒有理由就不要新增相依套件。
* 核心承諾（絕不移動真正的游標、絕不產生真正的桌面輸入、絕不取得前景）不開放設定。削弱這些承諾的變更不會被合併。

## DLL 中的兩條規則

程式碼會依其內容引用這兩條規則：

* **不在持有鎖時等待應用程式執行緒。** 任何 vcursor 的鎖（park、session、post、keyboard、command）都不得在可能等待應用程式執行緒的呼叫期間持有：跨執行緒的 `SetWindowPos` / `SetWindowPlacement` / `ShowWindow`、`SendMessage` / `SendMessageTimeout`、對排空的等待。在鎖內取得快照、釋放鎖，然後再動作；跨執行緒的視窗移動使用 `SWP_ASYNCWINDOWPOS`。唯一的例外是命令鎖，命令可以在等待期間持有它：沒有任何應用程式執行緒或掛鉤會取得它，而 worker 只會嘗試鎖定它。
* **掛鉤絕不阻塞。** 應用程式執行緒上掛鉤中的程式碼，只取得沒有任何執行緒在可能等待應用程式執行緒時持有的鎖；否則就嘗試鎖定，並略過或延後該工作。

鎖壓力測試（`tools\test-contract.ps1`，區段 `park-busy`，使用測試目標的壓力視窗）會檢查這兩條：應用程式執行緒在停放期間顯示一個視窗，忙碌的時間比一個 park tick 還長，然後透過 `SendMessage(WM_CLOSE)` 關閉它，同時 park tick、detach 和 attach 都在執行；什麼都不會卡住。

## 貢獻的授權

vcursor 採用 GPL 第 3 版（`LICENSE`）。送出 pull request，即表示你同意你的貢獻以相同的條款授權。第三方程式碼需要與 GPL 相容的授權，並在 `THIRD-PARTY-NOTICES.md` 中有一個項目。

## Fork

歡迎你依 GPL 對 vcursor 做 fork。為了把變更貢獻回來而建立的 fork（pull request 的來源副本）以及未修改的副本，可以保留該名稱。你轉交給他人、作為獨立軟體的修改版，不得自稱是官方的 vcursor，也不得自己使用「vcursor」這個名稱：請另取一個名稱（「based on vcursor」是可以的）。這些是 GPL 第 7 節 (c) 和 (e) 之下的附加條款；文字在 `LICENSE` 的「The name \"vcursor\"」中。
