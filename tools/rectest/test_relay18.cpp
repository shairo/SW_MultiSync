// test_relay18 — offline check of the msgType 18 relay (src/hook/relay18.h), the same code the DLL runs.
//   1. synthetic scenarios, run first, always;
//   2. replay of a .swcap in order (ch2 msgType 18 frames -> on_ch2, type-8 frames -> on_type8 + apply_type8), checking
//      every edit made on the way, and comparing each (recipient, vehicle) sample stream with and without the relay:
//      holes longer than kMaxHole ticks are where the client freezes the vehicle.
// Usage: test_relay18 <file.swcap> [--off] [--gap N] [--dump FILE] [--legacy|--pre1528]
// Build: cl /std:c++17 /O2 /EHsc /utf-8 /D_CRT_SECURE_NO_WARNINGS /Fe:build\test_relay18.exe /Fo:build\ tools\rectest\test_relay18.cpp
// Exit code: 0 = all checks pass, 2 = a violation (each printed), 1 = usage / I/O error.
#include <cstdio>
#include <cstdint>
#include <cstring>
#include <cstdlib>
#include <cmath>
#include <vector>
#include <map>
#include <algorithm>
#include <functional>
#include "../../src/hook/relay18.h"

using namespace relay18;

static int g_fail = 0;
static void check(bool ok, const char* what) { if (!ok) { g_fail++; printf("  FAIL: %s\n", what); } }

// ---------- builders (wire layout of rec.h: entry = u8 1 | u32 vid | u16 X | u8 flag | u16 bc | u16 heavy | bodies) ----------
static std::vector<uint8_t> make_entry(uint32_t vid, uint16_t x, uint8_t flag, int bc, double px, double py, double pz) {
    int len = rec::t18_entry_len(bc);
    std::vector<uint8_t> e(len, 0);
    rec::Entry18 ee{ vid, x, flag, (uint16_t)bc, 0, 0, len };
    e[0] = 1; memcpy(&e[1], &vid, 4); memcpy(&e[5], &x, 2); e[7] = flag;
    uint16_t b16 = (uint16_t)bc, h = 0; memcpy(&e[8], &b16, 2); memcpy(&e[10], &h, 2);
    for (int i = 0; i < bc; i++) {
        int o = rec::t18_body_off(ee, i);
        float rot[4] = { 0, 0, 0, 1 }; memcpy(&e[o], rot, 16);
        double dx = px + 0.1 * i;
        if (i == 0) { double p[3] = { dx, py, pz }; memcpy(&e[o + 16], p, 24); }
        else { float p[3] = { (float)dx, (float)py, (float)pz }; memcpy(&e[o + 16], p, 12); }
    }
    return e;
}
// ch2 frame: u32 0 | u32 bodyLen | body = u32 1 | u32 18 | u32 tick | u32 blobLen | blob (u32 tick | entries | u8 0)
static std::vector<uint8_t> make_ch2(uint32_t tick, const std::vector<std::vector<uint8_t>>& ents) {
    std::vector<uint8_t> ea; for (auto& e : ents) ea.insert(ea.end(), e.begin(), e.end());
    uint32_t blobLen = 4 + (uint32_t)ea.size() + 1, bodyLen = 16 + blobLen, z = 0, one = 1, id = 18;
    std::vector<uint8_t> f(8 + bodyLen, 0);
    memcpy(&f[0], &z, 4); memcpy(&f[4], &bodyLen, 4); memcpy(&f[8], &one, 4); memcpy(&f[12], &id, 4);
    memcpy(&f[16], &tick, 4); memcpy(&f[20], &blobLen, 4); memcpy(&f[24], &tick, 4);
    if (!ea.empty()) memcpy(&f[28], ea.data(), ea.size());
    f[f.size() - 1] = 0;
    return f;
}
// minimal type-8 frame: u32 0 | u32 12 | u32 1 (messageCount) | u32 8 | u32 tick
static std::vector<uint8_t> make_type8(uint32_t tick) {
    std::vector<uint8_t> f(20, 0);
    uint32_t z = 0, bl = 12, one = 1, id = 8;
    memcpy(&f[0], &z, 4); memcpy(&f[4], &bl, 4); memcpy(&f[8], &one, 4); memcpy(&f[12], &id, 4); memcpy(&f[16], &tick, 4);
    return f;
}
// type-8 body carrying one server record `tag` + u32 vid (0x2C remove, 0x38 despawn: 8 B)
static std::vector<uint8_t> make_removal(uint32_t tick, uint32_t tag, uint32_t vid) {
    std::vector<uint8_t> b(28, 0);
    uint32_t one = 1, id = 8, z = 0;
    memcpy(&b[0], &one, 4); memcpy(&b[4], &id, 4); memcpy(&b[8], &tick, 4); memcpy(&b[12], &z, 4); memcpy(&b[16], &one, 4);
    memcpy(&b[20], &tag, 4); memcpy(&b[24], &vid, 4);
    return b;
}
static double heavy_x(const std::vector<uint8_t>& ent) { double p[3]; memcpy(p, ent.data() + 12 + 16, 24); return p[0]; }

struct Ev { uint32_t tick, vid; uint16_t x; uint8_t flag; bool predicted; int32_t age; };
static const uint64_t kB = 100, kA = 200;                 // recipient, source
static Params base_params() { Params p; p.enabled = true; p.gap = 5; p.budgetWindow = 60; p.capKbpsPerPeer = 2000; return p; }
static double posx(uint32_t t) { return 0.5 * t; }

// Delivers one ch2 frame to `sid`. Returns the rewritten copy (or empty).
static std::vector<uint8_t> ch2(State& st, const Params& p, uint64_t sid, const std::vector<uint8_t>& f) {
    std::vector<rec::Entry18> es(kMaxFrameEnt);
    rec::Walk18 w = rec::walk18(f.data() + 8, (int)f.size() - 8, es.data(), kMaxFrameEnt);
    std::vector<uint8_t> out;
    if (!w.full || w.entries > kMaxFrameEnt) return out;
    uint32_t nc = 0; uint8_t* c = on_ch2(st, p, sid, f.data(), (uint32_t)f.size(), es.data(), w.entries, nc);
    if (c) { out.assign(c, c + nc); free(c); }
    return out;
}
// B's type-8 frame at tick t; the added entries go to `ev`, their bytes (in order) to `ents` when given.
static void type8(State& st, const Params& p, uint64_t sid, uint32_t t, std::vector<Ev>& ev, std::vector<std::vector<uint8_t>>* ents = nullptr) {
    std::vector<uint8_t> f = make_type8(t); std::vector<Added> log; uint32_t nc = 0;
    uint8_t* c = apply_type8(st, p, sid, t, f.data(), (uint32_t)f.size(), nc, &log);
    if (c && ents) {
        std::vector<uint8_t> m(4 + (nc - (uint32_t)f.size())); uint32_t one = 1; memcpy(m.data(), &one, 4);
        memcpy(m.data() + 4, c + f.size(), nc - f.size());
        std::vector<rec::Entry18> me(64); rec::Walk18 w = rec::walk18(m.data(), (int)m.size(), me.data(), 64);
        for (int i = 0; i < w.entries; i++) ents->push_back(std::vector<uint8_t>(m.begin() + me[i].off, m.begin() + me[i].off + me[i].len));
    }
    if (c) free(c);
    for (const Added& a : log) ev.push_back(Ev{ t, a.vid, a.x, a.flag, a.predicted, a.age });
}
// Longest hole (ticks) in B's sample stream of `vid` between `from` and `to`: native ticks + added ticks.
static int32_t longest_hole(std::vector<uint32_t> ticks, uint32_t from, uint32_t to) {
    ticks.push_back(from); ticks.push_back(to);
    std::sort(ticks.begin(), ticks.end());
    int32_t m = 0;
    for (size_t i = 1; i < ticks.size(); i++) if (ticks[i] >= from && ticks[i] <= to) m = std::max<int32_t>(m, (int32_t)(ticks[i] - ticks[i - 1]));
    return m;
}

// ---------- synthetic scenarios ----------
static void scenario_real() {
    printf("[S1] real samples: A gets V every 5 ticks, B every 85 -> B gets V every 5 ticks, first flag=1, X = gap\n");
    State st; Params p = base_params(); std::vector<Ev> ev; std::vector<uint32_t> natT;
    for (uint32_t t = 0; t <= 600; t++) {
        if (t % 5 == 0) ch2(st, p, kA, make_ch2(t, { make_entry(7, 5, 0, 2, posx(t), 10, 0) }));
        if (t % 85 == 0) {
            std::vector<uint8_t> r = ch2(st, p, kB, make_ch2(t, { make_entry(7, 85, 0, 2, posx(t), 10, 0) }));
            natT.push_back(t);
            if (t > 100) {
                rec::Entry18 e[4]; rec::Walk18 w = rec::walk18(r.data() + 8, (int)r.size() - 8, e, 4);
                check(!r.empty() && w.full && e[0].gap == 5, "running pair: native X rewritten to gap");
            }
        }
        type8(st, p, kB, t, ev);
    }
    check(!ev.empty() && ev[0].flag == 1, "first entry of the run has flag=1");
    int flags = 0, xbad = 0, pred = 0; for (auto& e : ev) { flags += e.flag; if (e.x != 5) xbad++; if (e.predicted) pred++; }
    check(flags == 1, "only the first entry has flag=1");
    check(xbad == 0, "every added entry has X = gap");
    check(pred == 0, "no prediction while a real source exists");
    std::vector<uint32_t> all = natT; for (auto& e : ev) all.push_back(e.tick);
    int32_t hole = longest_hole(all, 10, 600);
    check(hole <= 5, "B's stream has no hole above gap");
    printf("  entries %zu, longest hole %d\n", ev.size(), hole);
}
static void scenario_predict() {
    printf("[S2] prediction: only B gets V (5 ticks, then every 600) -> a predicted sample before every 30-tick hole\n");
    State st; Params p = base_params(); std::vector<Ev> ev; std::vector<std::vector<uint8_t>> ents; std::vector<uint32_t> natT;
    for (uint32_t t = 0; t <= 2000; t++) {
        bool nat = t <= 100 ? t % 5 == 0 : (t - 100) % 600 == 0;
        if (nat) { ch2(st, p, kB, make_ch2(t, { make_entry(7, t <= 100 ? 5 : 600, 0, 1, posx(t), 10, 0) })); natT.push_back(t); }
        type8(st, p, kB, t, ev, &ents);
    }
    int32_t hole = 0; { std::vector<uint32_t> all = natT; for (auto& e : ev) all.push_back(e.tick); hole = longest_hole(all, 0, 2000); }
    check(hole <= kMaxHole, "no hole above 30 ticks");
    double worst = 0; int pred = 0;
    for (size_t i = 0; i < ev.size(); i++) if (ev[i].predicted) { pred++; worst = std::max(worst, fabs(heavy_x(ents[i]) - posx(ev[i].tick))); }
    check(pred > 0 && worst < 1e-6, "predicted positions follow the motion (linear)");
    check(ev[0].flag == 1, "the run starts with flag=1");
    printf("  entries %zu (predicted %d), longest hole %d, worst position error %.6f\n", ev.size(), pred, hole, worst);
}
static void scenario_guard() {
    printf("[S3] guard: no native entry after tick 100 -> predictions end once the newest is 720 ticks old\n");
    State st; Params p = base_params(); std::vector<Ev> ev;
    for (uint32_t t = 0; t <= 1500; t++) {
        if (t <= 100 && t % 5 == 0) ch2(st, p, kB, make_ch2(t, { make_entry(7, 5, 0, 1, posx(t), 10, 0) }));
        type8(st, p, kB, t, ev);
    }
    int32_t maxAge = 0; uint32_t last = 0; for (auto& e : ev) { maxAge = std::max(maxAge, e.age); last = e.tick; }
    check(maxAge <= kMaxNativeGap, "no entry from a sample older than 720 ticks");
    check(last <= 100 + kMaxNativeGap, "nothing added after the guard");
    check(st.cnt.noPrediction > 0, "the due predictions past the guard are counted");
    printf("  last added tick %u, oldest sample used %d ticks\n", last, maxAge);
}
static void scenario_jump() {
    printf("[S4] jump: V moves 51 km between two samples (map wrap) -> no prediction across it\n");
    State st; Params p = base_params(); std::vector<Ev> ev;
    for (uint32_t t = 0; t <= 400; t++) {
        if (t <= 100 && t % 5 == 0) ch2(st, p, kB, make_ch2(t, { make_entry(7, 5, 0, 1, t == 100 ? 256000.0 : posx(t), 10, 0) }));
        type8(st, p, kB, t, ev);
    }
    int after = 0; for (auto& e : ev) if (e.tick > 100) after++;
    check(after == 0, "no entry predicted from samples 51 km apart");
    printf("  entries after the jump %d\n", after);
}
static void scenario_off() {
    printf("[S5] relay off: nothing added; V's next native entry gets flag=1 with its own X, the run ends\n");
    State st; Params p = base_params(); std::vector<Ev> ev; std::vector<uint8_t> stopFrame;
    for (uint32_t t = 0; t <= 600; t++) {
        if (t == 300) p.enabled = false;
        if (t % 5 == 0) ch2(st, p, kA, make_ch2(t, { make_entry(7, 5, 0, 1, posx(t), 10, 0) }));
        if (t % 85 == 0) {
            std::vector<uint8_t> r = ch2(st, p, kB, make_ch2(t, { make_entry(7, 85, 0, 1, posx(t), 10, 0) }));
            if (t == 340) stopFrame = r;
        }
        type8(st, p, kB, t, ev);
    }
    int after = 0; for (auto& e : ev) if (e.tick >= 300) after++;
    check(after == 0, "nothing added while off");
    rec::Entry18 e[4]; rec::Walk18 w = stopFrame.empty() ? rec::Walk18{ false, 0, 0 } : rec::walk18(stopFrame.data() + 8, (int)stopFrame.size() - 8, e, 4);
    check(w.full && e[0].flag == 1 && e[0].gap == 85, "stop: next native entry flag=1, X = the server's 85");
    check(!is_active(st, kB, 7) && st.cnt.stopWhy[1] == 1, "run ended (reason off)");
}
static void scenario_close_stop() {
    printf("[S6] stop without a snap when the server's X is close to gap (<= 2 x gap)\n");
    State st; Params p = base_params(); std::vector<Ev> ev; std::vector<uint8_t> stopFrame;
    for (uint32_t t = 0; t <= 300; t++) {
        if (t == 200) p.enabled = false;
        if (t % 5 == 0) ch2(st, p, kA, make_ch2(t, { make_entry(7, 5, 0, 1, posx(t), 10, 0) }));
        if (t % 8 == 3) {
            std::vector<uint8_t> r = ch2(st, p, kB, make_ch2(t, { make_entry(7, 8, 0, 1, posx(t), 10, 0) }));
            if (t == 203) stopFrame = r;
        }
        type8(st, p, kB, t, ev);
    }
    check(stopFrame.empty(), "native X 8 (<= 10): the stop entry goes out untouched");
    check(!is_active(st, kB, 7), "run ended");
}
static void scenario_removal_idle() {
    printf("[S7] removal (0x2C / 0x38) and idle entries end the pair / run\n");
    {
        State st; Params p = base_params(); std::vector<Ev> ev;
        for (uint32_t t = 0; t <= 400; t++) {
            if (t <= 100 && t % 5 == 0) ch2(st, p, kB, make_ch2(t, { make_entry(7, 5, 0, 1, posx(t), 10, 0) }));
            if (t == 150) { std::vector<uint8_t> b = make_removal(t, 0x2C, 7); on_type8(st, kB, b.data(), (int)b.size()); }
            type8(st, p, kB, t, ev);
        }
        int after = 0; for (auto& e : ev) if (e.tick > 150) after++;
        check(after == 0 && st.cnt.removed == 1, "0x2C: nothing added for the vehicle after it");
    }
    {
        State st; Params p = base_params(); std::vector<Ev> ev;
        for (uint32_t t = 0; t <= 400; t++) {
            if (t % 5 == 0) ch2(st, p, kA, make_ch2(t, { make_entry(7, 5, 0, 1, posx(t), 10, 0) }));
            if (t == 50) ch2(st, p, kB, make_ch2(t, { make_entry(7, 85, 0, 1, posx(t), 10, 0) }));
            if (t == 150) { std::vector<uint8_t> b = make_removal(t, 0x38, 7); on_type8(st, kB, b.data(), (int)b.size()); }
            type8(st, p, kB, t, ev);
        }
        int after = 0; for (auto& e : ev) if (e.tick > 150 && e.tick < 155) after++;
        check(after == 0, "0x38: the pair is gone until the server sends the vehicle to B again");
    }
    {
        State st; Params p = base_params(); std::vector<Ev> ev; std::vector<uint8_t> idleOut;
        for (uint32_t t = 0; t <= 400; t++) {
            if (t <= 150 && t % 5 == 0) ch2(st, p, kA, make_ch2(t, { make_entry(7, 5, 0, 1, posx(t), 10, 0) }));
            if (t == 160) ch2(st, p, kA, make_ch2(t, { make_entry(7, kIdleX, 1, 1, posx(150), 10, 0) }));
            if (t == 50) ch2(st, p, kB, make_ch2(t, { make_entry(7, 85, 0, 1, posx(t), 10, 0) }));
            if (t == 170) idleOut = ch2(st, p, kB, make_ch2(t, { make_entry(7, kIdleX, 1, 1, posx(150), 10, 0) }));
            type8(st, p, kB, t, ev);
        }
        int after = 0; for (auto& e : ev) if (e.tick > 160) after++;
        check(after == 0, "idle: nothing added once the vehicle is at rest");
        check(idleOut.empty() && !is_active(st, kB, 7), "idle entry to B left as it is, run ended");
    }
}
static void scenario_caps() {
    printf("[S8] caps: 4096 B per frame, bandwidth cap\n");
    {
        State st; Params p = base_params(); std::vector<Ev> ev;
        for (uint32_t t = 0; t <= 6; t++) {
            if (t % 5 == 0) {
                std::vector<std::vector<uint8_t>> a, b;
                for (int i = 0; i < 12; i++) { a.push_back(make_entry(1000 + i, 5, 0, 12, posx(t), 10, i)); if (t == 0) b.push_back(make_entry(1000 + i, 85, 0, 12, posx(t), 10, i)); }
                ch2(st, p, kA, make_ch2(t, a)); if (t == 0) ch2(st, p, kB, make_ch2(t, b));
            }
            type8(st, p, kB, t, ev);
        }
        int at5 = 0; for (auto& e : ev) if (e.tick == 5) at5++;
        // 12-body entry = 12 + 40 + 28*11 = 360 B; 17 + 11*360 = 3977 <= 4096 < 17 + 12*360
        check(at5 == 11, "12-body entries: the 4096 B cap admits 11 per message");
    }
    {
        State st; Params p = base_params(); p.capKbpsPerPeer = 1; std::vector<Ev> ev;
        for (uint32_t t = 0; t <= 130; t++) {
            if (t % 5 == 0) ch2(st, p, kA, make_ch2(t, { make_entry(7, 5, 0, 2, posx(t), 10, 0) }));
            if (t == 0) ch2(st, p, kB, make_ch2(t, { make_entry(7, 85, 0, 2, posx(t), 10, 0) }));
            type8(st, p, kB, t, ev);
        }
        // cap = 1 kbit/s over a 60-tick window = 125 B; one 97 B message per window
        check(ev.size() == 3, "bandwidth cap: one message per 60-tick window");
    }
}
static void scenario_same_tick() {
    printf("[S9] no entry at the tick of a native entry to the recipient; ch2 rewrite touches X only\n");
    State st; Params p = base_params(); std::vector<Ev> ev; bool onlyX = true;
    for (uint32_t t = 0; t <= 400; t++) {
        if (t % 5 == 0) ch2(st, p, kA, make_ch2(t, { make_entry(7, 5, 0, 2, posx(t), 10, 0) }));
        if (t % 37 == 0) {
            std::vector<uint8_t> f = make_ch2(t, { make_entry(7, 37, 0, 2, posx(t), 10, 0), make_entry(8, 37, 0, 2, 1, 2, 3) });
            std::vector<uint8_t> r = ch2(st, p, kB, f);
            if (!r.empty()) {                                 // both vehicles run (V by A's samples, 8 by prediction): X bytes only
                rec::Entry18 e[4]; rec::Walk18 w = rec::walk18(f.data() + 8, (int)f.size() - 8, e, 4);
                for (size_t k = 0; k < f.size(); k++) {
                    bool inX = false; for (int i = 0; i < w.entries; i++) if (k == 8 + (size_t)e[i].off + 5 || k == 8 + (size_t)e[i].off + 6) inX = true;
                    if (f[k] != r[k] && !inX) onlyX = false;
                }
            }
        }
        type8(st, p, kB, t, ev);
    }
    int same = 0; for (auto& e : ev) if (e.tick % 37 == 0) same++;
    check(same == 0, "no added entry at a native entry's tick");
    check(onlyX, "rewrite changes only the running pair's X bytes");
}
static int run_unit_tests() {
    scenario_real(); scenario_predict(); scenario_guard(); scenario_jump(); scenario_off(); scenario_close_stop();
    scenario_removal_idle(); scenario_caps(); scenario_same_tick();
    printf("unit scenarios: %s\n", g_fail ? "FAILED" : "all ok");
    return g_fail;
}

// ---------- capture replay ----------
struct PairStream { std::vector<uint32_t> nat, added; };
// --dump FILE: one line per edited frame (FNV-1a 64 of every output byte), for byte-identical checks across refactors.
static FILE* g_dump = nullptr;
static FILE* g_raw = nullptr;
static uint64_t fnv64(const uint8_t* q, size_t n) { uint64_t h = 1469598103934665603ull; for (size_t i = 0; i < n; i++) { h ^= q[i]; h *= 1099511628211ull; } return h; }
static void write_raw(uint64_t seq, uint64_t sid, int32_t ch, uint32_t tick, const uint8_t* bytes, uint32_t length) {
    if (!g_raw) return;
    fwrite(&seq, sizeof seq, 1, g_raw); fwrite(&sid, sizeof sid, 1, g_raw); fwrite(&ch, sizeof ch, 1, g_raw);
    fwrite(&tick, sizeof tick, 1, g_raw); fwrite(&length, sizeof length, 1, g_raw);
    if (length) fwrite(bytes, 1, length, g_raw);
}

int main(int argc, char** argv) {
    if (argc < 2) { printf("usage: test_relay18 <file.swcap> [--off] [--gap N] [--dump FILE] [--legacy|--pre1528]\n"); return 1; }
    bool off = false; int gap = 5;
    for (int i = 2; i < argc; i++) {
        rec::era_flag(argv[i]);
        if (!strcmp(argv[i], "--off")) off = true;
        else if (!strcmp(argv[i], "--gap") && i + 1 < argc) gap = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--dump") && i + 1 < argc) g_dump = fopen(argv[++i], "w");
        else if (!strcmp(argv[i], "--raw") && i + 1 < argc) g_raw = fopen(argv[++i], "wb");
    }
    int unit = run_unit_tests();
    if (unit) { printf("RESULT: FAIL (unit)\n"); return 2; }

    FILE* f = fopen(argv[1], "rb");
    if (!f) { printf("cannot open %s\n", argv[1]); return 1; }
    char hdr[7] = {0}; fread(hdr, 1, 6, f);
    if (hdr[0] != 'S' || hdr[5] != 0x02) { printf("not SWCAP v2\n"); fclose(f); return 1; }

    Params p = base_params(); p.enabled = !off; p.gap = gap;
    State st;
    uint64_t ch2Full = 0, ch2Edited = 0, t8 = 0, t8Edited = 0, addedEnt = 0, addedBytes = 0;
    uint64_t chkBytesBad = 0, chkPrefixBad = 0, chkMsgBad = 0, chkXBad = 0, chkFlagBad = 0, chkRewriteBad = 0, chkAgeBad = 0, chkSameTick = 0;
    std::map<std::pair<uint64_t, uint32_t>, PairStream> streams;
    std::map<std::pair<uint64_t, uint32_t>, bool> running;          // test's own view: a flag=1 entry went out, no stop yet
    std::vector<uint8_t> buf;
    for (;;) {
        uint8_t dir; if (fread(&dir, 1, 1, f) != 1) break;
        uint64_t seq, tickMs, sid; int32_t ch, flags_; uint32_t orig, stored;
        if (fread(&seq, 8, 1, f) != 1 || fread(&tickMs, 8, 1, f) != 1 || fread(&sid, 8, 1, f) != 1 ||
            fread(&ch, 4, 1, f) != 1 || fread(&flags_, 4, 1, f) != 1 || fread(&orig, 4, 1, f) != 1 || fread(&stored, 4, 1, f) != 1) break;
        buf.resize(stored); if (stored && fread(buf.data(), 1, stored, f) != stored) break;
        if (dir != 0 || stored != orig || stored < 28) continue;
        if (*reinterpret_cast<const uint32_t*>(buf.data()) != 0) continue;      // frag == 0 only (as the hook)
        if (rec::U32(buf.data(), (int)stored, 4) != stored - 8) continue;
        // ---- ch2 msgType 18 ----
        if (ch == 2 && stored - 8 >= 24 && rec::U32(buf.data(), (int)stored, 12) == 18) {
            std::vector<rec::Entry18> es(kMaxFrameEnt);
            rec::Walk18 w = rec::walk18(buf.data() + 8, (int)stored - 8, es.data(), kMaxFrameEnt);
            if (!w.full || w.entries > kMaxFrameEnt) continue;
            ch2Full++;
            uint32_t ftick = rec::U32(buf.data(), (int)stored, 16);
            for (int i = 0; i < w.entries; i++) if (usable_sample(es[i])) streams[{ sid, es[i].vehicleId }].nat.push_back(ftick);
            uint32_t nc = 0; uint8_t* c = on_ch2(st, p, sid, buf.data(), stored, es.data(), w.entries, nc);
            if (c) {
                ch2Edited++;
                std::vector<rec::Entry18> ed(kMaxFrameEnt);
                rec::Walk18 we = rec::walk18(c + 8, (int)nc - 8, ed.data(), kMaxFrameEnt);
                bool good = we.full && we.entries == w.entries && nc == stored;
                for (int i = 0; i < w.entries && good; i++) {
                    auto key = std::make_pair(sid, es[i].vehicleId);
                    bool xd = ed[i].gap != es[i].gap, fd = ed[i].flag != es[i].flag;
                    if (xd && (ed[i].gap != gap_of(p) || !running[key])) good = false;               // X -> gap on a run only
                    if (fd) { if (ed[i].flag != 1 || !running[key]) good = false; running[key] = false; }   // stop snap ends it
                    for (int k = es[i].off; k < es[i].off + es[i].len && good; k++) {
                        bool editable = k == es[i].off + 5 || k == es[i].off + 6 || k == es[i].off + 7;
                        if (!editable && buf[8 + k] != c[8 + k]) good = false;
                    }
                }
                if (!good) chkRewriteBad++;
                if (g_dump) fprintf(g_dump, "R %llu %u %u %016llx\n", (unsigned long long)sid, ftick, nc, (unsigned long long)fnv64(c, nc));
                write_raw(seq, sid, ch, ftick, c, nc);
                free(c);
            } else write_raw(seq, sid, ch, ftick, buf.data(), stored);
            for (int i = 0; i < w.entries; i++) running[{ sid, es[i].vehicleId }] = is_active(st, sid, es[i].vehicleId);
            continue;
        }
        // ---- type-8 frame to this recipient: removals, then the append ----
        if (ch == 0 && stored - 8 >= 20 && rec::U32(buf.data(), (int)stored, 12) == 8) {
            t8++;
            uint32_t tick = rec::U32(buf.data(), (int)stored, 16);
            if (rec::walk(buf.data() + 8, (int)stored - 8).full) on_type8(st, sid, buf.data() + 8, (int)stored - 8);
            std::vector<Added> log; uint32_t nc = 0;
            uint8_t* c = apply_type8(st, p, sid, tick, buf.data(), stored, nc, &log);
            if (!c) { write_raw(seq, sid, ch, tick, buf.data(), stored); continue; }
            t8Edited++;
            if (g_dump) fprintf(g_dump, "A %llu %u %u %016llx\n", (unsigned long long)sid, tick, nc, (unsigned long long)fnv64(c, nc));
            write_raw(seq, sid, ch, tick, c, nc);
            bool prefOk = nc > stored && rec::U32(c, (int)nc, 0) == 0 && rec::U32(c, (int)nc, 4) == nc - 8 &&
                          rec::U32(c, (int)nc, 8) == rec::U32(buf.data(), (int)stored, 8) + 1 &&
                          memcmp(c + 12, buf.data() + 12, stored - 12) == 0;
            if (!prefOk) chkPrefixBad++;
            std::vector<uint8_t> chk(4 + (nc - stored)); uint32_t one = 1; memcpy(chk.data(), &one, 4);
            memcpy(chk.data() + 4, c + stored, nc - stored);
            std::vector<rec::Entry18> me(64);
            rec::Walk18 wm = rec::walk18(chk.data(), (int)chk.size(), me.data(), 64);
            bool msgOk = wm.full && wm.entries == (int)log.size() && rec::U32(chk.data(), (int)chk.size(), 4) == 18 &&
                         rec::U32(chk.data(), (int)chk.size(), 8) == tick && rec::U32(chk.data(), (int)chk.size(), 16) == tick;
            if (!msgOk) chkMsgBad++;
            if (nc - stored > kMaxAppendBytes) chkBytesBad++;
            addedBytes += nc - stored;
            for (size_t i = 0; i < log.size(); i++) {
                const Added& a = log[i];
                auto key = std::make_pair(sid, a.vid);
                const rec::Entry18* e = i < (size_t)wm.entries ? &me[i] : nullptr;
                if (!e || e->gap != gap_of(p) || e->flag != a.flag) chkXBad++;
                if (a.flag != (running[key] ? 0 : 1)) chkFlagBad++;                          // flag=1 exactly on a run's first entry
                if (a.age < 0 || a.age > kMaxNativeGap) chkAgeBad++;
                auto& s = streams[key];
                if (!s.nat.empty() && s.nat.back() == tick) chkSameTick++;
                s.added.push_back(tick);
                running[key] = true;
                addedEnt++;
            }
            free(c);
        }
    }
    fclose(f);
    if (g_raw) fclose(g_raw);
    // holes above kMaxHole in each pair's stream, native only vs with the added entries (from its first native entry to
    // its last one: past that the vehicle left the recipient or the capture ended)
    uint64_t holesNat = 0, holesRelay = 0, frozeNat = 0, frozeRelay = 0;
    for (auto& [key, s] : streams) {
        if (s.nat.size() < 2) continue;
        uint32_t a = s.nat.front(), b = s.nat.back();
        auto count = [&](std::vector<uint32_t> t, uint64_t& holes, uint64_t& froze) {
            std::sort(t.begin(), t.end());
            for (size_t i = 1; i < t.size(); i++) {
                if (t[i] < a || t[i] > b) continue;
                int32_t h = (int32_t)(t[i] - t[i - 1]);
                if (h > kMaxHole) { holes++; froze += (uint64_t)(h - kMaxHole); }
            }
        };
        count(s.nat, holesNat, frozeNat);
        std::vector<uint32_t> all = s.nat; all.insert(all.end(), s.added.begin(), s.added.end());
        count(all, holesRelay, frozeRelay);
    }
    printf("capture %s: ch2 msgType18 frames (full walk) %llu, type-8 frames %llu, relay %s, gap %d\n", argv[1],
           (unsigned long long)ch2Full, (unsigned long long)t8, off ? "OFF" : "ON", gap_of(p));
    printf("  type-8 frames with an added message %llu, entries %llu (real %llu, predicted %llu), bytes %llu\n",
           (unsigned long long)t8Edited, (unsigned long long)addedEnt, (unsigned long long)st.cnt.entriesReal,
           (unsigned long long)st.cnt.entriesPredicted, (unsigned long long)addedBytes);
    printf("  ch2 frames edited %llu (X rewritten %llu), runs started %llu / stopped %llu (snap %llu; off %llu, no data %llu, idle %llu)\n",
           (unsigned long long)ch2Edited, (unsigned long long)st.cnt.ch2Rewrites, (unsigned long long)st.cnt.pairsStarted,
           (unsigned long long)st.cnt.pairsStopped, (unsigned long long)st.cnt.snapsStop, (unsigned long long)st.cnt.stopWhy[1],
           (unsigned long long)st.cnt.stopWhy[2], (unsigned long long)st.cnt.stopWhy[3]);
    printf("  no prediction possible %llu, budget skips %llu, refused %llu, removed %llu, held for a same-tick native %llu\n",
           (unsigned long long)st.cnt.noPrediction, (unsigned long long)st.cnt.budgetSkips, (unsigned long long)st.cnt.refusedAppends,
           (unsigned long long)st.cnt.removed, (unsigned long long)st.cnt.deferredSameTick);
    printf("  holes > %d ticks (the client freezes): native only %llu (%llu ticks frozen) -> with the relay %llu (%llu ticks)\n",
           kMaxHole, (unsigned long long)holesNat, (unsigned long long)frozeNat, (unsigned long long)holesRelay, (unsigned long long)frozeRelay);
    struct Row { const char* name; uint64_t v; } rows[] = {
        { "entry bytes <= 4096 per frame", chkBytesBad }, { "prefix unchanged (bodyLen/count only)", chkPrefixBad },
        { "message walks, tick = frame tick", chkMsgBad }, { "added X = gap, flag as logged", chkXBad },
        { "flag=1 exactly on a run's first entry", chkFlagBad }, { "sample used at most 720 ticks old", chkAgeBad },
        { "no added entry after a same-tick native", chkSameTick }, { "ch2 edit: X -> gap / stop flag on runs only", chkRewriteBad } };
    uint64_t total = 0;
    for (auto& r : rows) { printf("  check %-42s %s (%llu)\n", r.name, r.v ? "FAIL" : "ok", (unsigned long long)r.v); total += r.v; }
    if (g_dump) fclose(g_dump);
    if (total) { printf("RESULT: FAIL (%llu violations)\n", (unsigned long long)total); return 2; }
    printf("RESULT: ok\n");
    return 0;
}
