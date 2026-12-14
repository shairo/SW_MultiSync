# 連携プラグイン API

`src/pluginapi/swplugin.h` は `swhook.dll` と連携プラグイン DLL が共有する唯一のサーバー ABI 定義です。GUI 用 ABI は第2回の対象で、この版にはありません。

## 配置と公開関数

`swhook.dll` と同じディレクトリに `plugins\` を作り、`<id>.dll` を置きます。`pluginsEnabled=1` のとき、起動時に `plugins\*.dll` をファイル名順で列挙します。既定値は有効です。DLL の探索先はプラグイン DLL のディレクトリと Windows の System32 に限定します。

DLL は次の二つだけを公開してください。

- `swplugin_describe` — 副作用を起こさず、ID、製品版、必要なサーバー ABI と依存を返します。
- `swplugin_init` — ホスト関数表を受け取り、コールバック関数表を返します。

`SWPLUGIN_BUILD_DLL` を定義し、`SWPLUGIN_EXPORT` を使います。MSVC x64、C リンケージ、`__cdecl`、固定幅整数、POD 構造体を使い、C++ オブジェクト、例外、メモリ所有権を ABI の境界に出さないでください。テキストは NUL を含まない UTF-8 です。詳しい構造体・呼出規約・関数の有効段階は公開ヘッダーを参照してください。

## 依存と寿命

全候補の宣言を読んだ後、必須依存先から初期化します。任意依存は解決可能で、循環を作らない場合にのみ有効になります。同じ ID を宣言した DLL は全て失敗です。自己依存と必須依存の循環も失敗します。無関係なプラグインは続けて初期化します。

プラグイン同士で関数表を共有する場合、利用側は依存先 ID と最低製品版を宣言します。初期化またはコールバック中に `with_interface` で表を一時的に借りてください。visitor の実行中にホスト API を再入できません。表や提供側の内部ポインタを保存しないでください。

初期化とコールバックはホストが状態ロックを持って同期的に呼びます。待機、ファイル I/O、スレッド作成、ホストへの IPC 再入は行わないでください。プラグインのコールバックが失敗すると、そのプラグインと依存するプラグインを隔離します。通常終了・隔離では逆依存順に `shutdown` を呼び、DLL は後で逆順に解放します。

IPC の `status.plugins[]` と `stats.get.plugins[]` は有効項目を初期化順に、失敗・隔離項目を候補順に返します。状態は `active`、`failed`、`disabled` です。`reasonCode` は機械判定用、`error` はログ向けです。依存、診断行、設定ファイルの状態は同じ項目に含まれます。

## 設定ファイル

設定は DLL ファイル名ではなく ID で識別する `plugins\<id>.ini` に保存されます。ホストが読む形式は UTF-8（先頭 BOM 可）の無節 `key = value` です。空行と `#` / `;` コメントを許可し、未知の設定行やコメントは保存時に保持します。重複キー、節、壊れた行、型・範囲違反、不正 UTF-8、NUL、64 KiB 超過はファイル全体の異常です。

プラグインは `register_config` でキー、型、範囲、日本語の表示名と説明を宣言します。起動時にファイルがない場合は既定値を使い、変更時にファイルを作ります。異常ファイルは既定値で起動し、IPC の `configFile` とログに警告を出します。

`config.set` はプラグインの設定を一時ファイルに書いてから原子的に置き換えます。保存が失敗した場合はファイル、実効値、通知を変えません。`config.set` に `plugin` と `defaults:true` を渡すと、そのプラグインの全キーを既定値に戻します。手編集を反映するには `config.reload` を実行します。再読込に失敗したプラグインは直前の実効値を維持し、他の設定は独立に反映します。`config.save` は `swhook.ini` の本体設定だけを保存します。

旧ルートキーや旧 `[mod.<id>]` 節は読み込みません。

## WebMap

`plugins\webmap.dll` はオプションのサンプルプラグインです。`addon.poses` と `addon.kinds` の IPC 形式は維持しています。`addonPoses` の親設定はなく、`addonMissile`、`addonShip`、`addonTank`、`addonSub`、`addonAir`、`addonOther` の六つの種類設定で投入を制御します。六つ全てを ON から OFF にしたとき WebMap の外部履歴を破棄し、以後の束を中継に投入しません。照合・信頼・中継の動作は従来どおりです。

診断値には最後に処理した束までの `receiveAgeMs`、Steam が受理した WebMap 由来の追記数 `sentEntries`、最後の受理からの `lastSentAgeMs` が含まれます。受信前の `receiveAgeMs` と未送信の `lastSentAgeMs` は省略されます。これらの計数は診断用で、中継判断には使いません。

WebMap 製品版 **1.1.0** は `webmap.fake_orders` **1.0.0** の読み取り専用表を提供します。宣言は [fake_orders_api.h](plugins/webmap/fake_orders_api.h) にあります。受理した `addon.poses` 束から `al=[[F,T],…]`、`pk=[[F,S],…]`、`fk=[F,…]` を置き換えます。各 ID は `1..UINT32_MAX-1`、各一覧は128件、車両 ID の和集合も128件までです。省略は空として扱い、不正な fake 欄はその束の三一覧を空にします。位置データの受理結果は変えません。

`plugins\fakemissile.dll` は製品版 **1.0.0** です。必須依存 `webmap >= 1.0.0` を宣言し、初期化時に `webmap.fake_orders` の版と表サイズを検査します。WebMap と同じ `plugins\` に置くと、受理済みの命令から `FOLLOW`、`SELF_OFFSET` の見え方ルールを登録します。優先順位は alias、park、standby です。WebMap の車種別位置投入設定と FakeMissile の `enabled` 設定は独立しています。FakeMissile の設定は `plugins\fakemissile.ini` に保存され、既定で有効です。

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

位置・オフセットは有限値に限られます。絶対位置は各軸 ±10,000,000 m、相対位置と世界オフセットは各軸 ±10,000 m、`trail_m` は 0〜10,000 m、四元数は単位長から 0.001 以内です。FOLLOW の対象は自分自身や別の見え方規則で隠す車両にできません。登録は所有者あたり128件、全体512件までです。失敗コードは `SWPLUGIN_E_INVALID`（形式・範囲）、`SWPLUGIN_E_PHASE`（許可外の段階）、`SWPLUGIN_E_OLD`（期限・世代）、`SWPLUGIN_E_CONFLICT`（別所有者または追従制約）、`SWPLUGIN_E_LIMIT`（上限）、`SWPLUGIN_E_UNSUPPORTED`（ABI 1.0）です。

## ABI の互換性

現在のサーバー ABI は **1.1** です。追加フィールドやコールバックは末尾に加えて ABI minor を上げます。既存フィールドの配置・意味・所有権・呼出段階・順序を変える場合は ABI major を上げます。削除した値や意味を再利用しないでください。ABI を変更した場合はこの文書と `ipc-protocol.md` を同時に更新してください。
