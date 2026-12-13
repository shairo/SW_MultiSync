# swhook control-plane (IPC) protocol — v1

`swhook.dll` listens on **127.0.0.1:`ipcPort`** (default 28215, `swhook.ini`). Transport is plain TCP,
**one JSON object per line** in each direction. Any language that can open a socket can drive the
tool; the bundled GUI / `swctl` use exactly this and nothing else.

```
→ {"cmd":"status"}
← {"ok":true,"version":"0.2.0",...}
```

- A request is a flat object with `cmd` plus command-specific fields. Optional `id` (string) is
  echoed back unchanged so a client may pipeline requests.
- Every response has `ok` (bool). On failure `error` (string) says why.
- Numbers that are counters are **cumulative** since DLL load; `nowMs` (GetTickCount64) is included
  so clients compute rates by differencing two samples.
- Connection is persistent; blank lines are ignored; a line over 64 KB closes the socket.
- A connection starting with `GET ` / `POST ` gets an HTTP `501` — reserved for a future HTTP shim
  (Stormworks addon `server.httpGet`).

## Commands

| cmd | request fields | response (besides `ok`) |
|---|---|---|
| `ping` / `version` | – | `version`, `protocol`, `pid`, `hooked` |
| `status` | – | see *status fields* + `config{}` |
| `stats.get` | – | *status fields* + `peers[]` |
| `peers.get` | – | `nowMs`, `peers[]` |
| `vehicles.get` | – | `nowMs`, `vehicles[]` |
| `relay.set` | `enabled` bool | `relay` — the sync relay (relay18) on / off |
| `capture.start` | – | `captureFile` (rolls a new .swcap) |
| `capture.stop` | – | – |
| `capture.mark` | – | `mark` ordinal (error if not capturing) |
| `config.get` | – | `config{}`, `fields[{name,type,startupOnly,help}]` |
| `say` | `text` (1..200 B), optional `peer` | `queued` — chat line from "[SW_MultiSync]" to that peer or every connected peer, delivered on its next type-8 frame as an extra msgType 8 message holding only the chat record (logged; experiments announce their phases with it) |
| `config.set` | `key`, `value` | `key`, `value` (after clamping), `startupOnly` |
| `config.reload` | – | `keys` applied, `config{}` |
| `config.save` | – | `path` (writes swhook.ini, comments preserved) |
| `debug.hold` | `peer` (SteamID64), `ms` (0..60000, default 5000) | `peer`, `ms`, `extended` — DROP every send to that peer (the game is told it was sent) until `ms` elapse or `debug.release`; nothing is queued or replayed, so the client gets a real hole in its tick stream. (An earlier queue-and-flush variant only showed the client waiting for ticks and fast-forwarding.) Calling it again extends the deadline; the window ends lazily on the next send after it |
| `debug.release` | `peer` | `peer`, `dropped` — end a hold now |
| `debug.nudge` | `peer`, `kind` (`tp` \| `tile` \| `unload` \| `reload` \| `raw`), optional `x` `y` `z` / `tileX` `tileZ` / `hex` + `count` | `peer`, `kind`, `records`, `bytes`[, `pos[3]`] — append records to the peer's NEXT fully-decoded tick message (one-shot). `tp` = 0x5E fast-travel to x,y,z (default: the player's last pose) + bare 0x09; `tile` = 0x45 load handshake for the tile at x,z (default: the player's own tile); `unload` = 0x46 unload of that tile (the server does not know, so nothing reloads it — a client-side "tile gone" state on demand); `reload` = the 0x46 now and a 0x45 for the same tile 500 ms later (forced tile reload; see the 2026-09-22 experiment in `tools/swcap/README.md`); `raw` = your own records as hex, refused unless they walk with the server-side length rules as exactly `count` records. Freeze-mitigation probes, see `tools/swcap/README.md` |
| `debug.t18` / `debug.t18.clear` | `peer`, `vehicle` (id), `kind` (`dup` \| `pos` \| `gap` \| `flag` \| `dense` \| `dense8`), `value`, optional `count` (default 1, max 30 frames; `dense`: max 3000), `ms` (window, default 30000) | `peer`, `vehicle`, `kind`, `value`, `count`, `ms` — arm a one-vehicle edit of the msgType 18 (transform_stream, ch2) stream to that peer. `dup` appends a byte-identical copy of the vehicle's entry; `pos` adds `value` metres to every body's height; `gap` sets the entry's u16 X; `flag` sets its u8 flag; `dense` appends, to every frame to that peer without the vehicle, an entry predicted for the frame tick (linear from the last two native samples, quaternions extrapolated and normalised) with X = `value` (1..720), and sets X = `value` on the vehicle's native entries — no entry until two samples are known, none when the newest sample is older than 2× its X or the vehicle moved > 8 m/tick (teleport); `dense8` is the same but the predicted entry rides on the peer's every-tick type-8 frame (ch0) as a second message `u32 18 | u32 tick | u32 blobLen | blob` (frame messageCount 1 → 2), so no ch2 frame to the peer is needed. Optional `pace` (dense/dense8, ticks between added entries, default = `value`) decouples the cadence from X; optional `snap` (dense8, 1..3) sends the next added entries with flag=1 so the client drops its queued samples and takes X as its render delay at once (one visible snap); optional `src` (SteamID) learns the vehicle from the frames to that peer instead of the target's own (dedicated server: the driver's 5-tick stream); re-arming the same vehicle with the same dense kind and src keeps the learned samples (used to ramp X back up before stopping). Edits a copy and sends it only if it still walks as a whole (else the original goes out); every use is logged. Experiments only (docs/progress/type18-relay.md), never on by default, never in the GUI. `.clear` disarms |
| `unload` | – | `hooked` — restores the vtable, drains in-flight calls, closes IPC/files and unmaps the DLL (~1 s later). Development aid: `swctl unload && build && swctl inject` iterates without a server restart. All counters/caches reset. |

`startupOnly` keys (`relay`, `capture`, `ipcPort`) change the stored value only; the running
behaviour of those is controlled live via `relay.set` / `capture.*`, and the port needs a restart.

### status fields
`version protocol pid uptimeMs nowMs hooked hookError relay capturing captureFile
captureBytes logFile walkFailFile ipcPort ipcClients ipcRequests peerCount vehicleCount seq marks`
`host` — `server64` (dedicated server) or `client` (the game `stormworks64.exe` hosting a listen
server), decided at startup from the host exe. All commands behave the same in both.
`walk{type8 full partial dumped}` — record-walker understanding gate
(`full/type8` = walk rate). `inject{sends appended rewritten bytes}` — relay totals: frames with added
entries, entries added, native ch2 entries whose X was rewritten (= `relay18.ch2Rewrites`), bytes added.
`relay18{on activePairs pairsStarted pairsStopped snapsStart snapsStop entriesAdded bytesAdded msgs ch2Rewrites ch2Frames refusedAppends budgetSkips paused stopNoTemplate stopUnsent rollbacks idleResets deferredSameTick sameTickNative nativeEntries stopOff stopNatX stopStale stopIsrc}` — msgType 18 relay (switched with `relay` / `relay.set`; `src/hook/relay18.h`, design in `目的と設計.md` §3.4). `on` = the switch (`relay`); `activePairs` = (recipient, vehicle) pairs now being fed; the rest are cumulative since injection: `pairsStarted/Stopped` (start / stop decisions committed), `snapsStart/Stop` (flag=1 entries), `entriesAdded` / `bytesAdded` / `msgs` (one msgType 18 message per type-8 frame at most; also counted in `inject` and `peers[].inj*`), `ch2Rewrites` (native X set to `lag`) / `ch2Frames`, `refusedAppends` (frame refused; nothing committed), `budgetSkips` (per-recipient cap hit), `paused` (a due entry could not be built: source too old or too fast), `stopNoTemplate`, `stopUnsent` (pair stopped before any entry went out: no stop entry), `rollbacks` (Steam refused a frame with added entries; the pairs were put back so the snap / stop goes out again), `idleResets` (a source vehicle went idle; its history restarted at the idle pose), `deferredSameTick` (a start snap / stop held one tick because a native entry already went to the recipient at that tick; the client would drop it), `sameTickNative` (a native entry for the pair came at the same tick as an added one), `nativeEntries`, `stopOff / stopNatX / stopStale / stopIsrc` (stop decisions by reason: switched off, natX below `relayMinGap`, newest source sample older than 125 ticks, I_src too high).

### peers[] entry
`steamId name connected firstSeenMs lastSeenMs lastTick sendCount sendBytes recvCount recvBytes
injSends injBytes injRecords type8 walkFull walkPartial vehicles
type3 rwalkFull rwalkPartial [sync{…}] [pos[3] posMs]`
`name` is the in-game player name (UTF-8) from the client's join request (RECV msgType=1, see
`protocol/transport.md`); for players who joined before the DLL was injected it is filled from their
first chat line (the server's 0x01 echo carries the sender name, `protocol/ui-chat.md`); `""` until then.
`type3`/`rwalkFull`/`rwalkPartial` are the client→server (msgType=3) counterparts of the walk KPI;
`pos` is the player's last world position from client 0x2F (absent until one is seen), `posMs` its
GetTickCount64 stamp (compare with `nowMs`).
`sync{clientTick clientTps framesBehind tickLag hbMs}` — the client's own sync report from its ~1 Hz
0x34 heartbeat (`protocol/client.md`; the server relays the same clientTps / framesBehind in its 0x05
player-list row, which is what the in-game player list shows as TPS / "+N f"). `clientTick` is the last
world tick the client simulated (0 while it is still loading after a join); `tickLag` = `lastTick` −
`clientTick` when the heartbeat arrived; `hbMs` its GetTickCount64 stamp — treat the block as stale if
it is more than a couple of seconds old. Absent until the first heartbeat.
`sendBytes` = what the game itself sent this peer (native); `injBytes` = extra bytes we added on
top. `connected` is false after the ch15 close byte or 5 s without any traffic to that peer; peers silent
for over 10 minutes are dropped from the list (and from the DLL's table). Counters are per DLL lifetime.

### vehicles[] entry
`id tick pos[3] rot[4] bodies heavy srcGap [group] feeds[{steamId,gap,tick,relayed}]`
Built from the ch2 msgType 18 entries the server sends to any peer (`src/hook/vehicles.h`). `tick` is the
frame tick of the newest entry; `pos` / `rot` are the heavy body's (the one with absolute f64 coordinates;
quaternion x, y, z, w); `bodies` the body count and `heavy` the heavy body's index.
`group` is the spawn group id (a multi-body spawn shares one; equals the first vehicle's id), present
only for vehicles whose 0x2B placement was seen while hooked.
`srcGap` is I_src: the smallest X (≤ 720) any peer got for this vehicle within 125 ticks of its newest
entry (0 = idle everywhere). Compare `tick` with the world tick to see how old that is.
`feeds` lists which recipients have this vehicle: `gap` = X of their last native entry (the server's
cadence to them, a distance proxy; 16447 = idle), `tick` its frame tick, `relayed` = relay18 is feeding
the vehicle to that peer. A vehicle leaves the list once every peer got its 0x2C (remove) or left.

## Example (Python)

```python
import socket, json
s = socket.create_connection(("127.0.0.1", 28215)); f = s.makefile("rw")
def call(**req):
    f.write(json.dumps(req) + "\n"); f.flush(); return json.loads(f.readline())
print(call(cmd="status")["walk"])
call(cmd="relay.set", enabled=True)
for v in call(cmd="vehicles.get")["vehicles"]: print(v["id"], v["pos"])
```
