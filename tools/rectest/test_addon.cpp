// test_addon — WebMap 連携プラグインを共有ホストで動かすオフライン再生。
//
//   1. read the capture three times: count the usable (X in 1..720) msgType 18 entries sent per peer; collect the
//      heavy-body poses of the NEAR peer (the one with the most entries at X <= 5); replay.
//   2. synthesise the addon: for every vehicle of the near peer, a sample every 3 world ticks (tc = world - K), taken
//      from the near peer's own poses (linear interpolation). Batches are delivered at tc + K + delay (delay 0 mostly, 1..3
//      sometimes; fl = 1 when delayed; arrivals never reordered). Batches go through the host IPC dispatcher.
//   3. replay the capture's sent frames in order. Before a frame, the batches that have arrived are delivered (nowTick =
//      arrival). The NEAR peer's frames are shown to neither relay18 nor addon::on_t18 (nobody near). Far peers:
//      the host game-pose callback + relay18::on_ch2 for ch2 msgType 18, relay18::apply_type8 for type-8.
//
// Checks: K found and equal to the injected K; trusted; entries added from addon-fed sources; walk / prefix / rewrite
// violations of the edited frames (must be 0). Position error of the added entries against the near peer's poses (a
// measure of the extrapolation, not of the matching: the addon is built from those same poses, so matching agrees by
// construction; see docs/progress/webmap-vpos.md section 6).
//
// Usage: test_addon <file.swcap> [--K n] [--fl1] [--corrupt] [--off-at T] [--stop-at T] [--badquat] [--other0]
//   --stop-at T: the Bridge stops: batches arriving at world tick >= T are not delivered. Once the addon poses are older than
//                kAddonStaleTicks no entry may come from a history that still holds them, and the runs must end
//   --badquat  : every vehicle id divisible by 7 is sent with a zero quaternion (a failed read): refused, never fed
// Every mode: no run may stay on with an empty history (it would rewrite the native X to gap with nothing between).
//   --other0   : keep addonOther = 0 (the default): no kind list is sent, so every vehicle is Other and nothing may be fed
//   --off-at T : the test turns every enabled vehicle kind off immediately before that batch is processed
//                from a history that still holds addon poses (relay18 drop_addon), and some history must have been dropped
//   --fl1     : every batch fl = 1 (no arrival estimate: K must come from the matching alone)
//   --corrupt : the synthetic addon positions are moved 20 m in x: the feed is used once K is known (the old vpos rule),
//               then the matching must refuse it (vehicles go bad, the whole feed is refused, and nothing built from an
//               addon pose is added after the refusal)
// Build: cl /std:c++17 /O2 /EHsc /utf-8 /D_CRT_SECURE_NO_WARNINGS /Fe:build\test_addon.exe /Fo:build\ tools\rectest\test_addon.cpp
// Exit code: 0 = all checks pass, 2 = a check fails (printed), 1 = usage / I/O error.
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <cstdio>
#include <cstdint>
#include <cstring>
#include <cstdlib>
#include <cmath>
#include <string>
#include <vector>
#include <map>
#include <set>
#include <deque>
#include <algorithm>
#include "../../src/hook/pluginhost.h"
#include "../../src/hook/relay18.h"

extern "C" SwResult SWPLUGIN_CALL swplugin_init(const SwHostApi*, SwPluginApi*);

namespace {

int g_fail = 0;
void fail(const char* what) { g_fail++; printf("  FAIL: %s\n", what); }
// --dump FILE: one line per delivered batch (its reply) and per edited frame (FNV-1a 64 of every output byte), so a
// refactor can be checked for byte-identical output against a baseline taken before it.
static FILE* g_dump = nullptr;
static FILE* g_raw = nullptr;
static uint64_t fnv64(const uint8_t* p, size_t n) { uint64_t h = 1469598103934665603ull; for (size_t i = 0; i < n; i++) { h ^= p[i]; h *= 1099511628211ull; } return h; }
static void write_raw(uint64_t seq, uint64_t sid, int32_t ch, uint32_t tick, const uint8_t* bytes, uint32_t length) {
    if (!g_raw) return;
    fwrite(&seq, sizeof seq, 1, g_raw); fwrite(&sid, sizeof sid, 1, g_raw); fwrite(&ch, sizeof ch, 1, g_raw);
    fwrite(&tick, sizeof tick, 1, g_raw); fwrite(&length, sizeof length, 1, g_raw);
    if (length) fwrite(bytes, 1, length, g_raw);
}

struct Event { uint8_t dir = 0; uint64_t seq = 0, sid = 0; int32_t ch = 0; uint32_t orig = 0, stored = 0; std::vector<uint8_t> buf; };
bool read_event(FILE* f, Event& e) {
    uint64_t tms; int32_t flags;
    if (fread(&e.dir, 1, 1, f) != 1) return false;
    if (fread(&e.seq, 8, 1, f) != 1 || fread(&tms, 8, 1, f) != 1 || fread(&e.sid, 8, 1, f) != 1 || fread(&e.ch, 4, 1, f) != 1 ||
        fread(&flags, 4, 1, f) != 1 || fread(&e.orig, 4, 1, f) != 1 || fread(&e.stored, 4, 1, f) != 1) return false;
    e.buf.resize(e.stored);
    if (e.stored && fread(e.buf.data(), 1, e.stored, f) != e.stored) return false;
    return true;
}
// Sent, complete, fully stored frame: the tick and the kind (1 = ch2 msgType 18, 2 = type-8). 0 = other.
int frame_kind(const Event& e) {
    if (e.dir != 0 || e.stored != e.orig || e.stored < 28) return 0;
    const uint8_t* b = e.buf.data(); int s = (int)e.stored;
    if (rec::U32(b, s, 0) != 0 || rec::U32(b, s, 4) != e.stored - 8) return 0;
    if (e.ch == 2 && e.stored - 8 >= 24 && rec::U32(b, s, 12) == 18) return 1;
    if (e.ch == 0 && e.stored - 8 >= 20 && rec::U32(b, s, 12) == 8) return 2;
    return 0;
}

struct NatRec { uint32_t tick; double pos[3]; float rot[4]; };

// Heavy-body pose of a native entry of `body` (the msgType 18 body after the 8-byte transport header).
void heavy_pose(const uint8_t* body, const rec::Entry18& e, double pos[3], float rot[4]) {
    int o = rec::t18_body_off(e, e.heavy);
    memcpy(rot, body + o, 16); memcpy(pos, body + o + 16, 24);
}

// Linear interpolation of a vehicle's native poses at world tick W (quaternion: normalised lerp, sign-aligned).
bool interp_nat(const std::vector<NatRec>& v, uint32_t W, double pos[3], float rot[4]) {
    auto hi = std::lower_bound(v.begin(), v.end(), W, [](const NatRec& r, uint32_t t) { return r.tick < t; });
    if (hi == v.end()) return false;
    if (hi->tick == W) { memcpy(pos, hi->pos, 24); memcpy(rot, hi->rot, 16); return true; }
    if (hi == v.begin()) return false;
    const NatRec& lo = *(hi - 1);
    uint32_t gap = hi->tick - lo.tick;
    if (gap == 0 || gap > 10) return false;
    double f = (double)(W - lo.tick) / gap;
    for (int c = 0; c < 3; c++) pos[c] = lo.pos[c] + (hi->pos[c] - lo.pos[c]) * f;
    double dot = 0; for (int c = 0; c < 4; c++) dot += lo.rot[c] * hi->rot[c];
    double sg = dot < 0 ? -1.0 : 1.0, q[4], n2 = 0;
    for (int c = 0; c < 4; c++) { q[c] = lo.rot[c] + (sg * hi->rot[c] - lo.rot[c]) * f; n2 += q[c] * q[c]; }
    double n = std::sqrt(n2); if (n < 1e-9) return false;
    for (int c = 0; c < 4; c++) rot[c] = (float)(q[c] / n);
    return true;
}

relay18::Params base_params() {   // as the DLL's r18_params() with the Cfg defaults
    relay18::Params p; p.enabled = true; p.gap = 5; p.budgetWindow = 60; p.capKbpsPerPeer = 2000;
    return p;
}

struct Batch { uint32_t tc; uint32_t arrival; bool fl; };

double number(const std::string& line, const char* key, double fallback = 0) {
    double v; return json::get_num(line.c_str(), key, v) ? v : fallback;
}
bool boolean(const std::string& line, const char* key) {
    bool v = false; json::get_bool(line.c_str(), key, v); return v;
}
std::string string_value(const std::string& line, const char* key) {
    std::string v; json::get_str(line.c_str(), key, v); return v;
}
std::string plugin_status_data(pluginhost::Host& host, const char* id) {
    for (auto& p : host.slots) if (p->active && p->meta.id == id) return host.status(*p).data;
    return "{}";
}
bool external_fed(const relay18::State& r, uint32_t vid, uint32_t tick) {
    auto it = r.srcs.find(vid); return it != r.srcs.end() && it->second.extTick != 0 && it->second.ext_fed(tick);
}
void notify_native(pluginhost::Host& host, uint64_t sid, uint32_t tick, const uint8_t* body,
                   int bodyBytes, const rec::Entry18* es, int n) {
    host.dispatch_game_poses(sid, tick, body, bodyBytes, es, n);
}

bool set_all_kinds(pluginhost::Host& host, bool enabled) {
    if (host.slots.empty()) return false;
    pluginhost::Slot& slot = *host.slots.front();
    std::vector<double> values(slot.configs.size(), enabled ? 1.0 : 0.0);
    return host.apply_config_values(slot, values, SWPLUGIN_CFG_SET);
}

struct DynamicPlugin {
    HMODULE module = nullptr;
    ~DynamicPlugin() { if (module) FreeLibrary(module); }
};
std::string plugin_text(const SwText& value) {
    return value.data && value.bytes ? std::string(value.data, value.bytes) : std::string();
}
bool load_fake_missile(pluginhost::Host& host, const char* path, DynamicPlugin& loaded) {
    loaded.module = LoadLibraryA(path); if (!loaded.module) return false;
    auto describe = reinterpret_cast<SwPluginDescribe>(GetProcAddress(loaded.module, "swplugin_describe"));
    auto init = reinterpret_cast<SwPluginInit>(GetProcAddress(loaded.module, "swplugin_init"));
    if (!describe || !init) return false;
    SwPluginInfo info{}; info.size = sizeof info;
    if (describe(&info) != SWPLUGIN_OK || info.size < sizeof info) return false;
    pluginhost::Metadata meta; meta.id = plugin_text(info.id); meta.name = plugin_text(info.name);
    meta.version = { info.version.major, info.version.minor, info.version.patch };
    meta.versionText = pluginhost::version_text(meta.version); meta.file = path;
    meta.requiredMajor = info.required_major; meta.requiredMinor = info.required_minor;
    meta.requiredCapabilities = info.required_capabilities;
    for (uint32_t i = 0; i < info.dependency_count; ++i) {
        const SwPluginDependency& input = info.dependencies[i];
        pluginhost::Dependency dep; dep.id = plugin_text(input.id);
        dep.minimum = { input.minimum_version.major, input.minimum_version.minor, input.minimum_version.patch };
        dep.optional = (input.flags & SWPLUGIN_DEP_OPTIONAL) != 0;
        if (dep.id == "webmap") { dep.resolved = true; dep.actualVersion = "1.2.0"; }
        meta.dependencies.push_back(std::move(dep));
    }
    return host.load(meta, init, L"build\\r1\\plugin_test_config_missing\\fakemissile.ini") == SWPLUGIN_OK;
}

} // namespace

int main(int argc, char** argv) {
    if (argc < 2) { printf("usage: test_addon <file.swcap> [--K n] [--fl1] [--corrupt] [--off-at T] [--stop-at T] [--badquat] [--other0] [--dump FILE] [--raw FILE] [--fake-missile DLL]\n"); return 1; }
    uint32_t stopAt = 0; bool stopSeen = false; uint32_t stopTick = 0; uint64_t afterStop = 0; bool badquat = false; uint64_t emptyActive = 0;
    uint32_t K = 12345; bool fl1 = false, corrupt = false; uint32_t offAt = 0; bool other0 = false; bool offSeen = false; uint32_t offTick = 0; uint64_t afterOff = 0;
    const char* fakeMissilePath = nullptr;
    uint32_t kindSwitchAt = 0, kindBackAt = 0; bool backSeen = false; uint32_t backTick = 0; uint64_t addonAfterBack = 0;
    for (int i = 2; i < argc; i++) {
        if (!strcmp(argv[i], "--kind-switch") && i + 1 < argc) { kindSwitchAt = (uint32_t)strtoul(argv[++i], nullptr, 10); }   // Drone -> AirCraft (addonAir = 0)
        else if (!strcmp(argv[i], "--kind-back") && i + 1 < argc) { kindBackAt = (uint32_t)strtoul(argv[++i], nullptr, 10); }  // AirCraft -> Drone again
        if (!strcmp(argv[i], "--fl1")) fl1 = true;
        else if (!strcmp(argv[i], "--corrupt")) corrupt = true;
        else if (!strcmp(argv[i], "--K") && i + 1 < argc) { K = (uint32_t)strtoul(argv[++i], nullptr, 10); }
        else if (!strcmp(argv[i], "--other0")) other0 = true;
        else if (!strcmp(argv[i], "--dump") && i + 1 < argc) { g_dump = fopen(argv[++i], "w"); if (!g_dump) { printf("cannot write dump\n"); return 1; } }
        else if (!strcmp(argv[i], "--raw") && i + 1 < argc) { g_raw = fopen(argv[++i], "wb"); if (!g_raw) { printf("cannot write raw output\n"); return 1; } }
        else if (!strcmp(argv[i], "--fake-missile") && i + 1 < argc) fakeMissilePath = argv[++i];
        else if (!strcmp(argv[i], "--badquat")) badquat = true;
        else if (!strcmp(argv[i], "--stop-at") && i + 1 < argc) { stopAt = (uint32_t)strtoul(argv[++i], nullptr, 10); }
        else if (!strcmp(argv[i], "--off-at") && i + 1 < argc) { offAt = (uint32_t)strtoul(argv[++i], nullptr, 10); }
    }

    // ---- pass 1: usable entries sent per peer, and the near peer (most entries at X <= 5) ----
    std::map<uint64_t, uint64_t> near5, all;
    uint64_t events = 0;
    {
        FILE* f = fopen(argv[1], "rb");
        if (!f) { printf("cannot open %s\n", argv[1]); return 1; }
        char hdr[7] = {0}; if (fread(hdr, 1, 6, f) != 6 || hdr[0] != 'S' || hdr[5] != 0x02) { printf("not SWCAP v2\n"); fclose(f); return 1; }
        Event e;
        std::vector<rec::Entry18> es(relay18::kMaxFrameEnt);
        while (read_event(f, e)) {
            events++;
            if (frame_kind(e) != 1) continue;
            rec::Walk18 w = rec::walk18(e.buf.data() + 8, (int)e.stored - 8, es.data(), relay18::kMaxFrameEnt);
            if (!w.full || w.entries > relay18::kMaxFrameEnt) continue;
            for (int i = 0; i < w.entries; i++) {
                if (!relay18::usable_sample(es[i])) continue;
                all[e.sid]++;
                if (es[i].gap <= 5) near5[e.sid]++;
            }
        }
        fclose(f);
    }
    uint64_t nearSid = 0, best = 0;
    for (auto& kv : near5) if (kv.second > best) { best = kv.second; nearSid = kv.first; }
    if (!nearSid) { printf("no peer receives a vehicle at X <= 5 in this capture\n"); return 1; }
    printf("capture %s: events %llu\n", argv[1], (unsigned long long)events);
    printf("  peers (usable entries, entries at X <= 5):");
    for (auto& kv : all) printf(" %llu:(%llu,%llu)", (unsigned long long)kv.first, (unsigned long long)kv.second, (unsigned long long)near5[kv.first]);
    printf("\n  near peer %llu (%llu entries at X <= 5): its frames are shown to neither relay18 nor addon::on_t18\n",
           (unsigned long long)nearSid, (unsigned long long)best);

    // ---- pass 2: the near peer's heavy poses, per vehicle ----
    std::map<uint32_t, std::vector<NatRec>> nat;
    uint32_t nearMin = UINT32_MAX, nearMax = 0;
    {
        FILE* f = fopen(argv[1], "rb");
        char hdr[7] = {0}; fread(hdr, 1, 6, f);
        Event e;
        std::vector<rec::Entry18> es(relay18::kMaxFrameEnt);
        while (read_event(f, e)) {
            if (e.sid != nearSid || frame_kind(e) != 1) continue;
            rec::Walk18 w = rec::walk18(e.buf.data() + 8, (int)e.stored - 8, es.data(), relay18::kMaxFrameEnt);
            if (!w.full || w.entries > relay18::kMaxFrameEnt) continue;
            uint32_t ft = rec::U32(e.buf.data(), (int)e.stored, 16);
            for (int i = 0; i < w.entries; i++) {
                if (!relay18::usable_sample(es[i])) continue;
                NatRec r; r.tick = ft; heavy_pose(e.buf.data() + 8, es[i], r.pos, r.rot);
                nat[es[i].vehicleId].push_back(r);
                nearMin = std::min(nearMin, ft); nearMax = std::max(nearMax, ft);
            }
        }
        fclose(f);
    }
    for (auto& kv : nat) {
        auto& v = kv.second;
        std::stable_sort(v.begin(), v.end(), [](const NatRec& a, const NatRec& b) { return a.tick < b.tick; });
        v.erase(std::unique(v.begin(), v.end(), [](const NatRec& a, const NatRec& b) { return a.tick == b.tick; }), v.end());
    }
    printf("  near peer: %zu vehicles, world ticks %u..%u\n", nat.size(), nearMin, nearMax);
    if (nat.empty() || nearMax < K + 30) { printf("not enough near-peer data for K = %u\n", K); return 1; }

    // ---- the batch schedule: tc = world - K every 3 ticks; delivery delay mostly 0 ----
    std::vector<Batch> batches;
    {
        uint64_t rng = 88172645463325252ULL;
        auto rnd = [&]() { rng ^= rng << 13; rng ^= rng >> 7; rng ^= rng << 17; return rng; };
        uint32_t wStart = std::max<uint32_t>(nearMin, K);
        uint32_t tc0 = ((wStart - K) + 2) / 3 * 3;
        uint32_t prevArr = 0;
        int delayed = 0;
        for (uint32_t tc = tc0; (uint64_t)tc + K <= nearMax; tc += 3) {
            uint64_t r = rnd() % 100;
            uint32_t delay = r < 70 ? 0u : (uint32_t)(1 + rnd() % 3);
            if (delay) delayed++;
            uint32_t arr = std::max<uint32_t>(prevArr, tc + K + delay);   // no reordering of the batches
            prevArr = arr;
            batches.push_back(Batch{ tc, arr, fl1 ? true : delay != 0 });
        }
        printf("  addon batches: %zu (every 3 ticks, %d delayed 1..3 ticks, fl = %s)\n", batches.size(), delayed,
               fl1 ? "1 for all (--fl1)" : "1 when delayed");
    }

    // The IPC line of one batch, from the near peer's poses at world tick tc + K.
    auto build_line = [&](const Batch& b) {
        uint32_t W = b.tc + K;
        std::string s = "{\"cmd\":\"addon.poses\",\"ep\":1,\"tc\":" + std::to_string(b.tc) + ",\"fl\":" + (b.fl ? "1" : "0") + ",\"data\":[";
        bool first = true;
        for (auto& kv : nat) {
            double pos[3]; float rot[4];
            if (!interp_nat(kv.second, W, pos, rot)) continue;
            if (corrupt) pos[0] += 20.0;
            if (badquat && kv.first % 7 == 0) rot[0] = rot[1] = rot[2] = rot[3] = 0;
            char buf[320];
            snprintf(buf, sizeof buf, "%s[%u,%.9g,%.9g,%.9g,%.9g,%.9g,%.9g,%.9g]", first ? "" : ",", kv.first,
                     pos[0], pos[1], pos[2], rot[0], rot[1], rot[2], rot[3]);
            s += buf; first = false;
        }
        s += "]}";
        return s;
    };

    // addon.kinds line that puts every vehicle of the near peer into one kind list (for --kind-switch / --kind-back)
    auto kinds_line = [&](const char* kind) {
        std::string ids;
        for (auto& kv : nat) { if (!ids.empty()) ids += ","; ids += std::to_string(kv.first); }
        return std::string("{\"cmd\":\"addon.kinds\",\"") + kind + "\":[" + ids + "]}";
    };

    // ---- shared host + WebMap plugin ----
    relay18::Params p = base_params();
    DynamicPlugin fakeModule;
    relay18::State r;
    pluginhost::Host host(r);
    pluginhost::Metadata meta; meta.id = "webmap"; meta.name = "WebMap"; meta.versionText = "1.2.0";
    meta.version = { 1, 2, 0 }; meta.file = "webmap.dll"; meta.requiredMajor = SWPLUGIN_ABI_MAJOR;
    meta.requiredMinor = 0; meta.requiredCapabilities = SWPLUGIN_CAP_EXTERNAL;
    if (host.load(meta, swplugin_init, L"build\\r1\\plugin_test_config_missing\\webmap.ini") != SWPLUGIN_OK) {
        printf("could not initialize the WebMap plugin\n"); return 2;
    }
    bool fakeMissileLoaded = false;
    if (fakeMissilePath) {
        fakeMissileLoaded = load_fake_missile(host, fakeMissilePath, fakeModule);
        if (!fakeMissileLoaded) { printf("could not initialize FakeMissile from %s\n", fakeMissilePath); return 2; }
    }
    if (offAt) {
        if (!set_all_kinds(host, true)) { printf("could not enable test vehicle kinds\n"); return 2; }
    } else if (!other0 && host.set_config("webmap.addonOther", 1) != SWPLUGIN_OK) {
        printf("could not set test default\n"); return 2;
    }
    if (kindSwitchAt && !boolean(host.ipc(kinds_line("Drone").c_str()), "ok")) {
        printf("could not send the Drone list\n"); return 2;
    }
    uint64_t batchesOut = 0, recordsOut = 0, fedOut = 0, badOut = 0;
    bool knownSeen = false, trustSeen = false; uint32_t knownAt = 0, trustAt = 0; std::string knownSrc;
    bool refuseSeen = false; uint32_t refuseAt = 0; uint64_t afterRefuse = 0, beforeRefuse = 0;   // --corrupt
    auto deliver = [&](const Batch& b) {
        if (stopAt && b.arrival >= stopAt) { if (!stopSeen) { stopSeen = true; stopTick = b.arrival; } return; }   // the Bridge stopped
        std::string line = build_line(b);
        if (offAt && b.arrival >= offAt && !offSeen) {
            offSeen = set_all_kinds(host, false); offTick = b.arrival;
        }
        if (kindSwitchAt && b.arrival >= kindSwitchAt && !offSeen) {   // the vehicles leave the on-kind (reuses the --off-at checks)
            offSeen = boolean(host.ipc(kinds_line("AirCraft").c_str()), "ok"); offTick = b.arrival;
        }
        if (kindBackAt && b.arrival >= kindBackAt && !backSeen) {
            backSeen = boolean(host.ipc(kinds_line("Drone").c_str()), "ok"); backTick = b.arrival;
        }
        host.set_world_tick(b.arrival);
        std::string reply = host.ipc(line.c_str());
        if (fakeMissileLoaded) {
            SwWorldTick event{}; event.size = sizeof event; event.tick = b.arrival; event.generation = 1; event.known = 1;
            host.dispatch_tick(event);
        }
        bool ok = boolean(reply, "ok");
        int n = ok ? (int)number(reply, "records", 0) : -1;
        int fed = ok ? (int)number(reply, "fed", 0) : 0;
        batchesOut++;
        if (n < 0) badOut++; else recordsOut += (uint64_t)n;
        fedOut += (uint64_t)fed;
        std::string st = plugin_status_data(host, "webmap");
        bool kKnown = boolean(st, "offsetKnown"); int64_t kValue = (int64_t)number(st, "offset", 0);
        bool isTrusted = boolean(st, "trusted");
        if (kKnown && !knownSeen) { knownSeen = true; knownAt = b.arrival; knownSrc = string_value(st, "source"); }
        if (isTrusted && !trustSeen) { trustSeen = true; trustAt = b.arrival; }
        if (kKnown && !isTrusted && !refuseSeen) { refuseSeen = true; refuseAt = b.arrival; }
        if (g_dump) fprintf(g_dump, "B %u n=%d fed=%d known=%d k=%lld trusted=%d\n", b.arrival, n, fed, kKnown ? 1 : 0,
                            (long long)kValue, isTrusted ? 1 : 0);
    };

    // ---- pass 3: replay ----
    struct Stat { uint64_t adds = 0, addonAdds = 0, stops = 0, snaps = 0; std::set<uint32_t> addonVids; };
    Stat stat;
    uint64_t t8Edited = 0, prefBad = 0, msgBad = 0, xBad = 0, rewriteBad = 0, rewriteEdited = 0, entBytesBad = 0;
    double errSum = 0, errMax = 0; uint64_t errN = 0, errOver1 = 0; uint32_t errVid = 0, errTick = 0;
    uint64_t far2 = 0;                                            // ch2 frames of far peers
    size_t bi = 0;
    // a batch arriving at tick T is delivered after the frames of tick T (live: the batch comes after the server sent T)
    auto flush = [&](uint32_t upto) { while (bi < batches.size() && batches[bi].arrival < upto) deliver(batches[bi++]); };
    // relay18's own invariants (as test_relay18), on the entries added to the far peers
    using Key = std::pair<uint64_t, uint32_t>;
    std::map<Key, uint32_t> natOrig, lastAny;                     // original native X per (recipient, vehicle); last added tick
    std::map<Key, bool> sawSnap;
    std::map<Key, std::deque<uint32_t>> flagTicks;
    uint64_t chkSpacing = 0, chkStart = 0, chkReg = 0, chkNoSnap = 0, chkStop = 0, chkFlagCap = 0, flag1 = 0;
    size_t maxFlagWin = 0;
    std::map<int, uint64_t> lagHist;
    {
        FILE* f = fopen(argv[1], "rb");
        char hdr[7] = {0}; fread(hdr, 1, 6, f);
        Event e;
        std::vector<rec::Entry18> es(relay18::kMaxFrameEnt);
        while (read_event(f, e)) {
            int kind = frame_kind(e);
            if (!kind) continue;
            uint32_t ftick = rec::U32(e.buf.data(), (int)e.stored, 16);
            flush(ftick);                                          // the batches that arrived by now
            if (e.sid == nearSid) continue;                        // nobody near: the near peer's frames are not shown
            const uint8_t* buf = e.buf.data(); uint32_t stored = e.stored;
            if (kind == 1) {
                rec::Walk18 w = rec::walk18(buf + 8, (int)stored - 8, es.data(), relay18::kMaxFrameEnt);
                if (!w.full || w.entries > relay18::kMaxFrameEnt) continue;
                appearance::set_world(r.appearances, ftick, true, 1);
                appearance::expire(r.appearances, ftick, 1);
                appearance::observe_templates(r.appearances, e.sid, ftick, buf + 8, (int)stored - 8, es.data(), w.entries);
                far2++;
                for (int i = 0; i < w.entries; i++)                // the native X before any rewrite
                    if (relay18::usable_sample(es[i])) natOrig[Key(e.sid, es[i].vehicleId)] = es[i].gap;
                notify_native(host, e.sid, ftick, buf + 8, (int)stored - 8, es.data(), w.entries);
                uint32_t nc = 0; uint8_t* c = relay18::on_ch2(r, p, e.sid, buf, stored, es.data(), w.entries, nc);
                {
                    const uint8_t* base = c ? c : buf; const uint32_t baseBytes = c ? nc : stored;
                    uint32_t appearanceBytes = baseBytes; appearance::Transaction tx{};
                    uint8_t* edited = appearance::prepare_ch2(r.appearances, e.sid, ftick, base, baseBytes, 5, e.seq, tx, appearanceBytes);
                    if (edited) { if (c) free(c); c = edited; nc = appearanceBytes; }
                    appearance::commit(r.appearances, tx, true);
                }
                if (c) {
                    rewriteEdited++;
                    std::vector<rec::Entry18> ed(relay18::kMaxFrameEnt);
                    rec::Walk18 we = rec::walk18(c + 8, (int)nc - 8, ed.data(), relay18::kMaxFrameEnt);
                    bool good = we.full && we.entries == w.entries && nc == stored;
                    for (int i = 0; i < w.entries && good; i++) {
                        if (ed[i].off != es[i].off || ed[i].len != es[i].len) good = false;
                        for (int k = es[i].off; k < es[i].off + es[i].len && good; k++) {
                            bool inX = (k >= es[i].off + 5 && k <= es[i].off + 7);   // X (gap on a run) and flag (stop snap) only
                            if (!inX && buf[8 + k] != c[8 + k]) good = false;
                        }
                    }
                    if (!good) rewriteBad++;
                    if (g_dump) fprintf(g_dump, "R %llu %u %u %016llx\n", (unsigned long long)e.sid, ftick, nc, (unsigned long long)fnv64(c, nc));
                    write_raw(e.seq, e.sid, e.ch, ftick, c, nc);
                    free(c);
                } else write_raw(e.seq, e.sid, e.ch, ftick, buf, stored);
                continue;
            }
            // kind 2: type-8 frame of a far peer
            relay18::on_type8(r, e.sid, buf + 8, (int)stored - 8);   // removals (0x2C / 0x38), as the DLL does
            if (!p.enabled) { write_raw(e.seq, e.sid, e.ch, ftick, buf, stored); continue; }
            uint32_t tick = ftick;
            std::vector<relay18::Added> log; uint32_t nc = 0;
            uint8_t* c = relay18::apply_type8(r, p, e.sid, tick, buf, stored, nc, &log);
            appearance::set_world(r.appearances, tick, true, 1);
            appearance::expire(r.appearances, tick, 1);
            {
                const uint32_t relayBytes = c && nc > stored ? nc - stored : 0;
                const uint32_t maxAppendBytes = relayBytes >= relay18::kMaxAppendBytes ? 0 : relay18::kMaxAppendBytes - relayBytes;
                uint32_t appearanceBytes = c ? nc : stored; appearance::Transaction tx{};
                uint8_t* edited = appearance::prepare_type8(r.appearances, e.sid, tick, c ? c : buf,
                    c ? nc : stored, c ? (int)stored : -1, 5, maxAppendBytes,
                    relay18::append_budget_available(r, p, e.sid, tick), p.budgetWindow, e.seq, tx, appearanceBytes);
                if (edited) { if (c) free(c); c = edited; nc = appearanceBytes; }
                appearance::commit(r.appearances, tx, true);
            }
            // no run stays on with an empty history once something is due (the native X would stay rewritten to gap)
            for (auto& [vid, pr] : r.peers[e.sid].pairs) {
                if (!pr.active || pr.stopPending || !pr.hasNat) continue;
                int32_t since = (int32_t)(tick - relay18::newest_of(pr));
                if (since < p.gap || (pr.natX <= p.gap && since <= pr.natX)) continue;
                auto sit = r.srcs.find(vid);
                if (sit == r.srcs.end() || sit->second.hist.n == 0) emptyActive++;
            }
            if (!c) { write_raw(e.seq, e.sid, e.ch, tick, buf, stored); continue; }
            t8Edited++;
            if (g_dump) fprintf(g_dump, "A %llu %u %u %016llx\n", (unsigned long long)e.sid, tick, nc, (unsigned long long)fnv64(c, nc));
            write_raw(e.seq, e.sid, e.ch, tick, c, nc);
            bool prefOk = nc > stored && rec::U32(c, (int)nc, 0) == 0 && rec::U32(c, (int)nc, 4) == nc - 8 &&
                          rec::U32(c, (int)nc, 8) == rec::U32(buf, (int)stored, 8) + 1 &&
                          memcmp(c + 12, buf + 12, stored - 12) == 0;
            if (!prefOk) prefBad++;
            std::vector<uint8_t> chk(4 + (nc - stored)); uint32_t one = 1; memcpy(chk.data(), &one, 4);
            memcpy(chk.data() + 4, c + stored, nc - stored);
            std::vector<rec::Entry18> me(64);
            rec::Walk18 wm = rec::walk18(chk.data(), (int)chk.size(), me.data(), 64);
            bool msgOk = wm.full && wm.entries == (int)log.size() && rec::U32(chk.data(), (int)chk.size(), 4) == 18 &&
                         rec::U32(chk.data(), (int)chk.size(), 8) == tick && rec::U32(chk.data(), (int)chk.size(), 16) == tick;
            if (!msgOk) msgBad++;
            if ((nc - stored) > relay18::kMaxAppendBytes) entBytesBad++;
            for (size_t i = 0; i < log.size(); i++) {
                const relay18::Added& ad = log[i];
                stat.adds++;
                if (ad.flag) stat.snaps++;
                if (ad.predicted) stat.stops++;                          // (reused) predicted entries
                if (i < (size_t)wm.entries && (me[i].flag != ad.flag || me[i].gap != ad.x)) xBad++;
                // relay18 invariants (gap relay): every added entry has X = gap; flag=1 only on the first of a run;
                // added entries of one pair are at least gap ticks apart
                Key key(e.sid, ad.vid);
                uint8_t wireFlag = i < (size_t)wm.entries ? me[i].flag : 255;
                uint16_t wireX = i < (size_t)wm.entries ? me[i].gap : 0;
                if (wireX != (uint16_t)p.gap) chkReg++;
                if (wireFlag == 1) sawSnap[key] = true;
                else if (wireFlag != 0) chkReg++;
                auto la = lastAny.find(key);
                if (la != lastAny.end() && (int32_t)(tick - la->second) < p.gap) chkSpacing++;
                lagHist[ad.predicted ? 1 : 0]++;
                if (ad.flag) {
                    auto& dq = flagTicks[key];
                    while (!dq.empty() && (int32_t)(tick - dq.front()) >= 3750) dq.pop_front();
                    dq.push_back(tick); flag1++;
                    maxFlagWin = std::max(maxFlagWin, dq.size());
                }
                lastAny[key] = tick;
                auto sit = r.srcs.find(ad.vid);
                if (offSeen && (int32_t)(tick - offTick) > 0 && sit != r.srcs.end() && sit->second.extTick != 0) afterOff++;
                if (stopSeen && (int32_t)(tick - stopTick) > relay18::kExtStaleTicks + 10 && sit != r.srcs.end() && sit->second.extTick != 0) afterStop++;
                bool fed = sit != r.srcs.end() && sit->second.ext_fed(tick);
                if (backSeen && (int32_t)(tick - backTick) > 0 && fed && i < (size_t)wm.entries) addonAfterBack++;
                if (!fed || i >= (size_t)wm.entries) continue;
                stat.addonAdds++; stat.addonVids.insert(ad.vid);
                if (refuseSeen && (int32_t)(tick - refuseAt) > 10) afterRefuse++; else beforeRefuse++;
                // position of the added entry (heavy body) against the near peer's own pose at the same world tick
                int o = rec::t18_body_off(me[i], me[i].heavy);
                double pp[3]; memcpy(pp, chk.data() + o + 16, 24);
                double tp[3]; float tr[4];
                auto nit = nat.find(ad.vid);
                if (nit != nat.end() && interp_nat(nit->second, tick, tp, tr)) {
                    double dx = pp[0] - tp[0], dy = pp[1] - tp[1], dz = pp[2] - tp[2];
                    double d = std::sqrt(dx * dx + dy * dy + dz * dz);
                    errSum += d; errN++;
                    if (d > errMax) { errMax = d; errVid = ad.vid; errTick = tick; }
                    if (d > 1.0) errOver1++;
                }
            }
            free(c);
        }
        fclose(f);
    }
    // everything that arrived after the last frame still counts for K / trust
    flush(UINT32_MAX);

    // ---- report ----
    std::string pluginStatus = plugin_status_data(host, "webmap");
    bool offsetKnown = boolean(pluginStatus, "offsetKnown"), trustedNow = boolean(pluginStatus, "trusted");
    int64_t offset = (int64_t)number(pluginStatus, "offset", 0);
    int quatOrder = (int)number(pluginStatus, "quatOrder", 0);
    uint64_t badQuatCount = (uint64_t)number(pluginStatus, "badQuat", 0);
    uint64_t matchOk = (uint64_t)number(pluginStatus, "matchOk", 0), matchBad = (uint64_t)number(pluginStatus, "matchBad", 0);
    uint64_t matchBand = (uint64_t)number(pluginStatus, "matchBand", 0), fedCount = (uint64_t)number(pluginStatus, "fed", 0);
    uint64_t kindSkipped = (uint64_t)number(pluginStatus, "kindSkipped", 0);
    uint64_t hits[4] = {};
    { double tmp[4] = {}; int n = json::arr_nums(json::find_value(pluginStatus.c_str(), "quatHits"), tmp, 4); for (int i = 0; i < n; ++i) hits[i] = (uint64_t)tmp[i]; }
    printf("  batches delivered %llu (records %llu, handed to relay18 %llu, malformed %llu)\n",
           (unsigned long long)batchesOut, (unsigned long long)recordsOut, (unsigned long long)fedOut, (unsigned long long)badOut);
    printf("  K: injected %u; offsetKnown %d, offset %lld (%s), source %s, first known at batch arrival %u (world %u)\n",
           K, offsetKnown ? 1 : 0, (long long)offset, (offsetKnown && offset == (int64_t)K) ? "equal" : "DIFFERENT",
           string_value(pluginStatus, "source").c_str(), knownSeen ? knownAt : 0, knownSeen ? knownAt : 0);
    printf("  trusted: %s (vehicles matched %.0f)\n", trustedNow ? "yes" : "no", number(pluginStatus, "vehMatched", 0));
    if (trustSeen) printf("    trusted from batch arrival (world tick) %u\n", trustAt);
    printf("  verification: ok %llu, bad %llu, band %llu; quatOrder %d, quatHits [%llu %llu %llu %llu]\n",
           (unsigned long long)matchOk, (unsigned long long)matchBad, (unsigned long long)matchBand, quatOrder,
           (unsigned long long)hits[0], (unsigned long long)hits[1], (unsigned long long)hits[2], (unsigned long long)hits[3]);
    printf("  status.plugin: {\"webmap\":%s}\n", pluginStatus.c_str());
    printf("  far peers: ch2 frames %llu, type-8 frames with an appended message %llu\n",
           (unsigned long long)far2, (unsigned long long)t8Edited);
    printf("  entries added %llu (predicted %llu, run starts %llu), from addon-fed sources %llu (vehicles %zu)\n",
           (unsigned long long)stat.adds, (unsigned long long)stat.stops, (unsigned long long)stat.snaps,
           (unsigned long long)stat.addonAdds, stat.addonVids.size());
    if (errN)
        printf("  position error of addon-fed entries vs the near peer's poses at the same tick: mean %.3f m, max %.3f m at vehicle %u tick %u, above 1 m: %llu (n %llu)\n",
               errSum / (double)errN, errMax, errVid, errTick, (unsigned long long)errOver1, (unsigned long long)errN);
    else printf("  position error: no addon-fed entry to compare\n");
    if (errN && errMax > 3.0 && nat.count(errVid)) {   // the worst entry against the near peer's own native samples around it
        for (const NatRec& q : nat[errVid]) if (q.tick + 15 >= errTick && q.tick <= errTick + 15)
            printf("    near native vehicle %u tick %u pos (%.2f %.2f %.2f)\n", errVid, q.tick, q.pos[0], q.pos[1], q.pos[2]);
    }
    printf("  relay18 pairs started %llu, stopped %llu, snaps %llu/%llu, refused appends %llu, rollbacks %llu\n",
           (unsigned long long)r.cnt.pairsStarted, (unsigned long long)r.cnt.pairsStopped, (unsigned long long)r.cnt.snapsStart,
           (unsigned long long)r.cnt.snapsStop, (unsigned long long)r.cnt.refusedAppends, (unsigned long long)r.cnt.rollbacks);
    printf("  checks: appended frames not walking %llu, prefix changed %llu, entry X/flag as logged %llu, edited ch2 frames %llu (bad %llu), oversize %llu\n",
           (unsigned long long)msgBad, (unsigned long long)prefBad, (unsigned long long)xBad,
           (unsigned long long)rewriteEdited, (unsigned long long)rewriteBad, (unsigned long long)entBytesBad);
    printf("  relay18 invariants: added spacing >= gap violations %llu, X != gap or flag not 0/1 %llu (flag=1 total %llu, max per pair in 3750 ticks %zu)\n",
           (unsigned long long)chkSpacing, (unsigned long long)chkReg, (unsigned long long)flag1, maxFlagWin);
    printf("    added entries real:predicted = %llu:%llu\n", (unsigned long long)lagHist[0], (unsigned long long)lagHist[1]);

    // ---- verdict ----
    if (msgBad) fail("appended frames do not walk / tick mismatch");
    if (prefBad) fail("appended frame prefix changed");
    if (xBad) fail("added entry X / flag not as logged");
    if (rewriteBad) fail("ch2 rewrite changed more than the X of an active pair");
    if (entBytesBad) fail("appended bytes above the cap");
    if (chkSpacing) fail("added entries of one pair closer than gap");
    if (chkReg) fail("added entry X != gap or flag not 0/1");
    printf("  empty-history runs left on: %llu; addonStale %llu, addonHandback %llu, emptyStops %llu, badQuat %llu\n",
           (unsigned long long)emptyActive, (unsigned long long)r.cnt.extStale, (unsigned long long)r.cnt.extHandback,
           (unsigned long long)r.cnt.emptyStops, (unsigned long long)badQuatCount);
    if (emptyActive) fail("a run stayed on with an empty history");
    if (badquat) {
        bool fedBad = false; for (uint32_t v : stat.addonVids) if (v % 7 == 0) fedBad = true;
        if (!badQuatCount) fail("--badquat: no zero quaternion refused");
        if (fedBad) fail("--badquat: a vehicle sent with a zero quaternion was fed");
    }
    if (stopAt) {
        printf("  --stop-at %u: stopped at %u, entries from addon-holding histories after the stale time %llu\n", stopAt, stopTick,
               (unsigned long long)afterStop);
        if (!stopSeen) fail("--stop-at tick never reached");
        if (afterStop) fail("entries built from stale addon poses after the Bridge stopped");
        if (!r.cnt.extStale) fail("no stale addon history dropped after the Bridge stopped");
    }
    if (other0) {
        printf("  --other0: fed %llu, entries from addon-fed sources %llu, kindSkipped %llu\n", (unsigned long long)fedCount,
               (unsigned long long)stat.addonAdds, (unsigned long long)kindSkipped);
        if (fedCount || stat.addonAdds) fail("addon poses used with no kind list and addonOther = 0");
        if (!kindSkipped) fail("no record skipped by kind");
    } else if (corrupt) {
        printf("  --corrupt: refused at %u (K known at %u), entries from addon-fed sources before it %llu, after it %llu\n",
               refuseAt, knownAt, (unsigned long long)beforeRefuse, (unsigned long long)afterRefuse);
        if (!refuseSeen || trustedNow) fail("corrupt addon not refused (matching does not refuse)");
        if (afterRefuse) fail("corrupt addon still fed entries after it was refused");
    } else {
        if (!offsetKnown || offset != (int64_t)K) fail("K not found / not equal to the injected K");
        if (!trustSeen) fail("addon never used");
        if (refuseSeen) fail("a correct addon was refused by the matching");
        if (!stat.addonAdds) fail("no entry added from an addon-fed source");
        if (offAt) {
            printf("  --off-at %u: switched off at %u, entries from addon-holding histories after it %llu, histories dropped %llu\n",
                   offAt, offTick, (unsigned long long)afterOff, (unsigned long long)r.cnt.extDropped);
            if (!offSeen) fail("--off-at tick never reached");
            if (afterOff) fail("external relay entries remained after every vehicle kind was switched off");
            if (!r.cnt.extDropped) fail("no addon history dropped after every vehicle kind was switched off");
        }
        if (kindSwitchAt) {
            printf("  --kind-switch %u: AirCraft list (addonAir = 0) at %u, entries from addon-holding histories after it %llu, histories dropped %llu; "
                   "--kind-back %u: list back to Drone at %u, addon-fed entries after it %llu\n",
                   kindSwitchAt, offTick, (unsigned long long)afterOff, (unsigned long long)r.cnt.extDropped,
                   kindBackAt, backTick, (unsigned long long)addonAfterBack);
            if (!offSeen) fail("--kind-switch tick never reached");
            if (afterOff) fail("external relay entries remained after the vehicles left the on-kind (Drone)");
            if (!r.cnt.extDropped) fail("no addon history dropped at the Drone -> AirCraft switch");
            if (kindBackAt && !backSeen) fail("--kind-back tick never reached");
            if (kindBackAt && !addonAfterBack) fail("no addon-fed entry after the list returned to Drone");
        }
    }
    if (fakeMissileLoaded && !r.appearances.rules.empty()) fail("FakeMissile without fake order registered an appearance rule");
    host.shutdown_all();
    if (g_dump) fclose(g_dump);
    if (g_raw) fclose(g_raw);
    if (g_fail) { printf("RESULT: FAIL (%d checks)\n", g_fail); return 2; }
    printf(corrupt ? "RESULT: ok (negative control: the corrupt addon is refused)\n" : "RESULT: ok\n");
    return 0;
}
