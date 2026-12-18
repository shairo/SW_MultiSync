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

GUI と DLL の同時保存は `plugins\<id>.ini.lock` を使って排他し、置換直前にファイルの識別情報と内容を再確認します。このロックファイルは保存後も残るため、そのまま使用してください。外部エディタによる同時置換には競合の余地が残ります。

設定ファイルの場所は、最初は DLL のあるフォルダーです。GUI（`SWMultiSync.exe`）が接続すると、`config.root` で GUI のフォルダーを DLL に教えます。教えたあとは `swhook.ini` と `plugins\<id>.ini` を、そのフォルダーから読み書きします（DLL を別のフォルダーから入れても設定は GUI のフォルダーにまとまります）。起動時の項目は次の起動から効きます。`status` の `configDir` が、今の設定のフォルダーです。

GUI は、サーバーが起動していないときも、この同じ書き込み処理（`pluginconfig.h`）で ini を保存します。保存先は、サーバーがいてもいなくても GUI のフォルダーの `plugins\<id>.ini` です。サーバーが起動していれば、GUI は接続するたびに `config.root` で自分のフォルダーを教え、教えられたことを確かめてから画面と保存を使えるようにします。教えられるまでは、そのサーバーのプラグイン画面は使えず、保存も断ります（サーバーの ini と GUI の ini が別々になるのを防ぐため）。教えたあとの保存は、そのプラグインだけ `config.reload` で読み直させます。読み直しに失敗しても、保存できていれば保存は成功とし（返事の `reloaded:false`）、画面は「次の接続のときに反映」と出します。反映されていない保存は GUI が覚えておき、サーバーとつながった（つながり直した）ときに、そのプラグインだけ 1 回読み直させます。その間の次の変更は、覚えた値を基準にして `config_stale` で断られません。`config.save` は設定のフォルダーの `swhook.ini` の本体設定だけを保存します。

公開前は、`swplugin_config_table` のない古い DLL を読めなくてかまいません（ユーザーの判断、2026-12-16）。設定の項目の定義はこの表の1か所だけにするためで、表のない DLL は GUI でもサーバーでも設定の項目を知る手段がありません。公開後は、この例外を外します。

旧ルートキーや旧 `[mod.<id>]` 節は読み込みません。

## GUI ABI

`swplugin_gui.h` は Windows x64 専用の C ABI 1.0 です。`SwPluginGuiLayout`、`SwPluginGuiSnapshot`、ホスト・作成・ビュー・関数表はサイズ付きの固定レイアウトです。文字列は NUL を含まない長さ付き UTF-8 を使い、コールバックと HWND は GUI の UI スレッドで扱います。画面 DLL は別スレッドや入れ子のメッセージループを作らず、例外を ABI 境界の外へ出しません。

作成後の呼出順は `create` → `layout` → `set_connected(true)` → `update` → `set_visible(true)` です。画面の子ウィンドウの位置と大きさはホストが決めます。GUI の大きさや DPI が変わると、ホストが子ウィンドウをプラグインの領域いっぱい（`width_px`×`height_px`）に動かしてから `layout` を呼びます。サブタブの切替では表示状態を更新し、画面が隠れていても新しいスナップショットを渡します。切断時は専用 IPC 操作を拒否してから切断状態を通知し、再接続では新しいサーバー・インスタンスのスナップショットで更新します。終了時は非表示、切断、`destroy`、DLL 解放、一時複製の削除の順です。画面 DLL がない、入口がない、または検査・作成に失敗した場合も汎用表を使えます。

画面からの IPC は表示中かつ接続中の UI 操作だけに限定します。ホストが要求 ID、接続インスタンス、プラグイン ID・製品版を追加し、許可した設定・コマンドだけをサーバー側で所有者検査します。GUI の共有 IPC 接続は一件ずつ使い、送受信全体に 200 ms と 64 KiB の上限を設けます。応答 ID またはインスタンスが違う場合とタイムアウトでは接続を破棄し、再送しません。再取得は UI 操作が戻った後にまとめて予約します。

ホストが JSON に書く小数（`F64` の値、設定値）は、読み戻して同じ値になる最短の桁（6・15・17 桁のいずれか）で書きます。6 桁で表せない値（例: 1/3 は `0.33333333333333331`）は長くなるので、多数の小数を返すプラグインは、応答の上限 `SWPLUGIN_MAX_IPC_BYTES`（64 KiB）を超えないよう、値の数か桁（プラグインの側で丸めてから渡す）を抑えてください。

既定に戻すなど元に戻しにくい操作の前には、画面はホストの確認 `host.confirm`（`SwPluginGuiHost` の末尾に追加。はい・いいえ）で利用者に尋ねます。確認はホストが出し（MessageBox、オーナーはホストの窓、既定は「いいえ」）、はいのときだけ送ります。いいえのときは何も送らず、画面も変えません。確認を出している間、ホストは 1 秒ごとの更新と再取得を止め、閉じたあとに再取得を一度予約します。確認はボタン処理の中、利用者の入力の処理中、画面が見えているときだけ受け付けます。`size` が `confirm` の位置より小さい古いホスト（または `confirm` が null）では確認を出さず、従来どおり送ります。公開前のため GUI ABI の minor は上げていません。

ABI 1.x で項目を追加するときは末尾に追加して GUI ABI minor を上げます。既存項目の配置・意味・所有権・呼出段階や順序・ホスト呼出動作を変える場合は GUI ABI major を上げます。サーバー ABI の版を GUI ABI の版として再利用しません。サーバーと GUI の DLL の製品版は major.minor を一致させます（patch は違ってよい）。そのため patch の版では、画面が読む診断値（`status.plugins[].data`）、設定のキー・型・既定値・範囲・意味、コマンドの形を変えません。これらを変えるときは minor 以上を上げます。サーバーに接続中、GUI は画面 DLL の設定の表をサーバーの設定項目（`config.get` の `fields` のキー・型・既定値・範囲）と照合し、違う場合は画面からの保存と既定への復帰を `config_table_mismatch` で断ります。

専用画面を持つプラグインは `swplugin_describe`、`swplugin_init`、`swplugin_gui_init` の三つを公開します。サーバー DLL は GUI ABI の入口を呼ばず、GUI はサーバー ABI の二つの入口を呼びません。設定変更は一回の `config.set` で反映・保存されます。

## 公開されているプラグイン

プラグインは本体とは別のリポジトリで作り、DLL を `plugins\` に置いて使います。標準配布 ZIP にプラグイン DLL は含まれません。設定・コマンド・診断値などの仕様は各リポジトリの `docs/spec.md` にあります。

| プラグイン | リポジトリ | 内容 |
|---|---|---|
| WebMap | [SW_MultiSync-WebMap](https://github.com/sk7z-xyz/SW_MultiSync-WebMap) | WebMap アドオン（Bridge 経由）の車両の位置を、遠くの車両の中継の元データに使う。IPC `addon.poses`・`addon.kinds` を登録し、表 `webmap.fake_orders` を提供する |
| FakeMissile | [SW_MultiSync-FakeMissile](https://github.com/sk7z-xyz/SW_MultiSync-FakeMissile) | WebMap の `webmap.fake_orders` の命令から、見え方ルール（下記）を登録する。WebMap に依存する |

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

## 外部の位置（`put_external`）の中継

`SWPLUGIN_CAP_EXTERNAL` を受けた DLL は、車両の世界位置を `put_external` で入れられます。本体の同期改善（`relay`）はそれを
その車両の最新のサンプルとして使い、遠くの受け手へ次の形で届けます（設計は `目的と設計.md` §3.4「外部の源」）。

- サーバーがその受け手へ最も細かい間隔（`X` 5）で送っていて遅れていない間は、外部の位置を足しません（元の位置だけが届きます）。
- それ以外の受け手には、外部の位置が 30 tick 以内に届いている間、足すエントリと、その受け手への元のエントリの `X` を 5 にします。
  受け手ごとの最初の1件は、受け手の表示の遅れが 10 tick を超えているときだけ `flag = 1` にし、遅れをすぐ 5 tick にします。
  近くでゲームの位置を細かく受けていた受け手（遅れがもう 5 tick ほど）には付けません。`flag = 1` はクライアントに
  持っているサンプルを捨てさせるので、付けるとその瞬間に車両が飛びます（ミサイルの煙の線が分かれます）。この車両には予測を足しません。
- 源が終わると（`drop_external`、`drop_all_external`、60 tick 位置が届かない、サーバーの位置に戻す、relay OFF、
  プラグインのアンロードなど）、受け手への次の元のエントリの `X` が 10 を超えていれば `flag = 1` を付け、表示の遅れを
  一度にサーバーの間隔へ戻します。本体の DLL を外すとき（`swctl unload`）は、送信のフックを外す前にすべての源を終わらせ、
  止めが送られるまで最大 13 秒（サーバーの最も長い間隔 720 tick ＋ 余裕）待ちます。その間、新しい外部の位置は `SWPLUGIN_E_PHASE` で断ります。`get_external_counters` の `empty_stops` は、源が終わったために受け手が中継をやめた回数
  （本体全体。受け手と中継の1回ごとに1回）です。relay OFF でやめた分は数えません（源は終わっていないため）。
- 見え方ルールのある車両は、外部の位置があっても中継しません。

## ABI の互換性

現在のサーバー ABI は **1.1**、GUI ABI は **1.0** です。各 ABI で追加フィールドやコールバックは末尾に加えて、その ABI の minor を上げます。既存フィールドの配置・意味・所有権・呼出段階・順序を変える場合は該当する ABI の major を上げます。削除した値や意味を再利用しないでください。ABI を変更した場合はこの文書と `ipc-protocol.md` など関係するプロトコル文書を同時に更新してください。

## 互換性を守るテスト

本体の検査（`tools/rectest/`）は、プラグインのソースに依存せず、次の項目を実際の段階で呼びます。`test_pluginhost.cpp` の互換用プラグイン（`compat`）が各 API と各コールバックを使い、リレーのバイト列は `test_relay18.cpp` と `test_pluginhost.cpp` で直接見ます。

| 項目 | テストファイル | チェック名（`check` の文字列） |
|---|---|---|
| ABI 版・テーブル大きさ・`SWPLUGIN_CAP_EXTERNAL`・`host_context`（初期化時） | `test_pluginhost.cpp` | `host table at init: ABI version, table size, CAP_EXTERNAL, host context` |
| ABI 1.0 の DLL は `CAP_APPEARANCE` を受け取らない | `test_pluginhost.cpp` | `ABI 1.0 host table hides CAP_APPEARANCE` |
| ABI 1.0 の `set_appearance` は `SWPLUGIN_E_UNSUPPORTED`（規則は作られない） | `test_pluginhost.cpp` | `ABI 1.0 appearance call keeps the reserved UNSUPPORTED behavior` |
| ABI 1.1 の DLL は `CAP_APPEARANCE` を受け取り、規則を登録できる | `test_pluginhost.cpp` | `ABI 1.1 owner registers and stores an appearance rule` |
| 所有者が違う車両の規則は置き換え・解除できない | `test_pluginhost.cpp` | `a different owner cannot replace or clear the rule` |
| `set_appearance` `FOLLOW` で規則を登録する | `test_pluginhost.cpp` | `set_appearance FOLLOW: the rule is stored with its mode` |
| `SELF_OFFSET` は既存の `FOLLOW` 規則を置き換える | `test_pluginhost.cpp` | `set_appearance SELF_OFFSET replaces the rule` |
| 規則のある車両は中継の対象にならない | `test_pluginhost.cpp` | `a vehicle under an appearance rule is not relayed` |
| `CLEAR` で規則を解除する | `test_pluginhost.cpp` | `set_appearance CLEAR removes the rule` |
| 依存先が先に初期化される | `test_pluginhost.cpp` | `required dependent initializes after provider` |
| 宣言した依存のインターフェースを `with_interface` で借りて呼べる（表の内容も届く） | `test_pluginhost.cpp` | `declared interface is borrowed and called during init` |
| 宣言のない依存先のインターフェースは借りられない | `test_pluginhost.cpp` | `interface lookup without a declared dependency is rejected` |
| インターフェースの版が合わないと `SWPLUGIN_E_ABI` | `test_pluginhost.cpp` | `interface version mismatch is rejected` |
| インターフェース訪問中の本体 API 呼び出しは `SWPLUGIN_E_PHASE` | `test_pluginhost.cpp` | `host API reentry from interface visitor is rejected` |
| 初期化中の外部変更は `SWPLUGIN_E_PHASE` | `test_pluginhost.cpp` | `external mutation during init is rejected` |
| 状態表の順序（依存先が先） | `test_plugin_dllload.cpp` | `status array lists provider before dependent` |
| 終了順（依存先は後、依存元が先に終わる） | `test_plugin_dllload.cpp` | `dependent shutdown precedes provider shutdown`、`consumer shutdown precedes provider shutdown` |
| 依存の版違い・ABI 違いの理由 | `test_plugin_dllload.cpp` | `server ABI mismatch is reported` |
| `log`（警告が指定の段階でホストのログに届く） | `test_pluginhost.cpp` | `log: the plug-in's line reaches the host log at its level` |
| `put_external`（取り込まれ、外部の最新標本になる） | `test_pluginhost.cpp` | `put_external: the pose becomes the vehicle's newest sample` |
| `get_external_counters`（受理数の計上） | `test_pluginhost.cpp` | `get_external_counters: the accepted sample is counted` |
| `get_external_counters`（`empty_stops`: 源が止まって受け手がやめた回数、1回の中継につき1回） | `test_pluginhost.cpp` | `get_external_counters: empty_stops counts the run that ended with its source`、`get_external_counters: a run that already owes its stop is counted once` |
| `drop_external`（外部の履歴が消える） | `test_pluginhost.cpp` | `drop_external: the source's history is gone` |
| 外部の送り手の最初の項目は flag 1、X 5 で、ブリッジされない（バイト） | `test_pluginhost.cpp` | `A2 (bytes): the source's first entry to B is flag 1 at X 5` |
| 外部の送り手の残りの項目は flag 0、X 5（バイト） | `test_pluginhost.cpp` | `A2 (bytes): the rest of the run is flag 0 at X 5` |
| 外部の送り手が消えた後の、受け手の次の自前の項目は flag 1、自分の X（バイト） | `test_pluginhost.cpp` | `A3 (bytes): B's next native entry of V is flag 1 at its own X` |
| 外部の送り手の走行（X 5、遅れが大きい受け手への最初は flag 1、停止時 flag 1 は一度だけ） | `test_relay18.cpp` | `run: every added entry of V carries X 5 and is not bridged`、`run: the first added entry is flag 1, the others flag 0`、`stop: B's next native entry of V is flag 1 at its X` |
| Steam が断った、または Steam に渡らなかった ch2 のコピーの停止は、次の元のエントリでもう一度送る（`ch2_sent`、`dllmain.cpp` が送信の結果で呼ぶ） | `test_relay18.cpp` | `refused copy: the stop is sent again`、`copy not handed to Steam: the stop is sent again`、`stop: sent once, the native entry after it is flag 0` |
| 実際のキャプチャで、動くすべての車両に外部の位置を入れた再生（最も細かい間隔の受け手には足さない、X 5、走りの始めは遅れが大きいときだけ flag 1、止めの flag 1、出力のハッシュ） | `test_relay18_ext.cpp`（`relay_baseline.sh`） | `check near`、`x`、`start`、`stop`、`bytes` が 0、`relay_ext_*.dump` のハッシュ |
| 外部の位置があっても、サーバーが最も細かい間隔（X 5）で送っている受け手には足さない。間隔が広がると走り始める（遅れは 5 tick ほどなので flag 1 は付けない） | `test_relay18.cpp` | `near: nothing added from the external source while the server's X to B is 5`、`near: once the server's X to B widens, the run starts without flag 1 (D is already about 5)` |
| 送り手が静かな間（held・未供給）はブリッジしない | `test_relay18.cpp` | `held, not fed: no bridged entry for the externally fed vehicle`、`held, not fed: nothing added while the source is quiet` |
| `on_tick` が時計と世代を受け取る | `test_pluginhost.cpp` | `on_tick: the plug-in gets the tick and its generation` |
| `on_world_reset` が理由・新 tick・世代を受け取る | `test_pluginhost.cpp` | `on_world_reset: the plug-in gets the reason, the new tick and the generation` |
| `on_vehicle_removed`（`REMOVE_WORLD`）で規則が終わる | `test_pluginhost.cpp` | `on_vehicle_removed (WORLD): the plug-in is told and the vehicle's rule ends` |
| `shutdown` は一度だけ呼ばれる | `test_pluginhost.cpp` | `shutdown: the fixture is shut down once` |
| 状態の行（`key`・`label`・`value`）と `data` の名前 | `test_pluginhost.cpp` | `status rows: key, label and value keep their names`、`status data: the written field keeps its name and value` |
| 登録コマンドが引数付きで応答を返す | `test_plugin_dllload.cpp` | `a plug-in command with its arguments replies with its records and fed counts`、`failed plug-in command replies with one error key holding the plug-in's reason` |
| 設定の読み込み・既定値・日本語の表示名 | `test_plugin_dllload.cpp` | `reload reads prepared plugin settings`、`defaults command resets all plugin settings in one save`、`config field metadata exposes Japanese-only plugin labels` |
| `get_world_tick`（既知の tick と世代を返す） | `test_pluginhost.cpp` | `get_world_tick: the plug-in reads the known tick and its generation` |
| `on_config`（初回は各設定の値を受け取る） | `test_pluginhost.cpp` | `on_config: the initial value of each setting reaches the plug-in` |
| `on_game_pose`（元の msgType 18 の項目。ch2 のフレームからは、中継が書き換える前の X・flag・姿勢・受け手が届く。`dllmain.cpp` は `on_ch2_frame` で、プラグインへ渡してから中継する） | `test_pluginhost.cpp` | `on_game_pose: the plug-in gets the original pose fields`、`on_game_pose from a ch2 frame: the server's own X, flag, pose and recipient, not the relay's copy`、`on_ch2_frame: the copy to B carries the relay's X` |
| `drop_all_external`（外部の源をすべて消す）、消したあとの `put_external` | `test_pluginhost.cpp` | `drop_all_external: every external source is dropped`、`put_external again after the drop: a new source is accepted` |
| 本体を外すとき（`close_external`）: 源をすべて終わらせ、新しい `put_external` は `SWPLUGIN_E_PHASE`、受け手の次の元のエントリーに止め | `test_pluginhost.cpp` | `close_external: every source ends; the run on B still owes its stop`、`close_external: a new pose is refused`、`close_external: B's next native entry carries the stop, and nothing is pending after it` |
| 設定の範囲外の値は拒否し、ファイルと有効値は変えない | `test_plugin_dllload.cpp` | `an out-of-range value is refused and the file and effective value stay unchanged` |
| GUI の入口 `call_ipc`（応答・重複する項目・未所有のコマンド・同時実行・プラグインが決めた要求 ID） | `test_plugin_gui_host.cpp` | `matching response accepted`、`host attaches instance, id, and version scope`、`duplicate request fields rejected`、`unowned command rejected`、`shared IPC gate rejects a concurrent request`、`plugin supplied request id rejected` |
| GUI の応答バッファ（`SWPLUGIN_GUI_MAX_REPLY_BYTES` より小さいものは送信前に拒否） | `test_plugin_gui_host.cpp` | `a reply buffer smaller than SWPLUGIN_GUI_MAX_REPLY_BYTES is refused before any request is sent` |
| `SWPLUGIN_GUI_SNAPSHOT_HOOKED`・`RELAY`（サーバーが応答しているあいだだけ立つ） | `test_plugin_gui_host.cpp` | `a running server sets HOOKED and RELAY on the screens`、`a server that is up but not hooked does not set HOOKED`、`the server coming back sets HOOKED again` |
| GUI の版の照合（major.minor が同じなら patch の違いは開く） | `test_plugin_gui_host.cpp` | `a newer patch of the same major.minor opens the screen`、`a different product minor version falls back` |
| GUI の更新要求（`request_refresh`、GUI ABI 側のみ） | `test_plugin_gui_host.cpp` | `exactly one refresh is posted after the question closes` |

`request_refresh` は GUI ABI（`src/pluginapi/swplugin_gui.h`）にだけあり、プラグイン本体の ABI にはありません。上の表のとおり GUI 側の検査で扱います。

新しい連携機能（API の呼び出し、コールバック、フィールド、登録の種類）を足すときは、この表に行を足し、対応するチェックを同じ変更で書いてください。表のチェック名を変える場合は、この文書も同時に直してください。
