# MultiSync MOD API

`src/modapi/swmod.h` is the sole ABI definition shared by `swhook.dll` and native MOD DLLs. The host discovers `mods\*.dll` beside `swhook.dll` when `modsEnabled=1`, calls each DLL's `swmod_init`, and exposes the registered MOD through the local IPC and GUI. The GUI never loads MOD DLLs.

## ABI and versioning

- The current ABI is **1.0** (`SWMOD_ABI_MAJOR=1`, `SWMOD_ABI_MINOR=0`). A MOD exports only `swmod_init` with the `__cdecl` calling convention. Use fixed-width integers, C linkage and POD structures; do not pass C++ objects, exceptions, allocator ownership, or compiler runtime objects across the boundary.
- Every ABI structure starts with `size`. Set it to the size supplied by the caller. Read or write only fields that fit within that size. Strings are borrowed UTF-8 byte spans with an explicit length and no embedded NUL; copy them if needed after a call.
- A compatible additive ABI change appends optional fields or callbacks and increases the minor version. A MOD may require the same major and a minor no newer than the host. The host accepts older `SwModApi` prefixes through `shutdown`; fields not supplied by an older MOD are zero. A change that alters an existing field's layout, meaning, ownership, call phase, or ordering is breaking and requires a major version increase. Do not reuse removed values or meanings.
- A MOD has its own display version, independent from the ABI version. `status.mods[]` reports both ABI and MOD metadata.

## Loading and callbacks

The host enumerates the `mods` directory in case-insensitive ordinal filename order, then case-sensitive ordinal order to break ties. It loads each absolute path with its directory and the Windows system directory as the DLL search locations. Missing exports, failed initialization, duplicate IDs or command/config names, registration errors, and ABI mismatches are recorded as `state:"failed"`; later candidates still load. `modsEnabled=0` skips discovery and reports `mods:[]`.

Initialization and every callback run synchronously on a host thread while the DLL's `g_cs` lock is held. The host reads the INI settings after registration and then sends one `SWMOD_CFG_INITIAL` callback per registered setting. Runtime configuration changes send `SWMOD_CFG_SET`; `config.reload` sends `SWMOD_CFG_RELOAD` only for changed values.

For complete native ch2 msgType 18 messages, `on_game_pose` runs once for each entry and its original recipient. It runs after the vehicle table is updated and before `relay18::on_ch2`; the callback receives the original, unrewritten heavy-body pose. The host skips the notification for a partial walk or a frame above the host entry limit.

For fully decoded type-8 messages, the host first applies the vehicle and relay removal, then calls `on_vehicle_removed` once for each `0x2C` (recipient scope) or `0x38` (world scope) record. A repeated world removal received by another peer remains a repeated callback.

When the original type-8 world tick is first known or advances, the host updates its clock and calls `on_tick` before processing that frame's records. This release does not detect world-tick rollback and does not send reset callbacks.

IPC commands are dispatched to a MOD only after built-in commands have been checked and only when the complete command name was registered during initialization. The complete JSON request line is passed as a length-delimited span. `status` and `stats.get` include `mods[]`: active entries have `file`, `id`, `name`, `version`, `abiMajor`, `abiMinor`, `state`, `commands`, GUI `rows`, and MOD `data`; failed candidates have `file`, `state:"failed"`, and `error`; a callback exception can leave a loaded entry `state:"disabled"`.

## Rules for MOD code

- Keep callbacks short and return promptly. Do not block, perform file or network I/O, start threads, send requests back to this IPC listener, retain borrowed pointers, or call host APIs outside the active callback that owns the context.
- Do not let C++ exceptions escape. The host catches C++ exceptions at callback boundaries and disables a failing MOD, but it cannot recover from access violations or isolate arbitrary native code from the server process.
- Registration is allowed only inside `swmod_init`. The host copies metadata and settings. Runtime callbacks and host calls are serialized; a MOD must not try to acquire `g_cs` itself.
- Use the external-pose host calls only from runtime callbacks. They are owner-scoped; a MOD cannot overwrite or drop another MOD's source. Unsupported appearance and body-pose calls return `SWMOD_E_UNSUPPORTED` in ABI 1.0.
- During unload, after callbacks have drained, the host calls `shutdown` in reverse initialization order while holding `g_cs`, then calls `FreeLibrary` in reverse order outside the lock, and finally unloads the host DLL. Shutdown should release MOD-owned memory and return promptly.

`SwAppearance`, `SwTransform`, and `SwBodyPose` are **provisional**. Until the host advertises and implements `SWMOD_CAP_APPEARANCE` or `SWMOD_CAP_BODY_POSE`, their mathematical meaning is not a stable promise and calls return unsupported. Do not build production behavior on these types yet.

## WebMap MOD

The optional `mods\webmap.dll` registers the WebMap Bridge commands `addon.poses` and `addon.kinds`. The Bridge can continue to send the same IPC requests. With this MOD absent, those names follow the normal unknown-command response.

WebMap settings are owned by the MOD and appear as fully qualified IPC keys such as `webmap.addonTank`. They are stored in `[mod.webmap]` in `swhook.ini`. Existing unsectioned keys (`addonPoses`, `addonMissile`, `addonShip`, `addonTank`, `addonSub`, `addonAir`, `addonOther`) remain valid as a read fallback; a setting in `[mod.webmap]` takes precedence. `config.save` writes the declared values in the MOD section. The GUI's generic MOD page uses the settings and diagnostic metadata returned by IPC and does not need the DLL file itself.
