# swhook 制御コマンド（IPC）リファレンス — プロトコル v4

`swhook.dll` が受け付けるコマンドと、それぞれが返す内容の一覧です。同梱の GUI（SWMultiSync.exe）と
`swctl.exe` も、ここにあるコマンドだけで動いています。ほかのツールから操作するときも同じものを使います。

## つなぎ方

- **接続先**：`127.0.0.1:ipcPort`（初期値 28215、`swhook.ini` の `ipcPort`）。外部からはつなげません。
- **形式**：ふつうの TCP で、**1行に JSON オブジェクトを1つ**送り、1行の JSON が返ります（HTTP ではありません）。
- **要求**：`cmd` とコマンドごとの項目を持つ平らなオブジェクトです。`id`（文字列）を付けると、そのまま返事にも付くので、返事を待たずに続けて送れます。
- **返事**：必ず `ok`（真偽値）があります。失敗したときは `error`（文字列）に理由が入ります。
- 接続はつなぎっぱなしで使えます。空行は無視します。64 KB を超える行が来ると切断します。
- `GET ` / `POST ` で始まる接続には HTTP の `501` を返します（将来の HTTP 対応のための予約）。
- **数値**：カウンターは DLL を読み込んでからの**累計**です。秒あたりの値は、`nowMs`（ミリ秒の時刻）と一緒に2回取って差を取って求めてください。
- **プロトコル番号**：`ping` の `protocol` です。要求や返事の形が変わると上がります（見え方状態と fake missile 命令、連携プラグインの画面の照合で 4）。
- **DLL の識別**（4 から）：`status` と `config.get` の返事に `instance`（DLL を読み込むたびに変わる GUID の文字列）が付きます。
- **画面からの要求**（4 から）：GUI のプラグイン画面は、要求に `id`・`expectedInstance`・`expectedPlugin`・`expectedPluginVersion` の4つを付けます。どれか1つでも付いた要求は、4つがそろい、`expectedInstance` が今の `instance` と同じで、指定のプラグインが active でその版と一致し、コマンドがそのプラグインのもの（`config.set` ならそのプラグインのキーか、`plugin` と `defaults:true` だけ）のときに限って実行します。そうでなければ実行せず `{"ok":false,"id":…,"instance":…,"error":"stale_plugin"}` を返します。実行した返事には `id` と `instance` が付きます。

```
→ {"cmd":"ping"}
← {"ok":true,"version":"0.3.0","protocol":4,"pid":21236,"hooked":true}
```

## コマンド一覧

| コマンド | 内容 |
|---|---|
| [`ping` / `version`](#ping--version) | DLL が動いているか、そのバージョン |
| [`status`](#status) | 全体の状態と累計、設定 |
| [`stats.get`](#statsget) | `status` + プレイヤー一覧 |
| [`peers.get`](#peersget) | プレイヤー（接続先）の一覧 |
| [`vehicles.get`](#vehiclesget) | 車両の一覧 |
| [`addon.poses`](#addonposes) | WebMap アドオンの車両の姿勢（中継の元データ） |
| [`addon.kinds`](#addonkinds) | アドオンの元データを使う車両の種類 |
| [`relay.set`](#relayset) | 同期改善の ON / OFF |
| [`capture.start` / `capture.stop` / `capture.mark`](#capturestart--capturestop--capturemark) | 通信の記録（.swcap） |
| [`config.get`](#configget) | 設定の値と、項目の説明・初期値 |
| [`config.set`](#configset) | 設定を1つ変える（すぐ効く） |
| [`config.root`](#configroot) | 設定を読み書きするフォルダーを変える（GUI が自分のフォルダーを教える） |
| [`config.reload` / `config.save`](#configreload--configsave) | swhook.ini を読み直す / 書き出す |
| [`say`](#say) | ゲームのチャットに1行出す |
| [`unload`](#unload) | DLL を外す（開発用） |
| [`debug.*`](#開発者向けの実験コマンド) | 開発者向けの実験。通常は使わない |

存在しないコマンドには `{"ok":false,"error":"unknown cmd: <cmd>"}` を返します。

---

## `ping` / `version`

DLL が応答するか、どのバージョンかを確かめます。2つは同じものです。

```
→ {"cmd":"ping"}
← {"ok":true,"version":"0.3.0","protocol":4,"pid":21236,"hooked":true}
```

| 項目 | 内容 |
|---|---|
| `version` | DLL のバージョン |
| `protocol` | IPC のプロトコル番号 |
| `pid` | DLL が入っているプロセス（server64.exe）の ID |
| `hooked` | 送信の横取りが入っているか。`false` なら何もしていません |

## `status`

全体の状態です。GUI の「状態」タブはこれを1秒ごとに取っています。

```
→ {"cmd":"status"}
← {"ok":true,"version":"0.3.0","protocol":4,"pid":21236,"uptimeMs":7375,"nowMs":99054375,
   "hooked":true,"hookError":"","host":"server64","sendResults":{"1":{"calls":460,"bytes":19089}},
   "relay":false,"capturing":false,"captureFile":"","captureBytes":0,
   "logFile":"C:\\...\\captures\\session_20261213_183839.log","walkFailFile":"",
   "ipcPort":28215,"ipcClients":1,"ipcRequests":3,"serverTick":959341,"serverTickMs":99054359,"peerCount":1,"vehicleCount":0,
   "walk":{"type8":460,"full":460,"partial":0,"dumped":0},
   "inject":{"sends":0,"appended":0,"rewritten":0,"bytes":0},
   "relayStats":{"on":false,"activePairs":0, ...},"plugins":[],
   "seq":921,"marks":0,
   "config":{"gap":5,"budgetWindow":60, ...}}
```

**基本**

| 項目 | 内容 |
|---|---|
| `version` `protocol` `pid` `hooked` | `ping` と同じ |
| `uptimeMs` | DLL を入れてからの経過ミリ秒 |
| `nowMs` | 今の時刻（GetTickCount64、ミリ秒）。差を取るときの基準 |
| `hookError` | 横取りに失敗したときの理由。正常なら `""` |
| `host` | `server64`（専用サーバー）。開発用に `client`（ゲーム本体でホスト）もあります |
| `sendResults` | Steam の送信結果コード（EResult）ごとの `{calls, bytes}`。`"1"` が成功 |
| `relay` | 同期改善が ON か |
| `peerCount` `vehicleCount` | プレイヤー数、車両数 |
| `serverTick` `serverTickMs` | サーバーのワールド tick（だれかへの毎 tick の送信から読んだいちばん新しい値）と、それが進んだ時刻（`nowMs` と比べる）。DLL を入れてから一度も送信がなければどちらも 0 |

**記録・ログ**

| 項目 | 内容 |
|---|---|
| `capturing` `captureFile` `captureBytes` | .swcap を記録中か、そのファイル、書いたバイト数 |
| `logFile` | このセッションの .log |
| `walkFailFile` | 読み取れなかった送信の記録先（`dumpWalkFail=1` のとき） |
| `seq` | 横取りした送受信の通し番号 |
| `marks` | `capture.mark` で打った印の数 |
| `ipcPort` `ipcClients` `ipcRequests` | 制御ポート、今つながっているツールの数、受けた要求の累計 |
| `configDir` | この DLL が設定（`swhook.ini` と `plugins\<id>.ini`）を読む・書くフォルダー（末尾の `\` なし）。最初は DLL のあるフォルダーで、GUI が `config.root` で教えると、そのフォルダーに変わります |

**`walk{type8 full partial dumped}`** — ゲームの毎 tick の送信（type-8）を最後まで読み取れた割合です。
`full / type8` が読み取り率で、100% でないと同期改善は安全のためその送信に手を出しません。
`dumped` は読み取れずに記録した数です。

**`inject{sends appended rewritten bytes}`** — 同期改善で足したものの累計です。
`sends` は足した送信の数、`appended` は足した車両の位置の数、`rewritten` はゲーム自身の位置の X（表示の遅らせ幅）を `gap` に書き換えた数、`bytes` は増えたバイト数です。

**`relayStats{…}`** — 同期改善の内訳（開発・調査向け）。`on` はスイッチ、`activePairs` は今中継している（受け手, 車両）の組の数です。残りは累計です。

| 項目 | 内容 |
|---|---|
| `pairsStarted` `pairsStopped` | 中継を始めた / やめた組の数 |
| `snapsStart` `snapsStop` | 表示の遅れを一度に切り替えた（flag=1）回数 |
| `entriesAdded` `entriesReal` `entriesPredicted` | 足した位置の数と、そのうちほかの人宛ての本物 / 予測の数 |
| `bytesAdded` `msgs` | 足したバイト数、足したメッセージ数（1送信に1つまで） |
| `ch2Rewrites` `ch2Frames` | ゲーム自身の位置の X を `gap` に書き換えた数と、その送信の数 |
| `nativeEntries` | ゲーム自身の位置の数 |
| `refusedAppends` | 足すのをやめた送信（何も変えていない） |
| `budgetSkips` | 1人あたりの通信量の上限で見送った数 |
| `noPrediction` | 予測の時期なのに予測できなかった数（最新の本物が 720 tick より古い、瞬間移動など） |
| `rollbacks` | Steam が送信を断り、中継の状態を戻した数 |
| `idleResets` | 車両が止まった数（予測をやめる） |
| `removed` | 車両が消えて（0x2C / 0x38）捨てた組の数 |
| `deferredSameTick` | 同じ tick にゲーム自身の位置が出ていたので1 tick 遅らせた数 |
| `stopOff` `stopNoData` `stopIdle` | やめた理由ごとの数：OFF にした / 足すもの（本物も予測も）がなくなった / 車両が止まった |

**`appearanceStats{…}`** — FakeMissile などの見え方ルールと、Steam が受け付けた変更の内訳です。`rules` は現在登録中、`appliedPairs` は受け手別に反映済み、`pendingReleasePairs` は通常姿勢への復帰待ちです。`rewritten`、`appended`、`snaps`、`restored`、`expired` は累計です。`skippedNoTemplate`、`skippedNoTarget`、`skippedBudget`、`skippedLimit`、`sendFailures` は送信できなかった理由別の累計です。`skippedNoTemplate` は、足すべき F のひな形（その受け手が受け取った F の msgType 18 の記録）がなかった回数です。`skippedNotInFrame` は、チャネル 2 のフレームに F が入っていなかったため、そのフレームでは書き換えなかった回数です（眠っている F はほとんど入らないので、よく増えます。異常のしるしではありません）。

**`config{…}`** — 今の設定の値（`config.get` の `config` と同じ）。

**`plugins[]`** は有効化順の項目、その後に失敗・隔離された候補が続く配列です。項目には `file`、取得できた場合は `id`・`name`・`version`・`abiMajor`・`abiMinor`、`state` と `reasonCode` があります。有効項目は登録済み `commands[]`、診断行 `rows:[{key,label,value}]`、プラグイン固有 `data{}`、設定ファイルの `{state,message}`、依存 `dependencies[]` を持ちます。`state` は `active`、`failed`、実行中に隔離した `disabled` です。失敗の機械判定は `reasonCode` を使います。`status.plugins[]` と `stats.get.plugins[]` の形は同じです。プラグインがない場合は空配列です。WebMap の診断値は `id:"webmap"` の要素にあります。

WebMap の `data{…}`：`batches`・`samples`（受け取った記録）・`fed`（中継に渡した数）・`bad`（読めなかった記録）・`badQuat`（四元数の長さが 0.9〜1.1 の外で捨てた記録。読み取りの失敗）・
`ignored`（未使用の `bp` 欄を含む束の数）・`staleBatches`（遅れて届いた束）・`epChanges`・`resets`、`fakeOrdersBatches`（fake 命令欄を処理した束）・`fakeOrdersInvalid`（不正な fake 命令欄）・`fakeOrdersDespawn`（消滅により除いた命令数）、K は `offsetKnown` `offset` `source`
（`arrival` / `matched` / `matched-override`）、`arrivalSamples`・`votes`、`trusted`（WebMap の位置を使っているか。K が決まればすぐ使う。直近2分に照合が合わなくなった車両が2台以上あり、合った車両より多いときだけ使わない）・
`vehMatched`（直近2分に照合が合った車両の数）・`vehBadRecent`（直近2分に照合が3回続けて合わなくなった車両の数）・`vehMatchedMoving`（照合が合ったとき動いていた車両）、`quatOrder`・`quatHits[4]`（照合が合った四元数の並べ方）、`matchOk`・`matchBad`・`matchBand`、
`dMin`・`dMedian`（一致の距離 m、直近64件）・`dotMedian`、`vehBad`（照合が外れて止まっている車両）・`pending`、`kindsKnown`・`kindVehicles`（一覧の台数）・`kindUpdates`・`kindSkipped`・`kindDroneVehicles`（無人機の台数、無人機の一覧を受け取った後だけ）、
中継側で受け入れなかった数の `addonSamples`（受け入れた）・`addonNoTmpl`・`addonIdle`・`addonHeavy`・`addonOld`、
`addonDropped`（使うのをやめて捨てた履歴）・`addonGone`（その人に車両が届かなくなって足さなかった数）・`addonStale`（1秒アドオンの位置が来ず捨てた履歴。Bridge が止まった）・
`addonHandback`（ゲームの位置に戻った履歴）・`emptyStops`（履歴が空になって止めた中継）・`receiveAgeMs`（最後に処理した姿勢束からの経過。受信前は省略）・`sentEntries`（Steam が受理した WebMap 由来の追記数）・`lastSentAgeMs`（最後に受理された追記からの経過。未送信なら省略）。配信の計数は診断専用で、中継の判断には使いません。

## `stats.get`

`status` の内容に、`peers.get` の `peers[]` を足したものです。1回で両方ほしいときに使います。

## `peers.get`

DLL が見ているプレイヤー（Steam の接続先）の一覧です。

```
→ {"cmd":"peers.get"}
← {"ok":true,"nowMs":99054375,"peers":[{"steamId":76561197994178477,"name":"","connected":true,
   "firstSeenMs":99047000,"lastSeenMs":99054359,"lastTick":959341,
   "sendCount":460,"sendBytes":19089,"sendFail":0,"sendFailBytes":0,"lastFailRc":0,
   "recvCount":461,"recvBytes":16004,"injSends":0,"injBytes":0,"injRecords":0,
   "type8":460,"walkFull":460,"walkPartial":0,"vehicles":0,"type3":461,"rwalkFull":461,"rwalkPartial":0,
   "sync":{"clientTick":959308,"clientTps":62,"framesBehind":4,"tickLag":5,"hbMs":99053921},
   "pos":[4097,9.45174,-5919.74],"posMs":99054343}]}
```

| 項目 | 内容 |
|---|---|
| `steamId` | SteamID64 |
| `name` | ゲーム内のプレイヤー名。参加時の要求から取ります。DLL を入れる前に参加した人は、最初のチャットで分かるまで `""` |
| `connected` | 接続中か。切断の合図（ch15）か、5 秒間通信がないと `false`。10 分以上通信がないと一覧から消えます |
| `firstSeenMs` `lastSeenMs` | 最初と最後に通信した時刻（`nowMs` と比べる） |
| `lastTick` | 最後に送ったワールド tick |
| `sendCount` `sendBytes` | ゲーム自身がこの人に送り、Steam が受け付けた数とバイト数 |
| `sendFail` `sendFailBytes` `lastFailRc` | Steam が送信を断った数、そのバイト数、最後の結果コード。送信待ちがいっぱいで断られると（25）ゲームが同じデータをすぐ送り直すので、これは実際の通信量ではありません |
| `recvCount` `recvBytes` | この人から受けた数とバイト数 |
| `injSends` `injBytes` `injRecords` | 同期改善で足した送信の数、バイト数、位置の数 |
| `type8` `walkFull` `walkPartial` | この人への毎 tick の送信の数と、読み取れた / 途中までだった数 |
| `type3` `rwalkFull` `rwalkPartial` | この人からの送信（msgType 3）の数と、読み取れた / 途中までだった数 |
| `vehicles` | この人に位置が届いている車両の数 |
| `pos[3]` `posMs` | プレイヤーの最後の位置（x, y, z）とその時刻。まだ分からなければ項目がありません |
| `sync{…}` | クライアントが約1秒ごとに報告する同期の状態。最初の報告までは項目がありません |

`sync` の中身：`clientTick`（クライアントが計算し終えた tick。参加直後の読み込み中は 0）、`clientTps`、
`framesBehind`（ゲーム内のプレイヤー一覧の「+N f」と同じ）、`tickLag`（報告が届いた時点の `lastTick − clientTick`）、
`hbMs`（報告の時刻。数秒以上古ければ当てにしない）。

## `vehicles.get`

サーバーがだれかに位置を送っている車両の一覧です。ゲームの車両位置の送信（msgType 18）から作っています。

```
→ {"cmd":"vehicles.get"}
← {"ok":true,"nowMs":99054375,"vehicles":[{"id":16,"tick":12521,"pos":[4011.7,9.6,-5934.8],
   "rot":[0,0.7,0,0.7],"bodies":8,"heavy":0,"srcGap":5,"group":16,
   "feeds":[{"steamId":76561197994178477,"gap":5,"tick":12521,"relayed":false}]}]}
```

| 項目 | 内容 |
|---|---|
| `id` | 車両 ID |
| `tick` | いちばん新しい位置のワールド tick |
| `pos[3]` `rot[4]` | 車両の基準になるボディの位置（x, y, z）と向き（四元数 x, y, z, w） |
| `bodies` `heavy` | ボディの数と、基準のボディの番号 |
| `srcGap` | この車両がだれかに送られているいちばん細かい間隔（tick）。0 = どこでも止まっている |
| `group` | スポーンのグループ ID（いくつかの車両を一度に出したとき共通）。DLL を入れてから出た車両だけ |
| `feeds[]` | この車両の位置が届いている受け手 |

`feeds[]` の中身：`steamId`、`gap`（その人への送信間隔＝距離の目安。16447 は停止中）、`tick`（その人への最後の位置の tick）、
`relayed`（同期改善で中継中か）。見え方規則が関係する場合は `appearanceState` が `pending` / `applied` / `releasing`、確定済みの送信 tick が `appearanceTick` に入ります。すべての受け手から消えると、車両は一覧から消えます。

## `addon.poses`

WebMap プラグインに登録された命令です（Bridge が送ります）。WebMap プラグインがロードされていると車両の姿勢を受け取り、K（Bridge の tc からワールド tick への差）が決まり、
ゲームの送る位置と照合が取れた後は、遠くの車両の中継の元データになります。七つの種類設定 `webmap.addonMissile`、`webmap.addonDrone`、`webmap.addonShip`、`webmap.addonTank`、`webmap.addonSub`、`webmap.addonAir`、`webmap.addonOther` のどれかが ON なら、その種類に合う車両を使います。全て OFF にすると WebMap 所有の外部履歴を破棄し、その後の束は中継に追加しません。WebMap プラグインがなければ通常の unknown-command 応答です。

```
→ {"cmd":"addon.poses","ep":3,"tc":12000,"fl":0,"data":[[16,4011.7,9.6,-5934.8,0,0.7,0,0.7]]}
← {"ok":true,"records":1,"fed":1,"offsetKnown":true,"offset":987654}
```

- `tc`（必須）：アドオンの tick。`data`（必須）：`[車両ID, x, y, z, qx, qy, qz, qw]` の配列（ゲームの body0 と同じ軸・向き）。
- `ep`（任意）：アドオンの世代。変わると K を決め直します。`fl`（任意）：`0` = 送るものが溜まっていなかった（到着時刻から K を推定する材料）。
- `records`：読めた車両の数。`fed`：中継に渡した数（K が決まり、照合が取れ、その車両の種類が ON で、照合が外れていない場合だけ）。
- `offsetKnown` / `offset`：今の K。
- `al` は alias の `[F,T]`、`pk` は船下待機の `[F,S]`、`fk` は自車下待機の `F` の配列です。受理した束ごとに三種類とも置き換え、省略は空として扱います。各配列は128件、F の和集合も128車両までです。範囲外 ID、要素数・型の不一致、自己 alias、同種同一 F の異なる対象があれば、その束の fake 命令だけを空にして `status.plugins[]` の WebMap `data.fakeOrdersInvalid` を加算します。`bp` は読み捨てです。FakeMissile が有効で、WebMap との依存が解決している場合、命令は alias → park → standby の順で選ばれます。WebMap の種類別位置投入設定とは独立しています。
- 1行は 64 KB まで（おおむね 500 台分）。超えると接続を切られます。
- 形式が違うと `{"ok":false,"error":"need tc and data[[id,x,y,z,qx,qy,qz,qw],...]"}`。

## `addon.kinds`

WebMap プラグインに登録された命令です。車両の種類の一覧（MapViewer 由来、Bridge が送ります）を毎回まるごと置き換えます。一覧にない車両は「そのほか」です。
一度も来ていないときは、すべての車両が「Other」です（`webmap.addonOther` が ON のときだけ使います）。

```
→ {"cmd":"addon.kinds","Missile":[16,17],"Drone":[5],"Ship":[3],"Tank":[],"SubMarine":[],"AirCraft":[9]}
← {"ok":true,"vehicles":4}
```

種類ごとの ON / OFF は設定 `webmap.addonMissile` `webmap.addonDrone` `webmap.addonShip` `webmap.addonTank` `webmap.addonSub` `webmap.addonAir` `webmap.addonOther` で決めます（既定はミサイルと無人機が ON、ほかは OFF）。無人機 `webmap.addonDrone` は一覧の `Drone` 配列で車両を分けます。

## `relay.set`

同期改善を ON / OFF します。すぐ効きます（ini には残りません。起動時の状態は `relay` の設定で決めます）。

```
→ {"cmd":"relay.set","enabled":true}
← {"ok":true,"relay":true}
```

`enabled` がないと `{"ok":false,"error":"missing enabled"}`。

## `capture.start` / `capture.stop` / `capture.mark`

通信を .swcap ファイルに記録します（不具合の調査用）。ファイルは `captures` フォルダにできます。

```
→ {"cmd":"capture.start"}
← {"ok":true,"captureFile":"C:\\...\\captures\\session_20261213_190102_123.swcap"}
→ {"cmd":"capture.mark"}
← {"ok":true,"mark":1}
→ {"cmd":"capture.stop"}
← {"ok":true}
```

- `capture.start`：新しいファイルで記録を始めます（記録中なら新しいファイルに切り替え）。
- `capture.mark`：記録に印を打ちます。`mark` は何番目の印か。記録中でなければ `{"ok":false,"mark":0,"error":"not capturing"}`。
- `capture.stop`：記録をやめます。

## `config.get`

設定の今の値と、各項目の説明・初期値です。

```
→ {"cmd":"config.get"}
← {"ok":true,"config":{"gap":5,"budgetWindow":60,"capKbpsPerPeer":2000, ...},
   "fields":[{"name":"gap","type":"int","startupOnly":false,"default":5,
              "help":"least spacing of added entries and their X (ticks, 1..30); ..."}, ...]}
```

| 項目 | 内容 |
|---|---|
| `config{}` | 項目名 → 今の値 |
| `fields[].name` | 項目名 |
| `fields[].type` | `int` か `double` |
| `fields[].startupOnly` | `true` の項目は DLL を入れたときにだけ使われます（下の注意） |
| `fields[].default` | 初期値（プラグイン用 ini に書いていないときの値） |
| `fields[].help` | 日本語の説明 |
| `fields[].plugin` | プラグインが所有する設定の場合の ID。基底設定では省略 |
| `fields[].label` | プラグイン設定の日本語表示名 |
| `fields[].min` `max` `gui` | プラグイン設定の範囲と GUI 表示の有無 |

プラグイン設定の `config` キーは `webmap.addonTank` のような `<plugin-id>.<key>` です。値は `plugins\<id>.ini` に保存されます。UTF-8（先頭 BOM 可）、無節の `key = value` 形式で、未知の行とコメントは保存時に保たれます。旧ルートキーや `[mod.<id>]` 節は読み込みません。

各項目の意味は [swhook.ini](swhook.ini) のコメントにもあります。

## `config.set`

設定を1つ変えます。本体設定はメモリに反映され、`config.save` で `swhook.ini` に保存します。プラグイン設定は成功した時点で、対象プラグインの ini に即時保存されます。

```
→ {"cmd":"config.set","key":"gap","value":4}
← {"ok":true,"key":"gap","value":4,"startupOnly":false}
→ {"cmd":"config.set","key":"webmap.addonTank","value":1}
← {"ok":true,"key":"webmap.addonTank","value":1,"startupOnly":false}
→ {"cmd":"config.set","plugin":"webmap","defaults":true}
← {"ok":true,"plugin":"webmap","config":{"webmap.addonMissile":1,"webmap.addonShip":0,...}}
```

- `value` は数値です。型・範囲が合わない値は拒否されます。
- 知らない項目名には `{"ok":false,"error":"unknown key"}`。
- プラグインの全設定を既定値に戻すには `plugin` と `defaults:true` を指定します。
- プラグインの設定はすぐ `plugins\<id>.ini` に保存されます。保存後の内容が 64 KiB を超える場合は `{"ok":false,"error":"config_too_large"}` を返し、ファイルと実効値を変えません。変えるキー以外の値が、ファイルと実効値で食い違う(手で直して `config.reload` していない)ときは `config_stale` を返し、手で直した内容を上書きしません。`defaults:true` は確認せずに全部を既定に戻します。
- **`startupOnly` の項目**（`relay` `capture` `ipcPort` `autoInject` `debugUi` `pluginsEnabled`）は、値は変わっても動きは次に DLL を入れるまで変わりません。
  動いている間の同期改善と記録は `relay.set` / `capture.*` で切り替えます。ポートは入れ直しが必要です。

## `config.root`

設定（`swhook.ini` と `plugins\<id>.ini`）を読み書きするフォルダーを変えます。GUI（`SWMultiSync.exe`）が、接続するたびに自分のフォルダーを教えるために使います。

```
→ {"cmd":"config.root","dir":"C:\\...\\SW_MultiSync"}
← {"ok":true,"keys":12,"instance":"...","configDir":"C:\\...\\SW_MultiSync","swhookIni":"loaded","startupApplied":false,"pluginResults":[{"id":"webmap","state":"ok","changed":true}],"config":{...}}
← {"ok":false,"error":"config_root_invalid","message":"...","configDir":"<今のフォルダー>","instance":"..."}
```

- `dir` は、存在する絶対パスのフォルダーだけを受け付けます（ドライブ付き、または `\\` で始まる UNC）。それ以外は `config_root_invalid` で断り、設定のフォルダーは変えません。受け付けた場合は正規化したパスを `configDir` に返します。
- 受け付けたら `config.reload` と同じように、有効な全プラグインの ini と `swhook.ini` を新しいフォルダーから読み直します。ただし `swhook.ini` の `startupOnly` の項目（`relay` `capture` `ipcPort` `autoInject` `debugUi` `pluginsEnabled`）は実行中の値を変えません。次に DLL を入れたときから効きます（`startupApplied:false`）。
- `swhook.ini` がないフォルダーでは、本体設定は今の値のままです（`swhookIni:"missing"`）。`plugins\<id>.ini` がないプラグインは既定値になります（前のフォルダーの ini は読みません）。
- 今と同じフォルダーを教えられたとき（GUI のつながり直しや開き直し）は、`swhook.ini` を読み直しません（`swhookIni:"unchanged"`）。`config.set` で変えただけでまだ `config.save` していない本体の値は、そのまま残ります。プラグインの ini は読み直します（プラグインの値はいつも保存されているので失うものがなく、読み直しを待ったまま閉じた GUI の保存も、これで効きます）。
- 返事の `instance` は、GUI が見た `status` の `instance` と照らして確かめます。
- GUI は、教えたあとも毎回の `status` の `configDir` を自分のフォルダーと比べます。違えば（別の GUI が教えた）、その GUI は保存と読み直しを断り、同じ接続の間は教え直しません。`configDir` のない古い DLL には `config.root` を送りません。
- GUI を2つ同時に同じサーバーへつなぐのは、開発のときだけの使い方です。後から起動した GUI、または通信が一度切れてつながり直した GUI が、フォルダーを教え直して自分のものにします。先の GUI は、再起動するまで「別の設定フォルダーを使っています」のままです。確かめた直後（次の `status` まで）に別の GUI がフォルダーを変えると、効かない ini に保存して反映済みと出ることがあります。これらは直しません。
- DLL を別のフォルダーから入れたとき、`startupOnly` の項目は DLL のフォルダーの `swhook.ini` の値で動き、GUI の起動タブ（GUI のフォルダーの `swhook.ini`）とは食い違います。開発のときだけの配置なので、直しません。
- 設定のフォルダーは DLL の中だけにあります。DLL を入れ直すと DLL のあるフォルダーに戻ります。GUI は `instance` が変わるたびに、ほかの設定の要求より先にこれを送ります。
- 起動時と、GUI が教えるまでは、設定は DLL のあるフォルダーから読み、そこへ書きます。

## `config.reload` / `config.save`

```
→ {"cmd":"config.reload"}
← {"ok":true,"keys":15,"pluginResults":[{"id":"webmap","state":"ok","changed":true}],"config":{...}}
→ {"cmd":"config.save"}
← {"ok":true,"path":"C:\\...\\swhook.ini"}
```

- `config.reload`：設定のフォルダー（`configDir`）の swhook.ini と有効な全プラグインの ini を読み直します。返事の `pluginResults` に各プラグインの `id,state,changed,error?` が入ります。問題のあるプラグインは直前の実効値を維持し、他の設定とプラグインは反映します(全体の `ok` は真のまま)。`state` が `ok`・`missing` 以外のものが失敗で、`error` に理由が入ります。`swctl config reload` は失敗したプラグインを標準エラーに出し、終了コード 2 を返します。
- `config.reload` に `"plugin":"<id>"` を付けると、そのプラグインの ini だけを読み直します（`swhook.ini` と他のプラグインには触れません）。返事の形は通常の `config.reload` と同じで、`pluginResults` には対象の1件だけが入ります（`keys` は 0）。未知のプラグインは `{"ok":false,"error":"unknown_plugin"}` を返します。GUI はサーバー起動中、プラグイン設定を保存したあとにこの形で読み直させます。
- `config.save`：今の本体設定だけを、設定のフォルダーの swhook.ini に書きます。プラグイン設定には触れません。コメントや未知の行は保たれます。`startupOnly` の行は書き換えず、ファイルの値のまま残します（次の起動から効く値を、GUI の起動タブが書いた場合に消さないため）。

## `say`

ゲームのチャットに、`[SW_MultiSync]` からの1行を出します。

```
→ {"cmd":"say","text":"relay ON"}
← {"ok":true,"queued":1}
```

- `text`：1〜200 バイト（UTF-8）。外れると `"error":"text must be 1..200 bytes"`。
- `peer`（SteamID64、省略可）：その人だけに送ります。省略すると接続中の全員です。
- `queued`：送る予定に入れた人数。その人への次の毎 tick の送信に乗せます。0 人なら `ok` は `false`。1人あたり 8 行までためます。

## `unload`

DLL を外します（開発用：サーバーを止めずに DLL を作り直すため）。返事のあと約1秒で外れ、カウンターや中継の状態はすべて消えます。

```
→ {"cmd":"unload"}
← {"ok":true,"hooked":true}
```

---

## 開発者向けの実験コマンド

クライアントが受け取る内容を変えるので、調査のための実験専用です。初期状態では何もしておらず、GUI からは使えません（「デバッグ」タブは `debugUi=1` のときだけ）。使うたびにログに残ります。

| コマンド | 要求 | 返事（`ok` のほか） |
|---|---|---|
| `debug.hold` | `peer`（SteamID64）、`ms`（0〜60000、初期値 5000） | `peer`、`ms`、`extended` — その人への送信を `ms` の間**すべて捨てます**（ゲームには送ったことにする）。ためて後で送ることはしないので、クライアントには本当に穴があきます。もう一度呼ぶと期限を延ばします |
| `debug.release` | `peer` | `peer`、`dropped` — `debug.hold` をすぐ終えます |
| `debug.nudge` | `peer`、`kind`（`tp` \| `tile` \| `unload` \| `reload` \| `raw`）、省略可 `x` `y` `z` / `tileX` `tileZ` / `hex` + `count` | `peer`、`kind`、`records`、`bytes`[、`pos[3]`] — その人への次の毎 tick の送信に、記録を1回だけ足します。`tp` = 0x5E で x,y,z へ移動（省略時はその人の最後の位置）+ 0x09。`tile` = x,z のタイルの読み込み（0x45、省略時はその人のタイル）。`unload` = そのタイルの破棄（0x46）。`reload` = 0x46 のあと 500 ms で 0x45。`raw` = 自分で作った記録（16進）。サーバー側の長さの規則でちょうど `count` 個に読めなければ断ります |
| `debug.t18` / `debug.t18.clear` | `peer`、`vehicle`、`kind`（`dup` \| `pos` \| `gap` \| `flag` \| `dense` \| `dense8`）、`value`、省略可 `count`（初期値 1、最大 30。`dense` は 3000）、`ms`（期間、初期値 30000）、`pace`、`snap`、`src` | `peer`、`vehicle`、`kind`、`value`、`count`、`ms` — その人への車両の位置の送信（msgType 18）を、1台だけ書き換えます。`dup` = 同じ位置をもう1つ足す、`pos` = 高さに `value` m 足す、`gap` = X を `value` に、`flag` = flag を `value` に、`dense` = 予測した位置を X=`value` で毎回足す、`dense8` = それを毎 tick の送信（ch0）に乗せる。`pace` は足す間隔、`snap` は最初の数個を flag=1 にする、`src` は元データにする人の SteamID。書き換えた結果が読み取れなければ元のまま送ります。詳しくは `docs/progress/type18-relay.md`。`.clear` で解除 |

---

## 例（Python）

```python
import socket, json
s = socket.create_connection(("127.0.0.1", 28215)); f = s.makefile("rw", encoding="utf-8")
def call(**req):
    f.write(json.dumps(req) + "\n"); f.flush(); return json.loads(f.readline())
print(call(cmd="status")["walk"])
call(cmd="relay.set", enabled=True)
for v in call(cmd="vehicles.get")["vehicles"]:
    print(v["id"], v["pos"], [fd["steamId"] for fd in v["feeds"]])
```
