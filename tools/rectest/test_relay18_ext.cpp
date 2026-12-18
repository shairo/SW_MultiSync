// test_relay18_ext — replays a capture through relay18 with an external source (as a plug-in's put_external) for every
// vehicle that moves, and checks what each recipient gets for those vehicles. The captures hold the server's frames only
// (no plug-in poses), so the external poses are made here: every tick, the vehicle's pose interpolated between its native
// samples (a perfect source), from its first moving native sample to its last one; then the source is dropped.
//
// Checks, per (recipient B, vehicle V fed externally):
//   near  : nothing is added for V while the server feeds B at the finest cadence (its last native X <= 5) and is not late
//   x     : every entry added for V carries X 5 (the source's cadence)
//   start : the first added entry of a run is flag 1 when the client's D is far above 5 (else 0), the others flag 0
//   stop  : after the source is dropped, B's next native entry of V with X above 10 carries flag 1 (D goes back at once)
//   bytes : added messages walk fully and stay within kMaxAppendBytes
// With --dump FILE every added entry and every rewritten native entry is written (tick, recipient, vehicle, X, flag, pose),
// so tools/rectest/relay_baseline.sh can pin the external path's output.
//
// Usage: test_relay18_ext <file.swcap> [--dump FILE] [--legacy|--pre1528]
// Build: cl /std:c++17 /O2 /EHsc /utf-8 /Fe:build\test_relay18_ext.exe tools\rectest\test_relay18_ext.cpp
#include <cstdio>
#include <cstdint>
#include <cstring>
#include <cstdlib>
#include <cmath>
#include <array>
#include <vector>
#include <map>
#include <set>
#include <algorithm>
#include "../../src/hook/relay18.h"
using namespace relay18;

namespace {
struct Ev { uint8_t dir; uint64_t sid; int32_t ch; std::vector<uint8_t> b; };
struct Pose { std::array<double, 3> pos; std::array<float, 4> rot; };
struct PairCheck { bool hasNat = false; uint32_t natTick = 0; uint16_t natX = 0; bool run = false; bool stopOwed = false; };
constexpr uint32_t kOwner = 1;
constexpr double kMoving = 0.05;                     // m/tick between native samples: the vehicle moves
}

int main(int argc, char** argv) {
    if (argc < 2) { printf("usage: test_relay18_ext <file.swcap> [--dump FILE] [--legacy|--pre1528]\n"); return 1; }
    FILE* dump = nullptr;
    for (int i = 2; i < argc; i++) {
        rec::era_flag(argv[i]);
        if (!strcmp(argv[i], "--dump") && i + 1 < argc) dump = fopen(argv[++i], "w");
    }
    FILE* f = fopen(argv[1], "rb");
    if (!f) { printf("cannot open %s\n", argv[1]); return 1; }
    char hdr[7] = {0}; fread(hdr, 1, 6, f);
    if (hdr[0] != 'S' || hdr[5] != 0x02) { printf("not SWCAP v2\n"); fclose(f); return 1; }

    // ---- pass 1: the events, and every vehicle's native poses (heavy body 0, usable X) ----
    std::vector<Ev> evs;
    std::map<uint32_t, std::map<uint32_t, Pose>> nat;
    for (;;) {
        Ev e; uint64_t seq, ms; int32_t fl; uint32_t orig, stored;
        if (fread(&e.dir, 1, 1, f) != 1) break;
        if (fread(&seq, 8, 1, f) != 1 || fread(&ms, 8, 1, f) != 1 || fread(&e.sid, 8, 1, f) != 1 || fread(&e.ch, 4, 1, f) != 1 ||
            fread(&fl, 4, 1, f) != 1 || fread(&orig, 4, 1, f) != 1 || fread(&stored, 4, 1, f) != 1) break;
        e.b.resize(stored); if (stored && fread(e.b.data(), 1, stored, f) != stored) break;
        if (stored != orig) continue;
        const int n = (int)stored;
        if (e.dir == 0 && e.ch == 2 && n >= 32 && rec::U32(e.b.data(), n, 0) == 0 && rec::U32(e.b.data(), n, 12) == 18) {
            std::vector<rec::Entry18> es(kMaxFrameEnt);
            rec::Walk18 w = rec::walk18(e.b.data() + 8, n - 8, es.data(), kMaxFrameEnt);
            const uint32_t t = rec::U32(e.b.data(), n, 16);
            if (w.full) for (int i = 0; i < w.entries; i++) {
                if (es[i].heavy != 0 || !usable_sample(es[i])) continue;
                Pose p; memcpy(p.rot.data(), e.b.data() + 8 + es[i].off + 12, 16); memcpy(p.pos.data(), e.b.data() + 8 + es[i].off + 28, 24);
                nat[es[i].vehicleId][t] = p;
            }
        }
        evs.push_back(std::move(e));
    }
    fclose(f);

    // The window each vehicle is fed in: from its first moving native sample to its last one.
    std::map<uint32_t, std::pair<uint32_t, uint32_t>> win;
    for (auto& [vid, m] : nat) {
        uint32_t first = 0, last = 0; bool any = false;
        for (auto it = std::next(m.begin()); it != m.end() && m.size() > 1; ++it) {
            auto pv = std::prev(it); double d = 0;
            for (int k = 0; k < 3; k++) d += (it->second.pos[k] - pv->second.pos[k]) * (it->second.pos[k] - pv->second.pos[k]);
            if (std::sqrt(d) / (double)(it->first - pv->first) < kMoving) continue;
            if (!any) { first = pv->first; any = true; }
            last = it->first;
        }
        if (any && last > first + 10) win[vid] = { first, last };
    }
    auto interp = [&](uint32_t vid, uint32_t t, double pos[3], float rot[4]) {
        const auto& m = nat[vid];
        auto hi = m.lower_bound(t);
        if (hi == m.end()) return false;
        if (hi->first == t || hi == m.begin()) { for (int k = 0; k < 3; k++) pos[k] = hi->second.pos[k]; for (int k = 0; k < 4; k++) rot[k] = hi->second.rot[k]; return true; }
        auto lo = std::prev(hi); double a = double(t - lo->first) / double(hi->first - lo->first);
        for (int k = 0; k < 3; k++) pos[k] = lo->second.pos[k] + (hi->second.pos[k] - lo->second.pos[k]) * a;
        for (int k = 0; k < 4; k++) rot[k] = hi->second.rot[k];
        return true;
    };

    // ---- pass 2: replay with the external source ----
    Params p; p.enabled = true; p.budgetWindow = 60; p.capKbpsPerPeer = 2000;
    State st;
    std::map<std::pair<uint64_t, uint32_t>, PairCheck> pc;
    std::set<uint32_t> dropped;
    uint32_t lastFedTick = 0;
    uint64_t fed = 0, added = 0, nearBad = 0, xBad = 0, startBad = 0, stopBad = 0, stopsChecked = 0, bytesBad = 0, runs = 0, rewrites = 0;
    for (const Ev& e : evs) {
        const int n = (int)e.b.size();
        if (e.dir == 1 && e.ch == 0 && n >= 22 && rec::U32(e.b.data(), n, 0) == 0 && rec::U32(e.b.data(), n, 8) == 1 &&
            rec::U32(e.b.data(), n, 12) == 3) {                                          // client 0x2F: the peer's position
            rec::Walk w = rec::walk_client(e.b.data() + 8, n - 8);
            if (w.firstPose >= 0 && w.firstPose + 56 <= n - 8) { double pp[3]; memcpy(pp, e.b.data() + 8 + w.firstPose + 28, 24); on_peer_pos(st, e.sid, pp); }
            continue;
        }
        if (e.dir != 0 || n < 28 || rec::U32(e.b.data(), n, 0) != 0 || rec::U32(e.b.data(), n, 4) != (uint32_t)n - 8) continue;
        if (e.ch == 2 && rec::U32(e.b.data(), n, 12) == 18) {
            std::vector<rec::Entry18> es(kMaxFrameEnt);
            rec::Walk18 w = rec::walk18(e.b.data() + 8, n - 8, es.data(), kMaxFrameEnt);
            if (!w.full || w.entries > kMaxFrameEnt) continue;
            const uint32_t t = rec::U32(e.b.data(), n, 16); uint32_t nc = 0;
            uint8_t* c = on_ch2(st, p, e.sid, e.b.data(), (uint32_t)n, es.data(), w.entries, nc);
            std::vector<rec::Entry18> ed(kMaxFrameEnt); rec::Walk18 we{};
            if (c) we = rec::walk18(c + 8, (int)nc - 8, ed.data(), kMaxFrameEnt);
            for (int i = 0; i < w.entries; i++) {
                const uint32_t vid = es[i].vehicleId;
                if (!win.count(vid)) continue;
                const rec::Entry18& o = c && we.full && i < we.entries ? ed[i] : es[i];
                PairCheck& q = pc[{ e.sid, vid }];
                q.hasNat = true; q.natTick = t; q.natX = es[i].gap;
                if (o.gap != es[i].gap || o.flag != es[i].flag) {
                    rewrites++;
                    if (dump) { double px[3]; memcpy(px, c + 8 + o.off + 28, 24);
                        fprintf(dump, "N %u %llu %u %u %u %.3f %.3f %.3f\n", t, (unsigned long long)e.sid, vid, o.gap, o.flag, px[0], px[1], px[2]); }
                }
                if (q.stopOwed && usable_sample(es[i]) && o.gap > 2 * kMinSpacing) {
                    stopsChecked++;
                    if (o.flag != 1) { stopBad++; if (stopBad <= 5) printf("  stop: %llu V %u t %u X %u flag %u\n", (unsigned long long)e.sid, vid, t, o.gap, o.flag); }
                    q.stopOwed = false;
                } else if (q.stopOwed && (!usable_sample(es[i]) || o.gap <= 2 * kMinSpacing)) q.stopOwed = false;   // idle, or near: no flag due
            }
            if (c) { ch2_sent(st, e.sid, t, true, 1); free(c); }
            continue;
        }
        if (e.ch == 0 && rec::U32(e.b.data(), n, 12) == 8) {
            const uint32_t t = rec::U32(e.b.data(), n, 16);
            if (t != lastFedTick) {                                                       // the plug-in's poses of this tick
                lastFedTick = t;
                for (auto& [vid, w] : win) {
                    if (t >= w.first && t <= w.second) {
                        double pos[3]; float rot[4];
                        if (interp(vid, t, pos, rot) && observe_external(st, kOwner, vid, t, pos, rot, 1) == kExternalAccepted) fed++;
                    } else if (t > w.second && !dropped.count(vid)) {
                        for (auto& [sid, ps] : st.peers) {                                 // recipients running on it owe a stop
                            auto pit = ps.pairs.find(vid);
                            if (pit != ps.pairs.end() && pit->second.extOn && !pit->second.extEnd) pc[{ sid, vid }].stopOwed = true;
                        }
                        drop_external(st, kOwner, vid); dropped.insert(vid);
                    }
                }
            }
            if (rec::walk(e.b.data() + 8, n - 8).full) on_type8(st, e.sid, e.b.data() + 8, n - 8);
            std::map<uint32_t, bool> onBefore;                                           // the relay's runs before this frame
            std::map<uint32_t, bool> dFar;                                               // the client's D (as the relay estimates it) far above 5
            { auto pit = st.peers.find(e.sid); if (pit != st.peers.end()) for (auto& [vid, pr] : pit->second.pairs) {
                onBefore[vid] = pr.extOn && !pr.extEnd;
                dFar[vid] = (pr.hasD ? d_at(pr, t) : pr.hasNat ? (double)pr.natX : 0.0) > 2.0 * kMinSpacing; } }
            std::vector<Added> log; uint32_t nc = 0;
            uint8_t* c = apply_type8(st, p, e.sid, t, e.b.data(), (uint32_t)n, nc, &log);
            if (!c) continue;
            std::vector<uint8_t> m(4 + (nc - n)); uint32_t one = 1; memcpy(m.data(), &one, 4); memcpy(m.data() + 4, c + n, nc - n);
            std::vector<rec::Entry18> me(64); rec::Walk18 wm = rec::walk18(m.data(), (int)m.size(), me.data(), 64);
            if (!wm.full || wm.entries != (int)log.size() || nc - n > kMaxAppendBytes) bytesBad++;
            for (int i = 0; i < wm.entries; i++) {
                const uint32_t vid = me[i].vehicleId;
                if (!win.count(vid) || dropped.count(vid) || t < win[vid].first) continue;   // a native relay, not the source's
                PairCheck& q = pc[{ e.sid, vid }];
                added++;
                if (q.hasNat && q.natX <= kMinSpacing && (int32_t)(t - q.natTick) <= (int32_t)q.natX) {
                    nearBad++; if (nearBad <= 5) printf("  near: %llu V %u t %u (native X %u at %u)\n", (unsigned long long)e.sid, vid, t, q.natX, q.natTick);
                }
                if (me[i].gap != kMinSpacing) xBad++;
                q.run = onBefore[vid];
                if (!q.run) { runs++; if (me[i].flag != (dFar[vid] ? 1 : 0)) { startBad++; if (startBad <= 8) printf("  start: %llu V %u t %u wrong flag on a run's first entry (native X %u at %u)\n", (unsigned long long)e.sid, vid, t, q.natX, q.natTick); } q.run = true; }
                else if (me[i].flag != 0) { startBad++; if (startBad <= 8) printf("  start: %llu V %u t %u flag 1 inside a run (native X %u at %u)\n", (unsigned long long)e.sid, vid, t, q.natX, q.natTick); }
                if (dump) { double px[3]; memcpy(px, m.data() + me[i].off + 28, 24);
                    fprintf(dump, "A %u %llu %u %u %u %.3f %.3f %.3f\n", t, (unsigned long long)e.sid, vid, me[i].gap, me[i].flag, px[0], px[1], px[2]); }
            }
            free(c);
        }
    }
    if (dump) fclose(dump);
    printf("vehicles fed %zu, poses accepted %llu, entries added %llu in %llu runs, native rewrites %llu, stops checked %llu\n",
           win.size(), (unsigned long long)fed, (unsigned long long)added, (unsigned long long)runs, (unsigned long long)rewrites,
           (unsigned long long)stopsChecked);
    printf("check near %llu, x %llu, start %llu, stop %llu, bytes %llu\n", (unsigned long long)nearBad, (unsigned long long)xBad,
           (unsigned long long)startBad, (unsigned long long)stopBad, (unsigned long long)bytesBad);
    // a capture where no vehicle moves feeds nothing and checks nothing: that is a failure, not a pass
    const bool ok = !win.empty() && added > 0 && nearBad == 0 && xBad == 0 && startBad == 0 && stopBad == 0 && bytesBad == 0;
    printf("RESULT: %s\n", ok ? "ok" : "FAIL");
    return ok ? 0 : 1;
}
