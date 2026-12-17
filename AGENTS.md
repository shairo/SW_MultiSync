# AGENTS.md

Context for coding agents. Keep short; details live in the linked docs.

## What this is

A DLL injected into the Stormworks dedicated server (`server64.exe`) that hooks the one Steam
networking call every server→client packet goes through, and uses it to (1) capture the wire
protocol and (2) relay vehicle position records between peers so distant vehicles stop lagging by
seconds. Server-side only; clients are unmodified.

## Docs map

- [目的と設計.md](目的と設計.md) — purpose, client behaviour model, relay design + invariants (Japanese).
- [hooking.md](hooking.md) — the `SendMessageToUser` seam, interface-pointer acquisition, vtable swap, unload.
- [protocol.md](protocol.md) + [protocol/](protocol/) — record-level wire protocol; [protocol/transport.md](protocol/transport.md)
  for frame header / channels / fragmentation. Length rules: `tools/swcap/Records.cs` is the source of truth.
- [ipc-protocol.md](ipc-protocol.md) — control-plane (IPC) commands.
- [plugin-api.md](plugin-api.md) — native plug-in ABI, callback contract, versions; links to the plug-in repositories.
- [tools/swcap/README.md](tools/swcap/README.md) — capture analysis playbook; [tools/swcap/FORMAT.md](tools/swcap/FORMAT.md) — `.swcap` container.
- [README.md](README.md) — end-user overview; `packaging/README_*.txt` ships in the zip.

## Toolchain (no external deps)

MSVC BuildTools x64 (`cl.exe` under
`C:\Program Files (x86)\Microsoft Visual Studio\18\BuildTools\...`). `build.bat` calls
`vcvars64.bat` then compiles. No Steamworks SDK headers vendored (`src/hook/steam_min.h` declares
the few types/offsets we touch). The analyzer `tools/swcap` is C# / net10.0
(`cd tools/swcap && dotnet run -c Release -- <cmd> <absolute path>.swcap`).

## Layout

- `src/hook/` — the injected DLL (`swhook.dll`): DllMain, interface-pointer acquisition, vtable
  swap, SendMessageToUser thunk, logging, `rec.h` (record walker, port of `Records.cs`, + `walk18`),
  `relay18.h` (the msgType 18 relay, design in 目的と設計.md §3.4), `appearance.h` (recipient-specific
  appearance rules and transactional msgType 18 edits), `config.h` (`Cfg` table, ini
  load/save), `pluginhost.h` (plug-in ABI host, registration, callbacks and IPC/config/status bridge),
  `pluginloader.h` (runtime plug-in DLL discovery, dependency order and lifetime), `vehicles.h` (vehicle table for `vehicles.get`, fed from msgType 18), `stats.h`
  (per-peer counters), `tiles.h` (per-peer ledger of server tile load/unload + client acks, reported
  by `?unstuck`), `t18dbg.h` (`debug.t18` experiments), `ipc.h` (control-plane transport).
- `src/common/` — `version.h` (single version string) and `json.h` (dependency-free writer +
  reader), shared by the DLL and the C++ clients; `ipc_client.h` is the shared IPC client.
- `src/pluginapi/swplugin.h` and `swplugin_gui.h` — independent server and GUI native plug-in ABIs.
  Plug-ins live in their own repositories (SW_MultiSync-WebMap, SW_MultiSync-FakeMissile), vendor these headers
  and are built and tested there; their compatibility tests take this checkout as `CORE_ROOT`. Nothing here may
  depend on a particular plug-in; the core tests use the small test plug-ins in `tools/rectest/`.
- `src/inject/` — `injector.h` (shared LoadLibrary-via-CreateRemoteThread core) and the tiny
  `inject.exe` wrapper around it.
- `src/swctl/` — `swctl.exe`, the CLI client: inject, status/peers/vehicles/watch, relay, capture,
  config. Reference implementation of `src/common/ipc_client.h`.
- `src/gui/` — `SWMultiSync.exe`, the Win32 GUI (no deps, asInvoker manifest: admin only if server64 runs elevated): watches
  for server64.exe, auto-injects, then polls the DLL over IPC. Startup-only keys (`relay`,
  `capture`, `ipcPort`, `autoInject`, `pluginsEnabled`) are edited on its startup tab by reading/writing swhook.ini
  directly via `config.h`; everything else goes through IPC. `plugin_gui_host.h` loads a protected
  local copy for a plugin subtab, falls back to the generic settings/status table, and scopes GUI IPC.
  Without the server it reads each plug-in DLL's `swplugin_describe` and `swplugin_config_table` (from a
  copy, nothing initialized) and saves `plugins\<id>.ini` itself through the same writer as the DLL
  (`pluginconfig.h`). It saves into the GUI's folder (`plugins\<id>.ini` beside `SWMultiSync.exe`). With the
  server, the GUI first teaches the server that folder (`config.root`) and, until the server confirms it, shows no
  plug-in screen and saves nothing. With the server it then asks that plug-in to re-read; a save the server has not confirmed is kept and re-read once per connection. See the
  control-plane note below.
- `tools/swcap/` — offline analyzer; `tools/rectest/` — `test_rec` applies `rec.h` to real captures
  (type-8 and msgType 18 walk rates); `test_relay18` replays `relay18.h` over a capture and checks
  every added / rewritten entry (must print `RESULT: ok`); `test_relay18_ext` replays it with an external source
  (a plug-in's `put_external`) for every moving vehicle and checks the external path (no entry beside a finest-cadence
  native feed, X 5, flag 1 at a run's start and stop); `test_appearance` covers transactional appearance edits;
  `test_t18` checks `debug.t18` edits;
  `test_tiles` replays the `tiles.h` ledger and prints each peer's 5x5 ring; `test_dist` pairs 0x81
  dETA with recipient-vehicle distance (old captures only, see protocol/sync.md). GUI plug-in checks
  use `test_swplugin_gui_abi.c` and `test_plugin_gui_host.cpp`, launched by
  `tools/rectest/plugin_gui_tests.bat`; plug-in loading, dependencies and config files use the test plug-ins
  of `test_badplugin.cpp` through `tools/rectest/plugin_dllload.bat`; `relay_baseline.sh` compares `test_relay18` and `test_relay18_ext` dumps. Build each from a
  vcvars64 shell: `cl /std:c++17 /O2 /EHsc /utf-8 /Fe:build\test_x.exe tools\rectest\test_x.cpp`.
- Server tag numbering changed twice (protocol.md top): captures from the 2026-11 update up to game v1.15.27 need
  `--pre1528`, captures from before the 2026-11 update need `--legacy`, on every `swcap` command and `test_*` tool.
  The default (no flag) is the current game (v1.15.28+, no 0x81). Temporary; drop with the old captures.
- `build.bat` — builds DLL, inject.exe, swctl.exe, SWMultiSync.exe.
- `package.bat` — build + stage `dist\SW_MultiSync_v<ver>\` + zip. Ships GUI, CLI, DLL, ini (with
  `relay=1` forced), `packaging/README_*.txt`, `ipc-protocol.md`. Version = `src/common/version.h`.
  Keep .bat files ASCII-only (cmd parses them in the OEM codepage).
- Dev loop without a server restart: `swctl unload` → `build.bat` → `swctl inject` (see hooking.md).
  Counters and relay caches reset. Dev aid only — not exposed in the GUI or the end-user README.

## Control plane (since 0.2 — no hotkeys)

All runtime control goes through **127.0.0.1:`ipcPort`** (JSON lines, see `ipc-protocol.md`):
relay on/off, capture start/stop/mark, config get/set/reload/save, stats, peers, vehicles,
version. The GUI, the CLI and any third-party tool use the same commands — never add a control
path that bypasses it. Config knobs are table-driven (`config::kCfgFields`): adding one = a struct
member + one table row, and ini load/save + IPC pick it up automatically. The DLL exposes
cumulative counters only; clients compute rates. Plug-in settings (`plugins\<id>.ini`) are the one
exception to IPC-only control: the GUI writes them directly while the server is not running (same writer
as the DLL), and with the server running it still writes them, then asks the DLL to re-read only that
plug-in (`config.reload` with `plugin`). Anything else in this area stays on IPC. To test the IPC without the game, LoadLibrary the
DLL from any process: the listener comes up before the Steam wait.

## Working rules

- Relay changes: keep the invariants in 目的と設計.md §4 (append to the tick's own frame, touch
  only fully-walked messages, edit a copy, world-tick arithmetic only, never change `bodyCount`,
  keep the client's render delay small and restore it in one step). Re-run `test_relay18` (and
  `test_rec`) on the current captures before calling it done.
- Protocol findings go in `protocol/*.md` + `Records.cs`, not here. Always analyse captures
  per recipient (`--peer <SteamID>`).
- Listen-server hosting (`swctl inject --client`, DLL in `stormworks64.exe`) is a developer debugging aid only: keep it
  out of the GUI, the swctl usage text and the end-user README (VAC risk). See hooking.md.
- Settings location: `swhook.ini` and `plugins\<id>.ini` are read and written in the settings folder. That is the
  DLL's own folder until the GUI teaches its folder (`config.root`), and the GUI's folder after that (`status.configDir`
  says which). A DLL loaded from another folder for debugging must not move the settings. Startup-only keys apply at the
  next start.
- Debug IPC commands (`debug.hold`, `debug.nudge`) alter what a real client receives — experiments
  only, never on by default, never in the GUI; every use is logged.
- Keep both `src/pluginapi/swplugin.h` and `swplugin_gui.h` compatible with already-built plug-in DLLs.
  Their ABI versions are independent. Additive fields and callbacks are appended and increase the ABI
  minor version. Increase the ABI major version for any change
  to an existing field's layout or meaning, ownership, callback phase/order, or host-call behavior;
  never silently reuse an ABI value. Keep `plugin-api.md` in sync and verify the required
  `swplugin_describe`, `swplugin_init` and `swplugin_config_table` exports. The host must tolerate individual load failures
  and unload successful plug-ins in reverse dependency order. Before the first public release, a DLL without the
  `swplugin_config_table` export may stop loading (the settings table is the one definition of its settings;
  user decision, 2026-12-16). Remove this exception at the first release.
