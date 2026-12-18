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
// own, from the samples and the X values seen. The one exception is a vehicle fed by an external source (below), which
// keeps a per-recipient run and uses flag = 1 at its start and its stop.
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
// External sources (plug-ins, see pluginhost.h): a plug-in may supply V's world pose (observe_external). That pose becomes
// the newest real sample of V's history, so relay uses it like a native sample of another peer. The history stays
// external while the external feed is fresh (kExtFedTicks); a vehicle with no external sample for kExtStaleTicks is
// dropped. While the source is held (extTick != 0) V's entries to a recipient carry X = kMinSpacing (the source's own
// cadence), the first one of a run with flag = 1 (D = X at once), there is no bridge or prediction for V, and the
// recipient's native entries of V go out with X = kMinSpacing too. When the source ends (drop, stale, handback, layout
// change, idle, relay off, unload) each recipient running on it owes a stop: its next native entry of V gets flag = 1
// when its X is above 2 * kMinSpacing, so its D goes back to the server's cadence at once. A stop or a run's start is
// taken back when Steam refuses the frame that carried it (rollback_ch2 / Pair undo), so it is sent again.
// Appearance rules (appearance.h) own their vehicles: the relay neither appends nor rewrites them.
//
// All calls run under the DLL's g_cs.
//   observe + rewrite : on_ch2()      every ch2 msgType 18 frame that walks fully, to any peer
//   copy sent / refused: ch2_sent()   (Steam's result for the copy on_ch2 built; a refused copy takes its stop back)
//   peer position     : on_peer_pos() every client 0x2F (world position of the peer's player)
//   removals          : on_type8()    every fully walked type-8 frame (0x2C gone for that peer, 0x38 despawned)
//   append            : apply_type8() the type-8 frame of a recipient, appends at most one msgType 18 message
//   external pose     : observe_external() / drop_external() / drop_all_external() (plug-in host)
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
#include "appearance.h"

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
// An external source is preferred for this many ticks after its latest sample.
constexpr int32_t  kExtFedTicks    = 30;
// External history with no sample for this many ticks is dropped; the recipients stop getting the vehicle from it.
constexpr int32_t  kExtStaleTicks  = 60;
constexpr uint32_t kMaxExternalOwners = 16;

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
// Bytes a recipient may take in one budget window (per-recipient cap).
inline uint64_t budget_cap(const Params& p) {
    const int window = p.budgetWindow < 1 ? 1 : p.budgetWindow;
    return (uint64_t)(p.capKbpsPerPeer < 0 ? 0 : p.capKbpsPerPeer) * 1000 / 8 * (uint64_t)window / 60;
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
    uint64_t extSamples = 0;       // external poses accepted
    uint64_t extNoTmpl = 0, extIdle = 0, extHeavy = 0, extOld = 0;   // external poses refused, by reason
    uint64_t extDropped = 0, extGone = 0, extStale = 0, extHandback = 0;
    uint64_t extStarts = 0;        // entries added with flag = 1 from an external source (a run's first)
    uint64_t emptyStops = 0;       // external runs that came to owe a stop because their source ended (once per recipient and run)
    uint64_t extStops = 0;         // native entries that ended a run (flag = 1 when their X is far)
};

struct ExternalCounters {
    uint64_t samples = 0, noTemplate = 0, idle = 0, heavyNotZero = 0, old = 0;
    uint64_t dropped = 0, gone = 0, stale = 0, handback = 0;
    uint64_t sentEntries = 0, lastSentMs = 0;
};

struct Src {                                                     // one vehicle, all peers' native samples
    T18Dense hist;                                               // newest two real samples (own = false); the external source when externally fed
    bool idle = false;                                           // the newest native entry was an idle one
    uint32_t extTick = 0;                                        // tick of newest external sample in hist (0 = none)
    uint32_t extOwner = 0;                                       // owner slot (1..16), or 0 when no external source is held
    bool hasNative = false;
    uint32_t nativeTick = 0;
    uint16_t nativeBodyCount = 0, nativeHeavy = 0;
    bool ext_fed(uint32_t tick) const { return extTick != 0 && (int32_t)(tick - extTick) <= kExtFedTicks; }
};
struct Pair {                                                    // one (recipient, vehicle)
    uint32_t vid = 0;
    bool hasNat = false; uint16_t natX = 0; uint32_t natTick = 0;   // the server's own last entry to this recipient (its X)
    bool hasAdded = false; uint32_t lastAdded = 0;                  // our last added entry
    bool hasD = false; double d = 0; uint16_t dX = 0; uint32_t dTick = 0;   // the client's D as estimated at dTick, drifting to dX
    uint64_t added = 0;
    bool extOn = false;   // V's entries to this recipient are fed from an external source (X = kMinSpacing, a run's first went out with flag 1)
    bool extEnd = false;  // that source ended: the recipient's next native entry of V gets flag 1 when its X is above 2 * kMinSpacing
};
struct PeerState {
    std::map<uint32_t, Pair> pairs;
    bool hasPos = false; double pos[3] = { 0, 0, 0 };   // the peer's player, from its newest 0x2F
    uint32_t budgetWin = 0; uint64_t budgetUsed = 0; bool budgetInit = false;
    // The pairs as they were before the last commit, so a send Steam refuses can be taken back (rollback()).
    std::vector<std::pair<uint32_t, Pair>> undo; uint64_t undoBytes = 0; uint32_t undoTick = 0; bool hasUndo = false;
    std::vector<uint32_t> pendingSentOwners; uint32_t pendingSentTick = 0; bool hasPendingSent = false;
    // The external-run state on_ch2 changed in the last ch2 copy for this peer: extEnd and the D estimate before the copy.
    // Taken back when Steam refuses the copy (rollback_ch2): the stop it carried is owed again, and the client's D is
    // still where it was (it got neither the stop nor its X).
    struct Ch2Undo { uint32_t vid; bool wasEnd; bool hasD; double d; uint16_t dX; uint32_t dTick; };
    std::vector<Ch2Undo> ch2Undo; uint32_t ch2UndoTick = 0; bool hasCh2Undo = false;
};
struct State {
    std::map<uint32_t, Src> srcs;
    std::map<uint64_t, PeerState> peers;
    appearance::State appearances;
    Counters cnt;
    ExternalCounters extOwnerCounters[kMaxExternalOwners + 1];
    uint32_t lastPrune = 0; bool pruneInit = false;
    uint32_t lastTick = 0;                                       // newest frame tick seen (status only)
};

inline void reset_world(State& st) {
    st.srcs.clear(); st.peers.clear(); st.lastPrune = 0; st.pruneInit = false; st.lastTick = 0;
}

// V's external source is held: its history is the external one (not yet ended).
inline bool ext_held(const State& st, uint32_t vid) {
    auto it = st.srcs.find(vid);
    return it != st.srcs.end() && it->second.extTick != 0;
}
// V's external source ended: every recipient running on it owes a stop (its next native entry of V gets flag 1 when far).
inline void ext_ended(State& st, uint32_t vid) {
    for (auto& [sid, ps] : st.peers) {
        auto it = ps.pairs.find(vid);
        if (it != ps.pairs.end() && it->second.extOn && !it->second.extEnd) { it->second.extEnd = true; st.cnt.emptyStops++; }
    }
}

// Appearance additions share the same recipient window as relay18. The hook holds g_cs
// across reservation and transaction construction, so this does not need a second lock.
inline uint64_t append_budget_available(State& st, const Params& p, uint64_t sid, uint32_t tick) {
    PeerState& peer = st.peers[sid];
    const uint32_t window = (uint32_t)(p.budgetWindow < 1 ? 1 : p.budgetWindow);
    const uint32_t win = tick / window;
    if (!peer.budgetInit || win != peer.budgetWin) { peer.budgetInit = true; peer.budgetWin = win; peer.budgetUsed = 0; }
    const uint64_t cap = budget_cap(p);
    return peer.budgetUsed >= cap ? 0 : cap - peer.budgetUsed;
}
inline bool reserve_appearance_budget(State& st, const Params& p, uint64_t sid, uint32_t tick, uint64_t bytes) {
    PeerState& peer = st.peers[sid];
    const uint32_t window = (uint32_t)(p.budgetWindow < 1 ? 1 : p.budgetWindow);
    const uint32_t win = tick / window;
    if (!peer.budgetInit || win != peer.budgetWin) { peer.budgetInit = true; peer.budgetWin = win; peer.budgetUsed = 0; }
    const uint64_t cap = budget_cap(p);
    if (peer.budgetUsed > cap || bytes > cap - peer.budgetUsed) return false;
    peer.budgetUsed += bytes;
    return true;
}
inline void rollback_appearance_budget(State& st, const Params& p, uint64_t sid, uint32_t tick, uint64_t bytes) {
    auto it = st.peers.find(sid); if (it == st.peers.end()) return;
    PeerState& peer = it->second;
    const uint32_t window = (uint32_t)(p.budgetWindow < 1 ? 1 : p.budgetWindow);
    if (!peer.budgetInit || peer.budgetWin != tick / window) return;
    peer.budgetUsed = peer.budgetUsed >= bytes ? peer.budgetUsed - bytes : 0;
}

enum ExternalResult { kExternalAccepted, kExternalNoTemplate, kExternalIdle, kExternalHeavyNotZero,
                      kExternalOld, kExternalConflict, kExternalInvalidOwner };

// One entry of an appended message, as the test sees it.
struct Added { uint32_t vid; uint16_t x; bool bridged; uint32_t bytes; int32_t age; uint8_t flag; };   // age: frame tick - newest real sample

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

// Copies a native entry over the template of an external-fed source, except the heavy body (the external pose): the header
// and the other bodies, which are relative to the heavy one. Same bodyCount / heavy / length (caller checks).
inline void patch_template_nonheavy(std::vector<uint8_t>& tmpl, const uint8_t* body, const rec::Entry18& e) {
    const size_t heavyAt = 12, heavyLen = 40;                    // heavy body first after the 12-byte header: rot f32 x4 + pos f64 x3
    memcpy(tmpl.data(), body + e.off, heavyAt);
    memcpy(tmpl.data() + heavyAt + heavyLen, body + e.off + heavyAt + heavyLen, tmpl.size() - heavyAt - heavyLen);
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
        if (!s.hasNative || (int32_t)(tick - s.nativeTick) > 0) {
            s.hasNative = true; s.nativeTick = tick; s.nativeBodyCount = e.bodyCount; s.nativeHeavy = e.heavy;
        }
        if (!usable_sample(e)) {                    // at rest: the motion so far is not to be extrapolated any more
            if (!s.idle) st.cnt.idleResets++;
            if (s.extTick != 0) ext_ended(st, e.vehicleId);   // an idle entry carries flag 1 itself: no stop snap owed
            s.idle = true; s.hist.n = 0; s.extTick = 0; s.extOwner = 0;
            continue;
        }
        s.idle = false;
        if (s.ext_fed(tick)) {
            // The history stays external (a native sample a tick away would make a false velocity);
            // only the template's other bodies follow the native stream. A layout change goes back to the native stream.
            if (s.hist.n > 0 && s.hist.bodyCount == e.bodyCount && s.hist.heavy == e.heavy && s.hist.tmpl.size() == (size_t)e.len)
                patch_template_nonheavy(s.hist.tmpl, body, e);
            else {
                ext_ended(st, e.vehicleId);
                s.hist.n = 0; s.extTick = 0; s.extOwner = 0; t18_dense_observe(s.hist, body, e, tick, false);
            }
        } else {
            // Back from an external source: restart from native to avoid mixing source velocities.
            if (s.extTick != 0) {
                uint32_t owner = s.extOwner;
                ext_ended(st, e.vehicleId);
                s.hist.n = 0; s.extTick = 0; s.extOwner = 0; st.cnt.extHandback++;
                if (owner <= kMaxExternalOwners) st.extOwnerCounters[owner].handback++;
            }
            if (s.hist.n == 0 || (int32_t)(tick - s.hist.s[1].tick) > 0) t18_dense_observe(s.hist, body, e, tick, false);
        }
    }
}

// Accept one externally supplied pose as the newest real sample. Validation order matches the historical source path.
inline ExternalResult observe_external(State& st, uint32_t owner, uint32_t vid, uint32_t tick,
                                       const double pos[3], const float rot[4], int gap) {
    if (owner == 0 || owner > kMaxExternalOwners) return kExternalInvalidOwner;
    ExternalCounters& oc = st.extOwnerCounters[owner];
    auto it = st.srcs.find(vid);
    if (it == st.srcs.end() || it->second.hist.n == 0 || it->second.hist.tmpl.empty()) {
        st.cnt.extNoTmpl++; oc.noTemplate++; return kExternalNoTemplate;
    }
    Src& s = it->second;
    if (s.idle) { st.cnt.extIdle++; oc.idle++; return kExternalIdle; }
    T18Dense& h = s.hist;
    if (h.heavy != 0) { st.cnt.extHeavy++; oc.heavyNotZero++; return kExternalHeavyNotZero; }
    if ((int32_t)(tick - h.s[1].tick) <= 0) { st.cnt.extOld++; oc.old++; return kExternalOld; }
    if (s.extTick != 0 && s.extOwner != owner) return kExternalConflict;
    T18Sample smp = h.s[1];                                      // the other bodies as the newest sample had them
    smp.tick = tick; smp.gap = (uint16_t)(gap < 1 ? 1 : gap > 720 ? 720 : gap);
    for (int c = 0; c < 4; c++) smp.bodies[h.heavy].rot[c] = rot[c];
    for (int c = 0; c < 3; c++) smp.bodies[h.heavy].pos[c] = pos[c];
    if (s.extTick == 0) {                                        // first external sample: do not mix source velocities
        h.s[0] = smp; h.s[0].tick = tick - (uint32_t)smp.gap;   // hold still until the next external sample
    } else h.s[0] = h.s[1];
    h.s[1] = smp; h.n = 2;
    memcpy(h.tmpl.data() + 12, rot, 16);                         // template heavy body = the external pose
    memcpy(h.tmpl.data() + 28, pos, 24);
    s.extTick = tick; s.extOwner = owner;
    st.cnt.extSamples++; oc.samples++;
    return kExternalAccepted;
}

// The caller's external poses of `vid` are no longer to be used: empty the history, so nothing is added from them. The
// recipients then get the vehicle natively again (apply_type8 skips a vehicle with no history).
inline void drop_external(State& st, uint32_t owner, uint32_t vid) {
    auto it = st.srcs.find(vid);
    if (it == st.srcs.end() || it->second.extTick == 0 || it->second.extOwner != owner) return;
    it->second.hist.n = 0; it->second.extTick = 0; it->second.extOwner = 0;
    st.cnt.extDropped++;
    if (owner <= kMaxExternalOwners) st.extOwnerCounters[owner].dropped++;
    ext_ended(st, vid);
}
inline void drop_all_external(State& st, uint32_t owner) {
    for (auto& [vid, s] : st.srcs) if (s.extTick != 0 && s.extOwner == owner) {
        s.hist.n = 0; s.extTick = 0; s.extOwner = 0; st.cnt.extDropped++;
        if (owner <= kMaxExternalOwners) st.extOwnerCounters[owner].dropped++;
        ext_ended(st, vid);
    }
}
// Unload: every external source ends now, while the send hook is still installed, so each recipient running on one
// gets its stop (flag 1 when far) on its next native entry of the vehicle.
inline void drop_every_external(State& st) {
    for (uint32_t owner = 1; owner <= kMaxExternalOwners; owner++) drop_all_external(st, owner);
}
// Recipients still running on an external source: their stop has not gone out yet.
inline uint32_t pending_ext_stops(const State& st) {
    uint32_t n = 0;
    for (const auto& [sid, ps] : st.peers) for (const auto& [vid, pr] : ps.pairs) if (pr.extOn) n++;
    return n;
}

// Drops idle pairs and sources once a minute, so the maps do not grow on a server with vehicle / player churn.
inline void prune(State& st, uint32_t tick) {
    if (st.pruneInit && (int32_t)(tick - st.lastPrune) < kPruneTicks) return;
    st.pruneInit = true; st.lastPrune = tick;
    for (auto& [sid, ps] : st.peers)
        for (auto qit = ps.pairs.begin(); qit != ps.pairs.end();) {
            const Pair& q = qit->second;
            if (!q.extOn && (int32_t)(tick - newest_of(q)) > kPruneTicks) qit = ps.pairs.erase(qit);   // a run owing its stop stays
            else ++qit;
        }
    for (auto sit = st.srcs.begin(); sit != st.srcs.end();) {
        const Src& s = sit->second;
        if (s.hist.n == 0 || (int32_t)(tick - s.hist.s[1].tick) > kPruneTicks) sit = st.srcs.erase(sit);
        else ++sit;
    }
}

// A vehicle an appearance rule drives (e.g. FakeMissile's fake): appearance.h alone decides what every recipient is
// shown, so the relay neither appends its real pose nor rewrites its native entries. appearance.h edits the fake only
// when it is due, so a real pose the relay appended between those edits would show the fake back at its parking spot
// (0.2.x overwrote every fake record last, the relay's included).
inline bool appearance_owned(const State& st, uint32_t vid) { return st.appearances.rules.count(vid) != 0; }

// ch2 msgType 18 frame to `sid` (`frame` = transport header + body, `es`/`n` = its entries, walked fully by the caller).
// Observes, then (relay on) edits a COPY: the X of each entry is lowered to the smallest X the server last gave any peer
// for that vehicle. Poses, flags and lengths stay. Returns the copy (caller frees), or nullptr when nothing changes.
// Either way the recipient's D estimate takes the X that goes out.
// The copy edits X (min rewrite; during an external run the source's cadence) and, for a run's stop, flag 1. Not done with
// rewrite = false (a debug.t18 dense run is armed): then nothing changes, the run stays as it is.
inline uint8_t* on_ch2(State& st, const Params& p, uint64_t sid, const uint8_t* frame, uint32_t cub,
                       const rec::Entry18* es, int n, uint32_t& outcub, bool rewrite = true) {
    const uint8_t* body = frame + 8; int blen = (int)cub - 8;
    uint32_t tick = rec::U32(body, blen, 8);
    st.lastTick = tick;
    observe(st, sid, tick, body, es, n);
    prune(st, tick);
    PeerState& ps = st.peers[sid];
    std::vector<uint16_t> xs(n);
    std::vector<uint8_t> setFlag(n, 0);
    std::vector<PeerState::Ch2Undo> undo;            // the external-run state this frame changes (see PeerState::ch2Undo)
    bool any = false;
    for (int i = 0; i < n; i++) {
        xs[i] = es[i].gap;
        const uint32_t vid = es[i].vehicleId;
        if (!rewrite || appearance_owned(st, vid)) continue;
        auto pit = ps.pairs.find(vid);
        Pair* pr = pit != ps.pairs.end() && pit->second.extOn ? &pit->second : nullptr;
        if (pr && p.enabled && !pr->extEnd && usable_sample(es[i]) && ext_held(st, vid)) {
            // An external run: the entry carries the source's own cadence (kMinSpacing) and keeps D there.
            if (es[i].gap > kMinSpacing) { xs[i] = kMinSpacing; any = true; }
            continue;
        }
        if (p.enabled && usable_sample(es[i])) {
            uint16_t m = min_nat_x(st, vid);
            if (m < es[i].gap) { xs[i] = m; any = true; }
        }
        if (pr) {
            // The run ends on this entry (relay off, the source ended, or a stop owed): the X that goes out decides.
            // Far above the source's cadence, D is set to it at once (flag 1), instead of creeping up from kMinSpacing.
            // Only a stop that a copy carries needs taking back if the copy is refused (rollback_ch2).
            const bool wasEnd = pr->extEnd;
            pr->extOn = false; pr->extEnd = false;
            st.cnt.extStops++;
            if (xs[i] > 2 * kMinSpacing && es[i].flag == 0) {
                setFlag[i] = 1; any = true;
                undo.push_back({ vid, wasEnd, pr->hasD, pr->d, pr->dX, pr->dTick });   // D before d_got below
            }
        }
    }
    uint8_t* s = nullptr;
    if (any && (s = static_cast<uint8_t*>(malloc(cub))) != nullptr) {
        memcpy(s, frame, cub);
        for (int i = 0; i < n; i++) {                                         // X and flag only
            if (xs[i] != es[i].gap) memcpy(s + 8 + es[i].off + 5, &xs[i], 2);
            if (setFlag[i]) s[8 + es[i].off + 7] = 1;
        }
        rec::Walk18 w = rec::walk18(s + 8, blen);
        if (!w.full || w.entries != n) { free(s); s = nullptr; }
    }
    if (!s) {                                                  // nothing rewritten: what goes out is the server's own
        for (int i = 0; i < n; i++) { xs[i] = es[i].gap; setFlag[i] = 0; }
        for (const auto& u : undo) {                           // no copy carries the stop: it stays owed
            Pair& q = ps.pairs[u.vid]; q.extOn = true; q.extEnd = u.wasEnd;
        }
        undo.clear();
    }
    ps.ch2Undo = undo; ps.ch2UndoTick = tick; ps.hasCh2Undo = !undo.empty();
    for (int i = 0; i < n; i++) d_got(ps.pairs[es[i].vehicleId], tick, xs[i], es[i].flag == 1 || setFlag[i]);
    if (!s) return nullptr;
    for (int i = 0; i < n; i++) if (xs[i] != es[i].gap) st.cnt.ch2Rewrites++;
    st.cnt.ch2Frames++;
    outcub = cub;
    return s;
}

// The ch2 copy on_ch2 built for `sid` at `tick` went to Steam and was accepted (commit), or refused (rollback: the run's
// stop is owed again, so the next native entry carries it).
inline void commit_ch2(State& st, uint64_t sid, uint32_t tick) {
    auto it = st.peers.find(sid);
    if (it == st.peers.end() || !it->second.hasCh2Undo || it->second.ch2UndoTick != tick) return;
    it->second.ch2Undo.clear(); it->second.hasCh2Undo = false;
}
inline void rollback_ch2(State& st, uint64_t sid, uint32_t tick) {
    auto it = st.peers.find(sid);
    if (it == st.peers.end() || !it->second.hasCh2Undo || it->second.ch2UndoTick != tick) return;
    PeerState& ps = it->second;
    for (const auto& u : ps.ch2Undo) {
        auto q = ps.pairs.find(u.vid);
        if (q == ps.pairs.end()) continue;
        Pair& pr = q->second;
        pr.extOn = true; pr.extEnd = u.wasEnd;
        pr.hasD = u.hasD; pr.d = u.d; pr.dX = u.dX; pr.dTick = u.dTick;   // the client never got the stop's X
    }
    ps.ch2Undo.clear(); ps.hasCh2Undo = false;
}

// What Steam made of the ch2 copy on_ch2 built: accepted only when Steam was called and returned k_EResultOK (1).
// Anything else (refused, or not handed to Steam at all) takes the copy's stop back, so the next native entry carries it.
inline void ch2_sent(State& st, uint64_t sid, uint32_t tick, bool calledSteam, int32_t rc) {
    if (calledSteam && rc == 1) commit_ch2(st, sid, tick);
    else rollback_ch2(st, sid, tick);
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
        if (appearance_owned(st, vid)) continue;
        auto sit = st.srcs.find(vid);
        if (sit != st.srcs.end() && sit->second.extTick != 0 && (int32_t)(tick - sit->second.extTick) > kExtStaleTicks) {
            uint32_t owner = sit->second.extOwner;
            sit->second.hist.n = 0; sit->second.extTick = 0; sit->second.extOwner = 0; st.cnt.extStale++;
            if (owner <= kMaxExternalOwners) st.extOwnerCounters[owner].stale++;
            ext_ended(st, vid);
        }
        if (sit == st.srcs.end() || sit->second.idle || sit->second.hist.n == 0) continue;
        // An external source can keep samples fresh after the server stopped sending to this recipient (0x2C missed):
        // no native entry for longer than the server's longest cadence (plus the bridge's reach) means the recipient
        // no longer has the vehicle.
        if (sit->second.extTick != 0 && (int32_t)(tick - pr.natTick) > kMaxNativeGap + kMaxHole) {
            st.cnt.extGone++;
            uint32_t owner = sit->second.extOwner;
            if (owner <= kMaxExternalOwners) st.extOwnerCounters[owner].gone++;
            continue;
        }
        const T18Dense& h = sit->second.hist;
        int32_t since = (int32_t)(tick - newest_of(pr));
        if (since < kMinSpacing) continue;
        // An external source is for recipients the server feeds coarsely. One it already feeds at the finest cadence, and
        // not late, gets the server's own entries only: an external pose beside them (the same tick, a few cm and a few
        // ticks off) makes the vehicle shake (as before the 0.3.1 merge, and as the 0x81 relay with relayMinGap).
        if (sit->second.extTick != 0 && pr.natX <= kMinSpacing && since <= pr.natX) continue;
        const bool held = sit->second.extTick != 0;           // an external source feeds V (its X and flag rules apply)
        if ((int32_t)(h.s[1].tick - newest_of(pr)) > 0) {   // relay: a newer sample went to another peer
            cands.push_back({ vid, since, held ? (uint16_t)kMinSpacing : min_nat_x(st, vid), false });
            continue;
        }
        if (held) continue;                                  // no bridge for a vehicle the external poses are fed to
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
    const uint64_t cap = budget_cap(p);
    // ---- build the message ----
    struct Pend { uint32_t vid; uint16_t x; bool bridged; uint32_t bytes; int32_t age; uint8_t flag; bool ext; };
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
        const bool ext = s.extTick != 0;
        // A run's first entry from an external source is flag 1 only when the client's D is far above the source's cadence
        // (the recipient was fed coarsely): flag 1 makes the client drop the samples it holds, which shows the vehicle
        // jumping (a missile's trail splits) when it hands over from a close native feed whose D is already about X.
        const double dNow = pr.hasD ? d_at(pr, tick) : pr.hasNat ? (double)pr.natX : 0.0;   // no sample yet: its first sets D itself
        const uint8_t flag = ext && (!pr.extOn || pr.extEnd) && dNow > 2.0 * kMinSpacing ? 1 : 0;
        ent[7] = flag;
        uint32_t sz = (uint32_t)ent.size();
        if (total + sz > kMaxAppendBytes) continue;            // does not fit beside the others: a smaller one still may
        if (ps.budgetUsed + total + sz > cap) { st.cnt.budgetSkips++; continue; }
        ents.insert(ents.end(), ent.begin(), ent.end());
        total += sz;
        pend.push_back({ c.vid, c.x, c.bridged, sz, (int32_t)(tick - s.hist.s[1].tick), flag, ext });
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
    ps.pendingSentOwners.clear(); ps.hasPendingSent = true; ps.pendingSentTick = tick;
    for (const Pend& q : pend) ps.undo.push_back({ q.vid, ps.pairs[q.vid] });
    for (const Pend& q : pend) {
        Pair& pr = ps.pairs[q.vid];
        uint32_t owner = st.srcs[q.vid].extOwner;
        if (owner > 0 && owner <= kMaxExternalOwners) ps.pendingSentOwners.push_back(owner);
        pr.hasAdded = true; pr.lastAdded = tick; pr.added++;
        if (q.ext) { if (q.flag) st.cnt.extStarts++; pr.extOn = true; pr.extEnd = false; }
        d_got(pr, tick, q.x, q.flag == 1);
        st.cnt.entriesAdded++; (q.bridged ? st.cnt.entriesBridged : st.cnt.entriesRelayed)++;
        st.cnt.bytesAdded += q.bytes;
        if (log) log->push_back(Added{ q.vid, q.x, q.bridged, q.bytes, q.age, q.flag });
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
    if (ps.hasPendingSent && ps.pendingSentTick == tick) { ps.pendingSentOwners.clear(); ps.hasPendingSent = false; }
    st.cnt.rollbacks++;
}

// The appended frame was accepted by Steam. Count only entries whose source still belongs to a plug-in.
inline void sent(State& st, uint64_t sid, uint32_t tick, uint64_t nowMs) {
    auto it = st.peers.find(sid);
    if (it == st.peers.end() || !it->second.hasPendingSent || it->second.pendingSentTick != tick) return;
    PeerState& ps = it->second;
    for (uint32_t owner : ps.pendingSentOwners) if (owner <= kMaxExternalOwners) {
        ExternalCounters& c = st.extOwnerCounters[owner]; c.sentEntries++; c.lastSentMs = nowMs;
    }
    ps.pendingSentOwners.clear(); ps.hasPendingSent = false;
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
