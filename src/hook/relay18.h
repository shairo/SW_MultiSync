// relay18.h — msgType 18 relay (switched with `relay`). Header-only so tools/rectest/test_relay18 runs the exact code
// the DLL runs (dllmain.cpp Hooked_Send). Design: 目的と設計.md §3.4.
//
// The client keeps a sample queue per vehicle, renders `D` ticks behind the newest sample (D drifts toward the X of the
// samples, 0.1 % a frame; flag=1 sets D = X at once) and extrapolates at most 30 ticks past the newest sample: a longer
// hole freezes the vehicle until the next sample, which then jumps.
//
// The server sends vehicle V to each peer p when the ticks since its last send to p reach interval(distance(p, V)) =
// clamp(0.1 d - 6, 5, 720) (checked every tick with the current distance; a vehicle that barely moves is skipped), and
// carries that interval as X. So a peer near V gets it often, a far one rarely, and one receding fast gets nothing for
// hundreds of ticks.
//
// For every (recipient B, vehicle V) the server sends natively. No run state and no flags: each entry is decided on its
// own, from the samples and the X values seen.
//   relay   : another peer got a sample of V newer than B's newest, at least kMinSpacing ticks after it -> that sample
//             goes to B on its per-tick type-8 frame (ch0), extrapolated the few ticks to the frame tick.
//             X = the smallest X the server last gave any peer for V (B's own included).
//   rewrite : V's native entries to B carry that smallest X too (when it is below theirs), so B's D follows the densest
//             source rather than its own far feed.
//   bridge  : no newer sample, and B's newest is about to be kMaxHole ticks past its estimated D (dEst, the client's D
//             replayed from the X values B got) -> one entry predicted from V's two newest real samples, so the client
//             does not freeze. X = the smallest interval() over the peers by their current distance (0x2F) to V.
//             Not for a vehicle at rest, nor from a sample older than kMaxNativeGap, nor across a jump.
//
// All calls run under the DLL's g_cs.
//   observe + rewrite : on_ch2()      every ch2 msgType 18 frame that walks fully, to any peer
//   peer position     : on_peer_pos() every client 0x2F (world position of the peer's player)
//   removals          : on_type8()    every fully walked type-8 frame (0x2C gone for that peer, 0x38 despawned)
//   append            : apply_type8() the type-8 frame of a recipient, appends at most one msgType 18 message
//   reset             : reset_peer()  on ch15 close / join
#pragma once
#include <cstdint>
#include <cstring>
#include <cstdlib>
#include <cmath>
#include <map>
#include <vector>
#include <algorithm>
#include "rec.h"
#include "t18dbg.h"

namespace relay18 {

constexpr int32_t  kMaxHole        = 30;    // the client extrapolates this far past its newest sample, then freezes
constexpr int32_t  kBridgeMargin   = 5;     // bridge this many ticks before the freeze (frames to a peer are 1..4 ticks apart)
constexpr double   kDRate          = 0.001; // the client's D moves this share of (X - D) a tick (0.1 % a frame, ~1 frame a tick)
constexpr int32_t  kMaxNativeGap   = 720;   // the server's longest cadence: a newest real sample older than this is not used
constexpr double   kMaxSpeed       = 40.0;  // m/tick between the two samples; faster = a jump (teleport, map wrap), not motion
constexpr int32_t  kMinSpacing     = 5;     // least ticks between samples to a recipient (the server's own finest cadence)
constexpr uint32_t kMaxAppendBytes = 4096;  // bytes added to one type-8 frame
constexpr int      kMaxFrameEnt    = 512;   // entries of one ch2 frame we are willing to walk (more: frame left alone)
constexpr int32_t  kPruneTicks     = 3750;  // idle pairs / sources are dropped after this (1 minute)
constexpr int32_t  kRelayedTicks   = 720;   // a pair counts as relayed (status, vehicles.get) this long after an added entry
constexpr uint16_t kIdleX          = 16447; // X of the server's entries for a vehicle at rest (flag 1)

struct Params {
    bool enabled = false;          // `relay`
    int  budgetWindow = 60;        // per-recipient budget window (ticks)
    int  capKbpsPerPeer = 2000;    // per-recipient bandwidth cap (kbit/s)
};
// The server's send interval to a peer `d` metres from the vehicle (protocol/sync.md, distance LOD).
inline int32_t interval_for(double d) {
    double v = 0.1 * d - 6;
    return v <= 5 ? 5 : v >= 720 ? 720 : (int32_t)lround(v);
}

struct Counters {
    uint64_t entriesAdded = 0, entriesRelayed = 0, entriesBridged = 0, bytesAdded = 0, msgs = 0;
    uint64_t ch2Rewrites = 0;      // native entries whose X was lowered to the smallest source X
    uint64_t ch2Frames = 0;        // ch2 frames edited
    uint64_t refusedAppends = 0;   // type-8 append refused (state left as it was; retried next tick)
    uint64_t rollbacks = 0;        // frames with added entries that Steam refused (state taken back)
    uint64_t budgetSkips = 0;      // entry held back by the per-recipient cap
    uint64_t noEntry = 0;          // an entry was due but could not be built (one sample, too old, a jump)
    uint64_t deferredSameTick = 0; // entry held one tick: a native entry already went to the recipient at this tick
    uint64_t idleResets = 0;       // a vehicle went idle (X = 16447): its samples restart
    uint64_t removed = 0;          // pairs dropped on 0x2C / 0x38
    uint64_t nativeEntries = 0;
};

struct Src {                                                     // one vehicle, all peers' native samples
    T18Dense hist;                                               // newest two real samples (own = false)
    bool idle = false;                                           // the newest native entry was an idle one
};
struct Pair {                                                    // one (recipient, vehicle)
    uint32_t vid = 0;
    bool hasNat = false; uint16_t natX = 0; uint32_t natTick = 0;   // the server's own last entry to this recipient (its X)
    bool hasAdded = false; uint32_t lastAdded = 0;                  // our last added entry
    bool hasD = false; double d = 0; uint16_t dX = 0; uint32_t dTick = 0;   // the client's D as estimated at dTick, drifting to dX
    uint64_t added = 0;
};
struct PeerState {
    std::map<uint32_t, Pair> pairs;
    bool hasPos = false; double pos[3] = { 0, 0, 0 };   // the peer's player, from its newest 0x2F
    uint32_t budgetWin = 0; uint64_t budgetUsed = 0; bool budgetInit = false;
    // The pairs as they were before the last commit, so a send Steam refuses can be taken back (rollback()).
    std::vector<std::pair<uint32_t, Pair>> undo; uint64_t undoBytes = 0; uint32_t undoTick = 0; bool hasUndo = false;
};
struct State {
    std::map<uint32_t, Src> srcs;
    std::map<uint64_t, PeerState> peers;
    Counters cnt;
    uint32_t lastPrune = 0; bool pruneInit = false;
    uint32_t lastTick = 0;                                       // newest frame tick seen (status only)
};

// One entry of an appended message, as the test sees it.
struct Added { uint32_t vid; uint16_t x; bool bridged; uint32_t bytes; int32_t age; };   // age: frame tick - newest real sample

// Tick of the newest sample the recipient has for the pair (native or added).
inline uint32_t newest_of(const Pair& pr) {
    if (pr.hasAdded && (!pr.hasNat || (int32_t)(pr.lastAdded - pr.natTick) > 0)) return pr.lastAdded;
    return pr.natTick;
}
// A native entry with a real cadence (1..720). Idle entries (X = 16447) and others are not samples.
inline bool usable_sample(const rec::Entry18& e) { return e.gap >= 1 && e.gap <= 720; }

// The client's D for the pair at `tick` (D drifts toward the newest X; dTick is never ahead of a frame tick).
inline double d_at(const Pair& pr, uint32_t tick) {
    if (!pr.hasD) return 0;
    int32_t dt = (int32_t)(tick - pr.dTick);
    return dt <= 0 ? pr.d : pr.dX + (pr.d - pr.dX) * pow(1.0 - kDRate, dt);
}
// The recipient got an entry with X = `x` (flag = the server's flag 1, which sets D = X) at `tick`.
inline void d_got(Pair& pr, uint32_t tick, uint16_t x, bool flag) {
    if (x < 1 || x > 720) { pr.hasD = false; return; }          // idle: D restarts with the next sample
    if (!pr.hasD || flag) pr.d = x;                             // the first sample of a vehicle: D = its X (assumed)
    else pr.d = d_at(pr, tick);
    pr.hasD = true; pr.dX = x; pr.dTick = tick;
}

// The smallest X the server last gave any peer for vehicle `vid` (720 when none is known).
inline uint16_t min_nat_x(const State& st, uint32_t vid) {
    uint16_t best = 720;
    for (const auto& [sid, ps] : st.peers) {
        auto q = ps.pairs.find(vid);
        if (q != ps.pairs.end() && q->second.hasNat && q->second.natX >= 1 && q->second.natX < best) best = q->second.natX;
    }
    return best;
}
// The smallest send interval over the peers that get vehicle `vid`, by their current distance to it (`vpos`); a peer
// whose position is not known yet counts with the X the server last gave it.
inline uint16_t min_dist_x(const State& st, uint32_t vid, const double vpos[3]) {
    int32_t best = 720;
    for (const auto& [sid, ps] : st.peers) {
        auto q = ps.pairs.find(vid);
        if (q == ps.pairs.end() || !q->second.hasNat) continue;
        int32_t v;
        if (ps.hasPos) {
            double d2 = 0; for (int c = 0; c < 3; c++) { double w = ps.pos[c] - vpos[c]; d2 += w * w; }
            v = interval_for(sqrt(d2));
        } else v = q->second.natX >= 1 && q->second.natX <= 720 ? q->second.natX : 720;
        best = (std::min)(best, v);
    }
    return (uint16_t)best;
}

// Quaternion helpers, (x, y, z, w).
inline void q_mul(const double a[4], const double b[4], double o[4]) {
    o[3] = a[3] * b[3] - a[0] * b[0] - a[1] * b[1] - a[2] * b[2];
    o[0] = a[3] * b[0] + a[0] * b[3] + a[1] * b[2] - a[2] * b[1];
    o[1] = a[3] * b[1] - a[0] * b[2] + a[1] * b[3] + a[2] * b[0];
    o[2] = a[3] * b[2] + a[0] * b[1] - a[1] * b[0] + a[2] * b[3];
}
// The vehicle's entry at frame tick `tick` with X = `x`, from its two newest real samples: the heavy body (world pose)
// moved on at the samples' velocity and turned at their angular velocity (the few ticks from the newest sample to the
// frame); the other bodies keep their newest relative
// poses (目的と設計.md §4 invariant 5). Age 0 = the newest sample itself. False when no usable motion is known.
inline bool build_entry(const T18Dense& d, uint32_t tick, uint16_t x, std::vector<uint8_t>& out) {
    if (d.n < 1 || d.tmpl.empty()) return false;
    const T18Sample &a = d.s[0], &b = d.s[1];
    int32_t age = (int32_t)(tick - b.tick);
    if (age < 0 || age > kMaxNativeGap) return false;
    out = d.tmpl;
    memcpy(out.data() + 5, &x, 2);
    out[7] = 0;
    if (age == 0) return true;
    if (d.n < 2) return false;
    int32_t dt = (int32_t)(b.tick - a.tick);
    if (dt <= 0) return false;
    const T18Pose &p0 = a.bodies[d.heavy], &p1 = b.bodies[d.heavy];
    double mv = 0;
    for (int c = 0; c < 3; c++) { double v = p1.pos[c] - p0.pos[c]; mv += v * v; }
    if (sqrt(mv) > kMaxSpeed * dt) return false;                     // a jump, not motion
    double k = (double)age / dt;
    // rotation: delta = q1 * conj(q0) over dt, applied k times (axis-angle), then onto q1
    double q0[4], q1[4], c0[4], dq[4];
    for (int c = 0; c < 4; c++) { q0[c] = p0.rot[c]; q1[c] = p1.rot[c]; }
    c0[0] = -q0[0]; c0[1] = -q0[1]; c0[2] = -q0[2]; c0[3] = q0[3];
    q_mul(q1, c0, dq);
    if (dq[3] < 0) for (int c = 0; c < 4; c++) dq[c] = -dq[c];       // shortest way round
    double s = sqrt(dq[0] * dq[0] + dq[1] * dq[1] + dq[2] * dq[2]);
    double r[4] = { q1[0], q1[1], q1[2], q1[3] };
    if (s > 1e-9) {
        double ang = 2 * atan2(s, dq[3]) * k, h = sin(ang / 2) / s;
        double dk[4] = { dq[0] * h, dq[1] * h, dq[2] * h, cos(ang / 2) };
        q_mul(dk, q1, r);
    }
    double nn = sqrt(r[0] * r[0] + r[1] * r[1] + r[2] * r[2] + r[3] * r[3]);
    if (nn < 1e-6) return false;
    float rf[4]; for (int c = 0; c < 4; c++) rf[c] = (float)(r[c] / nn);
    rec::Entry18 e{ 0, x, 0, d.bodyCount, d.heavy, 0, (int)out.size() };
    int o = rec::t18_body_off(e, d.heavy);
    memcpy(out.data() + o, rf, 16);
    double pos[3]; for (int c = 0; c < 3; c++) pos[c] = p1.pos[c] + (p1.pos[c] - p0.pos[c]) * k;
    memcpy(out.data() + o + 16, pos, 24);
    return true;
}

// The two newest samples differ (the heavy body moved or turned): only then is there anything to bridge. A vehicle at
// rest looks the same frozen or not.
inline bool moving(const T18Dense& d) {
    if (d.n < 2) return false;
    const T18Pose &p0 = d.s[0].bodies[d.heavy], &p1 = d.s[1].bodies[d.heavy];
    for (int c = 0; c < 3; c++) if (fabs(p1.pos[c] - p0.pos[c]) > 0.01) return true;
    for (int c = 0; c < 4; c++) if (fabs(p1.rot[c] - p0.rot[c]) > 1e-4) return true;
    return false;
}

// Feeds the native entries of a ch2 msgType 18 frame to the vehicles' samples and the recipient's pairs. Passive.
inline void observe(State& st, uint64_t sid, uint32_t tick, const uint8_t* body, const rec::Entry18* es, int n) {
    PeerState& ps = st.peers[sid];
    for (int i = 0; i < n; i++) {
        const rec::Entry18& e = es[i];
        Pair& pr = ps.pairs[e.vehicleId];
        pr.vid = e.vehicleId; pr.hasNat = true; pr.natX = e.gap; pr.natTick = tick;
        st.cnt.nativeEntries++;
        Src& s = st.srcs[e.vehicleId];
        if (!usable_sample(e)) {                    // at rest: the motion so far is not to be extrapolated any more
            if (!s.idle) st.cnt.idleResets++;
            s.idle = true; s.hist.n = 0;
            continue;
        }
        s.idle = false;
        if (s.hist.n == 0 || (int32_t)(tick - s.hist.s[1].tick) > 0) t18_dense_observe(s.hist, body, e, tick, false);
    }
}

// Drops idle pairs and sources once a minute, so the maps do not grow on a server with vehicle / player churn.
inline void prune(State& st, uint32_t tick) {
    if (st.pruneInit && (int32_t)(tick - st.lastPrune) < kPruneTicks) return;
    st.pruneInit = true; st.lastPrune = tick;
    for (auto& [sid, ps] : st.peers)
        for (auto qit = ps.pairs.begin(); qit != ps.pairs.end();) {
            const Pair& q = qit->second;
            if ((int32_t)(tick - newest_of(q)) > kPruneTicks) qit = ps.pairs.erase(qit);
            else ++qit;
        }
    for (auto sit = st.srcs.begin(); sit != st.srcs.end();) {
        const Src& s = sit->second;
        if (s.hist.n == 0 || (int32_t)(tick - s.hist.s[1].tick) > kPruneTicks) sit = st.srcs.erase(sit);
        else ++sit;
    }
}

// ch2 msgType 18 frame to `sid` (`frame` = transport header + body, `es`/`n` = its entries, walked fully by the caller).
// Observes, then (relay on) edits a COPY: the X of each entry is lowered to the smallest X the server last gave any peer
// for that vehicle. Poses, flags and lengths stay. Returns the copy (caller frees), or nullptr when nothing changes.
// Either way the recipient's D estimate takes the X that goes out.
inline uint8_t* on_ch2(State& st, const Params& p, uint64_t sid, const uint8_t* frame, uint32_t cub,
                       const rec::Entry18* es, int n, uint32_t& outcub, bool rewrite = true) {
    const uint8_t* body = frame + 8; int blen = (int)cub - 8;
    uint32_t tick = rec::U32(body, blen, 8);
    st.lastTick = tick;
    observe(st, sid, tick, body, es, n);
    prune(st, tick);
    PeerState& ps = st.peers[sid];
    std::vector<uint16_t> xs(n);
    bool any = false;
    for (int i = 0; i < n; i++) {
        xs[i] = es[i].gap;
        if (!p.enabled || !rewrite || !usable_sample(es[i])) continue;
        uint16_t m = min_nat_x(st, es[i].vehicleId);
        if (m < es[i].gap) { xs[i] = m; any = true; }
    }
    uint8_t* s = nullptr;
    if (any && (s = static_cast<uint8_t*>(malloc(cub))) != nullptr) {
        memcpy(s, frame, cub);
        for (int i = 0; i < n; i++) if (xs[i] != es[i].gap) memcpy(s + 8 + es[i].off + 5, &xs[i], 2);   // X only
        rec::Walk18 w = rec::walk18(s + 8, blen);
        if (!w.full || w.entries != n) { free(s); s = nullptr; }
    }
    if (!s) for (int i = 0; i < n; i++) xs[i] = es[i].gap;    // nothing rewritten: what goes out is the server's own
    for (int i = 0; i < n; i++) d_got(ps.pairs[es[i].vehicleId], tick, xs[i], es[i].flag == 1);
    if (!s) return nullptr;
    for (int i = 0; i < n; i++) if (xs[i] != es[i].gap) st.cnt.ch2Rewrites++;
    st.cnt.ch2Frames++;
    outcub = cub;
    return s;
}

// The peer's player is at `pos` (client 0x2F).
inline void on_peer_pos(State& st, uint64_t sid, const double pos[3]) {
    PeerState& ps = st.peers[sid];
    ps.hasPos = true; for (int c = 0; c < 3; c++) ps.pos[c] = pos[c];
}

// A fully walked type-8 frame to `sid`: 0x2C = the vehicle is gone for this recipient, 0x38 = despawned for everyone.
inline void on_type8(State& st, uint64_t sid, const uint8_t* body, int blen) {
    int count = (int)rec::U32(body, blen, 16), off = 20;
    for (int i = 0; i < count && off < blen; i++) {
        uint32_t tag = rec::server_tag(rec::U32(body, blen, off));
        int L = rec::decode_len(body, blen, off);
        if (L <= 0) break;
        if (tag == 0x2C || tag == 0x38) {
            uint32_t vid = rec::U32(body, blen, off + 4);
            if (tag == 0x38) {
                st.srcs.erase(vid);
                for (auto& [psid, ps] : st.peers) if (ps.pairs.erase(vid)) st.cnt.removed++;
            } else {
                auto it = st.peers.find(sid);
                if (it != st.peers.end() && it->second.pairs.erase(vid)) st.cnt.removed++;
            }
        }
        off += L;
    }
}

// The entries due for recipient `sid` at frame tick `tick`, as one msgType 18 message appended to its type-8 frame.
// On success returns a malloc'd copy of the frame (messageCount + 1) and COMMITS the entries; if the append is refused
// nothing is committed (retried next tick). Returns nullptr when nothing is due or on refusal.
inline uint8_t* apply_type8(State& st, const Params& p, uint64_t sid, uint32_t tick,
                            const uint8_t* frame, uint32_t cub, uint32_t& outcub, std::vector<Added>* log = nullptr) {
    if (!p.enabled) return nullptr;
    if (cub < 12 || rec::U32(frame, (int)cub, 0) != 0 || rec::U32(frame, (int)cub, 4) != cub - 8) return nullptr;
    uint32_t count = rec::U32(frame, (int)cub, 8);
    if (count < 1 || count > 16) return nullptr;
    auto it = st.peers.find(sid);
    if (it == st.peers.end()) return nullptr;
    PeerState& ps = it->second;
    st.lastTick = tick;
    prune(st, tick);
    // ---- what is due, the most starved first ----
    struct Cand { uint32_t vid; int32_t since; uint16_t x; bool bridged; };
    std::vector<Cand> cands;
    for (auto& [vid, pr] : ps.pairs) {
        if (!pr.hasNat) continue;
        auto sit = st.srcs.find(vid);
        if (sit == st.srcs.end() || sit->second.idle || sit->second.hist.n == 0) continue;
        const T18Dense& h = sit->second.hist;
        int32_t since = (int32_t)(tick - newest_of(pr));
        if (since < kMinSpacing) continue;
        if ((int32_t)(h.s[1].tick - newest_of(pr)) > 0) {   // relay: a newer sample went to another peer
            cands.push_back({ vid, since, min_nat_x(st, vid), false });
            continue;
        }
        // bridge: the client is about to run past its newest sample
        if (!pr.hasD || since < d_at(pr, tick) + kMaxHole - kBridgeMargin || !moving(h)) continue;
        const T18Pose &p0 = h.s[0].bodies[h.heavy], &p1 = h.s[1].bodies[h.heavy];
        double k = (double)(int32_t)(tick - h.s[1].tick) / (double)(int32_t)(h.s[1].tick - h.s[0].tick), at[3];
        for (int c = 0; c < 3; c++) at[c] = p1.pos[c] + (p1.pos[c] - p0.pos[c]) * k;   // where the bridge puts V
        cands.push_back({ vid, since, min_dist_x(st, vid, at), true });
    }
    if (cands.empty()) return nullptr;
    std::sort(cands.begin(), cands.end(), [](const Cand& a, const Cand& b) { return a.since != b.since ? a.since > b.since : a.vid < b.vid; });
    // ---- budget window (per recipient) ----
    const uint32_t win = tick / (uint32_t)(p.budgetWindow < 1 ? 1 : p.budgetWindow);
    if (!ps.budgetInit || win != ps.budgetWin) { ps.budgetInit = true; ps.budgetWin = win; ps.budgetUsed = 0; }
    const uint64_t cap = (uint64_t)(p.capKbpsPerPeer < 0 ? 0 : p.capKbpsPerPeer) * 1000 / 8 * (uint64_t)(p.budgetWindow < 1 ? 1 : p.budgetWindow) / 60;
    // ---- build the message ----
    struct Pend { uint32_t vid; uint16_t x; bool bridged; uint32_t bytes; int32_t age; };
    std::vector<Pend> pend;
    std::vector<uint8_t> ents;
    uint32_t total = 17;                                  // id + tick + blobLen + blob tick + terminator
    for (const Cand& c : cands) {
        Pair& pr = ps.pairs[c.vid];
        // A sample at the tick of a native entry that already went to this recipient would be dropped by the client
        // (not newer than its newest): wait a tick.
        if (pr.natTick == tick) { st.cnt.deferredSameTick++; continue; }
        const Src& s = st.srcs[c.vid];
        std::vector<uint8_t> ent;
        if (!build_entry(s.hist, tick, c.x, ent)) { st.cnt.noEntry++; continue; }
        uint32_t sz = (uint32_t)ent.size();
        if (total + sz > kMaxAppendBytes) continue;            // does not fit beside the others: a smaller one still may
        if (ps.budgetUsed + total + sz > cap) { st.cnt.budgetSkips++; continue; }
        ents.insert(ents.end(), ent.begin(), ent.end());
        total += sz;
        pend.push_back({ c.vid, c.x, c.bridged, sz, (int32_t)(tick - s.hist.s[1].tick) });
    }
    if (pend.empty()) return nullptr;
    // ---- one message: u32 18 | u32 tick | u32 blobLen | u32 tick | entries | u8 0 ----
    std::vector<uint8_t> msg(total);
    uint32_t id = 18, blobLen = 4 + (uint32_t)ents.size() + 1;
    memcpy(msg.data(), &id, 4); memcpy(msg.data() + 4, &tick, 4); memcpy(msg.data() + 8, &blobLen, 4);
    memcpy(msg.data() + 12, &tick, 4);
    memcpy(msg.data() + 16, ents.data(), ents.size());
    msg[msg.size() - 1] = 0;
    uint8_t* out = t18_append_msg_n(frame, cub, msg, (int)pend.size(), outcub);
    if (!out) { st.cnt.refusedAppends++; return nullptr; }
    // ---- commit (only now that the frame carries the entries) ----
    ps.undo.clear(); ps.hasUndo = true; ps.undoTick = tick; ps.undoBytes = total;
    for (const Pend& q : pend) ps.undo.push_back({ q.vid, ps.pairs[q.vid] });
    for (const Pend& q : pend) {
        Pair& pr = ps.pairs[q.vid];
        pr.hasAdded = true; pr.lastAdded = tick; pr.added++;
        d_got(pr, tick, q.x, false);
        st.cnt.entriesAdded++; (q.bridged ? st.cnt.entriesBridged : st.cnt.entriesRelayed)++;
        st.cnt.bytesAdded += q.bytes;
        if (log) log->push_back(Added{ q.vid, q.x, q.bridged, q.bytes, q.age });
    }
    ps.budgetUsed += total;
    st.cnt.msgs++;
    return out;
}

// Steam refused the frame apply_type8 built for `sid` at `tick`: put its pairs back as they were, so the entries go out again on the
// next frame. Counters keep what was built (they count attempts).
inline void rollback(State& st, uint64_t sid, uint32_t tick) {
    auto it = st.peers.find(sid);
    if (it == st.peers.end() || !it->second.hasUndo || it->second.undoTick != tick) return;
    PeerState& ps = it->second;
    for (auto& [vid, old] : ps.undo) ps.pairs[vid] = old;
    ps.budgetUsed = ps.budgetUsed >= ps.undoBytes ? ps.budgetUsed - ps.undoBytes : 0;
    ps.undo.clear(); ps.hasUndo = false;
    st.cnt.rollbacks++;
}

// ch15 close / join: the peer's pairs are dropped (a new session starts without our runs).
inline void reset_peer(State& st, uint64_t sid) { st.peers.erase(sid); }

// Pairs that got an added entry in the last kRelayedTicks (status, vehicles.get).
inline bool relayed(const Pair& q, uint32_t now) { return q.hasAdded && (int32_t)(now - q.lastAdded) <= kRelayedTicks; }
inline int active_pairs(const State& st) {
    int n = 0;
    for (const auto& kv : st.peers) for (const auto& q : kv.second.pairs) if (relayed(q.second, st.lastTick)) n++;
    return n;
}
inline bool is_active(const State& st, uint64_t sid, uint32_t vid) {
    auto it = st.peers.find(sid);
    if (it == st.peers.end()) return false;
    auto q = it->second.pairs.find(vid);
    return q != it->second.pairs.end() && relayed(q->second, st.lastTick);
}

} // namespace relay18
