// relay18.h — msgType 18 relay (switched with `relay`). Header-only so tools/rectest/test_relay18 runs the exact code
// the DLL runs (dllmain.cpp Hooked_Send). Design: 目的と設計.md §3.4.
//
// The client keeps a sample queue per vehicle, renders `D` ticks behind the newest sample (D drifts toward the X of the
// samples; flag=1 sets D = X at once) and extrapolates at most 30 ticks past the newest sample: a longer hole freezes
// the vehicle until the next sample, which then jumps. The server sends a far vehicle every X ticks (up to 720), and X
// can jump from 5 to ~600 at once when the recipient moves away fast, so far vehicles freeze and lag.
//
// For every (recipient B, vehicle V) the server sends natively, on B's per-tick type-8 frame (ch0):
//   1. real    : a sample of V newer than B's newest (it went to another peer) and at least `gap` ticks since B's newest
//                -> that sample (extrapolated the few ticks to the frame tick)
//   2. predict : no such sample, and kPredictAfter ticks since B's newest -> V predicted from its two newest real samples
//                (never from predicted ones). Not when the newest is older than kMaxNativeGap (the server's longest
//                cadence: it should have sent one), nor across a jump faster than kMaxSpeed (a teleport / map wrap).
//   Entries carry X = gap. The first one of a run has flag=1 (D = gap at once); while a run is on, the X of V's native
//   entries to B is set to gap as well, so the server's large X does not pull D back up.
//   Stop (relay off, nothing to send any more, V idle): nothing is added; V's next native entry to B goes out with its own
//   X and flag=1 (D = the server's cadence at once) when that X is above 2 x gap, so the client does not freeze-and-jump
//   while its D creeps up.
//
// All calls run under the DLL's g_cs.
//   observe + rewrite : on_ch2()      every ch2 msgType 18 frame that walks fully, to any peer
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
#include "appearance.h"

namespace relay18 {

constexpr int32_t  kMaxHole        = 30;    // the client extrapolates this far past its newest sample, then freezes
constexpr int32_t  kPredictAfter   = 26;    // predict once B's newest sample is this old (frames to a peer are 1..4 ticks apart)
constexpr int32_t  kMaxNativeGap   = 720;   // the server's longest cadence: a newest real sample older than this is not used
constexpr double   kMaxSpeed       = 40.0;  // m/tick between the two samples; faster = a jump (teleport, map wrap), not motion
constexpr int      kMaxGap         = 30;    // Params::gap range 1..30
constexpr uint32_t kMaxAppendBytes = 4096;  // bytes added to one type-8 frame
constexpr int      kMaxFrameEnt    = 512;   // entries of one ch2 frame we are willing to walk (more: frame left alone)
constexpr int32_t  kPruneTicks     = 3750;  // idle pairs / sources are dropped after this (1 minute)
constexpr uint16_t kIdleX          = 16447; // X of the server's entries for a vehicle at rest (flag 1)
// An external source is preferred for this many ticks after its latest sample.
constexpr int32_t  kExtFedTicks  = 30;
// External history with no sample for this many ticks is dropped; recipient runs end on their next native entry.
constexpr int32_t  kExtStaleTicks = 60;
constexpr uint32_t kMaxExternalOwners = 16;

struct Params {
    bool enabled = false;          // `relay`
    int  gap = 5;                  // Cfg::gap: least spacing of added entries and their X (1..30)
    int  budgetWindow = 60;        // per-recipient budget window (ticks)
    int  capKbpsPerPeer = 2000;    // per-recipient bandwidth cap (kbit/s)
};
inline int gap_of(const Params& p) { return p.gap < 1 ? 1 : p.gap > kMaxGap ? kMaxGap : p.gap; }
inline uint64_t budget_cap(const Params& p) {
    const int window = p.budgetWindow < 1 ? 1 : p.budgetWindow;
    return (uint64_t)(p.capKbpsPerPeer < 0 ? 0 : p.capKbpsPerPeer) * 1000 / 8 * (uint64_t)window / 60;
}

struct Counters {
    uint64_t pairsStarted = 0, pairsStopped = 0, snapsStart = 0, snapsStop = 0;
    uint64_t entriesAdded = 0, entriesReal = 0, entriesPredicted = 0, bytesAdded = 0, msgs = 0;
    uint64_t ch2Rewrites = 0;      // native entries whose X was set to gap
    uint64_t ch2Frames = 0;        // ch2 frames edited
    uint64_t refusedAppends = 0;   // type-8 append refused (state left as it was; retried next tick)
    uint64_t rollbacks = 0;        // frames with added entries that Steam refused (state taken back)
    uint64_t budgetSkips = 0;      // entry held back by the per-recipient cap
    uint64_t noPrediction = 0;     // a prediction was due but not possible (one sample, too old, a jump)
    uint64_t deferredSameTick = 0; // entry held one tick: a native entry already went to the recipient at this tick
    uint64_t idleResets = 0;       // a vehicle went idle (X = 16447): its samples restart
    uint64_t removed = 0;          // pairs dropped on 0x2C / 0x38
    uint64_t nativeEntries = 0;
    uint64_t stopWhy[4] = { 0, 0, 0, 0 };   // stops by reason: 1 relay off, 2 nothing to send, 3 vehicle idle
    uint64_t extSamples = 0;
    uint64_t extNoTmpl = 0, extIdle = 0, extHeavy = 0, extOld = 0;
    uint64_t extDropped = 0, extGone = 0, extStale = 0, extHandback = 0;
    uint64_t emptyStops = 0;       // runs ended because their vehicle's history was emptied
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
    bool hasNat = false; uint16_t natX = 0; uint32_t natTick = 0;   // the server's own last entry to this recipient
    bool hasAdded = false; uint32_t lastAdded = 0;                  // our last added entry
    bool active = false;                            // a run is on (its first entry went out with flag=1)
    bool stopPending = false; uint8_t stopWhy = 0;   // end the run on the next native entry
    uint64_t added = 0;
};
struct PeerState {
    std::map<uint32_t, Pair> pairs;
    uint32_t budgetWin = 0; uint64_t budgetUsed = 0; bool budgetInit = false;
    // The pairs as they were before the last commit, so a send Steam refuses can be taken back (rollback()).
    std::vector<std::pair<uint32_t, Pair>> undo; uint64_t undoBytes = 0; uint32_t undoTick = 0; bool hasUndo = false;
    std::vector<uint32_t> pendingSentOwners; uint32_t pendingSentTick = 0; bool hasPendingSent = false;
};
struct State {
    std::map<uint32_t, Src> srcs;
    std::map<uint64_t, PeerState> peers;
    appearance::State appearances;
    Counters cnt;
    ExternalCounters extOwnerCounters[kMaxExternalOwners + 1];
    uint32_t lastPrune = 0; bool pruneInit = false;
};

inline void reset_world(State& st) {
    st.srcs.clear(); st.peers.clear(); st.lastPrune = 0; st.pruneInit = false;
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
struct Added { uint32_t vid; uint16_t x; uint8_t flag; bool predicted; uint32_t bytes; int32_t age; };   // age: frame tick - newest real sample

// Tick of the newest sample the recipient has for the pair (native or added).
inline uint32_t newest_of(const Pair& pr) {
    if (pr.hasAdded && (!pr.hasNat || (int32_t)(pr.lastAdded - pr.natTick) > 0)) return pr.lastAdded;
    return pr.natTick;
}
// A native entry with a real cadence (1..720). Idle entries (X = 16447) and others are not samples.
inline bool usable_sample(const rec::Entry18& e) { return e.gap >= 1 && e.gap <= 720; }

// Quaternion helpers, (x, y, z, w).
inline void q_mul(const double a[4], const double b[4], double o[4]) {
    o[3] = a[3] * b[3] - a[0] * b[0] - a[1] * b[1] - a[2] * b[2];
    o[0] = a[3] * b[0] + a[0] * b[3] + a[1] * b[2] - a[2] * b[1];
    o[1] = a[3] * b[1] - a[0] * b[2] + a[1] * b[3] + a[2] * b[0];
    o[2] = a[3] * b[2] + a[0] * b[1] - a[1] * b[0] + a[2] * b[3];
}
// The vehicle's entry at frame tick `tick` with X = `x`, from its two newest real samples: the heavy body (world pose)
// moved on at the samples' velocity and turned at their angular velocity; the other bodies keep their newest relative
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

// The two newest samples differ (the heavy body moved or turned): only then is there anything to predict. One sample
// (a far vehicle sent once) or two equal ones look the same frozen or not.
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
            s.idle = true; s.hist.n = 0; s.extTick = 0; s.extOwner = 0;
            continue;
        }
        s.idle = false;
        if (s.ext_fed(tick)) {
            // The history stays external (a native sample a tick away would make a false velocity);
            // only the template's other bodies follow the native stream. A layout change goes back to the native stream.
            if (s.hist.n > 0 && s.hist.bodyCount == e.bodyCount && s.hist.heavy == e.heavy && s.hist.tmpl.size() == (size_t)e.len)
                patch_template_nonheavy(s.hist.tmpl, body, e);
            else { s.hist.n = 0; s.extTick = 0; s.extOwner = 0; t18_dense_observe(s.hist, body, e, tick, false); }
        } else {
            // Back from an external source: restart from native to avoid mixing source velocities.
            if (s.extTick != 0) {
                uint32_t owner = s.extOwner;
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

// The caller's external poses of `vid` are no longer to be used: empty the history so nothing is predicted from them.
// The running pairs of `vid` end on their next native entry (its own X, flag=1 when far: the client's delay goes back to
// the server's cadence at once). Called when the vehicle's history is emptied: without it a run would go on rewriting
// the native X to gap with nothing to add between them, and the client would freeze and jump.
inline void stop_runs(State& st, uint32_t vid) {
    for (auto& [sid, ps] : st.peers) {
        auto it = ps.pairs.find(vid);
        if (it != ps.pairs.end() && it->second.active && !it->second.stopPending) { it->second.stopPending = true; it->second.stopWhy = 2; }
    }
}
inline void drop_external(State& st, uint32_t owner, uint32_t vid) {
    auto it = st.srcs.find(vid);
    if (it == st.srcs.end() || it->second.extTick == 0 || it->second.extOwner != owner) return;
    it->second.hist.n = 0; it->second.extTick = 0; it->second.extOwner = 0;
    st.cnt.extDropped++;
    if (owner <= kMaxExternalOwners) st.extOwnerCounters[owner].dropped++;
    stop_runs(st, vid);
}
inline void drop_all_external(State& st, uint32_t owner) {
    for (auto& [vid, s] : st.srcs) if (s.extTick != 0 && s.extOwner == owner) {
        s.hist.n = 0; s.extTick = 0; s.extOwner = 0; st.cnt.extDropped++;
        if (owner <= kMaxExternalOwners) st.extOwnerCounters[owner].dropped++;
        stop_runs(st, vid);
    }
}

// Drops idle pairs and sources once a minute, so the maps do not grow on a server with vehicle / player churn.
inline void prune(State& st, uint32_t tick) {
    if (st.pruneInit && (int32_t)(tick - st.lastPrune) < kPruneTicks) return;
    st.pruneInit = true; st.lastPrune = tick;
    for (auto& [sid, ps] : st.peers)
        for (auto qit = ps.pairs.begin(); qit != ps.pairs.end();) {
            const Pair& q = qit->second;
            if (!q.active && (int32_t)(tick - newest_of(q)) > kPruneTicks) qit = ps.pairs.erase(qit);
            else ++qit;
        }
    for (auto sit = st.srcs.begin(); sit != st.srcs.end();) {
        const Src& s = sit->second;
        if (s.hist.n == 0 || (int32_t)(tick - s.hist.s[1].tick) > kPruneTicks) sit = st.srcs.erase(sit);
        else ++sit;
    }
}

inline void end_run(State& st, Pair& pr, uint8_t why, bool snapped) {
    pr.active = false; pr.stopPending = false; pr.hasAdded = false;
    st.cnt.pairsStopped++; if (snapped) st.cnt.snapsStop++;
    if (why < 4) st.cnt.stopWhy[why]++;
}
// A vehicle a plug-in appearance rule drives (FakeMissile's fake): appearance.h alone decides what every recipient is
// shown, so the relay neither appends its real pose nor rewrites its native entries. appearance.h edits the fake only
// when it is due, so a real pose the relay appended between those edits would show the fake back at its parking spot
// (0.2.x overwrote every fake record last, the relay's included). A run of the fake is left as it is, not ended: the
// rule may be gone before appearance.h ever snapped the fake, and then the run's own stop snap is still owed.
inline bool appearance_owned(const State& st, uint32_t vid) { return st.appearances.rules.count(vid) != 0; }

// ch2 msgType 18 frame to `sid` (`frame` = transport header + body, `es`/`n` = its entries, walked fully by the caller).
// Observes, then edits a COPY for the recipient's runs: X = gap on running pairs' entries, and the stop (flag=1 with the
// entry's own X) on pairs whose run ends. Returns the copy (caller frees), or nullptr when nothing changes.
inline uint8_t* on_ch2(State& st, const Params& p, uint64_t sid, const uint8_t* frame, uint32_t cub,
                       const rec::Entry18* es, int n, uint32_t& outcub, bool rewrite = true) {
    const uint8_t* body = frame + 8; int blen = (int)cub - 8;
    uint32_t tick = rec::U32(body, blen, 8);
    observe(st, sid, tick, body, es, n);
    prune(st, tick);
    if (!rewrite) return nullptr;                          // observe only (a debug.t18 run is armed for this peer)
    PeerState& ps = st.peers[sid];
    const uint16_t g = (uint16_t)gap_of(p);
    struct Edit { int i; bool setX; bool setFlag; };
    std::vector<Edit> edits;
    for (int i = 0; i < n; i++) {
        auto pit = ps.pairs.find(es[i].vehicleId);
        if (pit == ps.pairs.end() || !pit->second.active) continue;
        Pair& pr = pit->second;
        if (appearance_owned(st, es[i].vehicleId)) continue;
        if (!usable_sample(es[i])) { end_run(st, pr, 3, false); continue; }   // idle entry: the server's own flag 1 stays
        if (!p.enabled && !pr.stopPending) { pr.stopPending = true; pr.stopWhy = 1; }
        if (pr.stopPending) {
            bool snap = es[i].gap > 2 * g;                  // close: D drifts from gap to the server's X by itself
            if (snap && es[i].flag == 0) edits.push_back({ i, false, true });
            end_run(st, pr, pr.stopWhy, snap);
        } else if (es[i].gap != g) edits.push_back({ i, true, false });
    }
    if (edits.empty()) return nullptr;
    uint8_t* s = static_cast<uint8_t*>(malloc(cub));
    if (!s) return nullptr;
    memcpy(s, frame, cub);
    for (const Edit& e : edits) {                          // X and flag only: poses and lengths untouched
        if (e.setX) memcpy(s + 8 + es[e.i].off + 5, &g, 2);
        if (e.setFlag) s[8 + es[e.i].off + 7] = 1;
    }
    rec::Walk18 w = rec::walk18(s + 8, blen);
    if (!w.full || w.entries != n) { free(s); return nullptr; }
    for (const Edit& e : edits) if (e.setX) st.cnt.ch2Rewrites++;
    st.cnt.ch2Frames++;
    outcub = cub;
    return s;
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
    if (!p.enabled) return nullptr;                       // runs end on their next native entry (on_ch2)
    if (cub < 12 || rec::U32(frame, (int)cub, 0) != 0 || rec::U32(frame, (int)cub, 4) != cub - 8) return nullptr;
    uint32_t count = rec::U32(frame, (int)cub, 8);
    if (count < 1 || count > 16) return nullptr;
    auto it = st.peers.find(sid);
    if (it == st.peers.end()) return nullptr;
    PeerState& ps = it->second;
    prune(st, tick);
    const int g = gap_of(p);
    // ---- what is due: the most starved first ----
    struct Cand { uint32_t vid; int32_t since; bool predicted; };
    std::vector<Cand> cands;
    for (auto& [vid, pr] : ps.pairs) {
        if (!pr.hasNat) continue;
        if (appearance_owned(st, vid)) continue;
        int32_t since = (int32_t)(tick - newest_of(pr));
        if (since < g) continue;
        if (pr.natX <= g && since <= pr.natX) continue;     // the server's own cadence already meets gap and is not late
        auto sit = st.srcs.find(vid);
        if (sit != st.srcs.end() && sit->second.extTick != 0 && (int32_t)(tick - sit->second.extTick) > kExtStaleTicks) {
            uint32_t owner = sit->second.extOwner;
            sit->second.hist.n = 0; sit->second.extTick = 0; sit->second.extOwner = 0; st.cnt.extStale++;
            if (owner <= kMaxExternalOwners) st.extOwnerCounters[owner].stale++;
            stop_runs(st, vid);
        }
        if (sit == st.srcs.end() || sit->second.idle || sit->second.hist.n == 0) {
            bool emptied = sit == st.srcs.end() || (!sit->second.idle && sit->second.hist.n == 0);   // idle ends on its own entry
            if (emptied && pr.active && !pr.stopPending) { pr.stopPending = true; pr.stopWhy = 2; st.cnt.emptyStops++; }
            continue;
        }
        // An external source can keep samples fresh after the server stopped sending to this recipient (0x2C missed):
        // no native entry for longer than the server's longest cadence means the recipient no longer has the vehicle.
        if (sit->second.extTick != 0 && (int32_t)(tick - pr.natTick) > kMaxNativeGap + kPredictAfter) {
            st.cnt.extGone++;
            uint32_t owner = sit->second.extOwner;
            if (owner <= kMaxExternalOwners) st.extOwnerCounters[owner].gone++;
            continue;
        }
        bool real = (int32_t)(sit->second.hist.s[1].tick - newest_of(pr)) > 0;
        if (!real && (since < kPredictAfter || !moving(sit->second.hist))) continue;   // a vehicle at rest stays put when frozen
        cands.push_back({ vid, since, !real });
    }
    if (cands.empty()) return nullptr;
    std::sort(cands.begin(), cands.end(), [](const Cand& a, const Cand& b) { return a.since != b.since ? a.since > b.since : a.vid < b.vid; });
    // ---- budget window (per recipient) ----
    const uint32_t win = tick / (uint32_t)(p.budgetWindow < 1 ? 1 : p.budgetWindow);
    if (!ps.budgetInit || win != ps.budgetWin) { ps.budgetInit = true; ps.budgetWin = win; ps.budgetUsed = 0; }
    const uint64_t cap = (uint64_t)(p.capKbpsPerPeer < 0 ? 0 : p.capKbpsPerPeer) * 1000 / 8 * (uint64_t)(p.budgetWindow < 1 ? 1 : p.budgetWindow) / 60;
    // ---- build the message ----
    struct Pend { uint32_t vid; bool snap; bool predicted; uint32_t bytes; int32_t age; };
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
        if (!build_entry(s.hist, tick, (uint16_t)g, ent)) {
            st.cnt.noPrediction++;
            if (pr.active && !pr.stopPending) { pr.stopPending = true; pr.stopWhy = 2; }   // ends on the next native entry
            continue;
        }
        bool snap = !pr.active;
        if (snap) ent[7] = 1;
        uint32_t sz = (uint32_t)ent.size();
        if (total + sz > kMaxAppendBytes) continue;            // does not fit beside the others: a smaller one still may
        if (ps.budgetUsed + total + sz > cap) { st.cnt.budgetSkips++; continue; }
        ents.insert(ents.end(), ent.begin(), ent.end());
        total += sz;
        pend.push_back({ c.vid, snap, c.predicted, sz, (int32_t)(tick - s.hist.s[1].tick) });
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
        if (q.snap) { pr.active = true; st.cnt.snapsStart++; st.cnt.pairsStarted++; }
        pr.stopPending = false;                            // something to send again: the run goes on
        pr.hasAdded = true; pr.lastAdded = tick; pr.added++;
        st.cnt.entriesAdded++; (q.predicted ? st.cnt.entriesPredicted : st.cnt.entriesReal)++;
        st.cnt.bytesAdded += q.bytes;
        if (log) log->push_back(Added{ q.vid, (uint16_t)g, (uint8_t)(q.snap ? 1 : 0), q.predicted, q.bytes, q.age });
    }
    ps.budgetUsed += total;
    st.cnt.msgs++;
    return out;
}

// Steam refused the frame apply_type8 built for `sid` at `tick`: put its pairs back as they were, so the entries (and a
// start snap) go out again on the next frame. Counters keep what was built (they count attempts).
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

inline int active_pairs(const State& st) {
    int n = 0;
    for (const auto& kv : st.peers) for (const auto& q : kv.second.pairs) if (q.second.active) n++;
    return n;
}
inline bool is_active(const State& st, uint64_t sid, uint32_t vid) {
    auto it = st.peers.find(sid);
    if (it == st.peers.end()) return false;
    auto q = it->second.pairs.find(vid);
    return q != it->second.pairs.end() && q->second.active;
}

} // namespace relay18
