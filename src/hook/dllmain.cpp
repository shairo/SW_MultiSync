// swhook.dll — hooks ISteamNetworkingMessages in server64.exe.
// Hooks SendMessageToUser (vtable[0]) and ReceiveMessagesOnChannel (vtable[1]). Every frame is
// captured raw to a per-session container (.swcap); events go to a human-readable .log; type=8 gameplay
// messages are walked with rec.h and, when relay is ON, rewritten/extended by relay.h before the
// original send. All runtime control (relay on/off, capture, config, stats) goes through the
// control-plane in ipc.h: a localhost TCP port speaking JSON lines. No hotkeys since 0.2.
#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <windows.h>
#include <objbase.h>
#include <cstdio>
#include <cstdint>
#include <cstdarg>
#include <cstring>
#include <string>
#include <memory>
#include <mutex>
#include <algorithm>

#include <vector>
#include "../common/version.h"
#include "../common/json.h"
#include "../common/u8path.h"
#include "steam_min.h"
#include "rec.h"
#include "config.h"
#include "stats.h"
#include "vehicles.h"
#include "tiles.h"
#include "t18dbg.h"
#include "relay18.h"
#include "pluginloader.h"
#include "ipc.h"

// Base directory = the folder swhook.dll lives in (resolved at load from the DLL's own path), so the
// build is portable: drop swhook.dll + inject.exe next to server64.exe and captures/, logs and
// swhook.ini all land there. g_base always ends with a backslash. Set once in DllMain.
// All paths here are UTF-8 (u8path.h): they go out over IPC as-is and are widened for file APIs.
static HMODULE g_hmod = nullptr;
constexpr size_t kPathMax = 2048;       // UTF-8 bytes; a MAX_PATH-char wide path fits
static char    g_base[kPathMax] = {0};
static const char* BaseDir() {
    if (g_base[0]) return g_base;
    if (g_hmod) strncpy_s(g_base, u8path::module_dir(g_hmod).c_str(), _TRUNCATE);
    if (!g_base[0]) strcpy_s(g_base, ".\\");   // last-resort: current dir
    return g_base;
}
static std::wstring BaseDirW() {
    wchar_t path[32768] = {};
    DWORD n = g_hmod ? GetModuleFileNameW(g_hmod, path, (DWORD)(sizeof(path) / sizeof(path[0]))) : 0;
    if (!n || n >= sizeof(path) / sizeof(path[0])) return L".";
    wchar_t* slash = wcsrchr(path, L'\\'); if (slash) slash[1] = 0;
    return path;
}
// Build "<basedir><suffix>" into caller buffer. suffix uses '\' separators.
static const char* BasePath(char* buf, size_t n, const char* suffix) {
    _snprintf_s(buf, n, _TRUNCATE, "%s%s", BaseDir(), suffix);
    return buf;
}

static FILE* g_log  = nullptr;
static FILE* g_cap  = nullptr;           // binary container
static char  g_capPath[kPathMax] = {0};  // current .swcap path ("" when none)
static char  g_logPath[kPathMax] = {0};
static CRITICAL_SECTION g_cs;            // guards g_log + g_cap + counters + relay/stats state
static uint64_t g_seq = 0;               // global, ordered across send+recv
static uint64_t g_capBytes = 0;
static uint64_t g_markCount = 0;         // marker ordinal
static uint64_t g_startMs = 0;           // GetTickCount64 at Worker start
static std::string g_instance;            // GUID unique to this DLL lifetime
static std::string new_instance_id() {
    GUID guid{}; wchar_t wide[40]{};
    if (CoCreateGuid(&guid) == S_OK && StringFromGUID2(guid, wide, _countof(wide))) {
        int n = WideCharToMultiByte(CP_UTF8, 0, wide, -1, nullptr, 0, nullptr, nullptr);
        std::string value(n > 0 ? (size_t)n : 0, '\0');
        if (n > 0) { WideCharToMultiByte(CP_UTF8, 0, wide, -1, &value[0], n, nullptr, nullptr); value.resize((size_t)n - 1); }
        return value;
    }
    LARGE_INTEGER qpc{}; QueryPerformanceCounter(&qpc);
    char fallback[80]; _snprintf_s(fallback, _TRUNCATE, "{%08lx-%04lx-%04lx-%04lx-%012llx}",
        (unsigned long)GetCurrentProcessId(), (unsigned long)(GetTickCount64() >> 32),
        (unsigned long)GetTickCount64() & 0xffff, (unsigned long)(qpc.QuadPart >> 48),
        (unsigned long long)qpc.QuadPart);
    return fallback;
}
static volatile bool g_capturing = true; // gate: capture.start / capture.stop
static volatile bool g_hooked = false;   // vtable slots swapped
static std::string g_hookError;          // why hooking failed (empty = ok / pending)
constexpr uint64_t kCapCap = 4ull * 1024 * 1024 * 1024;   // 4 GB safety cap

// ---- record-walker self-test ----
// PASSIVE: walks every outgoing type=8 message with the C++ port of the record rules and tallies
// whether it fully closes (understanding gate). Nothing sent is changed.
static volatile bool g_relay  = false;                 // relay18 switch (IPC relay.set / relay=1 at startup)
// Host process, decided once at startup: the dedicated server (server64.exe) or the game client
// (stormworks64.exe) hosting a listen server. The client has no GameServer API, so only the way the
// interface is found differs; relay and the rest behave the same. When the client is itself joined to
// another server its sends are client streams (msgType 3), never type 8, so nothing is edited.
static bool        g_client   = false;
static const char* g_hostKind = "server64";            // "server64" or "client" (status/log)
static uint64_t g_stFull = 0, g_stPartial = 0, g_stType8 = 0;
static uint64_t g_injSends = 0, g_injRecords = 0, g_injBytes = 0;   // relay18 totals (status inject{}); under g_cs

// Bulk thinning: frames larger than this store only their first kBulkKeepHead bytes (transport
// header + msg header + any filename prefix), enough to identify them, dropping the payload.
// Gameplay msgType=8 tops out ~15 KB so it is never thinned; tiles (523272 B) and big mod files
// are. The container still records each frame's TRUE size, so nothing about sizing is lost.
constexpr uint32_t kBulkThreshold = 65536;
constexpr uint32_t kBulkKeepHead  = 256;

static SendMessageToUser_t        g_origSend = nullptr;
static ReceiveMessagesOnChannel_t g_origRecv = nullptr;
static void** g_vtable = nullptr;
static volatile long g_inflight = 0;     // game threads currently inside a hook (unload waits for 0)
static HANDLE g_instMutex = nullptr;     // double-injection guard; released on unload so re-inject works
static HANDLE g_workerThread = nullptr;  // Worker's handle: unload waits for it (it may still be in the Steam wait)
static volatile bool g_stopping = false; // tells Worker's wait loops to give up
// RAII bump of g_inflight for the two hook bodies.
struct InFlight { InFlight() { InterlockedIncrement(&g_inflight); } ~InFlight() { InterlockedDecrement(&g_inflight); } };

// ---- .swcap container (v2) ----
// file header: "SWCAP" 0x02  (6 bytes)
// per event:  u8 dir(0=send,1=recv) | u64 seq | u64 tickMs | u64 steamID
//             i32 channel | i32 flags | u32 origCub | u32 storedCub | bytes[storedCub]
// origCub = the frame's true size; storedCub = bytes actually kept (< origCub when thinned).
static void cap_event(uint8_t dir, uint64_t seq, uint64_t steamid,
                      int32_t ch, int32_t flags, const void* data, uint32_t cub) {
    uint32_t stored = (cub > kBulkThreshold) ? kBulkKeepHead : cub;
    if (stored > cub) stored = cub;
    if (!g_capturing || !g_cap || g_capBytes + stored + 45 > kCapCap) return;
    uint64_t t = GetTickCount64();
    fwrite(&dir, 1, 1, g_cap);
    fwrite(&seq, 8, 1, g_cap);
    fwrite(&t, 8, 1, g_cap);
    fwrite(&steamid, 8, 1, g_cap);
    fwrite(&ch, 4, 1, g_cap);
    fwrite(&flags, 4, 1, g_cap);
    fwrite(&cub, 4, 1, g_cap);       // true size
    fwrite(&stored, 4, 1, g_cap);    // bytes stored
    if (stored && data) fwrite(data, 1, stored, g_cap);
    g_capBytes += stored + 45;
    if ((seq & 0xFF) == 0) { fflush(g_cap); if (g_log) fflush(g_log); }  // survive a kill
}

// Session .log: event lines only (startup, config, relay stats, hook status, walk-fail notes).
// Gated by cfg.log; the file is opened lazily on the first line written while enabled, so log=0 in
// the ini means no file at all, and flipping it on later just starts the file then.
static char g_stamp[32] = {0};
static void logf(const char* fmt, ...) {
    if (!config::g_cfg.log) return;
    if (!g_log) {
        char suffix[MAX_PATH];
        _snprintf_s(suffix, _TRUNCATE, "captures\\session_%s.log", g_stamp);
        g_log = u8path::fopen(BasePath(g_logPath, kPathMax, suffix), "a");
        if (!g_log) { g_logPath[0] = 0; return; }
        fprintf(g_log, "swhook %s session %s (pid %lu)\n", SWHOOK_VERSION, g_stamp, GetCurrentProcessId());
    }
    va_list ap; va_start(ap, fmt); vfprintf(g_log, fmt, ap); va_end(ap);
}
static void logflush() { if (g_log) fflush(g_log); }
static void plugin_log(uint32_t level, const char* message) {
    logf("== PLUGIN %s: %s ==\n", level == SWPLUGIN_LOG_ERROR ? "ERROR" : level == SWPLUGIN_LOG_WARNING ? "WARN" : "INFO", message ? message : "");
    logflush();
}

static uint64_t peer_id(const SteamNetworkingIdentity* id) {
    return (id && id->m_eType == kIdentityType_SteamID) ? id->m_steamID64 : 0;
}

// ---- player names (peers[].name). Caller holds g_cs. ----
// Two sources: the join request (RECV msgType=1, authoritative) and chat. A player's own chat line
// (client 0x02 text) comes back as a SEND 0x01 broadcast with the same text and the sender name,
// which for a player is always their in-game name (addons may announce under any name, but only a
// player line is waiting in g_chatPending). The echo rides the world tick after the one current when
// the line arrived: +1..+2 in every capture, so only that window pairs — players often type the same
// thing, and a wider window would let someone else's identical line pair instead. `?` lines are addon
// commands that never reach the chat, so they are not kept. Chat fills only a missing name: it covers
// players who joined before the DLL was injected. protocol/ui-chat.md.
static std::string clean_name(const uint8_t* s, int n) {
    std::string nm;
    for (int k = 0; k < n; k++) if (s[k] >= 0x20 && s[k] != 0x7F) nm += (char)s[k];
    return nm;
}
static void learn_name(uint64_t sid, stats::Peer& ps, const std::string& nm, const char* src) {
    if (nm.empty() || nm == ps.name) return;
    logf("name: peer %llu \"%s\" (%s)\n", (unsigned long long)sid, nm.c_str(), src);
    ps.name = nm;
}
static uint32_t g_worldTick = 0;                     // highest type=8 world tick sent to anyone
static bool g_worldTickKnown = false;
static uint64_t g_worldGeneration = 1;
static uint64_t g_worldTickMs = 0;   // GetTickCount64 when g_worldTick last advanced (status serverTickMs)
struct ChatLine { std::string text; uint32_t tick; };  // tick = g_worldTick when the line arrived
static std::map<uint64_t, ChatLine> g_chatPending;   // sid -> its last chat line, awaiting the 0x01 echo
static const uint32_t kChatEchoTicks = 2;
static void on_chat_line(uint64_t sid, const uint8_t* text, int n) {
    if (n > 0 && text[0] == '?') return;             // addon command: consumed by the addon, never echoed
    g_chatPending[sid] = { std::string((const char*)text, n), g_worldTick };
}
static void on_chat_echo(const std::string& text, const std::string& name, uint32_t tick) {
    uint64_t hit = 0; int n = 0;
    for (auto it = g_chatPending.begin(); it != g_chatPending.end();) {
        if (tick > it->second.tick + kChatEchoTicks) { it = g_chatPending.erase(it); continue; }
        if (it->second.text == text) { hit = it->first; n++; }
        ++it;
    }
    if (n != 1) return;                              // none, or two players said the same thing at once
    g_chatPending.erase(hit);
    auto pit = stats::g_peers.find(hit);
    if (pit != stats::g_peers.end() && pit->second.name.empty()) learn_name(hit, pit->second, name, "chat");
}

// Passive self-test on one type=8 message body (const1 at body[0]). Caller holds g_cs.
static rec::Walk selftest(const uint8_t* body, int blen) {
    g_stType8++;
    rec::Walk w = rec::walk(body, blen);
    if (w.full) g_stFull++; else g_stPartial++;
    if ((g_stType8 & 0xFF) == 0) {
        logf("== selftest: type8=%llu full=%llu partial=%llu (%.1f%%) ==\n",
             (unsigned long long)g_stType8, (unsigned long long)g_stFull,
             (unsigned long long)g_stPartial, 100.0 * g_stFull / (double)g_stType8);
        logflush();
    }
    return w;
}

// Walk-fail dump (cfg.dumpWalkFail): append the WHOLE frame (transport header + body) of a type=8
// message the walker could not close to ONE per-session container, captures/walkfail_<stamp>.swcap —
// same format as the main capture, so `swcap hex/rec/stats` read it directly and each event keeps
// its seq/peer/size/time for cross-referencing. Opened lazily on the first failure (no file when
// nothing fails). Capped by dumpWalkFailMax frames per session. Caller holds g_cs.
static FILE* g_wf = nullptr;
static char  g_wfPath[kPathMax] = {0};
static void dump_walkfail(uint8_t dir, uint64_t seq, uint64_t sid, int32_t ch, int32_t flags, const rec::Walk& w, const void* data, uint32_t cub) {
    if (!config::g_cfg.dumpWalkFail) return;
    if (stats::g_walkFailDumped >= (uint64_t)config::g_cfg.dumpWalkFailMax) return;
    if (!g_wf) {
        char suffix[MAX_PATH];
        _snprintf_s(suffix, _TRUNCATE, "captures\\walkfail_%s.swcap", g_stamp);
        g_wf = u8path::fopen(BasePath(g_wfPath, kPathMax, suffix), "wb");
        if (!g_wf) return;
        fwrite("SWCAP\x02", 1, 6, g_wf);
        logf("== walkfail file: %s ==\n", g_wfPath);
    }
    uint64_t t = GetTickCount64(); uint32_t stored = cub;
    fwrite(&dir, 1, 1, g_wf); fwrite(&seq, 8, 1, g_wf); fwrite(&t, 8, 1, g_wf); fwrite(&sid, 8, 1, g_wf);
    fwrite(&ch, 4, 1, g_wf); fwrite(&flags, 4, 1, g_wf); fwrite(&cub, 4, 1, g_wf); fwrite(&stored, 4, 1, g_wf);
    fwrite(data, 1, cub, g_wf); fflush(g_wf);
    stats::g_walkFailDumped++;
    const uint8_t* body = static_cast<const uint8_t*>(data) + 8;
    logf("== walkfail #%llu (%s): seq=%llu peer=%llu recs=%d walked=%d stop@%d tag=0x%X ==\n",
         (unsigned long long)stats::g_walkFailDumped, dir ? "recv" : "send", (unsigned long long)seq, (unsigned long long)sid,
         w.recordCount, w.walked, w.consumed, rec::U32(body, (int)cub - 8, w.consumed));
    logflush();
}

static uint64_t write_marker();   // capture marker (defined with the capture control below)

// ---- debug experiments from the client-freeze investigation (IPC debug.hold / debug.nudge) ----
// debug.hold: every send to ONE peer is DROPPED (the game is told it was sent) until `ms` elapse or
// debug.release. Nothing is queued or replayed: the peer simply misses everything the server said in
// that window. Earlier version queued and flushed in order, which only showed the client waiting
// for ticks and fast-forwarding (session_20260922_150005_474); dropping instead tests what the
// client does when its own tick stream has a real hole — does it resync, stall like the freeze, or
// request anything. The window ends lazily on the next send after the deadline (no thread).
// debug.nudge: append records (a teleport 0x5E to the player's own position, a tile-load 0x45 for its
// current tile, or raw hex) to the peer's NEXT fully-decoded type=8 message — one-shot probes of
// "does X un-freeze a frozen client".
struct Hold { uint64_t untilMs = 0, startMs = 0, bytes = 0, msgs = 0; };
static std::map<uint64_t, Hold> g_hold;                       // under g_cs
struct Nudge {
    std::vector<uint8_t> recs; int count = 0; std::string kind;
    uint64_t notBeforeMs = 0;                                 // deliver on the first type=8 send at/after this
    std::vector<uint8_t> follow; int followCount = 0;         // queued kReloadGapMs after delivery ("reload": the 0x45 half)
};
static std::map<uint64_t, Nudge> g_nudge;                     // under g_cs; consumed by the next type=8 send
static void put_u32(std::vector<uint8_t>& v, uint32_t x) { v.insert(v.end(), reinterpret_cast<uint8_t*>(&x), reinterpret_cast<uint8_t*>(&x) + 4); }

static std::map<uint64_t, T18Dbg> g_t18dbg;                   // under g_cs
static std::map<uint64_t, T18Dense> g_t18dense;               // under g_cs; dense samples of the armed vehicle, per peer
static std::map<uint64_t, std::vector<std::string>> g_say;     // under g_cs; IPC `say`: chat lines waiting for an empty heartbeat
static relay18::State g_r18;                                  // under g_cs; msgType 18 relay (config relay18)
static std::unique_ptr<pluginloader::Manager> g_plugins;
// relay18 parameters from the live config (under g_cs). Switched with `relay` (the 0x81 relay does nothing on game
// v1.15.28+, so one switch serves both). Off still observes the streams (cheap, no bytes change).
static relay18::Params r18_params() {
    relay18::Params p;
    p.enabled = g_relay;
    p.gap = config::g_cfg.gap;
    p.budgetWindow = config::g_cfg.budgetWindow; p.capKbpsPerPeer = config::g_cfg.capKbpsPerPeer;
    return p;
}
constexpr uint64_t kReloadGapMs = 500;                        // 0x46 → 0x45 spacing for the reload probe (a few ticks apart)
static int32_t tile_of(double c) { return (int32_t)floor((c + 500.0) / 1000.0); }   // 1 km grid, see protocol/reference.md
// Trailing u8 (= purchased) of the last 0x45 the server itself sent for each tile. The tile stream is
// broadcast identically to every peer, so one map serves all; ?unstuck re-sends it (1 if never seen).
static std::map<std::pair<int32_t, int32_t>, uint8_t> g_tileFlag;
static void put_tile_load(std::vector<uint8_t>& v, int32_t tx, int32_t tz) {   // SEND 0x45 with the tile's own flag
    auto tf = g_tileFlag.find({ tx, tz });
    put_u32(v, 0x45); put_u32(v, (uint32_t)tx); put_u32(v, (uint32_t)tz); v.push_back(tf != g_tileFlag.end() ? tf->second : 1);
}
static void put_tile_unload(std::vector<uint8_t>& v, int32_t tx, int32_t tz) { put_u32(v, 0x46); put_u32(v, (uint32_t)tx); put_u32(v, (uint32_t)tz); }

static void put_chat(std::vector<uint8_t>& v, const std::string& text, const std::string& from) {   // SEND 0x01
    put_u32(v, 0x01);
    uint16_t n = (uint16_t)text.size(); v.push_back((uint8_t)n); v.push_back((uint8_t)(n >> 8)); v.insert(v.end(), text.begin(), text.end());
    uint16_t m = (uint16_t)from.size(); v.push_back((uint8_t)m); v.push_back((uint8_t)(m >> 8)); v.insert(v.end(), from.begin(), from.end());
}

// ---- in-game chat commands (`?` lines go to addons and never reach the chat, so only the DLL sees them) ----
#include "unstuck.h"
// `?multisync`: tell that player alone the DLL version and whether relay is on — a status check from inside the game.
static void on_multisync(uint64_t sid) {
    std::vector<uint8_t> v;
    char msg[96]; _snprintf_s(msg, _TRUNCATE, "SW_MultiSync v%s  relay: %s", SWHOOK_VERSION, g_relay ? "ON" : "OFF");
    put_chat(v, msg, "[SW_MultiSync]");
    auto it = g_nudge.find(sid);                              // don't drop a pending nudge: ride along with it
    if (it != g_nudge.end()) { it->second.recs.insert(it->second.recs.end(), v.begin(), v.end()); ++it->second.count; }
    else { Nudge nd; nd.kind = "multisync"; nd.recs = std::move(v); nd.count = 1; g_nudge[sid] = std::move(nd); }
    logf("== multisync: peer=%llu relay=%d ==\n", (unsigned long long)sid, (int)g_relay);
}
static void on_chat_cmd(uint64_t sid, const stats::Peer& ps, const uint8_t* s, int n, uint64_t now) {   // exact match
    if (n == 10 && !memcmp(s, "?multisync", 10)) on_multisync(sid);
    else if (int mode = unstuck_cmd(s, n)) on_unstuck(sid, ps, mode, now);
}

// Ends a hold (called under g_cs) and logs what was dropped.
static void hold_end(std::map<uint64_t, Hold>::iterator it, const char* why) {
    Hold& h = it->second;
    logf("== debug.hold %s: peer=%llu held %llums, %llu msgs / %llu B dropped ==\n", why, (unsigned long long)it->first,
         (unsigned long long)(GetTickCount64() - h.startMs), (unsigned long long)h.msgs, (unsigned long long)h.bytes);
    logflush();
    g_hold.erase(it);
}
// Final delivery of one send: drop it (held peer) or pass it to the original.
static int32_t deliver(void* self, const SteamNetworkingIdentity* id, uint64_t sid,
                       const void* data, uint32_t cub, int32_t flags, int32_t ch, bool* calledSteam = nullptr) {
    if (calledSteam) *calledSteam = false;
    EnterCriticalSection(&g_cs);
    auto it = g_hold.find(sid);
    if (id && it != g_hold.end()) {
        if (GetTickCount64() >= it->second.untilMs || !g_hooked) hold_end(it, "released");
        else {
            it->second.msgs++; it->second.bytes += cub;
            LeaveCriticalSection(&g_cs);
            return 1;                                         // k_EResultOK: the game believes it was sent
        }
    }
    LeaveCriticalSection(&g_cs);
    if (calledSteam) *calledSteam = true;
    return g_origSend(self, id, data, cub, flags, ch);
}
// Append `n` records (already laid out back to back in `recs`) to a type=8 message: patch the
// transport total (+4) and recordCount (body+16). Returns a malloc'd buffer the caller frees.
static uint8_t* append_records(const uint8_t* src, uint32_t cub, const std::vector<uint8_t>& recs, int n, uint32_t& outCub) {
    outCub = cub + (uint32_t)recs.size();
    uint8_t* out = static_cast<uint8_t*>(malloc(outCub));
    if (!out) return nullptr;
    memcpy(out, src, cub); memcpy(out + cub, recs.data(), recs.size());
    uint32_t total = rec::U32(out, (int)outCub, 4) + (uint32_t)recs.size(); memcpy(out + 4, &total, 4);
    uint32_t cnt = rec::U32(out + 8, (int)outCub - 8, 16) + (uint32_t)n; memcpy(out + 8 + 16, &cnt, 4);
    return out;
}

// ---- hooks ----
static int32_t Hooked_Send(void* self, const SteamNetworkingIdentity* id,
                           const void* data, uint32_t cub, int32_t flags, int32_t ch) {
    InFlight guard;
    const uint8_t* b = static_cast<const uint8_t*>(data);
    bool head = cub >= 28 && *reinterpret_cast<const uint32_t*>(b) == 0;   // frag==0 (single-frame head)
    const uint8_t* body = b + 8; int blen = (int)cub - 8;
    bool type8 = head && blen >= 20 && *reinterpret_cast<const uint32_t*>(body + 4) == 8;
    bool t18 = head && ch == 2 && blen >= 24 && *reinterpret_cast<const uint32_t*>(body + 4) == 18;

    uint32_t tick = type8 ? *reinterpret_cast<const uint32_t*>(body + 8) : 0;
    EnterCriticalSection(&g_cs);
    uint64_t n = ++g_seq, sid = peer_id(id);
    cap_event(0, n, sid, ch, flags, data, cub);
    stats::Peer& ps = stats::touch(sid, GetTickCount64());
    // ch15 1-byte control: 0x01 session open, 0x02 close. Close marks the peer disconnected; any later
    // traffic re-marks it (stats::touch), so a rejoin shows up naturally.
    if (ch == 15 && cub == 1 && (b[0] == 0x01 || b[0] == 0x02)) {
        if (b[0] == 0x02) ps.connected = false;
        tiles::reset(sid, GetTickCount64()); relay18::reset_peer(g_r18, sid);
        appearance::reset_peer(g_r18.appearances, sid); vehs::reset_peer(sid);
    }
    bool full = false;
    if (type8) {
        ps.type8++;
        if (tick > ps.lastTick) ps.lastTick = tick;
        const int32_t worldDelta = g_worldTickKnown ? (int32_t)(tick - g_worldTick) : 1;
        if (!g_worldTickKnown || worldDelta > 0) {
            const uint32_t previousTick = g_worldTick;
            const bool wrapped = g_worldTickKnown && tick < g_worldTick;
            if (wrapped) {
                ++g_worldGeneration;
                relay18::reset_world(g_r18);
                if (g_plugins) {
                    SwWorldReset reset{}; reset.size = sizeof reset; reset.reason = SWPLUGIN_RESET_WRAP;
                    reset.previous_tick = previousTick; reset.new_tick = tick; reset.generation = g_worldGeneration;
                    g_plugins->host.dispatch_reset(reset);
                } else appearance::reset_world(g_r18.appearances, g_worldGeneration);
            }
            g_worldTickKnown = true; g_worldTick = tick; g_worldTickMs = GetTickCount64();
            if (g_plugins) {
                SwWorldTick event{}; event.size = sizeof event; event.known = 1; event.tick = tick; event.generation = g_worldGeneration;
                g_plugins->host.dispatch_tick(event);
            } else appearance::expire(g_r18.appearances, tick, g_worldGeneration);
        }
        rec::Walk w = selftest(body, blen);
        full = w.full;
        if (full) ps.walkFull++; else { ps.walkPartial++; tiles::on_gap(sid, GetTickCount64()); dump_walkfail(0, n, sid, ch, flags, w, data, cub); }
        if (!full) appearance::note_partial(g_r18.appearances, sid);
        if (full) {
            vehs::on_type8(sid, body, blen);                          // spawn groups, removals (vehicles.get)
            relay18::on_type8(g_r18, sid, body, blen);                // removals end the relay's pairs
            if (g_plugins) {
                for (int i = 0, off = 20, cnt = (int)rec::U32(body, blen, 16); i < cnt && off < blen; ++i) {
                    uint32_t tag = rec::server_tag(rec::U32(body, blen, off));
                    int L = rec::decode_len(body, blen, off); if (L <= 0) break;
                    if (tag == 0x2C || tag == 0x38) {
                        SwVehicleRemoved removed{}; removed.size = sizeof removed;
                        removed.vehicle_id = rec::U32(body, blen, off + 4);
                        removed.scope = tag == 0x2C ? SWPLUGIN_REMOVE_PEER : SWPLUGIN_REMOVE_WORLD;
                        removed.tick = tick; removed.peer_id = sid;
                        g_plugins->host.dispatch_removed(removed);
                    }
                    off += L;
                }
            }
            for (int i = 0, off = 20, cnt = (int)rec::U32(body, blen, 16); i < cnt && off < blen; i++) {
                int L = rec::decode_len(body, blen, off); if (L <= 0) break;
                if (rec::U32(body, blen, off) == 0x45) {   // tile load: i32 x · i32 z · u8 purchased
                    int32_t x = (int32_t)rec::U32(body, blen, off + 4), z = (int32_t)rec::U32(body, blen, off + 8);
                    g_tileFlag[{ x, z }] = body[off + 12];
                    tiles::on_load(sid, x, z, body[off + 12], tick, GetTickCount64());
                }
                else if (rec::U32(body, blen, off) == 0x46)     // tile unload: i32 x · i32 z
                    tiles::on_unload(sid, (int32_t)rec::U32(body, blen, off + 4), (int32_t)rec::U32(body, blen, off + 8), tick, GetTickCount64());
                else if (rec::U32(body, blen, off) == 0x01 && !g_chatPending.empty()) {   // chat: u16 n · text · u16 m · sender
                    int tn = (int)rec::U16(body, blen, off + 4), nn = (int)rec::U16(body, blen, off + 6 + tn);
                    if (nn > 0 && nn <= 64)
                        on_chat_echo(std::string((const char*)body + off + 6, tn), clean_name(body + off + 8 + tn, nn), tick);
                }
                off += L;
            }
        }
    }
    // debug.nudge (one-shot): take the pending records for this peer while still under the lock.
    Nudge nudge;
    if (type8 && full) {
        auto nit = g_nudge.find(sid);
        if (nit != g_nudge.end() && GetTickCount64() >= nit->second.notBeforeMs) { nudge = std::move(nit->second); g_nudge.erase(nit); }
    }
    // IPC `say`: one chat line rides on the type-8 frame as a SECOND msgType 8 message (messageCount + 1) holding only
    // the 0x01 record, so the game's own message is not walked (the type-8 walker cannot read today's version).
    std::string sayLine;
    if (type8 && rec::U32(b, (int)cub, 4) == cub - 8 && rec::U32(body, blen, 0) >= 1 && rec::U32(body, blen, 0) <= 15) {
        auto sit = g_say.find(sid);
        if (sit != g_say.end() && !sit->second.empty()) { sayLine = sit->second.front(); sit->second.erase(sit->second.begin()); }
    }
    // debug.t18 dense8: a predicted entry for the armed vehicle rides on this type-8 frame as a 2nd message.
    std::vector<uint8_t> t18msg; bool t18msgHit = false;
    if (type8) {
        auto it = g_t18dbg.find(sid);
        if (it != g_t18dbg.end() && it->second.kind == "dense8") {
            T18Dbg& a = it->second;
            if (GetTickCount64() > a.untilMs || a.remaining <= 0) {
                logf("== debug.t18 dense done: peer=%llu veh=%u appended=%d rewritten=%d skipped=%d ==\n",
                     (unsigned long long)sid, a.vid, a.appended, a.rewritten, a.skipped); logflush();
                g_t18dbg.erase(it); g_t18dense.erase(sid);
            } else {
                T18Dense& ds = g_t18dense[sid]; std::vector<uint8_t> ent;
                if (t18_dense_due(ds, tick, (uint16_t)(a.pace > 0 ? a.pace : a.value))) {
                    if (t18_dense_build(ds, tick, (uint16_t)a.value, ent)) {
                        if (a.snap > 0 && ent.size() > 7) {
                            ent[7] = 1; a.snap--;
                            logf("== debug.t18 dense8 snap: peer=%llu veh=%u tick=%u X=%u (flag=1) ==\n",
                                 (unsigned long long)sid, a.vid, tick, (unsigned)a.value); logflush();
                        }
                        t18_build_msg(tick, ent, t18msg); t18msgHit = true;
                        a.remaining--; ds.lastOut = tick; ds.hasOut = true;
                    } else a.skipped++;
                }
            }
        }
    }
    // relay18: every ch2 msgType 18 frame that walks fully is observed (history, natX); the X of active pairs'
    // entries is rewritten on a COPY (r18ch2). Skipped for the rewrite while a debug.t18 dense run is armed for the peer.
    uint8_t* r18ch2 = nullptr; uint32_t r18ch2cub = 0;
    appearance::Transaction appearanceTx{};
    if (t18) {
        static rec::Entry18 r18es[relay18::kMaxFrameEnt];             // under g_cs
        rec::Walk18 rw = rec::walk18(body, blen, r18es, relay18::kMaxFrameEnt);
        if (!rw.full || rw.entries > relay18::kMaxFrameEnt)   // not observed in full (partial, or past the entry array):
            appearance::note_partial(g_r18.appearances, sid);   // cancel the held idle poses (as for type-8)
        if (rw.full && rw.entries <= relay18::kMaxFrameEnt) {
            bool dense = false;
            for (auto& [dsid, da] : g_t18dbg) if (dsid == sid && (da.kind == "dense" || da.kind == "dense8")) dense = true;
            const uint32_t ch2Tick = rec::U32(body, blen, 8);
            vehs::on_t18(sid, ch2Tick, body, blen, r18es, rw.entries);
            appearance::observe_templates(g_r18.appearances, sid, ch2Tick, body, blen, r18es, rw.entries);
            if (g_plugins) g_plugins->host.dispatch_game_poses(sid, ch2Tick, body, blen, r18es, rw.entries);
            r18ch2 = relay18::on_ch2(g_r18, r18_params(), sid, b, cub, r18es, rw.entries, r18ch2cub, !dense);
            bool appearancePaused = dense;
            auto dbg = g_t18dbg.find(sid);
            if (dbg != g_t18dbg.end()) {
                if (dbg->second.kind == "dense" || dbg->second.kind == "dense8") appearancePaused = true;
                else for (int i = 0; i < rw.entries; ++i) if (r18es[i].vehicleId == dbg->second.vid) { appearancePaused = true; break; }
            }
            if (!appearancePaused) {
                const uint8_t* baseFrame = r18ch2 ? r18ch2 : b;
                const uint32_t baseCub = r18ch2 ? r18ch2cub : cub;
                uint32_t appearanceCub = 0;
                appearance::Transaction tx{};
                uint8_t* edited = appearance::prepare_ch2(g_r18.appearances, sid, ch2Tick, baseFrame, baseCub,
                                                          (uint16_t)config::g_cfg.gap, n, tx, appearanceCub);
                appearanceTx = std::move(tx);
                if (edited) {
                    if (r18ch2) free(r18ch2);
                    r18ch2 = edited; r18ch2cub = appearanceCub;
                }
            }
        }
    }
    // relay18 type-8: decided here, applied after the buffer is picked (below). Not while a dense debug run is armed.
    bool r18type8 = false;
    bool appearanceType8Paused = false;
    if (type8) {
        bool dense = false;
        for (auto& [dsid, da] : g_t18dbg) if (dsid == sid && (da.kind == "dense" || da.kind == "dense8")) dense = true;
        r18type8 = !dense && g_relay;                              // off: runs end on their next native entry (on_ch2)
        appearanceType8Paused = g_t18dbg.find(sid) != g_t18dbg.end();
    }
    // debug.t18: pick the armed edit if this frame carries the vehicle's entry (copy under the lock).
    T18Dbg t18d; rec::Entry18 t18e{}; bool t18hit = false;
    std::vector<uint8_t> t18add; bool t18addHit = false;            // dense: predicted entry to append
    if (t18) {   // dense `src`: frames to the source peer teach the armed vehicle to the target peers' samples
        rec::Entry18 se[64]; rec::Walk18 sw{ false, 0, 0 }; bool walked = false;
        for (auto& [rsid, ra] : g_t18dbg) {
            if (ra.src != sid || rsid == sid || (ra.kind != "dense" && ra.kind != "dense8")) continue;
            if (!walked) { sw = rec::walk18(body, blen, se, 64); walked = true; }
            if (!sw.full) break;
            for (int i = 0; i < sw.entries && i < 64; i++)
                if (se[i].vehicleId == ra.vid) { t18_dense_observe(g_t18dense[rsid], body, se[i], rec::U32(body, blen, 8), false); break; }
        }
    }
    if (t18) {
        auto it = g_t18dbg.find(sid);
        if (it != g_t18dbg.end()) {
            T18Dbg& a = it->second;
            if (GetTickCount64() > a.untilMs || a.remaining <= 0) {
                if (a.kind == "dense" || a.kind == "dense8")
                    logf("== debug.t18 dense done: peer=%llu veh=%u appended=%d rewritten=%d skipped=%d ==\n",
                         (unsigned long long)sid, a.vid, a.appended, a.rewritten, a.skipped), logflush();
                g_t18dbg.erase(it); g_t18dense.erase(sid);
            } else {
                rec::Entry18 es[64]; rec::Walk18 w18 = rec::walk18(body, blen, es, 64);
                int at = -1;
                if (w18.full) for (int i = 0; i < w18.entries && i < 64; i++) if (es[i].vehicleId == a.vid) { at = i; break; }
                bool dense = a.kind == "dense" || a.kind == "dense8";
                if (!dense) {
                    if (at >= 0) {
                        t18d = a; t18e = es[at]; t18hit = true;
                        if (--a.remaining <= 0) g_t18dbg.erase(it);
                    }
                } else if (w18.full && w18.entries < 64) {
                    uint32_t ftick = rec::U32(body, blen, 8);
                    T18Dense& ds = g_t18dense[sid];
                    if (at >= 0) {                                       // native entry: learn it (unless src), set its X
                        if (a.src) { ds.lastOut = ftick; ds.hasOut = true; }
                        else t18_dense_observe(ds, body, es[at], ftick);
                        t18d = a; t18d.kind = "gap"; t18e = es[at]; t18hit = true;
                        a.rewritten++; a.remaining--;
                    } else if (a.kind == "dense8") {
                        // dense8 adds its entries on the type-8 frame, not here
                    } else if (!t18_dense_due(ds, ftick, (uint16_t)(a.pace > 0 ? a.pace : a.value))) {
                        // paced: the last entry is younger than X
                    } else if (t18_dense_build(ds, ftick, (uint16_t)a.value, t18add)) {
                        t18addHit = true; a.remaining--; ds.lastOut = ftick; ds.hasOut = true;   // counted as appended once it walked (below)
                    } else a.skipped++;
                }
            }
        }
    }
    LeaveCriticalSection(&g_cs);

    // Pick the buffer to deliver: the relay's enlarged COPY, the stage-B demo COPY, or the original.
    // Never the caller's buffer when edited; only ever edited when the message fully decoded.
    const uint8_t* outp = b; uint32_t outcub = cub; uint8_t* owned = nullptr;
    if (r18ch2) { owned = r18ch2; outp = r18ch2; outcub = r18ch2cub; }   // relay18: rewritten copy of a ch2 frame (never with inj)
    if (nudge.count > 0) {
        uint32_t nc = 0;
        uint8_t* s = append_records(outp, outcub, nudge.recs, nudge.count, nc);
        if (s) {
            if (owned) free(owned);
            owned = s; outp = s; outcub = nc;
            EnterCriticalSection(&g_cs);
            logf("== nudge %s delivered: peer=%llu tick=%u +%d records (%u B) ==\n", nudge.kind.c_str(), (unsigned long long)sid, tick, nudge.count, (unsigned)nudge.recs.size());
            logflush();
            if (nudge.followCount) {                          // second half of "reload": the 0x45s a few ticks later
                Nudge f; f.kind = "reload/0x45"; f.notBeforeMs = GetTickCount64() + kReloadGapMs;
                f.recs = std::move(nudge.follow); f.count = nudge.followCount;
                g_nudge[sid] = std::move(f);
            }
            LeaveCriticalSection(&g_cs);
        }
    }
    if (!sayLine.empty()) {                                        // IPC say: extra msgType 8 message with the 0x01 record
        std::vector<uint8_t> v; put_u32(v, 8); put_u32(v, tick); put_u32(v, 0x10); put_u32(v, 1);   // msgType 8 | tick | subType | 1 record
        put_chat(v, sayLine, "[SW_MultiSync]");
        uint32_t nc = 0; uint8_t* s6 = nullptr;
        if (outcub >= 12 && rec::U32(outp, (int)outcub, 4) == outcub - 8) {
            s6 = static_cast<uint8_t*>(malloc(outcub + v.size()));
            if (s6) {
                memcpy(s6, outp, outcub); memcpy(s6 + outcub, v.data(), v.size());
                uint32_t bl = (uint32_t)(outcub - 8 + v.size()), mc = rec::U32(outp, (int)outcub, 8) + 1;
                memcpy(s6 + 4, &bl, 4); memcpy(s6 + 8, &mc, 4); nc = (uint32_t)(outcub + v.size());
            }
        }
        if (s6) { if (owned) free(owned); owned = s6; outp = s6; outcub = nc; }
        EnterCriticalSection(&g_cs);
        logf("== say %s: peer=%llu tick=%u \"%s\" ==\n", s6 ? "delivered" : "FAILED", (unsigned long long)sid, tick, sayLine.c_str()); logflush();
        LeaveCriticalSection(&g_cs);
    }
    if (t18msgHit) {                                              // dense8: append the msgType 18 message
        uint32_t nc = 0;
        uint8_t* s4 = t18_append_msg(outp, outcub, t18msg, nc);
        EnterCriticalSection(&g_cs);
        auto it = g_t18dbg.find(sid);
        if (s4) {
            if (owned) free(owned);
            owned = s4; outp = s4; outcub = nc;
            if (it != g_t18dbg.end() && (it->second.appended++ % 50) == 0) {   // thinned: one line per 50
                logf("== debug.t18 dense8 appended #%d: peer=%llu veh=%u tick=%u X=%g rewritten=%d skipped=%d (%u -> %u B) ==\n",
                     it->second.appended, (unsigned long long)sid, it->second.vid, tick, it->second.value,
                     it->second.rewritten, it->second.skipped, cub, nc);
                logflush();
            }
        } else {
            if (it != g_t18dbg.end()) it->second.skipped++;
            logf("== debug.t18 dense8 REFUSED (frame not appendable): peer=%llu, original sent ==\n", (unsigned long long)sid); logflush();
        }
        LeaveCriticalSection(&g_cs);
    }
    bool r18sent = false;
    uint32_t relayBaseCub = outcub;
    if (r18type8) {                                                // relay18: one msgType 18 message on this type-8 frame
        uint32_t nc = 0;
        EnterCriticalSection(&g_cs);
        relayBaseCub = outcub;
        uint64_t r18ent0 = g_r18.cnt.entriesAdded;
        uint8_t* s5 = relay18::apply_type8(g_r18, r18_params(), sid, tick, outp, outcub, nc);
        if (s5) {
            r18sent = true;
            uint64_t add = nc > outcub ? nc - outcub : 0;          // per-peer and total inject telemetry (GUI / watch read these)
            auto pit = stats::g_peers.find(sid);
            if (pit != stats::g_peers.end()) { pit->second.injSends++; pit->second.injBytes += add; pit->second.injRecords += g_r18.cnt.entriesAdded - r18ent0; }
            g_injSends++; g_injBytes += add; g_injRecords += g_r18.cnt.entriesAdded - r18ent0;
            if (owned) free(owned);
            owned = s5; outp = s5; outcub = nc;
            if (g_r18.cnt.msgs % 500 == 1)
                logf("== relay: msgs=%llu entries=%llu bytes=%llu started=%llu stopped=%llu active=%d refused=%llu (peer %llu, tick %u) ==\n",
                     (unsigned long long)g_r18.cnt.msgs, (unsigned long long)g_r18.cnt.entriesAdded, (unsigned long long)g_r18.cnt.bytesAdded,
                     (unsigned long long)g_r18.cnt.pairsStarted, (unsigned long long)g_r18.cnt.pairsStopped, relay18::active_pairs(g_r18),
                     (unsigned long long)g_r18.cnt.refusedAppends, (unsigned long long)sid, tick);
        }
        LeaveCriticalSection(&g_cs);
    }
    if (type8 && full && !appearanceType8Paused) {
        EnterCriticalSection(&g_cs);
        const bool hasAppearance = !g_r18.appearances.rules.empty() || appearance::pair_count(g_r18.appearances, true) != 0;
        {
            const uint32_t relayBytes = r18sent && outcub > relayBaseCub ? outcub - relayBaseCub : 0;
            const uint32_t maxAppendBytes = relayBytes >= relay18::kMaxAppendBytes ? 0 : relay18::kMaxAppendBytes - relayBytes;
            const uint64_t available = hasAppearance ? relay18::append_budget_available(g_r18, r18_params(), sid, tick) : UINT64_MAX;
            uint32_t nc = 0; appearance::Transaction tx{};
            uint8_t* s7 = appearance::prepare_type8(g_r18.appearances, sid, tick, outp, outcub,
                r18sent ? (int)relayBaseCub : -1, (uint16_t)config::g_cfg.gap,
                maxAppendBytes, available, (uint32_t)config::g_cfg.budgetWindow, n, tx, nc);
            appearanceTx = std::move(tx);
            if (s7) {
                if (appearanceTx.reservedBudget && !relay18::reserve_appearance_budget(g_r18, r18_params(), sid, tick, appearanceTx.reservedBudget)) {
                    free(s7);
                    // prepare_type8 reserved the per-peer appearance slot; release it if the
                    // shared relay budget refuses this reservation.
                    appearance::commit(g_r18.appearances, appearanceTx, false);
                    appearanceTx = appearance::Transaction{};
                } else {
                    if (owned) free(owned);
                    owned = s7; outp = s7; outcub = nc;
                }
            }
        }
        LeaveCriticalSection(&g_cs);
    }
    if (t18hit) {
        uint32_t nc = 0;
        uint8_t* s2 = apply_t18(t18d, t18e, outp, outcub, nc);
        EnterCriticalSection(&g_cs);
        if (s2) {
            if (owned) free(owned);
            owned = s2; outp = s2; outcub = nc;
            logf("== debug.t18 %s applied: peer=%llu veh=%u tick=%u X=%u flag=%u bodies=%d value=%g (%u -> %u B) ==\n", t18d.kind.c_str(),
                 (unsigned long long)sid, t18d.vid, *reinterpret_cast<const uint32_t*>(body + 8), t18e.gap, t18e.flag, t18e.bodyCount, t18d.value, cub, nc);
        } else logf("== debug.t18 %s REFUSED (edited copy no longer walks): peer=%llu veh=%u, original sent ==\n", t18d.kind.c_str(), (unsigned long long)sid, t18d.vid);
        logflush();
        LeaveCriticalSection(&g_cs);
    }
    if (t18addHit) {                                               // dense: append the predicted entry
        uint32_t nc = 0;
        uint8_t* s3 = t18_append_entry(outp, outcub, t18add.data(), (int)t18add.size(), nc);
        EnterCriticalSection(&g_cs);
        auto it = g_t18dbg.find(sid);
        if (s3) {
            if (owned) free(owned);
            owned = s3; outp = s3; outcub = nc;
            if (it != g_t18dbg.end() && (it->second.appended++ % 50) == 0) {   // thinned: one line per 50
                double y = 0; rec::Entry18 e0{ 0, 0, 0, (uint16_t)rec::U16(t18add.data(), (int)t18add.size(), 8), (uint16_t)rec::U16(t18add.data(), (int)t18add.size(), 10), 0, (int)t18add.size() };
                int o = rec::t18_body_off(e0, e0.heavy); double p[3]; memcpy(p, t18add.data() + o + 16, 24); y = p[1];
                logf("== debug.t18 dense appended #%d: peer=%llu veh=%u tick=%u X=%g pos=(%.2f %.2f %.2f) rewritten=%d skipped=%d (%u -> %u B) ==\n",
                     it->second.appended, (unsigned long long)sid, it->second.vid, *reinterpret_cast<const uint32_t*>(body + 8), it->second.value,
                     p[0], y, p[2], it->second.rewritten, it->second.skipped, cub, nc);
                logflush();
            }
        } else {
            if (it != g_t18dbg.end()) it->second.skipped++;
            logf("== debug.t18 dense REFUSED (appended copy no longer walks): peer=%llu, original sent ==\n", (unsigned long long)sid); logflush();
        }
        LeaveCriticalSection(&g_cs);
    }
    bool calledSteam = false;
    int32_t rc = deliver(self, id, sid, outp, outcub, flags, ch, &calledSteam);
    if (owned) free(owned);
    EnterCriticalSection(&g_cs);                                   // what Steam made of it (EResult, 1 = OK)
    stats::RcCount& rcc = stats::g_sendRc[rc]; rcc.calls++; rcc.bytes += cub;
    if (appearanceTx.valid) {
        const bool accepted = calledSteam && rc == 1;
        appearance::commit(g_r18.appearances, appearanceTx, accepted);
        if (!accepted && appearanceTx.reservedBudget)
            relay18::rollback_appearance_budget(g_r18, r18_params(), sid, tick, appearanceTx.reservedBudget);
    }
    if (r18sent && calledSteam && rc == 1) relay18::sent(g_r18, sid, tick, GetTickCount64());
    else if (r18sent) relay18::rollback(g_r18, sid, tick);          // not sent: the start snap / stop must go out again
    if (rc != 1) {
        auto pit = stats::g_peers.find(sid);
        if (pit != stats::g_peers.end()) { pit->second.sendFail++; pit->second.sendFailBytes += cub; pit->second.lastFailRc = rc; }
    } else {   // counted only once Steam took it: the game retries a refused frame (EResult 25) at once
        auto pit = stats::g_peers.find(sid);
        if (pit != stats::g_peers.end()) { pit->second.sendCount++; pit->second.sendBytes += cub; }
    }
    LeaveCriticalSection(&g_cs);
    return rc;
}

static int32_t Hooked_Recv(void* self, int32_t ch, SteamNetworkingMessage_t** ppOut, int32_t nMax) {
    InFlight guard;
    int32_t got = g_origRecv(self, ch, ppOut, nMax);   // fills ppOut with already-decrypted msgs
    if (got > 0 && ppOut) {
        EnterCriticalSection(&g_cs);
        uint64_t now = GetTickCount64();
        for (int32_t i = 0; i < got; ++i) {
            SteamNetworkingMessage_t* m = ppOut[i];
            if (!m) continue;
            uint64_t n = ++g_seq, sid = peer_id(&m->m_identityPeer);
            cap_event(1, n, sid, m->m_nChannel, m->m_nFlags, m->m_pData, (uint32_t)m->m_cbSize);
            stats::Peer& ps = stats::touch(sid, now);
            ps.recvCount++; ps.recvBytes += (uint64_t)m->m_cbSize;
            // Client stream (ch0 msgType=3, single-frame): walk it for the understanding KPI and pick
            // the player's world position out of 0x2F. Passive — nothing on the recv path is modified.
            const uint8_t* b = static_cast<const uint8_t*>(m->m_pData); uint32_t cub = (uint32_t)m->m_cbSize;
            if (m->m_nChannel == 0 && cub >= 22 && *reinterpret_cast<const uint32_t*>(b) == 0) {
                const uint8_t* body = b + 8; int blen = (int)cub - 8;
                // Join request (msgType=1, protocol/transport.md): u16 n · name[n] first. Sent on every join
                // attempt (again after a password prompt), so a rejoin under a new name overwrites.
                if (rec::U32(body, blen, 0) == 1 && rec::U32(body, blen, 4) == 1) {
                    int n = body[8] | (body[9] << 8);
                    if (n > 0 && n <= 64 && 10 + n <= blen) learn_name(sid, ps, clean_name(body + 10, n), "join");
                    tiles::reset(sid, now);                  // new client session: its tile set starts empty
                    relay18::reset_peer(g_r18, sid);         // ... and it has seen no relay18 start snap (timeouts send no ch15 close)
                    appearance::reset_peer(g_r18.appearances, sid); // ... and no vehicle appearance state from the old session
                    vehs::reset_peer(sid);                   // ... and has no vehicles yet
                }
                if (rec::U32(body, blen, 0) == 1 && rec::U32(body, blen, 4) == 3) {
                    ps.type3++;
                    rec::Walk w = rec::walk_client(body, blen);
                    if (w.full) ps.rwalkFull++; else { ps.rwalkPartial++; dump_walkfail(1, n, sid, m->m_nChannel, m->m_nFlags, w, b, cub); }
                    if (w.firstPose >= 0 && w.firstPose + 56 <= blen) {
                        memcpy(&ps.px, body + w.firstPose + 28, 8); memcpy(&ps.py, body + w.firstPose + 36, 8); memcpy(&ps.pz, body + w.firstPose + 44, 8);
                        ps.posMs = now;
                    }
                    for (int i = 0, off = 14; i < w.walked && off < blen; i++) {
                        int L = rec::decode_client_len(body, blen, off); if (L <= 0) break;
                        if (body[off] == 0x28)     // tile ack: i32 x · i32 z
                            tiles::on_ack(sid, (int32_t)rec::U32(body, blen, off + 4), (int32_t)rec::U32(body, blen, off + 8), now);
                        else if (body[off] == 0x02) {   // chat line: u16 n · text (L = 6 + n, walk-checked)
                            int tn = (int)rec::U16(body, blen, off + 4);
                            on_chat_line(sid, body + off + 6, tn);
                            on_chat_cmd(sid, ps, body + off + 6, tn, now);
                        }
                        else if (body[off] == 0x34) {   // heartbeat: u32 clientTick · u32 0 · u32 clientTps · u32 framesBehind
                            ps.cliTick = rec::U32(body, blen, off + 4); ps.cliTps = rec::U32(body, blen, off + 12);
                            ps.cliBehind = rec::U32(body, blen, off + 16); ps.hbMs = now;
                            ps.tickLag = ps.lastTick > ps.cliTick ? ps.lastTick - ps.cliTick : 0;
                        }
                        off += L;
                    }
                }
            }
        }
        LeaveCriticalSection(&g_cs);
    }
    return got;
}

// ---- capture control (capture.start / capture.stop / capture.mark) ----
// Roll a fresh .swcap file. Caller must hold g_cs. Filename carries ms so rapid restarts differ.
static void open_cap() {
    if (g_cap) { fflush(g_cap); fclose(g_cap); g_cap = nullptr; }
    SYSTEMTIME st; GetLocalTime(&st);
    char suffix[MAX_PATH];
    _snprintf_s(suffix, _TRUNCATE, "captures\\session_%04d%02d%02d_%02d%02d%02d_%03d.swcap",
                st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond, st.wMilliseconds);
    BasePath(g_capPath, kPathMax, suffix);
    g_cap = u8path::fopen(g_capPath, "wb");
    g_capBytes = 0;
    if (g_cap) fwrite("SWCAP\x02", 1, 6, g_cap); else g_capPath[0] = 0;
    logf("== capture file: %s ==\n", g_capPath); logflush();
}
static void close_cap() {                 // caller must hold g_cs
    if (g_cap) { fflush(g_cap); fclose(g_cap); g_cap = nullptr; }
    g_capPath[0] = 0;
}

// Marker event: same container layout, dir=2. steamId field carries the marker ordinal; no payload.
// Lets you annotate "I did action X now" while playing; `swcap marks` lists them on the t+ms clock.
// Returns the marker ordinal or 0 when not capturing. Caller must hold g_cs.
static uint64_t write_marker() {
    if (!(g_capturing && g_cap)) return 0;
    uint8_t dir = 2; uint64_t seq = ++g_seq, t = GetTickCount64(), mid = ++g_markCount;
    int32_t ch = 0, flags = 0; uint32_t cub = 0, stored = 0;
    fwrite(&dir, 1, 1, g_cap); fwrite(&seq, 8, 1, g_cap); fwrite(&t, 8, 1, g_cap);
    fwrite(&mid, 8, 1, g_cap); fwrite(&ch, 4, 1, g_cap); fwrite(&flags, 4, 1, g_cap);
    fwrite(&cub, 4, 1, g_cap); fwrite(&stored, 4, 1, g_cap);
    fflush(g_cap);
    logf("== MARK #%llu (seq %llu) ==\n", (unsigned long long)mid, (unsigned long long)seq);
    logflush();
    return mid;
}

// The folder the settings are read from and saved to: swhook.ini and plugins\<id>.ini. It is the DLL's own folder until
// config.root names another one (the GUI's folder). Logs, captures and the walk-fail files stay in the DLL's folder.
// Caller must hold g_cs.
static std::wstring g_configRoot;          // empty: the DLL's folder
static std::wstring ConfigRootLocked() {
    if (!g_configRoot.empty()) return g_configRoot;
    std::wstring dir = BaseDirW();         // ends with a backslash
    if (!dir.empty() && dir.back() == L'\\') dir.pop_back();
    return dir;
}
// Load swhook.ini from the config folder. Missing file = keep the running values. Logs the effective values so a
// live capture records the config used. skipStartupOnly: the startup-only keys keep their running values (config.root).
// Caller must hold g_cs.
static int load_relay_config(bool skipStartupOnly = false) {
    const std::string ini = pluginloader::utf8(ConfigRootLocked() + L"\\swhook.ini");
    int n = config::load_config_file(ini, skipStartupOnly);
    if (n < 0) logf("== config: %s not found, values kept ==\n", ini.c_str());
    else       logf("== config: %s loaded (%d keys%s) ==\n", ini.c_str(), n, skipStartupOnly ? ", startup-only keys skipped" : "");
    logf("  ");
    for (const config::CfgField& f : config::kCfgFields) {
        char v[64]; config::fmt_cfg(f, v, sizeof v);
        logf(" %s=%s", f.name, v);
    }
    logf("\n");
    logflush();
    return n;
}

// ---- IPC command handlers ----
// Every handler runs on an IPC client thread; anything touching hook state takes g_cs.
static void write_config(json::JsonW& w) {
    if (g_plugins) g_plugins->host.write_config(w);
    else { w.key("config").obj(); for (const config::CfgField& f : config::kCfgFields) w.kv(f.name, config::get_cfg(f)); w.end(); }
}
static void write_config_fields(json::JsonW& w) {
    if (g_plugins) { g_plugins->host.write_config_fields(w); return; }
    w.key("fields").arr();
    for (const config::CfgField& f : config::kCfgFields)
        w.obj().kv("name", f.name).kv("type", f.isInt ? "int" : "double")
         .kvb("startupOnly", f.startupOnly).kv("default", config::default_cfg(f)).kv("help", f.helpJa).end();
    w.end();
}
static void write_status(json::JsonW& w) {
    uint64_t now = GetTickCount64();
    w.kv("version", SWHOOK_VERSION).kv("protocol", SWHOOK_IPC_PROTOCOL).kv("instance", g_instance);
    w.kv("pid", (unsigned)GetCurrentProcessId()).kv("uptimeMs", now - g_startMs).kv("nowMs", now);
    w.kvb("hooked", g_hooked).kv("hookError", g_hookError);
    w.kv("host", g_hostKind);
    w.key("sendResults").obj();                                    // EResult → {calls, bytes}
    for (auto& r : stats::g_sendRc)
        w.key(std::to_string(r.first).c_str()).obj().kv("calls", r.second.calls).kv("bytes", r.second.bytes).end();
    w.end();
    w.kvb("relay", g_relay).kvb("capturing", g_capturing && g_cap != nullptr);
    w.kv("captureFile", g_capPath).kv("captureBytes", g_capBytes).kv("logFile", g_logPath).kv("walkFailFile", g_wfPath);
    w.kv("ipcPort", ipc::g_port).kv("ipcClients", (int)ipc::g_clients).kv("ipcRequests", (int)ipc::g_requests);
    // The folder this DLL reads and writes the settings in (swhook.ini, plugins\<id>.ini). config.root sets it (ipc-protocol.md).
    w.kv("configDir", pluginloader::utf8(ConfigRootLocked()));
    w.kv("serverTick", g_worldTick).kv("serverTickMs", g_worldTickMs);
    w.kv("peerCount", (int)stats::g_peers.size()).kv("vehicleCount", (int)vehs::g_veh.size());
    w.key("walk").obj()
        .kv("type8", g_stType8).kv("full", g_stFull).kv("partial", g_stPartial)
        .kv("dumped", stats::g_walkFailDumped).end();
    w.key("inject").obj()
        .kv("sends", g_injSends).kv("appended", g_injRecords)
        .kv("rewritten", g_r18.cnt.ch2Rewrites).kv("bytes", g_injBytes).end();
    w.key("relayStats").obj().kvb("on", g_relay).kv("activePairs", relay18::active_pairs(g_r18))
        .kv("pairsStarted", g_r18.cnt.pairsStarted).kv("pairsStopped", g_r18.cnt.pairsStopped)
        .kv("snapsStart", g_r18.cnt.snapsStart).kv("snapsStop", g_r18.cnt.snapsStop)
        .kv("entriesAdded", g_r18.cnt.entriesAdded).kv("entriesReal", g_r18.cnt.entriesReal).kv("entriesPredicted", g_r18.cnt.entriesPredicted)
        .kv("bytesAdded", g_r18.cnt.bytesAdded).kv("msgs", g_r18.cnt.msgs)
        .kv("ch2Rewrites", g_r18.cnt.ch2Rewrites).kv("ch2Frames", g_r18.cnt.ch2Frames)
        .kv("refusedAppends", g_r18.cnt.refusedAppends).kv("budgetSkips", g_r18.cnt.budgetSkips).kv("rollbacks", g_r18.cnt.rollbacks)
        .kv("noPrediction", g_r18.cnt.noPrediction).kv("deferredSameTick", g_r18.cnt.deferredSameTick)
        .kv("idleResets", g_r18.cnt.idleResets).kv("removed", g_r18.cnt.removed).kv("nativeEntries", g_r18.cnt.nativeEntries)
        .kv("stopOff", g_r18.cnt.stopWhy[1]).kv("stopNoData", g_r18.cnt.stopWhy[2]).kv("stopIdle", g_r18.cnt.stopWhy[3]).end();
    const appearance::Counters& ac = g_r18.appearances.counters;
    w.key("appearanceStats").obj()
        .kv("rules", appearance::rule_count(g_r18.appearances))
        .kv("appliedPairs", appearance::pair_count(g_r18.appearances, false))
        .kv("pendingReleasePairs", appearance::pair_count(g_r18.appearances, true))
        .kv("rewritten", ac.rewritten).kv("appended", ac.appended).kv("snaps", ac.snaps).kv("restored", ac.restored)
        .kv("expired", ac.expired).kv("skippedNoTemplate", ac.skippedNoTemplate).kv("skippedNotInFrame", ac.skippedNotInFrame).kv("skippedNoTarget", ac.skippedNoTarget)
        .kv("skippedBudget", ac.skippedBudget).kv("skippedLimit", ac.skippedLimit).kv("sendFailures", ac.sendFailures).end();
    if (g_plugins) g_plugins->write_status_items(w);
    else w.key("plugins").arr().end();
    w.kv("seq", g_seq).kv("marks", g_markCount);
}
static void write_peers(json::JsonW& w) {
    uint64_t now = GetTickCount64();
    stats::expire(now);
    w.key("peers").arr();
    for (auto& kv : stats::g_peers) {
        const stats::Peer& p = kv.second;
        int nveh = vehs::count_for(kv.first);
        bool connected = p.connected && now - p.lastSeenMs <= stats::kSilentMs;
        w.obj().kv("steamId", kv.first).kv("name", p.name).kvb("connected", connected)
         .kv("firstSeenMs", p.firstSeenMs).kv("lastSeenMs", p.lastSeenMs).kv("lastTick", p.lastTick)
         .kv("sendCount", p.sendCount).kv("sendBytes", p.sendBytes)
         .kv("sendFail", p.sendFail).kv("sendFailBytes", p.sendFailBytes).kv("lastFailRc", p.lastFailRc)
         .kv("recvCount", p.recvCount).kv("recvBytes", p.recvBytes)
         .kv("injSends", p.injSends).kv("injBytes", p.injBytes).kv("injRecords", p.injRecords)
         .kv("type8", p.type8).kv("walkFull", p.walkFull).kv("walkPartial", p.walkPartial)
         .kv("vehicles", nveh)
         .kv("type3", p.type3).kv("rwalkFull", p.rwalkFull).kv("rwalkPartial", p.rwalkPartial);
        if (p.hbMs) w.key("sync").obj().kv("clientTick", p.cliTick).kv("clientTps", p.cliTps)
                       .kv("framesBehind", p.cliBehind).kv("tickLag", p.tickLag).kv("hbMs", p.hbMs).end();
        if (p.posMs) w.key("pos").arr().num(p.px).num(p.py).num(p.pz).end().kv("posMs", p.posMs);
        w.end();
    }
    w.end();
}
static void write_vehicles(json::JsonW& w) {
    w.key("vehicles").arr();
    for (auto& [vid, v] : vehs::g_veh) {
        w.obj().kv("id", (unsigned)vid).kv("tick", (unsigned)v.tick)
         .key("pos").arr().num(v.pos[0]).num(v.pos[1]).num(v.pos[2]).end()
         .key("rot").arr().num((double)v.rot[0]).num((double)v.rot[1]).num((double)v.rot[2]).num((double)v.rot[3]).end()
         .kv("bodies", (unsigned)v.bodies).kv("heavy", (unsigned)v.heavy)
         .kv("srcGap", (unsigned)vehs::src_gap(v));   // finest recent X across peers (0 = idle everywhere / none lately)
        auto grp = vehs::g_group.find(vid);
        if (grp != vehs::g_group.end()) w.kv("group", (unsigned)grp->second);   // absent: spawned before we hooked
        auto rule = g_r18.appearances.rules.find(vid);
        if (rule != g_r18.appearances.rules.end()) {
            const char* mode = rule->second.mode == SWPLUGIN_VIEW_FOLLOW ? "follow" :
                rule->second.mode == SWPLUGIN_VIEW_WORLD ? "world" : "selfOffset";
            w.key("appearance").obj().kv("owner", rule->second.ownerId).kv("mode", mode);
            if (rule->second.mode == SWPLUGIN_VIEW_FOLLOW) w.kv("targetId", rule->second.target);
            w.kv("expiresTick", rule->second.expiresTick).end();
        }
        // which recipients have this vehicle, and how coarsely (their last native X; > 720 = idle)
        w.key("feeds").arr();
        for (auto& [sid, f] : v.feeds) {
            auto peer = g_r18.appearances.peers.find(sid);
            const appearance::PairState* pairState = nullptr;
            if (peer != g_r18.appearances.peers.end()) {
                auto pair = peer->second.pairs.find(vid);
                if (pair != peer->second.pairs.end()) pairState = &pair->second;
            }
            const bool havePair = pairState != nullptr;
            const bool activeRule = rule != g_r18.appearances.rules.end();
            const char* state = nullptr;
            if (havePair && pairState->releasePending) state = "releasing";
            else if (activeRule) state = havePair && pairState->applied && pairState->revision == rule->second.revision ? "applied" : "pending";
            w.obj().kv("steamId", sid).kv("gap", (unsigned)f.x).kv("tick", (unsigned)f.tick)
             .kvb("relayed", relay18::is_active(g_r18, sid, vid));
            if (state) w.kv("appearanceState", state);
            if (havePair && pairState->hasCommitted) w.kv("appearanceTick", pairState->outputTick);
            w.end();
        }
        w.end();
        w.end();
    }
    w.end();
}

// Configuration transactions are entered from IPC only. The lock order is this mutex, then g_cs.
// Hook callbacks never acquire the transaction mutex.
static std::mutex g_configTransactionMutex;
struct PluginConfigSnapshot {
    pluginloader::Manager* manager = nullptr;
    pluginhost::Slot* slot = nullptr;
    std::string id;
    std::wstring path;
    uint32_t generation = 0;
    std::vector<pluginconfig::Field> fields;
    std::vector<double> values;
};
struct PluginReloadPlan {
    PluginConfigSnapshot snapshot;
    pluginconfig::Document document;
    std::vector<double> values;
    std::string state, error;
    std::vector<size_t> changed;
    bool apply = false;
};
static bool plugin_config_snapshot(const std::string& id, PluginConfigSnapshot& out) {
    EnterCriticalSection(&g_cs);
    if (!g_plugins) { LeaveCriticalSection(&g_cs); return false; }
    pluginhost::Slot* slot = nullptr;
    for (auto& p : g_plugins->host.slots) if (p->active && p->meta.id == id) { slot = p.get(); break; }
    if (!slot) { LeaveCriticalSection(&g_cs); return false; }
    out.manager = g_plugins.get(); out.slot = slot; out.id = id; out.generation = slot->generation;
    out.path = ConfigRootLocked() + L"\\plugins\\" + pluginloader::utf16(id) + L".ini";
    out.fields = g_plugins->host.config_fields(*slot); out.values = g_plugins->host.config_values(*slot);
    LeaveCriticalSection(&g_cs); return true;
}
static void append_ipc_id(json::JsonW& w, const std::string& line) {
    std::string id; if (json::get_str(line.c_str(), "id", id)) w.kv("id", id);
}
struct GuiScope {
    bool enabled = false;
    std::string id, instance, plugin, version;
};
static bool mentions_gui_scope(const std::string& line) {
    return json::find_value(line.c_str(), "expectedInstance") != nullptr ||
        json::find_value(line.c_str(), "expectedPlugin") != nullptr ||
        json::find_value(line.c_str(), "expectedPluginVersion") != nullptr;
}
static bool read_gui_scope(const std::string& line, GuiScope& scope) {
    std::vector<json::ObjectField> fields;
    if (!json::scan_object(line, fields)) {
        scope.enabled = mentions_gui_scope(line);
        return !scope.enabled;
    }
    for (const json::ObjectField& field : fields) {
        if (field.name == "expectedInstance" || field.name == "expectedPlugin" || field.name == "expectedPluginVersion") {
            scope.enabled = true; break;
        }
    }
    if (!scope.enabled) return true;
    if (!json::get_str(line.c_str(), "id", scope.id) || scope.id.empty() || scope.id.size() > 128 ||
        !json::get_str(line.c_str(), "expectedInstance", scope.instance) || scope.instance.empty() ||
        !json::get_str(line.c_str(), "expectedPlugin", scope.plugin) || scope.plugin.empty() ||
        !json::get_str(line.c_str(), "expectedPluginVersion", scope.version) || scope.version.empty()) return false;
    return true;
}
static std::string scope_error(const GuiScope& scope, const char* error = "stale_plugin") {
    json::JsonW w; w.obj().kvb("ok", false);
    if (!scope.id.empty()) w.kv("id", scope.id);
    w.kv("instance", g_instance).kv("error", error).end(); return w.out;
}
static std::string decorate_gui_reply(const std::string& reply, const GuiScope& scope) {
    if (!scope.enabled) return reply;
    std::vector<json::ObjectField> fields;
    if (!json::scan_object(reply, fields)) return scope_error(scope);
    std::string replyId, instance;
    const bool hasId = json::get_str(reply.c_str(), "id", replyId);
    const bool hasInstance = json::get_str(reply.c_str(), "instance", instance);
    if ((hasId && replyId != scope.id) || (hasInstance && instance != g_instance)) return scope_error(scope);
    size_t end = reply.find_last_not_of(" \t\r\n");
    if (end == std::string::npos || reply[end] != '}') return scope_error(scope);
    std::string out = reply.substr(0, end);
    if (!hasId) { std::string escaped; json::escape_into(escaped, scope.id.c_str()); out += ",\"id\":\"" + escaped + "\""; }
    if (!hasInstance) { std::string escaped; json::escape_into(escaped, g_instance.c_str()); out += ",\"instance\":\"" + escaped + "\""; }
    out += '}'; return out;
}
static bool raw_string(const std::string* raw, std::string& value) {
    if (!raw) return false;
    std::string wrapped = "{\"v\":" + *raw + "}";
    return json::get_str(wrapped.c_str(), "v", value);
}
static bool raw_bool(const std::string* raw, bool& value) {
    if (!raw) return false;
    std::string wrapped = "{\"v\":" + *raw + "}";
    return json::get_bool(wrapped.c_str(), "v", value);
}
static bool raw_number(const std::string* raw) {
    if (!raw) return false;
    std::string wrapped = "{\"v\":" + *raw + "}"; double value = 0;
    return json::get_num(wrapped.c_str(), "v", value) && std::isfinite(value);
}
static bool valid_gui_scope(const std::string& line, const std::string& command, const GuiScope& scope) {
    if (!scope.enabled) return true;
    if (scope.instance != g_instance) return false;
    std::vector<json::ObjectField> fields;
    if (!json::scan_object(line, fields)) return false;
    auto required = [&](const char* name) { return json::object_value(fields, name) != nullptr; };
    if (!required("id") || !required("expectedInstance") || !required("expectedPlugin") || !required("expectedPluginVersion")) return false;
    pluginhost::Slot* owner = nullptr;
    EnterCriticalSection(&g_cs);
    if (g_plugins) {
        for (auto& candidate : g_plugins->host.slots)
            if (candidate->active && candidate->meta.id == scope.plugin && candidate->meta.versionText == scope.version) {
                owner = candidate.get(); break;
            }
    }
    bool valid = false;
    if (owner && command == "config.set") {
        auto cmdRaw = json::object_value(fields, "cmd"); std::string requestCommand;
        if (raw_string(cmdRaw, requestCommand) && requestCommand == command) {
            std::string key, plugin; bool defaults = false;
            const std::string* keyRaw = json::object_value(fields, "key");
            const std::string* valueRaw = json::object_value(fields, "value");
            const std::string* pluginRaw = json::object_value(fields, "plugin");
            const std::string* defaultsRaw = json::object_value(fields, "defaults");
            if (keyRaw && valueRaw && !pluginRaw && !defaultsRaw && fields.size() == 7 && raw_string(keyRaw, key) && raw_number(valueRaw)) {
                const std::string prefix = scope.plugin + ".";
                if (key.compare(0, prefix.size(), prefix) == 0) {
                    std::string local = key.substr(prefix.size());
                    for (const pluginhost::ConfigValue& cfg : owner->configs) if (cfg.key == local) { valid = true; break; }
                }
            } else if (!keyRaw && !valueRaw && pluginRaw && defaultsRaw && fields.size() == 7 && *defaultsRaw == "true" &&
                raw_string(pluginRaw, plugin) && plugin == scope.plugin && raw_bool(defaultsRaw, defaults)) valid = defaults;
            // A scoped config operation may contain only its operation fields and the four host fields.
            for (const json::ObjectField& f : fields) {
                if (f.name != "cmd" && f.name != "id" && f.name != "expectedInstance" &&
                    f.name != "expectedPlugin" && f.name != "expectedPluginVersion" &&
                    f.name != "key" && f.name != "value" && f.name != "plugin" && f.name != "defaults") valid = false;
            }
        }
    } else if (owner && command != "config.set") {
        auto commandOwner = g_plugins->host.commands.find(command);
        valid = commandOwner != g_plugins->host.commands.end() && commandOwner->second == owner;
    }
    LeaveCriticalSection(&g_cs);
    return valid;
}
static std::string config_set_ipc(const std::string& line) {
    json::JsonW w; w.obj().kvb("ok", false); append_ipc_id(w, line);
    const char* pluginArg = json::find_value(line.c_str(), "plugin");
    const char* defaultsArg = json::find_value(line.c_str(), "defaults");
    const char* keyArg = json::find_value(line.c_str(), "key");
    const char* valueArg = json::find_value(line.c_str(), "value");
    std::string plugin, key; double value = 0; bool defaults = false;
    bool defaultsForm = pluginArg || defaultsArg;
    if (defaultsForm) {
        if (!pluginArg || !defaultsArg || keyArg || valueArg || !json::get_str(line.c_str(), "plugin", plugin) ||
            !json::get_bool(line.c_str(), "defaults", defaults) || !defaults) {
            w.kv("error", "config_invalid").kv("message", "既定値への復帰には plugin と defaults:true を指定してください。").end(); return w.out;
        }
    } else if (!keyArg || !valueArg || !json::get_str(line.c_str(), "key", key) || !json::get_num(line.c_str(), "value", value)) {
        w.kv("error", "config_invalid").kv("message", "key と value を指定してください。").end(); return w.out;
    }

    if (!defaultsForm) {
        const config::CfgField* baseField = config::find_field(key.c_str());
        if (baseField) {
            EnterCriticalSection(&g_cs);
            bool ok = config::set_cfg(key.c_str(), value);
            double effective = config::get_cfg(*baseField);
            LeaveCriticalSection(&g_cs);
            if (!ok) w.kv("error", "config_invalid").kv("message", "設定値が正しくありません。").end();
            else {
                json::JsonW result; result.obj().kvb("ok", true); append_ipc_id(result, line);
                result.kv("key", key).kv("value", effective).kvb("startupOnly", baseField->startupOnly).end(); return result.out;
            }
            return w.out;
        }
    }

    PluginConfigSnapshot snapshot;
    if (!defaultsForm) {
        size_t dot = key.find('.'); if (dot == std::string::npos) { w.kv("error", "unknown_key").kv("message", "設定項目が見つかりません。").end(); return w.out; }
        plugin = key.substr(0, dot);
    }
    if (!plugin_config_snapshot(plugin, snapshot)) {
        w.kv("error", "unknown_plugin").kv("message", "有効な連携プラグインが見つかりません。").end(); return w.out;
    }
    pluginconfig::Change change; change.defaults = defaultsForm;
    if (!defaultsForm) {
        const std::string localKey = key.substr(plugin.size() + 1);
        size_t selected = (size_t)-1;
        for (size_t i = 0; i < snapshot.fields.size(); ++i) if (snapshot.fields[i].key == localKey) { selected = i; break; }
        if (selected == (size_t)-1) { w.kv("error", "unknown_key").kv("message", "設定項目が見つかりません。").end(); return w.out; }
        change.index = selected; change.value = value;
    }
    // Validation, the hand-edit check and the rendered bytes are shared with the GUI (pluginconfig.h).
    pluginconfig::Plan plan = pluginconfig::plan_change(snapshot.path, snapshot.fields, snapshot.values, change);
    if (!plan.ok) { w.kv("error", plan.code).kv("message", plan.message).end(); return w.out; }
    std::wstring tempPath; DWORD error = ERROR_SUCCESS;
    if (!pluginconfig::write_temp(plan, snapshot.path, tempPath, error)) {
        w.kv("error", "config_write_failed").kv("message", "設定ファイルの一時保存に失敗しました (" + std::to_string(error) + ")。").end(); return w.out;
    }
    EnterCriticalSection(&g_cs);
    bool current = g_plugins && g_plugins.get() == snapshot.manager;
    if (current) {
        current = snapshot.slot->active && snapshot.slot->meta.id == snapshot.id && snapshot.slot->generation == snapshot.generation;
    }
    const pluginconfig::Commit commit = pluginconfig::replace_planned(plan, snapshot.path, tempPath, current, error);
    if (commit != pluginconfig::Commit::ok) {
        LeaveCriticalSection(&g_cs);
        if (commit == pluginconfig::Commit::replace_failed) {
            w.kv("error", "config_write_failed").kv("message", "設定ファイルの置換に失敗しました (" + std::to_string(error) + ")。").end(); return w.out;
        }
        w.kv("error", commit == pluginconfig::Commit::plugin_changed ? "plugin_changed" : "config_changed")
         .kv("message", "保存中に対象または設定ファイルが変わりました。再取得してから操作してください。").end(); return w.out;
    }
    std::vector<size_t> changed;
    bool published = g_plugins->host.publish_config_values(*snapshot.slot, plan.values, changed);
    if (published) {
        snapshot.slot->configState = "ok"; snapshot.slot->configMessage = pluginconfig::state_message(pluginconfig::State::ok);
        g_plugins->host.notify_config_changes(*snapshot.slot, changed, SWPLUGIN_CFG_SET);
    }
    bool disabled = !snapshot.slot->active;
    double effective = defaultsForm ? 0 : plan.values[change.index];
    LeaveCriticalSection(&g_cs);
    logf("== config.set plugin=%s (%s) ==\n", plugin.c_str(), defaultsForm ? "defaults" : key.c_str()); logflush();
    json::JsonW result; result.obj().kvb("ok", published); append_ipc_id(result, line);
    if (defaultsForm) {
        result.kv("plugin", plugin).key("config").obj();
        for (size_t i = 0; i < snapshot.fields.size(); ++i) result.kv((plugin + "." + snapshot.fields[i].key).c_str(), plan.values[i]);
        result.end();
    } else result.kv("key", key).kv("value", effective).kvb("startupOnly", false);
    if (disabled) result.kv("pluginState", "disabled");
    if (!published) result.kv("error", "plugin_disabled");
    result.end(); return result.out;
}

// config.reload reads swhook.ini and every active plug-in's ini. With "plugin": only that plug-in's ini is read, and
// swhook.ini is left alone (its runtime values may differ from the file until the user saves them).
// sameRoot (config.root with the folder already in use): only the plug-in INI files are read; swhook.ini is not.
static std::string config_reload_ipc(const std::string& line, bool rootChange = false, bool sameRoot = false) {
    const bool single = json::find_value(line.c_str(), "plugin") != nullptr;
    std::string onlyPlugin;
    if (single && (!json::get_str(line.c_str(), "plugin", onlyPlugin) || onlyPlugin.empty())) {
        json::JsonW w; w.obj().kvb("ok", false); append_ipc_id(w, line);
        w.kv("error", "config_invalid").kv("message", "plugin には連携プラグインの ID を指定してください。").end(); return w.out;
    }
    std::vector<PluginReloadPlan> plans;
    EnterCriticalSection(&g_cs);
    pluginloader::Manager* manager = g_plugins.get();
    if (manager) for (auto& p : manager->host.slots) if (p->active && (!single || p->meta.id == onlyPlugin)) {
        PluginReloadPlan plan; PluginConfigSnapshot& s = plan.snapshot;
        s.manager = manager; s.slot = p.get(); s.id = p->meta.id; s.generation = p->generation;
        s.path = ConfigRootLocked() + L"\\plugins\\" + pluginloader::utf16(s.id) + L".ini";
        s.fields = manager->host.config_fields(*p); s.values = manager->host.config_values(*p);
        plans.push_back(std::move(plan));
    }
    LeaveCriticalSection(&g_cs);
    for (PluginReloadPlan& plan : plans) {
        plan.document = pluginconfig::read(plan.snapshot.path, plan.snapshot.fields);
        plan.state = pluginconfig::state_name(plan.document.state); plan.values = plan.snapshot.values;
        if (plan.document.state == pluginconfig::State::ok || plan.document.state == pluginconfig::State::missing) {
            for (size_t i = 0; i < plan.values.size(); ++i) {
                plan.values[i] = plan.snapshot.fields[i].def;
                auto it = plan.document.values.find(plan.snapshot.fields[i].key);
                if (it != plan.document.values.end()) plan.values[i] = it->second;
            }
            plan.apply = true;
        } else plan.error = plan.document.message;
    }
    EnterCriticalSection(&g_cs);
    bool sameManager = manager == g_plugins.get();
    if (single && plans.empty()) {
        LeaveCriticalSection(&g_cs);
        json::JsonW w; w.obj().kvb("ok", false); append_ipc_id(w, line);
        w.kv("error", "unknown_plugin").kv("message", "有効な連携プラグインが見つかりません。").end(); return w.out;
    }
    // A folder without swhook.ini keeps the running values (load_config_file); the reply says so for config.root.
    int keys = (single || sameRoot) ? 0 : load_relay_config(rootChange);
    const bool iniMissing = !single && !sameRoot && keys < 0;
    if (iniMissing) keys = 0;
    if (sameManager && manager) {
        for (PluginReloadPlan& plan : plans) {
            pluginhost::Slot& slot = *plan.snapshot.slot;
            if (!slot.active || slot.meta.id != plan.snapshot.id || slot.generation != plan.snapshot.generation) {
                plan.state = "disabled"; plan.error = "連携プラグインの状態が変わりました。"; plan.apply = false; continue;
            }
            slot.configState = plan.state; slot.configMessage = plan.error.empty() ? plan.document.message : plan.error;
            if (plan.apply) {
                if (!manager->host.publish_config_values(slot, plan.values, plan.changed)) {
                    plan.state = "invalid"; plan.error = "設定値を反映できません。"; plan.apply = false;
                } else {
                    bool changed = !plan.changed.empty();
                    if (changed) keys += (int)plan.changed.size();
                }
            }
        }
        for (PluginReloadPlan& plan : plans) if (plan.apply && plan.snapshot.slot->active)
            manager->host.notify_config_changes(*plan.snapshot.slot, plan.changed, SWPLUGIN_CFG_RELOAD);
        for (PluginReloadPlan& plan : plans) if (plan.document.state == pluginconfig::State::invalid || plan.document.state == pluginconfig::State::io_error)
            if (manager->host.logger) manager->host.logger(SWPLUGIN_LOG_WARNING, ("PLUGIN " + plan.snapshot.id + ": " + plan.document.message).c_str());
    }
    json::JsonW w; w.obj().kvb("ok", !iniMissing || rootChange); append_ipc_id(w, line); w.kv("keys", keys);
    if (iniMissing && !rootChange) w.kv("error", "swhook.ini not found");
    if (rootChange) {
        // The GUI checks configDir against its own folder, and instance against the status it polled.
        w.kv("instance", g_instance).kv("configDir", pluginloader::utf8(ConfigRootLocked()))
         .kv("swhookIni", sameRoot ? "unchanged" : iniMissing ? "missing" : "loaded").kvb("startupApplied", false);
    }
    w.key("pluginResults").arr();
    for (const PluginReloadPlan& plan : plans) {
        bool changed = !plan.changed.empty();
        w.obj().kv("id", plan.snapshot.id).kv("state", plan.state).kvb("changed", changed);
        if (!plan.error.empty()) w.kv("error", plan.error);
        else if (!plan.document.message.empty() && plan.state != "ok" && plan.state != "missing") w.kv("error", plan.document.message);
        w.end();
    }
    w.end();
    if (manager && sameManager) manager->host.write_config(w);
    else { w.key("config").obj(); for (const config::CfgField& f : config::kCfgFields) w.kv(f.name, config::get_cfg(f)); w.end(); }
    w.end(); LeaveCriticalSection(&g_cs); return w.out;
}

// config.root {"dir": "<folder>"}: from now on swhook.ini and plugins\<id>.ini are read from and saved to this folder.
// The GUI sends its own folder once per server connection. A folder that is not an existing absolute directory is
// refused and the current folder stays. Accepted, the folder is read as config.reload does, except that swhook.ini's
// startup-only keys keep their running values (they apply at the next start). Caller holds g_configTransactionMutex.
static std::string config_root_ipc(const std::string& line) {
    std::string dir;
    std::wstring full;
    if (json::get_str(line.c_str(), "dir", dir) && !dir.empty() && dir.size() <= 1024) {
        const std::wstring wide = pluginloader::utf16(dir);
        const bool drivePath = wide.size() >= 3 && wide[1] == L':' && (wide[2] == L'\\' || wide[2] == L'/') &&
            ((wide[0] >= L'A' && wide[0] <= L'Z') || (wide[0] >= L'a' && wide[0] <= L'z'));
        const bool uncPath = wide.size() >= 3 && wide[0] == L'\\' && wide[1] == L'\\';
        if (drivePath || uncPath) {
            DWORD n = GetFullPathNameW(wide.c_str(), 0, nullptr, nullptr);
            if (n) {
                full.assign(n, L'\0');
                DWORD got = GetFullPathNameW(wide.c_str(), n, &full[0], nullptr);
                if (got && got < n) full.resize(got); else full.clear();
            }
        }
        if (full.size() > 3 && full.back() == L'\\') full.pop_back();
        const DWORD attr = full.empty() ? INVALID_FILE_ATTRIBUTES : GetFileAttributesW(full.c_str());
        if (attr == INVALID_FILE_ATTRIBUTES || !(attr & FILE_ATTRIBUTE_DIRECTORY)) full.clear();
    }
    if (full.empty()) {
        EnterCriticalSection(&g_cs); const std::string current = pluginloader::utf8(ConfigRootLocked()); LeaveCriticalSection(&g_cs);
        json::JsonW w; w.obj().kvb("ok", false);
        w.kv("error", "config_root_invalid").kv("message", "設定フォルダーは、存在する絶対パスのフォルダーにしてください。")
         .kv("configDir", current).kv("instance", g_instance).end();
        return w.out;
    }
    // The same folder again (a GUI reconnecting or reopened): swhook.ini is not re-read, so body values applied but not
    // yet saved (config.set without config.save) stay. The plug-in INI files are read again: a GUI closed before its
    // unconfirmed save was re-read leaves the file ahead of the running values, and plug-in values are always saved,
    // so re-reading them loses nothing. A different folder reads everything.
    EnterCriticalSection(&g_cs);
    if (_wcsicmp(ConfigRootLocked().c_str(), full.c_str()) == 0) {
        LeaveCriticalSection(&g_cs);
        return config_reload_ipc(line, true, true);
    }
    g_configRoot = full; LeaveCriticalSection(&g_cs);
    logf("== config.root -> %s ==\n", pluginloader::utf8(full).c_str()); logflush();
    return config_reload_ipc(line, true);
}

static void* swap_slot(int index, void* repl);   // defined with the install code below

// ---- unload (development aid) ----
// Restores the vtable, waits for in-flight hook calls to drain, tears down IPC and files, then
// unmaps the DLL from a thread of its own so the next `swctl inject` loads fresh code without a
// server restart. Ordering matters: nothing that could still be running (game threads inside the
// hooks, IPC threads) may exist when FreeLibraryAndExitThread runs. The residual risk — a game
// thread that read the old slot value and got descheduled for longer than the grace period — is
// accepted for a development tool; players are not disconnected by this.
static DWORD WINAPI UnloadThread(LPVOID) {
    Sleep(50);                                              // let the "ok" reply leave the socket
    EnterCriticalSection(&g_cs);
    appearance::close(g_r18.appearances);
    LeaveCriticalSection(&g_cs);
    ULONGLONG closeStart = GetTickCount64();
    uint32_t pendingAppearance = 0;
    do {
        EnterCriticalSection(&g_cs);
        pendingAppearance = appearance::pair_count(g_r18.appearances, true) + appearance::outstanding_count(g_r18.appearances);
        LeaveCriticalSection(&g_cs);
        if (!pendingAppearance || GetTickCount64() - closeStart >= 5000) break;
        Sleep(10);
    } while (true);
    if (pendingAppearance) {
        EnterCriticalSection(&g_cs);
        logf("== unload: appearance restore pending=%u after 5s ==\n", pendingAppearance); logflush();
        LeaveCriticalSection(&g_cs);
    }
    if (g_hooked && g_vtable) {
        swap_slot(kVT_SendMessageToUser, (void*)g_origSend);
        swap_slot(kVT_ReceiveMessagesOnChannel, (void*)g_origRecv);
        g_hooked = false;
    }
    ULONGLONG t0 = GetTickCount64();
    while (g_inflight > 0 && GetTickCount64() - t0 < 5000) Sleep(5);
    Sleep(500);                                             // grace for a thread already past the slot read
    g_stopping = true;
    bool ipcClean = ipc::stop(3000);
    bool workerDone = !g_workerThread || WaitForSingleObject(g_workerThread, 3000) == WAIT_OBJECT_0;
    if (g_workerThread) { CloseHandle(g_workerThread); g_workerThread = nullptr; }
    EnterCriticalSection(&g_cs);
    bool safeToUnload = ipcClean && workerDone && g_inflight == 0;
    if (safeToUnload && g_plugins) g_plugins->shutdown();   // reverse initialization order; still under g_cs
    logf("== unload: hooks restored, inflight=%ld, ipc %s, worker %s ==\n", g_inflight,
         ipcClean ? "stopped" : "TIMEOUT (leaking DLL)", workerDone ? "exited" : "STUCK (leaking DLL)");
    logflush();
    if (g_cap) { fclose(g_cap); g_cap = nullptr; }
    if (g_wf)  { fclose(g_wf);  g_wf  = nullptr; }
    if (g_log) { fclose(g_log); g_log = nullptr; }
    LeaveCriticalSection(&g_cs);
    if (g_instMutex) { CloseHandle(g_instMutex); g_instMutex = nullptr; }
    if (!safeToUnload) return 0;   // a thread may still run our code: keep the host and plug-in DLLs mapped
    if (g_plugins) { g_plugins->unload(); g_plugins.reset(); }  // FreeLibrary outside g_cs, reverse initialization order
    DeleteCriticalSection(&g_cs);
    FreeLibraryAndExitThread(g_hmod, 0);
}

static std::string ipc_handle(const std::string& line) {
    GuiScope scope;
    if (!read_gui_scope(line, scope)) return scope_error(scope);
    std::string cmd;
    if (!json::get_str(line.c_str(), "cmd", cmd)) {
        if (scope.enabled) return scope_error(scope);
        json::JsonW missing; missing.obj().kvb("ok", false).kv("error", "missing cmd").end(); return missing.out;
    }
    if (scope.enabled && !valid_gui_scope(line, cmd, scope)) return scope_error(scope);
    if (cmd == "config.set") {
        std::lock_guard<std::mutex> transaction(g_configTransactionMutex);
        return decorate_gui_reply(config_set_ipc(line), scope);
    }
    if (cmd == "config.reload") {
        std::lock_guard<std::mutex> transaction(g_configTransactionMutex);
        return decorate_gui_reply(config_reload_ipc(line), scope);
    }
    if (cmd == "config.root") {
        std::lock_guard<std::mutex> transaction(g_configTransactionMutex);
        return decorate_gui_reply(config_root_ipc(line), scope);
    }
    json::JsonW w; w.obj();
    std::string id; if (json::get_str(line.c_str(), "id", id)) w.kv("id", id);   // echoed for clients that pipeline

    EnterCriticalSection(&g_cs);
    if (cmd == "ping" || cmd == "version") {
        w.kvb("ok", true).kv("version", SWHOOK_VERSION).kv("protocol", SWHOOK_IPC_PROTOCOL)
         .kv("pid", (unsigned)GetCurrentProcessId()).kvb("hooked", g_hooked);
    } else if (cmd == "status") {
        w.kvb("ok", true); write_status(w); write_config(w);
    } else if (cmd == "stats.get") {
        w.kvb("ok", true); write_status(w); write_peers(w);
    } else if (cmd == "peers.get") {
        w.kvb("ok", true).kv("nowMs", GetTickCount64()); write_peers(w);
    } else if (cmd == "vehicles.get") {
        w.kvb("ok", true).kv("nowMs", GetTickCount64()); write_vehicles(w);
    } else if (cmd == "relay.set") {
        bool en;
        if (!json::get_bool(line.c_str(), "enabled", en)) { w.kvb("ok", false).kv("error", "missing enabled"); }
        else {
            g_relay = en; logf("== RELAY %s (ipc) ==\n", en ? "ON" : "OFF");
            logflush();
            w.kvb("ok", true).kvb("relay", g_relay);
        }
    } else if (cmd == "capture.start") {
        open_cap(); g_capturing = g_cap != nullptr;
        w.kvb("ok", g_capturing).kv("captureFile", g_capPath);
    } else if (cmd == "capture.stop") {
        g_capturing = false; close_cap();
        w.kvb("ok", true);
    } else if (cmd == "capture.mark") {
        uint64_t m = write_marker();
        w.kvb("ok", m != 0).kv("mark", m);
        if (!m) w.kv("error", "not capturing");
    } else if (cmd == "config.get") {
        w.kvb("ok", true).kv("instance", g_instance); write_config(w); write_config_fields(w);
    } else if (g_plugins && g_plugins->host.has_command(cmd)) {
        std::string reply = g_plugins->host.ipc(line.c_str());
        LeaveCriticalSection(&g_cs); return decorate_gui_reply(reply, scope);
    } else if (cmd == "debug.hold" || cmd == "debug.release") {
        uint64_t sid = 0; double ms = 5000;
        if (!json::get_u64(line.c_str(), "peer", sid) || !sid) { w.kvb("ok", false).kv("error", "missing peer"); }
        else if (cmd == "debug.release") {
            auto it = g_hold.find(sid);
            if (it == g_hold.end()) w.kvb("ok", false).kv("error", "no hold on that peer");
            else { w.kvb("ok", true).kv("peer", sid).kv("dropped", it->second.msgs); hold_end(it, "released early"); }
        } else {
            json::get_num(line.c_str(), "ms", ms);
            if (ms < 0) ms = 0; if (ms > 60000) ms = 60000;
            uint64_t now = GetTickCount64();
            bool fresh = !g_hold.count(sid);
            Hold& h = g_hold[sid];
            h.untilMs = now + (uint64_t)ms;
            if (fresh) h.startMs = now;
            logf("== debug.hold: peer=%llu for %.0f ms (%s, sends are dropped) ==\n", (unsigned long long)sid, ms, fresh ? "new" : "extended"); logflush();
            w.kvb("ok", true).kv("peer", sid).kv("ms", ms).kvb("extended", !fresh);
        }
    } else if (cmd == "say") {   // chat line to one peer (`peer`) or every connected peer (no `peer`), from "[SW_MultiSync]"
        std::string text; uint64_t peer = 0;
        json::get_str(line.c_str(), "text", text); json::get_u64(line.c_str(), "peer", peer);
        if (text.empty() || text.size() > 200) w.kvb("ok", false).kv("error", "text must be 1..200 bytes");
        else {
            int n = 0;
            EnterCriticalSection(&g_cs);
            for (auto& [psid, pp] : stats::g_peers)
                if ((peer == 0 && pp.connected) || psid == peer) { auto& q = g_say[psid]; if (q.size() < 8) { q.push_back(text); n++; } }
            logf("== say queued (ipc): peers=%d \"%s\" ==\n", n, text.c_str()); logflush();
            LeaveCriticalSection(&g_cs);
            w.kvb("ok", n > 0).kv("queued", n);
        }
    } else if (cmd == "debug.nudge") {
        // kind: "tp" (0x5E fast-travel to x,y,z — default: the player's last pose — + bare 0x09),
        //       "tile" (0x45 load handshake for the tile at x,z — default: the player's own tile),
        //       "unload" (0x46 tile unload for the same tile; the server does NOT know, so nothing reloads it),
        //       "reload" (0x46 now, then 0x45 for the same tile kReloadGapMs later — the forced tile reload probe),
        //       "raw" (hex = records back to back, count = how many recordCount must grow by)
        uint64_t sid = 0; std::string kind = "tp", hex; double x = 0, y = 0, z = 0, cnt = 1;
        json::get_str(line.c_str(), "kind", kind);
        if (!json::get_u64(line.c_str(), "peer", sid) || !sid) { w.kvb("ok", false).kv("error", "missing peer"); }
        else {
            auto sp = stats::g_peers.find(sid);
            bool havePose = sp != stats::g_peers.end() && sp->second.posMs;
            if (havePose) { x = sp->second.px; y = sp->second.py; z = sp->second.pz; }
            bool hx = json::get_num(line.c_str(), "x", x), hy = json::get_num(line.c_str(), "y", y), hz = json::get_num(line.c_str(), "z", z);
            Nudge nd; nd.kind = kind; std::string err;
            auto put32 = [&](uint32_t v) { nd.recs.insert(nd.recs.end(), reinterpret_cast<uint8_t*>(&v), reinterpret_cast<uint8_t*>(&v) + 4); };
            auto putf64 = [&](double v) { nd.recs.insert(nd.recs.end(), reinterpret_cast<uint8_t*>(&v), reinterpret_cast<uint8_t*>(&v) + 8); };
            if (kind == "tp") {
                if (!havePose && !(hx && hy && hz)) err = "no pose known for peer; pass x,y,z";
                else { put32(0x5E); putf64(x); putf64(y); putf64(z); nd.recs.push_back(1); put32(0x09); nd.count = 2; }
            } else if (kind == "tile" || kind == "unload" || kind == "reload") {
                if (!havePose && !(hx && hz)) err = "no pose known for peer; pass x,z";
                else {
                    int32_t tx = tile_of(x), tz = tile_of(z);
                    if (json::get_num(line.c_str(), "tileX", x)) tx = (int32_t)x;
                    if (json::get_num(line.c_str(), "tileZ", z)) tz = (int32_t)z;
                    if (kind == "tile") put_tile_load(nd.recs, tx, tz);
                    else                put_tile_unload(nd.recs, tx, tz);
                    if (kind == "reload") { put_tile_load(nd.follow, tx, tz); nd.followCount = 1; }
                    if (kind != "unload") tiles::on_inject(sid, tx, tz, GetTickCount64());
                    nd.count = 1;
                }
            } else if (kind == "raw") {
                json::get_num(line.c_str(), "count", cnt);
                if (!json::get_str(line.c_str(), "hex", hex) || hex.size() < 8 || hex.size() % 2) err = "need hex (even length, >= 4 bytes) and count";
                else {
                    for (size_t i = 0; i + 1 < hex.size(); i += 2) {
                        unsigned v = 0; if (sscanf_s(hex.c_str() + i, "%2x", &v) != 1) { err = "bad hex"; break; }
                        nd.recs.push_back((uint8_t)v);
                    }
                    nd.count = (int)cnt;
                    // gate: the appended bytes must walk as `count` records with the server-side rules
                    if (err.empty()) {
                        int off = 0, n = 0;
                        while (off < (int)nd.recs.size()) { int L = rec::decode_len(nd.recs.data(), (int)nd.recs.size(), off); if (L <= 0) break; off += L; n++; }
                        if (off != (int)nd.recs.size()) err = "hex does not walk with the record rules";
                        else if (n != nd.count) err = "count mismatch: walked " + std::to_string(n) + " records";
                    }
                }
            } else err = "unknown kind (tp|tile|unload|reload|raw)";
            if (!err.empty()) w.kvb("ok", false).kv("error", err);
            else {
                g_nudge[sid] = nd;
                logf("== debug.nudge queued: peer=%llu kind=%s pos=(%.1f,%.1f,%.1f) %d records ==\n", (unsigned long long)sid, kind.c_str(), x, y, z, nd.count); logflush();
                w.kvb("ok", true).kv("peer", sid).kv("kind", kind).kv("records", nd.count).kv("bytes", (unsigned)nd.recs.size());
                if (kind == "tp") w.key("pos").arr().num(x).num(y).num(z).end();
            }
        }
    } else if (cmd == "debug.t18" || cmd == "debug.t18.clear") {
        uint64_t sid = 0; double veh = 0, val = 0, cnt = 1, ms = 30000; std::string kind;
        if (!json::get_u64(line.c_str(), "peer", sid) || !sid) { w.kvb("ok", false).kv("error", "missing peer"); }
        else if (cmd == "debug.t18.clear") { g_t18dense.erase(sid); w.kvb("ok", true).kvb("armed", g_t18dbg.erase(sid) > 0); }
        else {
            json::get_str(line.c_str(), "kind", kind); json::get_num(line.c_str(), "vehicle", veh);
            json::get_num(line.c_str(), "value", val); json::get_num(line.c_str(), "count", cnt); json::get_num(line.c_str(), "ms", ms);
            double pace = 0; json::get_num(line.c_str(), "pace", pace);
            uint64_t srcPeer = 0; json::get_u64(line.c_str(), "src", srcPeer);
            double snap = 0; json::get_num(line.c_str(), "snap", snap);
            std::string err;
            if (kind != "dup" && kind != "pos" && kind != "gap" && kind != "flag" && kind != "dense" && kind != "dense8") err = "kind must be dup|pos|gap|flag|dense|dense8";
            else if (veh < 1) err = "missing vehicle id";
            else if (kind == "gap" && (val < 1 || val > 65535)) err = "gap value must be 1..65535";
            else if ((kind == "dense" || kind == "dense8") && (pace < 0 || pace > 720)) err = "pace (ticks between added entries) must be 0..720";
            else if ((kind == "dense" || kind == "dense8") && (val < 1 || val > 720)) err = "dense value (X of the added entries) must be 1..720";
            else if (kind == "flag" && val != 0 && val != 1) err = "flag value must be 0 or 1";
            else if (kind == "pos" && (val < -100 || val > 100)) err = "pos value (metres) must be within +-100";
            if (!err.empty()) w.kvb("ok", false).kv("error", err);
            else {
                int cmax = (kind == "dense" || kind == "dense8") ? 3000 : 30;               // dense counts frames touched (~12/s at 5 ticks)
                if (cnt < 1) cnt = 1; if (cnt > cmax) cnt = cmax; if (ms < 1000) ms = 1000; if (ms > 120000) ms = 120000;
                T18Dbg d; d.vid = (uint32_t)veh; d.kind = kind; d.value = val; d.remaining = (int)cnt; d.untilMs = GetTickCount64() + (uint64_t)ms;
                d.pace = (int)pace; d.src = srcPeer; d.snap = (kind == "dense8" && snap > 0) ? (snap > 3 ? 3 : (int)snap) : 0;
                // Re-arming the same dense run (same vehicle, dense kind) keeps the learned samples, so a change of X
                // (e.g. ramping X back up before stopping) does not interrupt the added entries.
                auto prev = g_t18dbg.find(sid);
                bool keep = prev != g_t18dbg.end() && prev->second.vid == d.vid && prev->second.kind == kind && prev->second.src == d.src && (kind == "dense" || kind == "dense8");
                if (keep) { d.appended = prev->second.appended; d.rewritten = prev->second.rewritten; d.skipped = prev->second.skipped; }
                g_t18dbg[sid] = d; if (!keep) g_t18dense.erase(sid);
                logf("== debug.t18 armed: peer=%llu veh=%u kind=%s value=%g pace=%d src=%llu count=%d for %.0f ms%s (edits the msgType 18 stream to that peer) ==\n",
                     (unsigned long long)sid, d.vid, kind.c_str(), val, d.pace, (unsigned long long)d.src, d.remaining, ms, keep ? " (samples kept)" : ""); logflush();
                w.kvb("ok", true).kv("peer", sid).kv("vehicle", d.vid).kv("kind", kind).kv("value", val).kv("count", d.remaining).kv("ms", ms);
            }
        }
    } else if (cmd == "unload") {
        HANDLE t = CreateThread(nullptr, 0, UnloadThread, nullptr, 0, nullptr);
        if (t) { CloseHandle(t); w.kvb("ok", true).kvb("hooked", g_hooked); logf("== unload requested (ipc) ==\n"); logflush(); }
        else w.kvb("ok", false).kv("error", "CreateThread failed");
    } else if (cmd == "config.save") {
        // The startup-only lines of the file are kept as they are: they apply at the next start (config.h).
        const std::string ini = pluginloader::utf8(ConfigRootLocked() + L"\\swhook.ini");
        bool ok = config::save_config_file(ini, true);
        logf("== config.save -> %s: %s ==\n", ini.c_str(), ok ? "ok" : "FAILED"); logflush();
        w.kvb("ok", ok).kv("path", ini);
        if (!ok) w.kv("error", "write failed");
    } else {
        w.kvb("ok", false).kv("error", "unknown cmd: " + cmd);
    }
    LeaveCriticalSection(&g_cs);
    w.end();
    return decorate_gui_reply(w.out, scope);
}

static void* swap_slot(int index, void* repl) {
    void** slot = &g_vtable[index];
    void* orig = *slot;
    DWORD old;
    if (!VirtualProtect(slot, sizeof(void*), PAGE_READWRITE, &old)) return nullptr;
    *slot = repl;
    VirtualProtect(slot, sizeof(void*), old, &old);
    return orig;
}

static void fail(const char* why) {
    EnterCriticalSection(&g_cs);
    g_hookError = why;
    logf("%s\n", why); logflush();
    LeaveCriticalSection(&g_cs);
}

static DWORD WINAPI Worker(LPVOID) {
    // Double-injection guard: a per-process named mutex. Re-injecting the SAME dll is already a
    // LoadLibrary no-op (DllMain not re-run), but injecting a differently-named/pathed COPY would
    // run DllMain again and re-hook — the 2nd swap_slot would set g_origSend = &Hooked_Send, causing
    // infinite recursion. If the mutex already exists in this process, another instance hooked first
    // — bail out before touching anything (no CS, no files, no vtable swap).
    char mname[64];
    _snprintf_s(mname, _TRUNCATE, "swhook_installed_%lu", GetCurrentProcessId());
    HANDLE mtx = CreateMutexA(nullptr, FALSE, mname);   // held for the DLL's lifetime; closed on unload
    if (mtx && GetLastError() == ERROR_ALREADY_EXISTS) { if (mtx) CloseHandle(mtx); return 0; }
    g_instMutex = mtx;

    InitializeCriticalSection(&g_cs);
    g_startMs = GetTickCount64();
    g_instance = new_instance_id();

    SYSTEMTIME st; GetLocalTime(&st);
    char* stamp = g_stamp;
    _snprintf_s(g_stamp, _TRUNCATE, "%04d%02d%02d_%02d%02d%02d",
                st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);
    char p[kPathMax], suffix[MAX_PATH];
    u8path::mkdir(BasePath(p, kPathMax, "captures"));

    // Host process: server64.exe (dedicated) or the game client stormworks64.exe (listen server).
    // The client has no GameServer API, so the interface comes from the user-side FindOrCreate.
    {
        char exe[MAX_PATH] = {0};
        GetModuleFileNameA(nullptr, exe, MAX_PATH);
        const char* base = strrchr(exe, '\\'); base = base ? base + 1 : exe;
        if (_stricmp(base, "stormworks64.exe") == 0) { g_client = true; g_hostKind = "client"; }
    }

    // Config first: it decides the startup mode (auto-relay / capture on-off / ipc port / log).
    // The .log opens lazily inside logf() once cfg.log is known.
    EnterCriticalSection(&g_cs);
    load_relay_config();
    g_relay     = config::g_cfg.relay   != 0;      // auto-enable relay if configured
    g_capturing = config::g_cfg.capture != 0;      // auto-start capture unless disabled
    if (g_capturing) {
        _snprintf_s(suffix, _TRUNCATE, "captures\\session_%s.swcap", stamp);
        g_cap = u8path::fopen(BasePath(g_capPath, kPathMax, suffix), "wb");
        if (g_cap) fwrite("SWCAP\x02", 1, 6, g_cap); else g_capPath[0] = 0;
    }
    logf("== startup: host=%s relay=%s capture=%s ==\n", g_hostKind,
         g_relay ? "ON" : "OFF", g_capturing ? "ON" : "OFF");
    LeaveCriticalSection(&g_cs);

    // Enumerate and initialize plug-ins after config/log are ready and before IPC starts. All plug-in
    // callbacks are serialized with game hooks under g_cs; LoadLibrary itself stays out of DllMain.
    {
        EnterCriticalSection(&g_cs);
        g_plugins.reset(new pluginloader::Manager(g_r18, plugin_log));
        g_plugins->load(BaseDirW(), config::g_cfg.pluginsEnabled != 0);
        logf("== plugins: %s, loaded=%zu, failed=%zu ==\n", config::g_cfg.pluginsEnabled ? "enabled" : "disabled", g_plugins->modules.size(), g_plugins->failed.size());
        logflush();
        LeaveCriticalSection(&g_cs);
    }

    // Control plane up BEFORE the (possibly long) wait for Steam, so a GUI can already see status.
    int ie = ipc::start(config::g_cfg.ipcPort, ipc_handle);
    if (ie) logf("== ipc: FAILED to listen on 127.0.0.1:%d (wsa error %d) ==\n", config::g_cfg.ipcPort, ie);
    else    logf("== ipc: listening on 127.0.0.1:%d ==\n", config::g_cfg.ipcPort);
    logflush();

    HMODULE api = nullptr;
    for (int i = 0; i < 600 && !api && !g_stopping; ++i) { api = GetModuleHandleA("steam_api64.dll"); if (!api) Sleep(100); }
    if (g_stopping) return 0;
    if (!api) { fail("steam_api64.dll never loaded"); return 0; }

    auto GetHUser = reinterpret_cast<HSteamUser(*)()>(
        GetProcAddress(api, g_client ? "SteamAPI_GetHSteamUser" : "SteamGameServer_GetHSteamUser"));
    auto FindOrCreate = reinterpret_cast<void*(*)(HSteamUser, const char*)>(
        GetProcAddress(api, g_client ? "SteamInternal_FindOrCreateUserInterface"
                                      : "SteamInternal_FindOrCreateGameServerInterface"));
    if (!GetHUser || !FindOrCreate) { fail("missing steam_api exports"); return 0; }

    void* iface = nullptr;
    for (int i = 0; i < 1200 && !iface && !g_stopping; ++i) {
        HSteamUser h = GetHUser();
        if (h) iface = FindOrCreate(h, "SteamNetworkingMessages002");
        if (!iface) Sleep(100);
    }
    if (g_stopping) return 0;
    if (!iface) { fail("no SteamNetworkingMessages002"); return 0; }

    g_vtable = *reinterpret_cast<void***>(iface);
    logf("interface=%p vtable=%p\n", iface, (void*)g_vtable);
    g_origSend = reinterpret_cast<SendMessageToUser_t>(
        swap_slot(kVT_SendMessageToUser, (void*)&Hooked_Send));
    g_origRecv = reinterpret_cast<ReceiveMessagesOnChannel_t>(
        swap_slot(kVT_ReceiveMessagesOnChannel, (void*)&Hooked_Recv));
    if (!g_origSend || !g_origRecv) { fail("vtable swap failed (VirtualProtect)"); return 0; }
    g_hooked = true;
    logf("hooks installed: send orig=%p recv orig=%p\n", (void*)g_origSend, (void*)g_origRecv);
    logflush();
    return 0;
}

BOOL WINAPI DllMain(HINSTANCE h, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        g_hmod = h;                       // remember our own module for BaseDir()
        DisableThreadLibraryCalls(h);
        g_workerThread = CreateThread(nullptr, 0, Worker, nullptr, 0, nullptr);
    }
    return TRUE;
}
