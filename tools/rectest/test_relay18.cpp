// test_relay18 — offline check of the msgType 18 relay (src/hook/relay18.h), the same code the DLL runs.
//   1. synthetic scenarios, run first, always;
//   2. replay of a .swcap in order (ch2 msgType 18 frames -> on_ch2, type-8 frames -> on_type8 + apply_type8), checking
//      every edit made on the way (client 0x2F frames -> on_peer_pos), and comparing each (recipient, vehicle) sample
//      stream with and without the relay through a model of the client's D (frozen_ticks).
// Usage: test_relay18 <file.swcap> [--off] [--dump FILE] [--raw FILE] [--legacy|--pre1528]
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

struct Ev { uint32_t tick, vid; uint16_t x; bool bridged; int32_t age; };
static const uint64_t kB = 100, kA = 200;                 // recipient, source
static Params base_params() { Params p; p.enabled = true; p.budgetWindow = 60; p.capKbpsPerPeer = 2000; return p; }
static void at(State& st, uint64_t sid, double x) { const double p[3] = { x, 10, 0 }; on_peer_pos(st, sid, p); }
static double posx(uint32_t t) { return 0.01 * t; }      // slow: the distances (and so X) stay put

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
    for (const Added& a : log) ev.push_back(Ev{ t, a.vid, a.x, a.bridged, a.age });
}
// Longest hole (ticks) in B's sample stream of `vid` between `from` and `to`: native ticks + added ticks.
static int32_t longest_hole(std::vector<uint32_t> ticks, uint32_t from, uint32_t to) {
    ticks.push_back(from); ticks.push_back(to);
    std::sort(ticks.begin(), ticks.end());
    int32_t m = 0;
    for (size_t i = 1; i < ticks.size(); i++) if (ticks[i] >= from && ticks[i] <= to) m = std::max<int32_t>(m, (int32_t)(ticks[i] - ticks[i - 1]));
    return m;
}

// Ticks the client spends frozen, replaying its D from the (tick, X) of the entries it got: D drifts kDRate a tick
// toward the newest X (D = X on the first), and the vehicle freezes while now - newest > D + kMaxHole.
static int32_t frozen_ticks(std::vector<std::pair<uint32_t, uint16_t>> got, uint32_t to) {
    if (got.empty()) return 0;
    std::sort(got.begin(), got.end());
    double D = got[0].second; uint16_t X = got[0].second; uint32_t newest = got[0].first; size_t k = 1; int32_t frozen = 0;
    for (uint32_t t = got[0].first + 1; t <= to; t++) {
        D += (X - D) * kDRate;
        while (k < got.size() && got[k].first <= t) { X = got[k].second; newest = got[k].first; k++; }
        if ((double)(t - newest) > D + kMaxHole) frozen++;
    }
    return frozen;
}

// ---------- synthetic scenarios ----------
// V sits near x = 0 (drifting 0.01 m/tick unless a scenario moves it). A's player stands at x = 0, B's at x = 3000.
static rec::Entry18 ent0(const std::vector<uint8_t>& frame) { rec::Entry18 e[4] = {}; rec::walk18(frame.data() + 8, (int)frame.size() - 8, e, 4); return e[0]; }
static double heavy_x(const std::vector<uint8_t>& ent) { double q[3]; memcpy(q, ent.data() + 12 + 16, 24); return q[0]; }
static void scenario_relay(bool positions) {
    printf("[S1%s] A gets V every 5 ticks (X 5), B every 294 -> B also gets A's samples, X 5; B's native X -> 5\n", positions ? "" : "b (no 0x2F)");
    State st; Params p = base_params(); std::vector<Ev> ev; std::vector<uint32_t> natT;
    if (positions) { at(st, kA, 0); at(st, kB, 3000); }
    for (uint32_t t = 0; t <= 900; t++) {
        if (t % 5 == 0) ch2(st, p, kA, make_ch2(t, { make_entry(7, 5, 0, 2, posx(t), 10, 0) }));
        if (t % 294 == 0) {
            std::vector<uint8_t> r = ch2(st, p, kB, make_ch2(t, { make_entry(7, 294, 0, 2, posx(t), 10, 0) }));
            natT.push_back(t);
            if (t > 0) check(!r.empty() && ent0(r).gap == 5 && ent0(r).flag == 0, "native X 294 lowered to 5, no flag");
        }
        type8(st, p, kB, t, ev);
    }
    int xbad = 0, br = 0; for (auto& e : ev) { if (e.x != 5) xbad++; if (e.bridged) br++; }
    check(xbad == 0 && br == 0, "relayed entries carry X 5, nothing bridged");
    std::vector<uint32_t> all = natT; for (auto& e : ev) all.push_back(e.tick);
    int32_t hole = longest_hole(all, 10, 900);
    check(hole <= 5, "B's stream has no hole above 5");
    printf("  entries %zu, longest hole %d\n", ev.size(), hole);
}
static void scenario_min_x() {
    printf("[S2] A's X 94, B's 294 -> relayed X 94\n");
    State st; Params p = base_params(); std::vector<Ev> ev;
    for (uint32_t t = 0; t <= 1200; t++) {
        if (t % 94 == 0) ch2(st, p, kA, make_ch2(t, { make_entry(7, 94, 0, 1, posx(t), 10, 0) }));
        if (t % 294 == 0) ch2(st, p, kB, make_ch2(t, { make_entry(7, 294, 0, 1, posx(t), 10, 0) }));
        type8(st, p, kB, t, ev);
    }
    int xbad = 0; for (auto& e : ev) if (e.x != 94) xbad++;
    check(ev.size() >= 8 && xbad == 0, "X 94 on every entry");
}
static void scenario_equal() {
    printf("[S3] A and B both get V every 294, 147 ticks apart -> B gets A's samples too, X 294, B's native untouched\n");
    State st; Params p = base_params(); std::vector<Ev> ev; bool rewritten = false;
    for (uint32_t t = 0; t <= 1500; t++) {
        if (t % 294 == 147) ch2(st, p, kA, make_ch2(t, { make_entry(7, 294, 0, 1, posx(t), 10, 0) }));
        if (t % 294 == 0) if (!ch2(st, p, kB, make_ch2(t, { make_entry(7, 294, 0, 1, posx(t), 10, 0) })).empty()) rewritten = true;
        type8(st, p, kB, t, ev);
    }
    int bad = 0; for (auto& e : ev) if (e.x != 294 || e.bridged) bad++;
    check(ev.size() >= 4 && bad == 0, "A's samples added with X 294");
    check(!rewritten, "B's native entries untouched");
}
static void scenario_steady_sparse() {
    printf("[S4] only B gets V, steadily every 294 (D ~ 294) -> nothing added: the client never runs dry\n");
    State st; Params p = base_params(); std::vector<Ev> ev;
    at(st, kB, 3000);
    for (uint32_t t = 0; t <= 2000; t++) {
        if (t % 294 == 0) ch2(st, p, kB, make_ch2(t, { make_entry(7, 294, 0, 1, 0.5 * t, 10, 0) }));
        type8(st, p, kB, t, ev);
    }
    check(ev.empty(), "no bridge while B's own feed keeps D + 30 ahead");
}
static void scenario_bridge() {
    printf("[S5] V recedes from B: X 5 until tick 100, then 300-tick holes -> bridges before each freeze, on the line\n");
    State st; Params p = base_params(); std::vector<Ev> ev; std::vector<std::vector<uint8_t>> ents;
    std::vector<std::pair<uint32_t, uint16_t>> natOnly, got;
    at(st, kB, -3000);                                            // V (0.5 m/tick away from B) is 3000..3650 m off: X 294..359
    for (uint32_t t = 0; t <= 1300; t++) {
        bool nat = t <= 100 ? t % 5 == 0 : (t - 100) % 300 == 0;
        uint16_t x = t <= 100 ? 5 : 300;
        if (nat) { ch2(st, p, kB, make_ch2(t, { make_entry(7, x, 0, 1, 0.5 * t, 10, 0) })); natOnly.push_back({ t, x }); got.push_back({ t, x }); }
        size_t n0 = ev.size();
        type8(st, p, kB, t, ev, &ents);
        for (size_t i = n0; i < ev.size(); i++) got.push_back({ t, ev[i].x });
    }
    int32_t fNat = frozen_ticks(natOnly, 1300), fRelay = frozen_ticks(got, 1300);
    double worst = 0; int br = 0, xbad = 0;
    for (size_t i = 0; i < ev.size(); i++) { if (ev[i].bridged) br++; if (ev[i].x < 290 || ev[i].x > 365) xbad++; worst = std::max(worst, fabs(heavy_x(ents[i]) - 0.5 * ev[i].tick)); }
    check(fNat > 0 && fRelay == 0, "the client never freezes (it does without the bridges)");
    check(br == (int)ev.size() && worst < 1e-6, "all bridged, on the vehicle's line");
    check(xbad == 0, "bridge X = B's interval by its distance (294..359)");
    printf("  bridges %d at", br); for (auto& e : ev) printf(" %u", e.tick);
    printf("\n  frozen ticks without -> with: %d -> %d\n", fNat, fRelay);
}
static void scenario_guards() {
    printf("[S6] no bridge: from a sample older than 720 ticks, across a 51 km jump, for a vehicle at rest\n");
    {
        State st; Params p = base_params(); std::vector<Ev> ev;
        for (uint32_t t = 0; t <= 1500; t++) {
            if (t <= 100 && t % 5 == 0) ch2(st, p, kB, make_ch2(t, { make_entry(7, 5, 0, 1, 0.5 * t, 10, 0) }));
            type8(st, p, kB, t, ev);
        }
        int32_t maxAge = 0; for (auto& e : ev) maxAge = std::max(maxAge, e.age);
        check(!ev.empty() && maxAge <= kMaxNativeGap, "bridges end once the newest real sample is 720 ticks old");
    }
    {
        State st; Params p = base_params(); std::vector<Ev> ev;
        for (uint32_t t = 0; t <= 400; t++) {
            if (t <= 100 && t % 5 == 0) ch2(st, p, kB, make_ch2(t, { make_entry(7, 5, 0, 1, t == 100 ? 256000.0 : 0.5 * t, 10, 0) }));
            type8(st, p, kB, t, ev);
        }
        check(ev.empty(), "no bridge from samples 51 km apart");
    }
    {
        State st; Params p = base_params(); std::vector<Ev> ev;
        for (uint32_t t = 0; t <= 400; t++) {
            if (t <= 100 && t % 5 == 0) ch2(st, p, kB, make_ch2(t, { make_entry(7, 5, 0, 1, 12.0, 10, 0) }));
            type8(st, p, kB, t, ev);
        }
        check(ev.empty(), "no bridge for a vehicle at rest");
    }
}
static void scenario_off() {
    printf("[S7] relay off: nothing added, nothing rewritten\n");
    State st; Params p = base_params(); p.enabled = false; std::vector<Ev> ev; bool rewritten = false;
    for (uint32_t t = 0; t <= 900; t++) {
        if (t % 5 == 0) ch2(st, p, kA, make_ch2(t, { make_entry(7, 5, 0, 1, posx(t), 10, 0) }));
        if (t % 294 == 0) if (!ch2(st, p, kB, make_ch2(t, { make_entry(7, 294, 0, 1, posx(t), 10, 0) })).empty()) rewritten = true;
        type8(st, p, kB, t, ev);
    }
    check(ev.empty() && !rewritten, "off: the frames go out as they are");
}
static void scenario_removal_idle() {
    printf("[S8] removal (0x2C / 0x38) and idle entries stop the additions\n");
    {
        State st; Params p = base_params(); std::vector<Ev> ev;
        for (uint32_t t = 0; t <= 400; t++) {
            if (t % 5 == 0) ch2(st, p, kA, make_ch2(t, { make_entry(7, 5, 0, 1, posx(t), 10, 0) }));
            if (t == 0) ch2(st, p, kB, make_ch2(t, { make_entry(7, 294, 0, 1, posx(t), 10, 0) }));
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
            if (t == 50) ch2(st, p, kB, make_ch2(t, { make_entry(7, 294, 0, 1, posx(t), 10, 0) }));
            if (t == 150) { std::vector<uint8_t> b = make_removal(t, 0x38, 7); on_type8(st, kB, b.data(), (int)b.size()); }
            type8(st, p, kB, t, ev);
        }
        int after = 0; for (auto& e : ev) if (e.tick > 150) after++;
        check(after == 0, "0x38: the pair is gone until the server sends the vehicle to B again");
    }
    {
        State st; Params p = base_params(); std::vector<Ev> ev;
        for (uint32_t t = 0; t <= 400; t++) {
            if (t <= 150 && t % 5 == 0) ch2(st, p, kA, make_ch2(t, { make_entry(7, 5, 0, 1, posx(t), 10, 0) }));
            if (t == 160) ch2(st, p, kA, make_ch2(t, { make_entry(7, kIdleX, 1, 1, posx(150), 10, 0) }));
            if (t == 50) ch2(st, p, kB, make_ch2(t, { make_entry(7, 294, 0, 1, posx(t), 10, 0) }));
            type8(st, p, kB, t, ev);
        }
        int after = 0; for (auto& e : ev) if (e.tick > 160) after++;
        check(after == 0, "idle: nothing added once the vehicle is at rest");
    }
}
static void scenario_caps() {
    printf("[S9] caps: 4096 B per frame, bandwidth cap\n");
    {
        State st; Params p = base_params(); std::vector<Ev> ev;
        for (uint32_t t = 0; t <= 6; t++) {
            if (t % 5 == 0) {
                std::vector<std::vector<uint8_t>> a, b;
                for (int i = 0; i < 12; i++) { a.push_back(make_entry(1000 + i, 5, 0, 12, posx(t), 10, i)); if (t == 0) b.push_back(make_entry(1000 + i, 294, 0, 12, posx(t), 10, i)); }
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
            if (t == 0) ch2(st, p, kB, make_ch2(t, { make_entry(7, 294, 0, 2, posx(t), 10, 0) }));
            type8(st, p, kB, t, ev);
        }
        // cap = 1 kbit/s over a 60-tick window = 125 B; one 97 B message per window
        check(ev.size() == 3, "bandwidth cap: one message per 60-tick window");
    }
}
static void scenario_same_tick() {
    printf("[S10] no entry at the tick of a native entry to the recipient; ch2 rewrite touches X only\n");
    State st; Params p = base_params(); std::vector<Ev> ev; bool onlyX = true;
    for (uint32_t t = 0; t <= 400; t++) {
        if (t % 5 == 0) ch2(st, p, kA, make_ch2(t, { make_entry(7, 5, 0, 2, posx(t), 10, 0) }));
        if (t % 37 == 0) {
            std::vector<uint8_t> f = make_ch2(t, { make_entry(7, 294, 0, 2, posx(t), 10, 0), make_entry(8, 294, 0, 2, 1, 2, 3) });
            std::vector<uint8_t> r = ch2(st, p, kB, f);
            if (!r.empty()) {                                 // vehicle 7 has a denser source: its X bytes only
                rec::Entry18 e[4]; rec::walk18(f.data() + 8, (int)f.size() - 8, e, 4);
                size_t x0 = 8 + (size_t)e[0].off + 5;
                for (size_t k = 0; k < f.size(); k++) if (f[k] != r[k] && k != x0 && k != x0 + 1) onlyX = false;
            }
        }
        type8(st, p, kB, t, ev);
    }
    int same = 0; for (auto& e : ev) if (e.tick % 37 == 0) same++;
    check(same == 0, "no added entry at a native entry's tick");
    check(onlyX, "rewrite changes only vehicle 7's X bytes");
}
// ---------- external source runs (plug-in put_external): silent when they pass, so the capture output stays the same ----------
// V = vehicle 7, 3000 m from A and from B (X 294 for both); the plug-in (owner 1) feeds V's poses at posx(t).
static uint16_t ent_x(const std::vector<uint8_t>& e) { uint16_t x; memcpy(&x, e.data() + 5, 2); return x; }
static void ext_feed(State& st, uint32_t t) {
    const double pos[3] = { posx(t), 10, 0 }; const float rot[4] = { 0, 0, 0, 1 };
    observe_external(st, 1, 7, t, pos, rot, 5);
}
static std::vector<uint8_t> nat294(State& st, const Params& p, uint64_t sid, uint32_t t) {   // a native entry of V at X 294
    return ch2(st, p, sid, make_ch2(t, { make_entry(7, 294, 0, 1, posx(t), 10, 0) }));
}
// A recipient the server already feeds at the finest cadence (X 5) gets nothing from an external source, even while the
// source is fed every tick and the frame goes out before the native entry of the tick (as in a real session: 114641 on
// 2026-12-18 got an added pose beside every native one, the same tick, and shook). Once the server's X to it widens,
// the run starts at X 5 without flag 1: the client's D is already about 5, and flag 1 would make it drop the samples it
// holds (the trail split on 2026-12-18 04:41, gone without it at 04:44).
static void scenario_ext_near() {
    State st; Params p = base_params(); std::vector<Ev> ev; std::vector<std::vector<uint8_t>> ents;
    at(st, kB, 10);
    const uint32_t TW = 400;                                    // the server's X to B widens from 5 to 30 here
    for (uint32_t t = 0; t <= 700; t++) {
        if (t >= 100) ext_feed(st, t);
        type8(st, p, kB, t, ev, &ents);                        // the type-8 frame of the tick goes out first
        if (t < TW ? t % 5 == 0 : t % 30 == 0)
            ch2(st, p, kB, make_ch2(t, { make_entry(7, (uint16_t)(t < TW ? 5 : 30), 0, 1, posx(t), 10, 0) }));
    }
    int nearAdds = 0, farAdds = 0, firstFlag = -1;
    for (size_t i = 0; i < ev.size(); i++) {
        if (ev[i].vid != 7) continue;
        if (ev[i].tick < TW) nearAdds++;
        else { if (farAdds == 0 && i < ents.size()) firstFlag = ents[i][7]; farAdds++; }
    }
    check(nearAdds == 0, "near: nothing added from the external source while the server's X to B is 5");
    check(farAdds > 0 && firstFlag == 0, "near: once the server's X to B widens, the run starts without flag 1 (D is already about 5)");
}
// Steam refuses the copy that carries a run's stop (flag 1 at X 294), and the source is fed again before B's next native
// entry of V. B's client got neither the stop nor its X: its D is still about 5, so the new run starts without flag 1
// (flag 1 would make it drop the samples it holds and jump). The refusal must take back the D estimate the stop set.
static void scenario_ext_refused_stop_reacquire() {
    State st; Params p = base_params(); std::vector<Ev> ev; std::vector<std::vector<uint8_t>> ents;
    at(st, kA, 3000); at(st, kB, 3000);
    bool stopSeen = false;
    for (uint32_t t = 0; t <= 1000; t++) {
        if (t >= 400 && t < 700 && t % 5 == 0) ext_feed(st, t);
        if (t == 700) drop_external(st, 1, 7);
        if (t >= 885 && t % 5 == 0) ext_feed(st, t);
        if (t % 294 == 0) {
            nat294(st, p, kA, t);
            std::vector<uint8_t> rB = nat294(st, p, kB, t);
            if (t == 882) {
                stopSeen = !rB.empty() && ent0(rB).flag == 1;
                ch2_sent(st, kB, 882, true, 3);                // refused: nothing of it reached B
            }
        }
        type8(st, p, kB, t, ev, &ents);
    }
    check(stopSeen, "refused stop: the stop copy is built (flag 1)");
    size_t first = ev.size();
    for (size_t i = 0; i < ev.size(); i++) if (ev[i].vid == 7 && ev[i].tick > 882 && (first == ev.size() || ev[i].tick < ev[first].tick)) first = i;
    check(first < ev.size(), "refused stop, source again: the new run starts");
    check(first < ev.size() && ents[first][7] == 0, "refused stop, source again: B's D is still about 5, no flag");
}
// A2 + A3 + A4 on the bytes: a run (X 5, its first entry flag 1, native X 5), no bridge, the stop (flag 1 once) on the
// next native entry after drop_external, and Steam's refusal of that copy takes the stop back.
static void scenario_ext_run() {
    State st; Params p = base_params(); std::vector<Ev> ev; std::vector<std::vector<uint8_t>> ents;
    at(st, kA, 3000); at(st, kB, 3000);
    const uint32_t T0 = 400, T1 = 700;
    for (uint32_t t = 0; t <= 1300; t++) {
        if (t >= T0 && t < T1 && t % 5 == 0) ext_feed(st, t);
        if (t == T1) drop_external(st, 1, 7);
        if (t % 294 == 0) {
            nat294(st, p, kA, t);
            std::vector<uint8_t> rB = nat294(st, p, kB, t);
            if (t == 588) check(!rB.empty() && ent0(rB).gap == 5 && ent0(rB).flag == 0, "run: B's native entry of V goes out at X 5");
            if (t == 882) {
                check(!rB.empty() && ent0(rB).gap == 294 && ent0(rB).flag == 1, "stop: B's next native entry of V is flag 1 at its X");
                // Steam refused that copy (called, EResult != 1): the stop is owed again, so the same native entry carries it.
                ch2_sent(st, kB, 882, true, 3);
                std::vector<uint8_t> again = nat294(st, p, kB, 882);
                check(!again.empty() && ent0(again).flag == 1, "refused copy: the stop is sent again");
                // The copy never reached Steam (rc 1 but not called): the stop is owed again too.
                ch2_sent(st, kB, 882, false, 1);
                std::vector<uint8_t> again2 = nat294(st, p, kB, 882);
                check(!again2.empty() && ent0(again2).flag == 1, "copy not handed to Steam: the stop is sent again");
                ch2_sent(st, kB, 882, true, 1);
            }
            // (an empty result = nothing edited: the server's own entry, flag 0, goes out as it is)
            if (t == 1176) check(rB.empty() || ent0(rB).flag == 0, "stop: sent once, the native entry after it is flag 0");
        }
        type8(st, p, kB, t, ev, &ents);
    }
    // A2 on the added entries of the run: X 5, no bridge, the first one flag 1, the rest flag 0.
    int run = 0, xbad = 0, br = 0, flagBad = 0; uint32_t firstTick = 0; bool haveFirst = false;
    for (size_t i = 0; i < ev.size(); i++) {
        if (ev[i].tick < T0 || ev[i].tick >= T1) continue;
        run++;
        if (ev[i].x != 5 || ev[i].bridged) xbad++;
        if (!haveFirst || ev[i].tick < firstTick) { firstTick = ev[i].tick; haveFirst = true; }
    }
    for (size_t i = 0; i < ev.size(); i++) {
        if (ev[i].tick < T0 || ev[i].tick >= T1) continue;
        const bool first = ev[i].tick == firstTick;
        if (ents[i][7] != (first ? 1 : 0)) flagBad++;
        if (ent_x(ents[i]) != 5) xbad++;
        if (ev[i].bridged) br++;
    }
    check(run >= 20, "run: entries are added while the plug-in feeds V");
    check(xbad == 0, "run: every added entry of V carries X 5 and is not bridged");
    check(flagBad == 0, "run: the first added entry is flag 1, the others flag 0");
    check(br == 0, "run: no bridge for an externally fed vehicle");
    // After the drop and before B's next native entry: nothing is added (the dropped history is empty).
    int gap = 0; for (const Ev& e : ev) if (e.tick >= T1 && e.tick < 882) gap++;
    check(gap == 0, "stop: nothing added from the dropped source");
}
// A2 at its boundary: Steam refuses the append that carried a run's first entry; the next try starts the run again (flag 1).
static void scenario_ext_append_rollback() {
    State st; Params p = base_params();
    at(st, kA, 3000); at(st, kB, 3000);
    nat294(st, p, kA, 0); nat294(st, p, kB, 0);
    ext_feed(st, 400);
    std::vector<uint8_t> f = make_type8(400); std::vector<Added> log1, log2; uint32_t nc = 0;
    uint8_t* c = apply_type8(st, p, kB, 400, f.data(), (uint32_t)f.size(), nc, &log1);
    check(c != nullptr && !log1.empty() && log1[0].flag == 1 && log1[0].x == 5, "append: the run's first entry is flag 1 at X 5");
    free(c);
    rollback(st, kB, 400);                                        // refused by Steam: the run has not started
    c = apply_type8(st, p, kB, 400, f.data(), (uint32_t)f.size(), nc, &log2);
    check(c != nullptr && !log2.empty() && log2[0].flag == 1, "refused append: the next try is flag 1 again");
    free(c);
}
// The other ways a source ends (stale, handback, drop_all_external, relay off): each owes B's next native entry of V a flag 1.
static void scenario_ext_stop_kinds() {
    for (int how = 0; how < 4; how++) {
        State st; Params p = base_params(); std::vector<Ev> ev;
        at(st, kA, 3000); at(st, kB, 3000);
        nat294(st, p, kA, 0); nat294(st, p, kB, 0);
        bool started = false;
        for (uint32_t t = 400; t <= 500; t++) { ext_feed(st, t); type8(st, p, kB, t, ev); }
        for (const Ev& e : ev) if (e.vid == 7) started = true;
        check(started, "stop kinds: the run started");
        const uint32_t t = 588;
        if (how == 0) { for (uint32_t u = 501; u <= 600; u++) type8(st, p, kB, u, ev); }   // stale: no sample for 60+ ticks
        if (how == 1) nat294(st, p, kA, t);                                               // handback: A's native, no source fed for 30+
        if (how == 2) drop_all_external(st, 1);
        if (how == 3) { p.enabled = false; type8(st, p, kB, 550, ev); }                    // relay off: nothing added
        if (how == 3) { int late = 0; for (const Ev& e : ev) if (e.tick > 500) late++; check(late == 0, "relay off: nothing added after the switch"); }
        const std::vector<uint8_t> rB = nat294(st, p, kB, t);
        check(!rB.empty() && ent0(rB).flag == 1 && ent0(rB).gap == 294, "stop kinds: B's next native entry of V carries the stop (flag 1)");
    }
}

// A4: the source went quiet (held, not fed for 30+ ticks): the bridge would be due for B (moving V, B's newest old), but a
// vehicle the external poses are fed to is not bridged. Its history ends with the stale drop at 405 + 60.
static void scenario_ext_no_bridge() {
    State st; Params p = base_params(); std::vector<Ev> ev;
    at(st, kA, 3000); at(st, kB, 3000);
    nat294(st, p, kA, 0); nat294(st, p, kB, 0);
    for (uint32_t t = 400; t <= 464; t++) {
        if (t == 400 || t == 405) ext_feed(st, t);
        type8(st, p, kB, t, ev);
    }
    int late = 0, br = 0; for (const Ev& e : ev) if (e.vid == 7 && e.tick > 405) { late++; if (e.bridged) br++; }
    check(br == 0, "held, not fed: no bridged entry for the externally fed vehicle");
    check(late == 0, "held, not fed: nothing added while the source is quiet");
}

// A run that ends with no flag needed (relay off, B's next native X 5): when the relay comes back while the source still
// feeds V, the run starts again with flag 1.
static void scenario_ext_stop_near() {
    State st; Params p = base_params(); std::vector<Ev> ev; std::vector<std::vector<uint8_t>> ents;
    at(st, kA, 3000); at(st, kB, 3000);
    nat294(st, p, kA, 0); nat294(st, p, kB, 0);
    for (uint32_t t = 400; t <= 600; t++) {
        if (t == 550) p.enabled = false;
        if (t == 589) p.enabled = true;
        ext_feed(st, t);
        if (t == 588) ch2(st, p, kB, make_ch2(588, { make_entry(7, 5, 0, 1, posx(588), 10, 0) }));   // ends the run: X 5, no flag
        type8(st, p, kB, t, ev, &ents);
    }
    // the first entry after B's native at 588 (the run's stop) must start a run again. B's client never got the stop,
    // so its D is still about 5: flag 0 (flag 1 would make it drop its samples and jump)
    size_t first = ev.size();
    for (size_t i = 0; i < ev.size(); i++) if (ev[i].vid == 7 && ev[i].tick > 588 && (first == ev.size() || ev[i].tick < ev[first].tick)) first = i;
    check(first < ev.size(), "relay back on while the source feeds V: the run starts again");
    check(first < ev.size() && ents[first][7] == 0, "relay back on while the source feeds V: D is about 5, no flag");
}

// The source is dropped at 700, then fed again from 710 (a native of A came first, which gives the history back): the
// run that starts again is a new run, flag 1 at X 5 (the drop owed the stop).
static void scenario_ext_reacquire() {
    State st; Params p = base_params(); std::vector<Ev> ev; std::vector<std::vector<uint8_t>> ents;
    at(st, kA, 3000); at(st, kB, 3000);
    nat294(st, p, kA, 0); nat294(st, p, kB, 0);
    for (uint32_t t = 400; t <= 720; t++) {
        if (t >= 400 && t <= 700 && t % 5 == 0) ext_feed(st, t);
        if (t == 700) drop_external(st, 1, 7);
        if (t == 705) nat294(st, p, kA, t);
        if (t >= 710 && t % 5 == 0) ext_feed(st, t);
        type8(st, p, kB, t, ev, &ents);
    }
    size_t first = ev.size();
    for (size_t i = 0; i < ev.size(); i++) if (ev[i].vid == 7 && ev[i].x == 5 && ev[i].tick >= 705 && (first == ev.size() || ev[i].tick < ev[first].tick)) first = i;
    check(first < ev.size(), "re-acquired source: the new run starts");
    check(first < ev.size() && ents[first][7] == 0, "re-acquired source: D is about 5, no flag");
}

// The same, for the other ways the source ends: stale (no sample for 60+ ticks), handback (a native of A, no source fed for
// 30+), idle (a native at rest). The source is fed again from 610.
static void scenario_ext_reacquire_kinds() {
    for (int how = 0; how < 3; how++) {
        State st; Params p = base_params(); std::vector<Ev> ev; std::vector<std::vector<uint8_t>> ents;
        at(st, kA, 3000); at(st, kB, 3000);
        nat294(st, p, kA, 0); nat294(st, p, kB, 0);
        for (uint32_t t = 400; t <= 620; t++) {
            if (t <= 500) ext_feed(st, t);
            if (t == 550 && how == 2) ch2(st, p, kA, make_ch2(550, { make_entry(7, 16447, 0, 1, posx(550), 10, 0) }));
            if (t == 588 && how == 1) nat294(st, p, kA, t);
            if (t == 600) nat294(st, p, kA, t);
            if (t >= 610 && t % 5 == 0) ext_feed(st, t);
            if (how == 1 && t > 500 && t < 588) continue;      // no type-8 frame before the handback (else the stale check ends it)
            type8(st, p, kB, t, ev, &ents);
        }
        size_t first = ev.size();
        for (size_t i = 0; i < ev.size(); i++) if (ev[i].vid == 7 && ev[i].x == 5 && ev[i].tick >= 600 && (first == ev.size() || ev[i].tick < ev[first].tick)) first = i;
        check(first < ev.size(), "re-acquired after stale / handback / idle: the new run starts");
        // B's D: the run left it at 5, then B gets V's relayed natives at X 294 (from 600; with handback also from 588),
        // which pull D up at 0.1 % a tick. At 610 it is about 7.9 (stale, idle): no flag. With handback it is about 11,
        // above 2 * kMinSpacing: flag 1 brings it back to 5 at once.
        check(first < ev.size() && ents[first][7] == (how == 1 ? 1 : 0),
              "re-acquired after stale / handback / idle: flag 1 only when B's D has crept above 10");
    }
}

// A run that owes its stop is not pruned (the prune runs once a minute): B's next native after a long quiet time still gets flag 1.
static void scenario_ext_prune_keeps_stop() {
    State st; Params p = base_params(); std::vector<Ev> ev;
    at(st, kA, 3000); at(st, kB, 3000);
    nat294(st, p, kA, 0); nat294(st, p, kB, 0);
    for (uint32_t t = 400; t <= 500; t++) { ext_feed(st, t); type8(st, p, kB, t, ev); }
    drop_external(st, 1, 7);                                    // the stop is owed; nothing else happens for a long time
    nat294(st, p, kA, 4500);                                    // A's frame runs the prune; B's own frame would refresh its pair first
    const std::vector<uint8_t> r = nat294(st, p, kB, 4500);
    check(!r.empty() && ent0(r).flag == 1, "a stop owed survives the prune: flag 1 on B's next native");
}

static int run_unit_tests() {
    scenario_relay(true); scenario_relay(false); scenario_min_x(); scenario_equal(); scenario_steady_sparse();
    scenario_bridge(); scenario_guards(); scenario_off(); scenario_removal_idle(); scenario_caps(); scenario_same_tick();
    scenario_ext_near(); scenario_ext_run(); scenario_ext_refused_stop_reacquire(); scenario_ext_append_rollback(); scenario_ext_stop_kinds(); scenario_ext_stop_near(); scenario_ext_no_bridge();
    scenario_ext_reacquire(); scenario_ext_reacquire_kinds(); scenario_ext_prune_keeps_stop();
    printf("unit scenarios: %s\n", g_fail ? "FAILED" : "all ok");
    return g_fail;
}

struct PairStream {
    std::vector<std::pair<uint32_t, uint16_t>> nat, sent;   // (tick, X): the server's own entries / what B got (rewritten + added)
    uint32_t idleTick = 0;                                  // a stretch at rest ended the stream here (not counted)
};
// --dump FILE: one line per edited frame (FNV-1a 64 of every output byte), for byte-identical checks across refactors.
// --raw FILE: every frame of the replay as it went out (the edited one where edited), for byte-level comparison.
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
    if (argc < 2) { printf("usage: test_relay18 <file.swcap> [--off] [--dump FILE] [--raw FILE] [--legacy|--pre1528]\n"); return 1; }
    bool off = false;
    for (int i = 2; i < argc; i++) {
        rec::era_flag(argv[i]);
        if (!strcmp(argv[i], "--off")) off = true;
        else if (!strcmp(argv[i], "--dump") && i + 1 < argc) g_dump = fopen(argv[++i], "w");
        else if (!strcmp(argv[i], "--raw") && i + 1 < argc) g_raw = fopen(argv[++i], "wb");
    }
    int unit = run_unit_tests();
    if (unit) { printf("RESULT: FAIL (unit)\n"); return 2; }

    FILE* f = fopen(argv[1], "rb");
    if (!f) { printf("cannot open %s\n", argv[1]); return 1; }
    char hdr[7] = {0}; fread(hdr, 1, 6, f);
    if (hdr[0] != 'S' || hdr[5] != 0x02) { printf("not SWCAP v2\n"); fclose(f); return 1; }

    Params p = base_params(); p.enabled = !off;
    State st;
    uint64_t posUpdates = 0, ch2Full = 0, ch2Edited = 0, t8 = 0, t8Edited = 0, addedEnt = 0, addedBytes = 0;
    uint64_t chkBytesBad = 0, chkPrefixBad = 0, chkMsgBad = 0, chkXBad = 0, chkFlagBad = 0, chkRewriteBad = 0, chkAgeBad = 0, chkSameTick = 0;
    std::map<std::pair<uint64_t, uint32_t>, PairStream> streams;
    std::vector<uint8_t> buf;
    for (;;) {
        uint8_t dir; if (fread(&dir, 1, 1, f) != 1) break;
        uint64_t seq, tickMs, sid; int32_t ch, flags_; uint32_t orig, stored;
        if (fread(&seq, 8, 1, f) != 1 || fread(&tickMs, 8, 1, f) != 1 || fread(&sid, 8, 1, f) != 1 ||
            fread(&ch, 4, 1, f) != 1 || fread(&flags_, 4, 1, f) != 1 || fread(&orig, 4, 1, f) != 1 || fread(&stored, 4, 1, f) != 1) break;
        buf.resize(stored); if (stored && fread(buf.data(), 1, stored, f) != stored) break;
        if (dir == 1 && ch == 0 && stored == orig && stored >= 22 && rec::U32(buf.data(), (int)stored, 0) == 0 &&
            rec::U32(buf.data(), (int)stored, 8) == 1 && rec::U32(buf.data(), (int)stored, 12) == 3) {   // client stream: 0x2F
            const uint8_t* body = buf.data() + 8; int blen = (int)stored - 8;
            rec::Walk w = rec::walk_client(body, blen);
            if (w.firstPose >= 0 && w.firstPose + 56 <= blen) { double pp[3]; memcpy(pp, body + w.firstPose + 28, 24); on_peer_pos(st, sid, pp); posUpdates++; }
            continue;
        }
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
            uint32_t nc = 0; uint8_t* c = on_ch2(st, p, sid, buf.data(), stored, es.data(), w.entries, nc);
            std::vector<rec::Entry18> ed(kMaxFrameEnt);
            rec::Walk18 we{};
            if (c) we = rec::walk18(c + 8, (int)nc - 8, ed.data(), kMaxFrameEnt);
            for (int i = 0; i < w.entries; i++) {
                auto& ps = streams[{ sid, es[i].vehicleId }];
                if (!usable_sample(es[i])) { ps.nat.clear(); ps.sent.clear(); continue; }   // at rest: a new stream starts later
                ps.nat.push_back({ ftick, es[i].gap });
                ps.sent.push_back({ ftick, c && we.full && i < we.entries ? ed[i].gap : es[i].gap });
            }
            if (c) {
                ch2Edited++;
                bool good = we.full && we.entries == w.entries && nc == stored;
                for (int i = 0; i < w.entries && good; i++) {
                    if (ed[i].gap > es[i].gap || ed[i].flag != es[i].flag) good = false;           // X lowered only, flags kept
                    for (int k = es[i].off; k < es[i].off + es[i].len && good; k++) {
                        bool editable = k == es[i].off + 5 || k == es[i].off + 6;
                        if (!editable && buf[8 + k] != c[8 + k]) good = false;
                    }
                }
                if (!good) chkRewriteBad++;
                if (g_dump) fprintf(g_dump, "R %llu %u %u %016llx\n", (unsigned long long)sid, ftick, nc, (unsigned long long)fnv64(c, nc));
                write_raw(seq, sid, ch, ftick, c, nc);
                free(c);
            } else write_raw(seq, sid, ch, ftick, buf.data(), stored);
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
                if (!e || e->gap != a.x || a.x < 5 || a.x > 720) chkXBad++;
                if (!e || e->flag != 0) chkFlagBad++;                                            // no flags any more
                if (a.age < 0 || a.age > kMaxNativeGap) chkAgeBad++;
                auto& s = streams[key];
                if (!s.nat.empty() && s.nat.back().first == tick) chkSameTick++;
                s.sent.push_back({ tick, a.x });
                addedEnt++;
            }
            free(c);
        }
    }
    if (g_raw) fclose(g_raw);
    fclose(f);
    // ticks the client spends frozen per (recipient, vehicle), by the client model of frozen_ticks(), from its first native
    // entry to its last one (past that the vehicle left the recipient or the capture ended); streams restart at rest
    uint64_t frozeNat = 0, frozeRelay = 0, pairsFrozeNat = 0, pairsFrozeRelay = 0;
    for (auto& [key, s] : streams) {
        if (s.nat.size() < 2) continue;
        uint32_t b = s.nat.back().first;
        std::vector<std::pair<uint32_t, uint16_t>> sent;
        for (auto& e : s.sent) if (e.first <= b) sent.push_back(e);
        int32_t fn = frozen_ticks(s.nat, b), fr = frozen_ticks(sent, b);
        frozeNat += fn; frozeRelay += fr; if (fn) pairsFrozeNat++; if (fr) pairsFrozeRelay++;
    }
    printf("capture %s: ch2 msgType18 frames (full walk) %llu, type-8 frames %llu, peer positions %llu, relay %s\n", argv[1],
           (unsigned long long)ch2Full, (unsigned long long)t8, (unsigned long long)posUpdates, off ? "OFF" : "ON");
    printf("  type-8 frames with an added message %llu, entries %llu, bytes %llu\n",
           (unsigned long long)t8Edited, (unsigned long long)addedEnt, (unsigned long long)addedBytes);
    printf("  relayed %llu, bridged %llu; ch2 frames edited %llu (X lowered %llu)\n",
           (unsigned long long)st.cnt.entriesRelayed, (unsigned long long)st.cnt.entriesBridged,
           (unsigned long long)ch2Edited, (unsigned long long)st.cnt.ch2Rewrites);
    printf("  no entry possible %llu, budget skips %llu, refused %llu, removed %llu, held for a same-tick native %llu\n",
           (unsigned long long)st.cnt.noEntry, (unsigned long long)st.cnt.budgetSkips, (unsigned long long)st.cnt.refusedAppends,
           (unsigned long long)st.cnt.removed, (unsigned long long)st.cnt.deferredSameTick);
    printf("  client frozen (D model): native only %llu ticks in %llu pairs -> with the relay %llu ticks in %llu pairs\n",
           (unsigned long long)frozeNat, (unsigned long long)pairsFrozeNat, (unsigned long long)frozeRelay, (unsigned long long)pairsFrozeRelay);
    struct Row { const char* name; uint64_t v; } rows[] = {
        { "entry bytes <= 4096 per frame", chkBytesBad }, { "prefix unchanged (bodyLen/count only)", chkPrefixBad },
        { "message walks, tick = frame tick", chkMsgBad }, { "added X = logged source X (5..720), flag", chkXBad },
        { "added entries carry flag 0", chkFlagBad }, { "sample used at most 720 ticks old", chkAgeBad },
        { "no added entry after a same-tick native", chkSameTick }, { "ch2 edit: X lowered, nothing else", chkRewriteBad } };
    uint64_t total = 0;
    for (auto& r : rows) { printf("  check %-42s %s (%llu)\n", r.name, r.v ? "FAIL" : "ok", (unsigned long long)r.v); total += r.v; }
    if (g_dump) fclose(g_dump);
    if (total) { printf("RESULT: FAIL (%llu violations)\n", (unsigned long long)total); return 2; }
    printf("RESULT: ok\n");
    return 0;
}
