[English](README.md) | [简体中文](README.zh-CN.md) | [繁體中文](README.zh-TW.md) | 日本語

# vcursor

一度に 1 つの Windows アプリを対象に、仮想のマウスカーソルとキーボードを提供します。AI エージェントがデスクトップのプログラムを操作している間も、同じマシンで自分の作業を続けられます。

## vcursor が存在する理由

組み込みの「コンピューター操作」型の制御には 2 つのコストがあります。

* **高価です。** 毎ステップでデスクトップ全体のスクリーンショットを画像としてモデルに送り、エージェントはほぼすべての操作のあとでもう一度画面を確認します。
* **マシンを占有します。** 本物のマウスを動かし、本物のキーボードで入力し、ウィンドウを最前面に出します。実行中はコンピューターを使えず、あなたの操作が邪魔になります。

vcursor は **1 つのアプリ** を **専用の仮想カーソル** で操作します。

* 本物のカーソル、本物のキーボード、フォアグラウンドウィンドウはあなたのものです。アプリはほかのウィンドウの背後に置いたままで、あなたは作業を続けられます。
* エージェントは、テキスト中心で低コストに画面を確認します。
  * `windows` は、アプリのウィンドウ、仮想フォーカス、開いているポップアップメニューの項目を短いテキストで一覧にします。エージェントは画像なしで右クリックメニューの項目を選べます。
  * `shot` に `compare` を付けると、ピクセル差分をテキストで返します（画像トークン 0）。結果は `unchanged`、または変化した範囲と、開いた／閉じたウィンドウを示す `changed` です。
  * 全ウィンドウの画像より先に、小さく切り出した画像を使います（`around_cursor`：400 x 300 ピクセル、画像トークンは約 160。または変化した領域だけ）。全ウィンドウの画像は、1920 x 1080 のウィンドウを等倍で約 2,800 画像トークン、既定の半分のサイズで約 700 です。

  （トークン数は、幅 x 高さ / 750 ピクセル／トークンという一般的な画像トークンの見積もりを上記のサイズに当てはめたもので、`mcp/server.py` のツール説明がエージェントに示す数値と同じです。）
* 1 回の `act` 呼び出しで、一連のステップ（クリック、キー、入力、待機）をまとめて実行し、最後に小さな画像を返すこともできます。「これらの操作をして、確認する」が 1 往復で済みます。

## 決して行わないこと

以下は組み込みの動作で、設定で無効にすることはできません。

* 本物のカーソルを動かしません。デスクトップに本物の入力を生成することもありません。
* フォアグラウンドを奪いません。アプリが（誰にもフックできない経路で）奪った場合は、vcursor が返します。
* あなた自身がアプリをクリックすると、エージェントのセッションはただちに終了します（`auto-detached`）。明示的な `attach` があるまで、再接続は行われません。
* アタッチされたアプリには専用のクリップボードが与えられます。あなたのクリップボードには触れません。

どのプログラムを操作してよいか、テストウィンドウをどのモニターに出さないかは、あなたが決めます。それが **ターゲットポリシー** で、JSON ファイルです（`docs/policy.md`）。常に守られるべきルールは、ユーザーごとのポリシー `%USERPROFILE%\.vcursor\policy.json` に書いてください。これはあなたのアカウントのすべての vcursor に適用されます。`--policy`（または `VCURSOR_POLICY`、あるいは `vcursor.exe` と同じフォルダー）で指定したポリシーは、その上に制限を追加することしかできず、制限を緩めることはできません。ポリシーファイルがない場合、vcursor が開けるすべてのプログラムを対象にできます。

## 構成

```
vcursor.exe               controller CLI, overlay (the drawn cursor) and the MCP server's worker
vcursor.dll               injected into the target: hooks the input-reading APIs, routes the virtual input to the app's windows
vcursor-testtarget.exe    a small Win32 app that logs every input message (for the tests and for trying vcursor out)
mcp/server.py             the MCP server (stdio), a thin layer over vcursor.exe
```

## 動作要件

* Windows 10 または 11、x64。ターゲットは、vcursor と同じ整合性レベルの 64 ビットプロセスである必要があります（`docs/guidance.md` の「昇格されたターゲット」を参照）。
* Python 3.13 と、`mcp/requirements.txt` に記載のパッケージ（`pip install --user -r mcp/requirements.txt`）。
* ビルドする場合：Visual Studio 2022 以降（または Build Tools）の「C++ によるデスクトップ開発」ワークロードと、CMake（Visual Studio に付属のもので構いません）。

## インストール

**リリースから：** `vcursor-<version>-win-x64.zip` を書き込み可能なフォルダーに展開し（vcursor はビルドごとに DLL のコピーを `bin\loaded\` に保持します）、`pip install --user -r mcp\requirements.txt` を実行します。構成は次のとおりです。

```
bin\vcursor.exe, bin\vcursor.dll, bin\vcursor-testtarget.exe
mcp\server.py, mcp\cli.py, mcp\requirements.txt
docs\, examples\, README.md, USAGE.md, LICENSE, THIRD-PARTY-NOTICES.md, CONTRIBUTING.md
```

バイナリにはコード署名がありません。`docs/guidance.md`（ウイルス対策ソフト）を参照してください。

**ソースから：**

```
powershell -NoProfile -ExecutionPolicy Bypass -File build.ps1 [-Config Release] [-Clean]
```

`build.ps1` は、実行中の開発者プロンプトを使うか、`vswhere` で Visual Studio を探します（`VCURSOR_VS` に使用する Visual Studio のフォルダーを指定すると、そちらが優先されます）。出力は `build\vcursor.exe`、`build\vcursor.dll`、`build\vcursor-testtarget.exe` です。MinHook は `third_party\minhook` からコンパイルされます。このフォルダーの外には何も必要ありません。

**リリース zip：** `powershell -NoProfile -ExecutionPolicy Bypass -File tools\make-release.ps1 -Out <folder>` でクリーンな Release ビルドを行い、`vcursor-<version>-win-x64.zip`（上記の構成。バージョンは `VERSION` から取得）とその `.sha256` を書き出します。

## AI クライアントから使う（MCP）

vcursor は stdio 上の MCP サーバーです。次のコマンドで起動します。

```
python <vcursor folder>\mcp\server.py [--policy <your policy file>] [--require-policy]
```

このコマンドを、お使いの AI クライアントのドキュメントに従って、そのクライアントの MCP 設定に登録してください。多くのクライアントは、次のような一般的な形の JSON エントリを受け付けます（あくまで例です。キー名と記述するファイルはクライアントによって異なります）。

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

`--policy` はポリシーファイルを指定します（なければ `VCURSOR_POLICY`、それもなければ `vcursor.exe` と同じフォルダーの `vcursor-policy.json`）。ユーザーごとのファイル `%USERPROFILE%\.vcursor\policy.json` も、存在すれば常に適用されます（`docs/policy.md`）。`--require-policy` を付けると、ポリシーがまったくない場合にサーバーがツールを提供する前に停止します。読み取りまたは解析できないポリシーファイルがある場合は、常に停止します。サーバーは、`mcp\` と同じ階層の `build\` または `bin\` から `vcursor.exe` を探します（`VCURSOR_EXE` で上書きできます）。ツールは `attach`、`status`、`windows`、`act`、`shot`、`clipboard`、`detach` です。エージェントの使い方は `USAGE.md` にあります。エージェントにこのファイルを渡すか、サーバー自身の instructions を読ませてください。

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

* **ターゲット。** `--pid`（10 進数）、`--target`（ポリシーで定義した名前。例：`notepad` -> `notepad.exe`。`docs/policy.md` を参照）、`--title`（可視ウィンドウのタイトルの一部。複数のプロセスが一致した場合は、それらを列挙したエラーになります）のうち、ちょうど 1 つを指定します。操作してよいプログラムかどうかは、どの指定方法を使っても、そのイメージパスで判断されます。拒否されるプログラムにつながる pid、タイトル、名前は拒否され（`refused: ...` とポリシーの理由が表示され、終了コード 2）、イメージ名を読み取れないプロセスも同様です。ポリシーは重要な箇所で再度適用されます。プロセスへの書き込み前（まだ実行中で、作成時刻が選択時と同じで、イメージがまだ許可されていること。そこで拒否された場合は終了コード 3）と、ターゲット内で DLL が開始するとき（拒否された DLL は何もインストールせず、パイプも開かず、自分自身をアンロードします。終了コード 3）です。`run` の各ステップは、pid が選択したプロセスのものであることを（作成時刻が同じかどうかで）確認するため、長い `run` の途中で pid が別のプログラムに再利用されても、そのプログラムには何も届きません。`vcursor resolve` は、ターゲットが解決される pid を表示します。`shot`、`windows`、`status`、`hit`、`calls` 以外のすべてのコマンドは、ターゲットがアタッチされていなければ自動的にアタッチします（stderr に 1 行の `note:` が出ます）。あなたがアプリを使った後（`auto-detached`）は自動でアタッチしません。その場合は、明示的な `attach` だけが再開できます。
* **座標は shot のピクセルです。** (x, y) へのクリックは、同じウィンドウで `shot` が作る画像のピクセル (x, y) に着弾します。モニターのスケーリングやアプリの DPI 対応にかかわらず同じです（アプリが per-monitor-aware、system-aware、unaware の各設定で、150 % と 125 % のモニターで測定しました）。ウィンドウは、`windows` が `MAIN` と示すものです（`--hwnd H` を指定すると、そのコマンドに限って、ターゲットの別のトップレベルウィンドウを選べます。最小化されたメインウィンドウも引き続き `MAIN` で、`iconic` と表示され、shot やクリックは復元が必要だと答えます）。`shot` は次の 1 行を出力します。`ok method=wgc size=WxH origin=X,Y [region=x,y,w,h scale=s out=WxH] [cursor=x,y]`（size と origin はウィンドウ全体の画像のもので、origin は DWM フレームの左上の画面ピクセル座標です）。`--screen` を付けると、代わりに物理的な画面座標を取ります。
* **`shot --region x y w h [--scale n]`**、**`shot --around-cursor [WxH]`**、**`shot --changed [margin]`**：`--region` と `--around-cursor`（既定は仮想カーソルを中心にした `400x300`。アタッチしていなければウィンドウの中心）は、固定のボックスを倍率 `n` で切り出します。`--changed [margin]`（既定は 24 px）は、直前のベースラインとの差分を取り（まず安定を待ち、`--tolerance` と `--ignore` を考慮します）、変化したすべての領域を囲む範囲にマージンを加えた領域を等倍で切り出します。変化が散らばりすぎている場合（ウィンドウの 30 % を超える領域が 2 つ以上あり、充填率が 25 % 未満）、変化が大きすぎる場合（ウィンドウの 50 % 超）、または `no-prev` / `size-mismatch` / `unchanged` の場合は、半分のサイズの全ウィンドウ（`scale=0.5`）にフォールバックし、`changed=fallback(...)` と表示します。領域 shot の画像ピクセル p は、ウィンドウのピクセル `x + p / n` に当たります。
* **`shot --compare prev|<path>`**：テキストのみのピクセル差分です（`--out` も指定しない限り PNG は出力されません）。`prev` は、同じウィンドウの直前の shot と（カーソルのスプライトを除いて）比較します。ベースラインはターゲットの可視トップレベルウィンドウとともに `%TEMP%\vcursor-prev\` に圧縮して保存され、実行中のプロセス 1 つにつき最大 8 ウィンドウです。全ウィンドウの shot はベースラインを置き換え、切り出した shot はその切り出し範囲だけを更新するので、切り出し範囲外の変化が見逃されることはありません。最初の呼び出しはベースラインを保存し、`compare=no-prev` と答えます。`<path>` はディスク上の PNG と比較します（等倍と 0.5 倍の参照画像のどちらにも対応します）。`shot --out` が出力する PNG には、ターゲットの追加のトップレベルウィンドウが `tEXt` チャンク（`vcursor-wins`）に記録されるため、それと比較すると、開いた／閉じたウィンドウも報告されます（`window+` / `window-`。これらは `compare=changed` を強制します）。このチャンクのない PNG は、追加のウィンドウが開いていれば変化とみなします。結果は、`compare=unchanged|changed`、範囲（全ウィンドウのピクセル座標での `box=x,y,w,h`。倍率や切り出しに関係なく同じ）、領域ごとの統計（`changed_px`、`%`、`mean_diff`、`max_diff`）、安定待ちの状態です。状態は `settle=settled(...)`、または `settle=timeout(...) still_changing=<boxes|ui-busy>` です。安定待ちは `wait-idle` のバリア（下記）で、`--compare` / `--changed` の既定は 1500 ms、通常の `shot` では無効です。`--settle 0` で無効にできます。`--ignore x,y,w,h`（複数指定可）は、動き続けるメーター、時計、キャレットを、安定待ち、比較、`--changed` から除外します。`--tolerance N`（0-255）は、許容するチャンネルごとの差です。`unchanged` や切り出した shot は次のステップを決める手がかりにしかなりません。合格の判定には、全ウィンドウの shot か、参照画像との比較が必要です。
* **`run <file|->`**：1 行に 1 コマンド（`vcursor` も、ターゲットも書きません。`run` に与えたものが使われます。`#` はコメント、「二重引用符」で囲んでまとめ、その中では `\"` と `\\` を使えます）と、`wait <ms>` および `wait-idle` です。最初のエラーで `err step <n> <command>: <reason>` を出して停止し、バッチが押していたキーとボタンを解放します（`; released what the batch had pressed: ...`）。バッチ全体で、プロセスとターゲットの検索は 1 回だけです。
* **`serve`**（ターゲットなし）：MCP サーバーの常駐ワーカーです。stdin でフレーム化されたリクエストを読み取り、それぞれを `vcursor <args>` とまったく同じように実行します（ターゲットはリクエストごとに選択され、検査されます）。サーバー（`mcp/cli.py`、`WorkerPool`）は、一時的なシャドウコピーからワーカーを実行するため、再ビルドのために `vcursor.exe` は空いたままです（`VCURSOR_BUILD_DIR` を指定すると、`vcursor.dll`、`loaded\`、オーバーレイが実際のフォルダーに置かれます）。また、名前付きターゲットの pid は、そのプロセスがウィンドウ付きで動作している間キャッシュします。ワーカーが起動できない場合や死に続ける場合（または `VCURSOR_ONESHOT=1`）は、コマンドごとに 1 プロセスを使う方式にフォールバックします。フレーミング：`src/exe/main.cpp`、`serve`。
* **`wait-idle [--timeout ms]`**（既定は 10 秒。`--quiet ms`、既定は 300）：アプリの UI スレッドが `WM_NULL` に 100 ms 以内に応答し、DLL の `sync` マーカー（それより前にポストされたものがすべて取得された印）が 100 ms 以内に戻り、ウィンドウのピクセルが 300 ms 変化しなかったときに戻ります。変化し続けるウィンドウ（メーター、点滅するキャレット）は安定せず、`err wait-idle: timeout ...` になります。
* **`clipboard get | set <text>`**：アタッチされたプロセスは専用のクリップボードを持ちます（クリップボード関数は OLE クリップボードを含めてフックされます）。アタッチのたびに空から始まり、あなたのクリップボード（シーケンス番号と内容）には触れません。
* **`windows`** と **`popup-menu [--hwnd H] [--screen]`**：テキストで、画像はありません。`windows` は、ターゲットのトップレベルウィンドウを、`MAIN`、`visible|hidden|iconic`、クラス、画面上の矩形、`zoomed= show=`（アプリ自身の `IsZoomed` / `GetWindowPlacement` の答え）、仮想フォアグラウンドには `VFG`、タイトルとともに一覧にします。アタッチ中は `state= virtual-foreground= virtual-focus= focus-class= focus-text=` の行も出力します。ネイティブのポップアップメニュー（`#32768`）が開いているときは常に、その項目を MSAA で読み取って出力します（テキスト、`accel="..."`、`enabled` / `disabled`、`checked`、`submenu`、`offscreen`、`rect=x,y,w,h`、クリック座標での中心 `at=cx,cy`。スクロールで見えなくなった項目には `at=` がありません）。`popup-menu` は、開いているポップアップメニューだけを読み取ります。
* **途中で操作できるドラッグ**：`drag` は 1 つのコマンドで、実行中はほかの何も割り込めません。代わりに、ステップを組み合わせます。`keydown alt`、`down x0 y0`、`move x1 y1 --steps 10`、途中で必要な操作（`key esc`、`keyup alt`、`down --btn r` / `up --btn r`、`shot`）、`up`、`keyup alt` の順です。キーは `keyup`、`detach`、アイドル解除のいずれかまで押されたままです。`keydown` で押したキーは、ほかのコマンドの間も押されたままです。`click --hold`、`drag --hold`、`key shift+x`、`type` は、まだ押されていないキーだけを押して離します。最初から押されている修飾キー（`drag --hold alt`、または `down` の前の `keydown alt`）は、本物のキーボードと同様に、押下の時点で押されています。多くのアプリでは、ドラッグ中に同じ修飾キーを押すのとは別のジェスチャーになります。
* **タイトルバーと枠**：最小化／最大化／閉じるボタンは、本物のクリックと同様に動作します（同じボタンの上で離されたとき）。アタッチの前に本当に最大化されていたウィンドウは、そのボタンまたはキャプションのダブルクリックで、アクティブ化せずに元に戻ります。タイトルバーのクリックや枠の押下は、仮想的にアクティブにします（アプリは `SC_MOVE` / `SC_SIZE` を受け取ります）。ダブルクリックで最大化します。タイトルバーや枠からの `drag` と、ヘルプ (?) ボタンのクリックは、何かを送る前に理由を示して拒否されます（システムの移動／サイズ変更／ヘルプのループが本物のマウスを読むためです）。
* **`--client`**（または `VCURSOR_COORDS=client`）：クライアント領域の座標です。古いテストスクリプトのために残してあります。新しいスクリプトとエージェントは shot のピクセルを使います。

終了コードは、0 が成功、1 がターゲットによる拒否またはアタッチされていない、2 が使い方の誤り、壊れたポリシー、または選択時のポリシーによる拒否、3 がインジェクトできない（インジェクト中に見つかった拒否や、ターゲット内の DLL による拒否を含む）です。理由は stderr に 1 行で出力されます。各呼び出しはプロセスを起動し、ターゲットに再接続します。ステップは `run` でまとめてください。

## 仕組み

* **フック**（MinHook によるインライン方式。ole32 / comctl32 からの呼び出しも対象になります）。user32 の入力関連のエクスポートの多くは win32u への単なるサンクで、user32 自身のコントロールは win32u を直接呼び出します。そのため、エクスポートがそのようなサンクであることが確認できた場合は、フックは win32u の関数に置かれます（`vcursor calls` で、どちらにあるかが分かります。「N at win32u [...], M at user32」）。別のインラインフックがすでにそのエクスポートを覆っている場合は、代わりに user32.dll のクリーンなイメージビューでサンクを確認します（「read as shipped past another hook [...]」）。user32 の実際の関数（`GetKeyState`、`GetAsyncKeyState`、`GetForegroundWindow`、`GetFocus`、`GetActiveWindow`、`TranslateMessage`、`CreateWindowEx`）はそこでフックされます。`DefWindowProc` は user32 自身の実装でフックされます。アタッチ中は、`GetCursorPos GetCursorInfo GetMessagePos GetAsyncKeyState GetKeyState GetKeyboardState GetForegroundWindow GetFocus GetActiveWindow WindowFromPoint TrackMouseEvent` が仮想の状態から答えます（カーソル位置は呼び出し元スレッドの DPI ビューで返します）。`SetCursorPos ClipCursor SetForegroundWindow SetActiveWindow` は本物のデスクトップに届かず、`SetFocus` は仮想フォーカスを動かすだけで、`ShowWindow` / `SetWindowPos` にはアクティブ化しないフラグが付きます。本物のマウスやキーボードに対するカーネルのループを実行してしまうシステムコマンド（キーボードによる `SC_MOVE` / `SC_SIZE`、`SC_NEXTWINDOW`、`SC_CONTEXTHELP`）は、`DefWindowProc` で破棄されます。アプリ自身による `SendInput` / `mouse_event` / `keybd_event` は仮想入力になり、デスクトップには届きません。それ以外（`GetRawInputData SetCapture GetCapture ...`）は数えるだけです。`vcursor calls --pid P [--callers 1]` で、ターゲットが何を読み取っていて、どのモジュールが呼び出しているかが分かります。
* **ルーティング**：点の下にあるウィンドウは、ターゲット自身のウィンドウ（アンカーウィンドウ、その所有ウィンドウ、ネイティブメニュー）の中から、システムのルールで探します。マウスキャプチャが最優先で、次に `WM_NCHITTEST`（`HTTRANSPARENT`）、無効なウィンドウは入力を破棄します。クライアントメッセージには `MK_*` フラグが付き、非クライアント領域のヒットは `WM_NC*` になります。
* **キー**：仮想キーテーブルが `GetKeyState` / `GetAsyncKeyState` / `GetKeyboardState` に値を渡します。キーメッセージは、仮想フォーカスウィンドウが仮想フォアグラウンドのトップレベルウィンドウの下にあればそのウィンドウへ、なければそのウィンドウで記憶しているフォーカスへ、それもなければウィンドウ自身へ送られます。
* **オーバーレイ**：レイヤードで、クリックを通し、アクティブにならないウィンドウです。ターゲットの最前面ウィンドウの直上に保たれ、ターゲットが最小化されている間は非表示になります。`vcursor.exe _overlay` プロセス（`attach` が起動）の中にあり、ターゲットがデタッチされると終了します。
* **アプリの所有者**：アタッチされたプロセスはエージェントのものです。自分で使うには、アプリをクリックする（セッションが終了します）か、`vcursor detach --pid P` を実行します。セッションは 1 つのアトミックなワード `{state, reason, generation}` で、`status` が表示します。

  | state | 意味 |
  |---|---|
  | `detached`（reason は `cmd` / `idle`） | パススルー。コマンドは `detached` / `idle-released` で拒否されます |
  | `attached` | エージェントが操作中。フックは仮想の状態から答えます |
  | `contested` | まだ仮想状態ですが、アプリが本物のフォアグラウンドを取り続けています（3 秒間に 25 回を超える返却）。コマンドは拒否されます |
  | `draining` | 入力を解放中（ボタンを離し、キーを逆順に離し、`WM_MOUSELEAVE`、`WM_KILLFOCUS`、`WM_CANCELMODE`） |
  | `auto-detached`（reason は `human`） | 人がアプリを使いました。アプリが本物のフォアグラウンドを持っている間、または本物の入力から 30 秒たっていない間は、attach は拒否されます |

  すべての入力メッセージは、generation を確認する 1 つのゲートを通ります。セッションが `attached` でなくなると、実行中のコマンドは 1 ステップ以内に中断されます。`detach`、アイドルタイムアウト（`--idle`、既定は 600 秒）、自動デタッチは、すべて同じドレインで終わります。ドレインは、アプリのスレッドがそのスレッドの `WH_GETMESSAGE` フィルター経由で取得したものを把握するため、フェイルクローズです。アプリの GUI スレッドにフィルターがないと `attach` は拒否され、フィルターを失ったスレッドがあるとセッションは終了します。本物のフォアグラウンドは WinEvent で監視されます。アタッチ中にそれでもアプリのウィンドウになった場合は、その前にフォアグラウンドだったウィンドウ（なければ最前面の適格なウィンドウ、それもなければシェル）に戻し、結果を読み戻して確認します。人がアプリをクリックしたとき（フォアグラウンドイベントの時点で本物のボタン押下がある、アプリのスレッドが本物のボタン押下メッセージを取得した、Alt+Tab、Win キー、切り替えの直前にタスクバーまたはタスクバーのサムネイルをクリックした）は、自動デタッチされます（`reason=human`）。仮想状態の間にアプリに届いた本物のマウスメッセージとキーメッセージは破棄されます。DLL は決してアンロードされないので、セッション中にコントローラーやオーバーレイが死んでも、ターゲットは単にアイドルになり、自分でドレインします。
* **仮想最大化**：アタッチ中、最大化の要求は、アクティブ化せずにウィンドウをそのモニターの作業領域に合わせます。`IsZoomed` / `GetWindowPlacement` は「最大化」と答え、デタッチするとウィンドウは元の矩形に戻ります。
* **パーキング**（`attach --experimental-park`。実験的でオフです。下記を参照）：アタッチ中、アプリのウィンドウをすべてのモニターの外に移動し、デタッチで戻します。

## 既知の問題（パーキング）

パーキング（`attach --experimental-park`）は実験的で、既定ではオフです。単なる `attach --park` は CLI と DLL の両方に拒否されます。既知の問題で、未修正です。

* 非同期のパーキング移動は、ウィンドウのスレッドがメッセージを処理したときにだけ反映されます。`detach` は届いたウィンドウだけを復元するので、ビジー状態のスレッド（ドキュメントを読み込み中のアプリなど）でまだキューにある移動は、あとで反映されて、そのウィンドウが画面外に残ります。
* パーキング中にアプリが最小化したウィンドウは、パーキング時の復元位置を保持します。タスクバーから復元すると、画面外に出ます。
* スレッドがビジーの間は、同じ移動が毎ティックでキューに入れ直されます。古いキュー内の移動が、アプリ自身による後の移動を上書きすることがあります。
* ウィンドウを切り替えないタスクバーのクリック（トレイ、時計、スタート、検索）が 800 ms 以内にあった場合、または Win キーだけが 600 ms 以内に押された場合に、アプリ自身によるアクティブ化が重なると、人の操作とみなされることがあります。ドレイン中はワーカーが一時停止するため、人による素早い切り替えを見逃して、元に戻されることがあります。
* パーキング解除と最終的な状態変更の間にアプリがウィンドウを最大化すると、パーキング中の矩形を通常の矩形として記録することがあります。
* パーキング中に終了するアプリ、または `WM_CLOSE` を（`DefWindowProc` を通さず）自分で処理するアプリは、パーキング位置を保存することがあります。先にデタッチしてください。
* モニターごとの DPI に合わせて自分でレイアウトするアプリは、パーキング先の DPI が異なると、デタッチ時に最大化された矩形が正確に戻らないことがあります（最大化されたメインウィンドウを持つ大きなアプリで、断続的に確認されました）。

## 既知の問題（shot / compare）

* ネイティブのポップアップメニューが、仮想フォーカスとは別の GUI スレッド（プラグインのエディタースレッド）で動作しているとき、`key enter` / `key esc` の直後に待機なしで `type` を続けると、キーアップや最初の文字がメニューの所有者に届くことがあります。
* 独立した 2 つの CLI プロセス、または 2 つの MCP サーバーが、同じウィンドウのベースラインに対して同時に比較すると、最後に書いたものが勝ちます（1 つのサーバーは、ターゲットごとに自分の呼び出しを直列化します）。
* `window+` / `window-` の対象は、ターゲットプロセスの可視で、最小化されておらず、cloaked でないトップレベルウィンドウだけです。別のプロセスのウィンドウ（プロセス外のプラグインホスト）や、最小化された状態で開くウィンドウは一覧に出ません。ツールチップがノイズとして現れることがあります。
* 安定待ちは、ポストされた入力が処理されることと、画像が 300 ms 静かなことを待ちます。タイマーやワーカースレッドがあとで開くウィンドウは `unchanged` と報告されます。バリアがタイムアウトした場合（`ui-busy`）は、`settle=` フィールドも確認してください。
* 参照 PNG に保存されたウィンドウの一覧は、ハンドルでウィンドウを照合します。ターゲットの再起動前に保存した参照は、`windows=+N/-N` と報告します。
* 通常の `shot --out` もターゲットのウィンドウを一覧にし、ベースラインを書き込みます。`--changed` がフォールバックすると、明示的な `--scale` が 0.5 で上書きされます（出力行にその旨が示されます）。

## 既知の制限

* **メニューバー**：ネイティブのポップアップメニューは仮想マウスで動作します（`#32768` メニューが開いている間、DLL はメニューループが期待する形でマウスメッセージをポストします）。メニュー *バー* は、クリック、Alt、F10 では開きません。そのカーネルのループはスレッドのアクティブウィンドウに対してしか動かず、アタッチではアプリをアクティブにしないためです。`menu "File>Save"` を使ってください。ウィンドウのメニューから項目を探し、その `WM_COMMAND` をポストします。
* タイトルバーや枠によるウィンドウの移動やサイズ変更（本物のマウスに対するカーネルのループ）は実行できません。ウィンドウアイコンからシステムメニューを開くこともできません。非クライアント領域のスクロールバーは動作します。
* Raw Input / DirectInput で入力を読むものには、仮想入力が見えません。32 ビット、昇格された（昇格していない vcursor から見て）ターゲット、UWP のターゲットは対象外です。
* **クリップボード**：デタッチ時に、アプリ専用のクリップボード所有者にデータが失われたことを通知し、アタッチ中にアプリが追加したフォーマットリスナーを本物として登録します。アタッチ中は `SetClipboardData` が本物のクリップボードに届かないため、アタッチ前にアプリが設定した遅延レンダリングは、アタッチ中にはレンダリングされません。`clipboard get` は、フォーマットごとに最大 3 秒待ちます。
* **`WM_ACTIVATEAPP`**：`attach` は、アプリのメイン GUI スレッドに `WM_ACTIVATEAPP(TRUE)` をポストします（アタッチ中に本物の `FALSE` があった場合も再度ポストします）。これにより、アプリは本物のフォアグラウンドがなくても、モーダルなファイルダイアログをまたいで「アクティブ」な状態を保ちます。デタッチ時は、アプリが本物のフォアグラウンドを持っていなければ `FALSE` をポストします。そのため、再アタッチでは `FALSE` -> `TRUE` が循環し、一部のアプリでは開いているツールチップやポップアップが閉じます。
* **GPU が描画する子ウィンドウ**（オーディオアプリの一部のプラグインエディターなど。`WS_EX_NOREDIRECTIONBITMAP`）：その領域の画像は、ウィンドウを 1 度リサイズ（16 px 変更して戻す）するまで空白になることがあります。クリックは引き続き届きます。
* アプリ内の**ドラッグ＆ドロップ**（OLE）は動作します。アプリ自身の `DoDragDrop` ループが仮想カーソルに対して動くためです。プロセス間では動作しません。
* **テキスト入力**：`type` は `WM_CHAR` を送ります（中国語、サロゲートペア、ASCII がそのまま届きます）。IME による変換ではありません。1 文字ずつ送り、そのつど、仮想フォーカスがテキストフィールド（クラス `Edit` / `RichEdit*`、またはそのスレッドのキャレットを持つウィンドウ）で、ポップアップメニューが開いていないことを確認します。そうでなければ `type refused` / `type stopped (k of n characters typed)` になります。`--any-focus`（MCP では `type-raw`）は、確認なしですべてを一度に送ります。
* **どのウィンドウが MAIN か**：可視で、所有者がなく、キャプションとメニューバーを持ち、その面積が同種で最大のウィンドウの 4 分の 1 以上であるウィンドウ。次に、タイトルに exe 名の 4 文字以上の単語を含むもの。最後に最大のものです（`src/common/mainwin.h`）。`--hwnd` で上書きできます。
* **DPI**：カーソルとメッセージ位置の API は、システムが報告するモニターの矩形と DPI から計算した、呼び出しスレッドのビューで答えます。shot ピクセルの座標は、150 % と 125 % のモニター（マーカーの中心へのクリックが 2 px 以内に届く）と、DPI 非対応のウィンドウで測定しました。100 % のモニターは測定していません。
* フックできないカーネルのアクティブ化は、数ミリ秒の間、本物のフォアグラウンドを変えることがあります。ガードがそれを返します（`status` の `fg-restored`）。そのタイミングで届いた本物のキーは破棄されます。

## テスト

すべてのテストは `vcursor-testtarget.exe` に対して実行され、本物の入力は一切生成しません。テストウィンドウは `tools\monitor-guard.ps1` で配置します。これは、ポリシーの `monitors.keep_off` に挙げたモニター（`docs/policy.md`）にウィンドウを出さず、ウィンドウがそれに触れる前にテストを停止します（終了コード 4）。

* `build\vcursor.exe _selftest policy` と `_selftest typeguard`：純粋関数のテーブルです。
* `python mcp\test_steps.py`：MCP サーバーのステップパーサーとアダプターです。exe は起動しません。
* `python mcp\test_client.py --out <dir>`：MCP stdio クライアントを通した MCP サーバーのエンドツーエンドテストです。自分で書き出すテスト用ポリシーを使います。
* `tools\test-generic.ps1 -Out <dir>`：すべてのテストです。各フェーズの前後に本物のカーソルとフォアグラウンドのスナップショット（`tools\realstate.ps1`）を取り、イベント駆動のフォアグラウンドウォッチャー（`tools\fgwatch.ps1`）が動作します。
* `tools\test-batch2.ps1 -Out <dir> [-Only targets,policy,...]`：ターゲットの選択とポリシー（セクション `targets`、`policy`、`inject-check`）、クリップボード、ビジーなスレッド、DPI、shot と compare、`run`、`wait-idle`、タイトルバーと枠、開いたままのドラッグです。
* `tools\test-contract.ps1 -Out <dir> [-Only abort,fg-guard,...]`：`VCURSOR_TEST=1` で起動したターゲットでのセッション不変条件です（DLL はそのとき、ガードのために本物のデスクトップを偽装するテストコマンドを受け付けます）。
* `tools\test-maximize.ps1`、`tools\test-activation.ps1`、`tools\test-syscommand.ps1`、`tools\menubar-probe.ps1`、`tools\test-park.ps1`、`tools\check-no-clip-posts.ps1 [-SelfTest]`（vcursor の外でアプリにクリップボードコマンドをポストするスクリプトがないことを確認します）、`tools\overlay-check.ps1 -TargetPid P`（実行中のオーバーレイを調べます）。
* `tools\test-decoy.ps1 -Out <dir>` は、約 20 秒間、**本物の**フォアグラウンドを変更します（ガードがそれを返すことを確認します）。作業していないときに、自分で実行してください。

結果は `<dir>\results.txt`（PASS / FAIL / INFO）に出力されます。終了コードは FAIL の数です。

## ライセンス、名称、貢献

GPL バージョン 3（`LICENSE`）。MinHook は独自のライセンスを維持します（`THIRD-PARTY-NOTICES.md`）。名称に関する追加条件（GPL セクション 7(c) と 7(e)、`LICENSE` に記載）：改変したバージョンを他者に配布する場合、公式の vcursor を名乗ったり、自分のために「vcursor」の名称を使ったりしてはいけません。改変していないコピーと、変更を還元するために作ったフォークは、この名称を保持できます。貢献については `CONTRIBUTING.md` を参照してください。
