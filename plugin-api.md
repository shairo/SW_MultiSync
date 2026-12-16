# 連携プラグイン API

`src/pluginapi/swplugin.h` は `swhook.dll` と連携プラグイン DLL が共有するサーバー ABI 定義です。GUI の専用画面は独立した `src/pluginapi/swplugin_gui.h` の ABI を使います。二つの ABI の版は別々に管理します。

## 配置と公開関数

`swhook.dll` と同じディレクトリに `plugins\` を作り、`<id>.dll` を置きます。`pluginsEnabled=1` のとき、起動時に `plugins\*.dll` をファイル名順で列挙します。既定値は有効です。DLL の探索先はプラグイン DLL のディレクトリと Windows の System32 に限定します。

サーバー側のプラグイン API として次の三つを必ず公開してください。

- `swplugin_describe` — 副作用を起こさず、ID、製品版、必要なサーバー ABI と依存を返します。
- `swplugin_init` — ホスト関数表を受け取り、コールバック関数表を返します。
- `swplugin_config_table` — 副作用を起こさず、ID、製品版、設定の項目（`SwConfigDef`）の並びを返します。`swplugin_init` が `register_config` で登録する項目と、同じ並び・同じ内容でなければ、ホストは読み込みを失敗にします。サーバーが起動していない間も、GUI はこの表で設定の項目を見せ、保存します。

専用画面を持つ DLL は、GUI ABI の `swplugin_gui_init` も公開します。GUI は `plugins\<file>` に置かれたローカル DLL を保護した一時領域へ複製して読み込み、サーバーの `status.plugins[]` にあるファイル名と照合します。GUI は DLL の宣言 ID がサーバー側と完全一致し、製品版の major.minor がサーバー側と一致し（patch は違ってよい）、同じ DLL の設定の表の版が画面の宣言と完全一致し、GUI ABI major が一致し、要求 minor がホスト minor 以下で、関数表のサイズと必須コールバックが有効な場合にだけ専用画面を開きます。条件を満たさない場合は汎用の設定・診断表を表示します。GUI は `swplugin_init` を呼ばず、サーバーも `swplugin_gui_init` を呼びません。サーバーが起動していない間、GUI は手元の DLL の複製から `swplugin_describe` と `swplugin_config_table` だけを呼んで（副作用のない関数です）、プラグインの一覧と設定の項目を得ます。`swplugin_init` と、サーバーとの接続は行いません。

`SWPLUGIN_BUILD_DLL` を定義し、`SWPLUGIN_EXPORT` を使います。MSVC x64、C リンケージ、`__cdecl`、固定幅整数、POD 構造体を使い、C++ オブジェクト、例外、メモリ所有権を ABI の境界に出さないでください。テキストは NUL を含まない UTF-8 です。詳しい構造体・呼出規約・関数の有効段階は公開ヘッダーを参照してください。

GUI の入口を含める場合は `SWPLUGIN_GUI_BUILD_DLL` を定義し、`SWPLUGIN_GUI_EXPORT` を使います。GUI ABI の境界も同じ C リンケージと例外禁止の規則に従います。

## 依存と寿命

全候補の宣言を読んだ後、必須依存先から初期化します。任意依存は解決可能で、循環を作らない場合にのみ有効になります。同じ ID を宣言した DLL は全て失敗です。自己依存と必須依存の循環も失敗します。無関係なプラグインは続けて初期化します。

プラグイン同士で関数表を共有する場合、利用側は依存先 ID と最低製品版を宣言します。初期化またはコールバック中に `with_interface` で表を一時的に借りてください。visitor の実行中にホスト API を再入できません。表や提供側の内部ポインタを保存しないでください。

初期化とコールバックはホストが状態ロックを持って同期的に呼びます。待機、ファイル I/O、スレッド作成、ホストへの IPC 再入は行わないでください。プラグインのコールバックが失敗すると、そのプラグインと依存するプラグインを隔離します。通常終了・隔離では逆依存順に `shutdown` を呼び、DLL は後で逆順に解放します。

IPC の `status.plugins[]` と `stats.get.plugins[]` は有効項目を初期化順に、失敗・隔離項目を候補順に返します。状態は `active`、`failed`、`disabled` です。`reasonCode` は機械判定用、`error` はログ向けです。依存、診断行、設定ファイルの状態は同じ項目に含まれます。

## 設定ファイル

設定は DLL ファイル名ではなく ID で識別する `plugins\<id>.ini` に保存されます。ホストが読む形式は UTF-8（先頭 BOM 可）の無節 `key = value` です。空行と `#` / `;` コメントを許可し、未知の設定行やコメントは保存時に保持します。重複キー、節、壊れた行、型・範囲違反、不正 UTF-8、NUL、64 KiB 超過はファイル全体の異常です。

プラグインは `register_config` でキー、型、範囲、日本語の表示名と説明を宣言します。起動時にファイルがない場合は既定値を使い、変更時にファイルを作ります。異常ファイルは既定値で起動し、IPC の `configFile` とログに警告を出します。

`config.set` はプラグインの設定を一時ファイルに書いてから原子的に置き換えます。保存が失敗した場合はファイル、実効値、通知を変えません。`config.set` に `plugin` と `defaults:true` を渡すと、そのプラグインの全キーを既定値に戻します。手編集を反映するには `config.reload` を実行します。`plugin` を付けると、そのプラグインの ini だけを読み直します（本体の `swhook.ini` と他のプラグインには触れません）。再読込に失敗したプラグインは直前の実効値を維持し、他の設定は独立に反映します。

設定ファイルの場所は、最初は DLL のあるフォルダーです。GUI（`SWMultiSync.exe`）が接続すると、`config.root` で GUI のフォルダーを DLL に教えます。教えたあとは `swhook.ini` と `plugins\<id>.ini` を、そのフォルダーから読み書きします（DLL を別のフォルダーから入れても設定は GUI のフォルダーにまとまります）。起動時の項目は次の起動から効きます。`status` の `configDir` が、今の設定のフォルダーです。

GUI は、サーバーが起動していないときも、この同じ書き込み処理（`pluginconfig.h`）で ini を保存します。保存先は、サーバーがいてもいなくても GUI のフォルダーの `plugins\<id>.ini` です。サーバーが起動していれば、GUI は接続するたびに `config.root` で自分のフォルダーを教え、教えられたことを確かめてから画面と保存を使えるようにします。教えられるまでは、そのサーバーのプラグイン画面は使えず、保存も断ります（サーバーの ini と GUI の ini が別々になるのを防ぐため）。教えたあとの保存は、そのプラグインだけ `config.reload` で読み直させます。読み直しに失敗しても、保存できていれば保存は成功とし（返事の `reloaded:false`）、画面は「次の接続のときに反映」と出します。反映されていない保存は GUI が覚えておき、サーバーとつながった（つながり直した）ときに、そのプラグインだけ 1 回読み直させます。その間の次の変更は、覚えた値を基準にして `config_stale` で断られません。`config.save` は設定のフォルダーの `swhook.ini` の本体設定だけを保存します。

公開前は、`swplugin_config_table` のない古い DLL を読めなくてかまいません（ユーザーの判断、2026-12-16）。設定の項目の定義はこの表の1か所だけにするためで、表のない DLL は GUI でもサーバーでも設定の項目を知る手段がありません。公開後は、この例外を外します。

旧ルートキーや旧 `[mod.<id>]` 節は読み込みません。

## GUI ABI

`swplugin_gui.h` は Windows x64 専用の C ABI 1.0 です。`SwPluginGuiLayout`、`SwPluginGuiSnapshot`、ホスト・作成・ビュー・関数表はサイズ付きの固定レイアウトです。文字列は NUL を含まない長さ付き UTF-8 を使い、コールバックと HWND は GUI の UI スレッドで扱います。画面 DLL は別スレッドや入れ子のメッセージループを作らず、例外を ABI 境界の外へ出しません。

作成後の呼出順は `create` → `layout` → `set_connected(true)` → `update` → `set_visible(true)` です。画面の子ウィンドウの位置と大きさはホストが決めます。GUI の大きさや DPI が変わると、ホストが子ウィンドウをプラグインの領域いっぱい（`width_px`×`height_px`）に動かしてから `layout` を呼びます。サブタブの切替では表示状態を更新し、画面が隠れていても新しいスナップショットを渡します。切断時は専用 IPC 操作を拒否してから切断状態を通知し、再接続では新しいサーバー・インスタンスのスナップショットで更新します。終了時は非表示、切断、`destroy`、DLL 解放、一時複製の削除の順です。画面 DLL がない、入口がない、または検査・作成に失敗した場合も汎用表を使えます。

画面からの IPC は表示中かつ接続中の UI 操作だけに限定します。ホストが要求 ID、接続インスタンス、プラグイン ID・製品版を追加し、許可した設定・コマンドだけをサーバー側で所有者検査します。GUI の共有 IPC 接続は一件ずつ使い、送受信全体に 200 ms と 64 KiB の上限を設けます。応答 ID またはインスタンスが違う場合とタイムアウトでは接続を破棄し、再送しません。再取得は UI 操作が戻った後にまとめて予約します。

既定に戻すなど元に戻しにくい操作の前には、画面はホストの確認 `host.confirm`（`SwPluginGuiHost` の末尾に追加。はい・いいえ）で利用者に尋ねます。確認はホストが出し（MessageBox、オーナーはホストの窓、既定は「いいえ」）、はいのときだけ送ります。いいえのときは何も送らず、画面も変えません。確認を出している間、ホストは 1 秒ごとの更新と再取得を止め、閉じたあとに再取得を一度予約します。確認はボタン処理の中、利用者の入力の処理中、画面が見えているときだけ受け付けます。`size` が `confirm` の位置より小さい古いホスト（または `confirm` が null）では確認を出さず、従来どおり送ります。公開前のため GUI ABI の minor は上げていません。

ABI 1.x で項目を追加するときは末尾に追加して GUI ABI minor を上げます。既存項目の配置・意味・所有権・呼出段階や順序・ホスト呼出動作を変える場合は GUI ABI major を上げます。サーバー ABI の版を GUI ABI の版として再利用しません。サーバーと GUI の DLL の製品版は major.minor を一致させます（patch は違ってよい）。そのため patch の版では、画面が読む診断値（`status.plugins[].data`）、設定のキー・型・既定値・範囲・意味、コマンドの形を変えません。これらを変えるときは minor 以上を上げます。サーバーに接続中、GUI は画面 DLL の設定の表をサーバーの設定項目（`config.get` の `fields` のキー・型・既定値・範囲）と照合し、違う場合は画面からの保存と既定への復帰を `config_table_mismatch` で断ります。

WebMap と FakeMissile は画面入口を含むため `swplugin_describe`、`swplugin_init`、`swplugin_gui_init` の三つを公開します。サーバー DLL は GUI ABI の入口を呼ばず、GUI はサーバー ABI の二つの入口を呼びません。設定変更は一回の `config.set` で反映・保存され、画面に保存ボタンはありません。WebMap の「既定に戻す」は全種類を一度に戻します。状態の札は診断値から計算し、取得できない値をゼロとして表示しません。WebMap の画面文言は `docs/progress/webmap-gui-mock.html`、FakeMissile の専用画面文言は `docs/progress/fakemissile-gui-design.md` に合わせます。

## WebMap

`plugins\webmap.dll` はオプションのサンプルプラグインです。`addon.poses` と `addon.kinds` の IPC 形式は維持しています。`addonPoses` の親設定はなく、`addonMissile`、`addonDrone`、`addonShip`、`addonTank`、`addonSub`、`addonAir`、`addonOther` の七つの種類設定で投入を制御します。七つ全てを ON から OFF にしたとき WebMap の外部履歴を破棄し、以後の束を中継に投入しません。照合・信頼・中継の動作は従来どおりです。

診断値には最後に処理した束までの `receiveAgeMs`、Steam が受理した WebMap 由来の追記数 `sentEntries`、最後の受理からの `lastSentAgeMs` が含まれます。受信前の `receiveAgeMs` と未送信の `lastSentAgeMs` は省略されます。これらの計数は診断用で、中継判断には使いません。

WebMap 製品版 **1.2.0** は `webmap.fake_orders` **1.0.0** の読み取り専用表を提供します。宣言は [fake_orders_api.h](plugins/webmap/fake_orders_api.h) にあります。受理した `addon.poses` 束から `al=[[F,T],…]`、`pk=[[F,S],…]`、`fk=[F,…]` を置き換えます。各 ID は `1..UINT32_MAX-1`、各一覧は128件、車両 ID の和集合も128件までです。省略は空として扱い、不正な fake 欄はその束の三一覧を空にします。位置データの受理結果は変えません。

`plugins\fakemissile.dll` は製品版 **1.1.0** です。サーバー ABI 1.1 と `SWPLUGIN_CAP_APPEARANCE`、GUI ABI 1.0 を使い、必須依存 `webmap >= 1.0.0` を宣言します。初期化時に `webmap.fake_orders` の版と表サイズを検査します。WebMap と同じサーバー側 `plugins\` に置くと、受理済みの命令から `FOLLOW`、`SELF_OFFSET` の見え方ルールを登録します。GUI の専用画面を使う場合は、サーバー側と同じ製品版の DLL を GUI 実行ファイルの `plugins\` にも置きます。サーバーと GUI が使う DLL の製品版は完全一致が必要です。

同一車両の命令は alias、船下待機、待機位置の順で選びます。`parkUnderShip=false` の場合は船下待機を候補から除外します。`parkDepthM` は船下・待機位置の両方に使う深さです。既定は `enabled=1`、`trailM=5`、`parkDepthM=300`、`parkUnderShip=1`、`staleTicks=300` です。`standbyDepthM` は設定として登録せず、有効値にも移行しません。INI に残っている場合は未知行として保存時に保持されます。FakeMissile の設定は `plugins\fakemissile.ini` に保存され、各設定は `config.set` で変更・保存できます。WebMap の車種別位置投入設定と FakeMissile の設定は独立しています。

FakeMissile の `status.plugins[].data` は機械可読の診断値です。`providerState` と `orderState` は TEXT、`lastOrderAgeTicks` は条件付き U64、`followOrders`・`parkOrders`・`standbyOrders` は U64、`enabled` と `applyFailed` は BOOL、`appliedVehicles` と `errors` は U64 です。命令件数は有効な束の候補選択後の値で、`enabled` に依存しません。`lastOrderAgeTicks` は既知世界の同世代で年齢を計算できる場合だけ含まれます。専用画面や汎用状態行はこの型付き値を使い、人間向け行の文章は状態判定に使いません。

標準配布 ZIP に WebMap / FakeMissile DLL は含まれません。必要な場合はそれぞれのプラグイン DLL を `plugins\` に配置してください。

## 見え方ルール（サーバー ABI 1.1）

要求 ABI 1.1 以上で `SWPLUGIN_CAP_APPEARANCE` を受け取った DLL は `set_appearance` を使えます。要求 ABI 1.0 の DLL は従来どおりこの CAP を受け取らず、呼び出しには `SWPLUGIN_E_UNSUPPORTED` が返ります。`BODY_POSE` は引き続き予約です。

車両ごとに規則は一つで、登録したプラグインが所有します。`FOLLOW` は同じ受け手に届いた対象 T の姿勢から F の姿勢を作り、`WORLD` は指定した世界姿勢を使い、`SELF_OFFSET` は元の F の位置に世界座標オフセットを加えて回転を合成します。変更するのは F の heavy body の位置と回転、および X / flag です。ほかの body と構成は保持します。

| モード | 姿勢 |
|---|---|
| `FOLLOW` | `pT + R(qT)·position_m + world_offset_m − trail_m·dir`、回転 `normalize(qT ⊗ qLocal)` |
| `WORLD` | 指定した `position_m` と `qLocal` |
| `SELF_OFFSET` | `pF + position_m`、回転 `normalize(qF ⊗ qLocal)` |
| `CLEAR` | 規則を解除し、通常姿勢への復帰を要求 |

登録はゲーム通知または IPC コールバック中に行います。`CLEAR` は設定コールバックからも呼べます。期限 `expires_tick` は同じワールド世代の排他的上限です。`SWPLUGIN_OK` は規則の受理を示し、受け手への反映には元の車両電文、対象姿勢、送信予算が必要です。

規則がある間、その車両 F は同期改善の中継の対象から外れます。中継は F の本来の姿勢を追記せず、F の元の電文の X も書き換えません。受け手に見せる F の姿勢は、見え方の規則だけが決めます。規則が消えると、F は通常の車両として中継の対象に戻ります。

位置・オフセットは有限値に限られます。絶対位置は各軸 ±10,000,000 m、相対位置と世界オフセットは各軸 ±10,000 m、`trail_m` は 0〜10,000 m、四元数は単位長から 0.001 以内です。FOLLOW の対象は自分自身や別の見え方規則で隠す車両にできません。登録は所有者あたり128件、全体512件までです。失敗コードは `SWPLUGIN_E_INVALID`（形式・範囲）、`SWPLUGIN_E_PHASE`（許可外の段階）、`SWPLUGIN_E_OLD`（期限・世代）、`SWPLUGIN_E_CONFLICT`（別所有者または追従制約）、`SWPLUGIN_E_LIMIT`（上限）、`SWPLUGIN_E_UNSUPPORTED`（ABI 1.0）です。

## ABI の互換性

現在のサーバー ABI は **1.1**、GUI ABI は **1.0** です。各 ABI で追加フィールドやコールバックは末尾に加えて、その ABI の minor を上げます。既存フィールドの配置・意味・所有権・呼出段階・順序を変える場合は該当する ABI の major を上げます。削除した値や意味を再利用しないでください。ABI を変更した場合はこの文書と `ipc-protocol.md` など関係するプロトコル文書を同時に更新してください。
