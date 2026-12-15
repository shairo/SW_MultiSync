// WebMap feed logic. This file depends only on the public plug-in ABI and shared JSON helpers.
//
// The addon (script.lua) reads server.getVehiclePos for every vehicle every 3 ticks and sends [id, x, y, z, qx, qy, qz, qw]
// with its own counter tc (and ep = the addon generation, fl = 0 when nothing was queued in Stormworks). The world tick is
// tc + K. K comes from two estimators (arrival: the newest world tick minus tc, from fl == 0 batches; matched: a native
// heavy-body pose of the msgType 18 stream against the addon track). The feed is used as soon as K is known; the matching
// of native poses against the track only refuses it (see trusted() below): the whole feed stops while the vehicles that
// disagreed lately are at least kRefuseVehicles and outnumber the vehicles that agreed. Per vehicle, 3 disagreeing native
// poses in a row switch its addon feed off. Design: docs/progress/webmap-vpos.md (sections 1 to 3).
//
// Holds no globals: the plug-in owns one State and talks to the host only through SwHostApi.
#pragma once
#include <cstdint>
#include <cstring>
#include <cmath>
#include <cstdlib>
#include <cstddef>
#include <vector>
#include <unordered_map>
#include <unordered_set>
#include <algorithm>
#include "../../src/pluginapi/swplugin.h"
#include "../../src/common/json.h"

namespace webmap {

constexpr int    kRing        = 24;     // addon samples kept per vehicle (≈ 72 ticks at 3)
constexpr double kMatchDist   = 0.3;    // K vote: a native heavy pose matches the addon track within this (m)
constexpr double kMinStep     = 0.5;    // K vote: only vehicles moving at least this per tick can tell ticks apart (m)
constexpr int    kVoteRing    = 16;     // recent votes considered
constexpr int    kVotesNeeded = 4;      // agreeing votes needed to adopt / change K
constexpr int    kArrRing     = 64;     // fl == 0 arrivals kept
constexpr int    kArrMin      = 8;      // arrivals needed before the arrival offset is used
constexpr int    kPendingMax  = 1024, kPendingTries = 4; // native poses waiting for addon coverage (one vote + one check per vehicle at most)
constexpr int    kDiagRing    = 64;     // verification results kept for the diagnostics
constexpr double kOkDist      = 0.5;    // verification: match when the poses are within this (m) ...
constexpr double kOkDot       = 0.98;   // ... and some quaternion ordering has |dot| at least this
constexpr double kBadDist     = 2.0;    // verification: mismatch when farther than this (m) ...
constexpr double kBadDot      = 0.9;    // ... or every ordering has |dot| below this
constexpr int    kRefuseVehicles = 2;   // the whole feed is refused when at least this many vehicles went bad ...
constexpr uint32_t kRecentTicks = 7500; // ... within this many world ticks (2 min) and they outnumber the vehicles that matched
constexpr double kQuatNormMin = 0.9, kQuatNormMax = 1.1;   // an addon quaternion outside this norm is refused (a failed read)
constexpr double kPosMax      = 1e7;    // |x|, |y|, |z| above this (m) is refused
constexpr int    kBadStreak   = 3;      // consecutive mismatches that switch one vehicle's addon feed off
constexpr int    kGapFirst    = 3;      // addon spacing of a vehicle's first sample (ticks)
constexpr int    kGapMax      = 30;     // addon spacing clamp (ticks)
constexpr int64_t kTrackGap   = 6;      // K vote: addon samples further apart than this do not bracket a track (the tick must be exact)
constexpr int64_t kCheckGap   = 12;     // check: a moving vehicle's samples may be this far apart (?vpos interval up to ~8, overflow)
constexpr int64_t kRestGap    = 120;    // check: two equal samples (a vehicle at rest is resent only on the addon's keepalive) this far
constexpr double kRestDist    = 0.05;   // ... "equal": within this (m)
constexpr int    kQuatOrders  = 4;      // quaternion orderings tried (see order_quat)

// Kinds (IPC addon.kinds, MapViewer vehicle_kinds). Vehicles in no list are Other.
// Kind values are stored in the kindOf map: keep the existing values, append new kinds only.
enum Kind : uint8_t { kKindOther = 0, kKindMissile, kKindShip, kKindTank, kKindSub, kKindAir, kKindDrone, kKindCount };
inline const char* const kKindNames[kKindCount] = { "Other", "Missile", "Ship", "Tank", "SubMarine", "AirCraft", "Drone" };

struct Sample { uint32_t tc; double pos[3]; float q[4]; };     // q as sent: qx, qy, qz, qw
struct Veh {
    Sample s[kRing]; int n = 0, head = 0;                         // ring: head = next write slot
    bool hasLast = false; uint32_t lastTick = 0;                   // one evaluation per (vehicle, world tick)
    int streak = 0; bool bad = false;                              // consecutive mismatches / addon feed switched off
};
struct Pend { uint32_t V, T; double pos[3]; float rot[4]; bool vote; int tries; };   // vote: K vote; else: verification
struct Diag { double d; double dot[kQuatOrders]; };

struct State {
    // ---- offset ----
    bool kKnown = false; int64_t k = 0; int src = 0;               // src: 0 none, 1 arrival, 2 matched, 3 matched over a disagreeing arrival
    bool kMatchKnown = false; int64_t kMatch = 0;
    bool kArrKnown = false; int64_t kArr = 0;
    int64_t votes[kVoteRing] = {}; int nVotes = 0, voteHead = 0;
    int64_t arr[kArrRing] = {}; int nArr = 0, arrHead = 0;
    // ---- addon generation / batch order ----
    bool anyEp = false; double lastEp = 0;
    bool anyTc = false; uint32_t lastTc = 0;
    // ---- vehicles ----
    std::unordered_map<uint32_t, Veh> veh;
    std::unordered_map<uint32_t, uint32_t> matched;                // vehicle -> world tick of its last match under the current K
    std::unordered_map<uint32_t, uint32_t> badRecent;              // vehicle -> world tick it went bad (kBadStreak mismatches)
    std::unordered_map<uint32_t, uint32_t> matchedMoving;          // ... of a match while moving >= 2 x kOkDist per tick (a K one tick off would miss)
    uint32_t nowT = 0;                                             // newest world tick of a native pose seen (on_t18)
    std::unordered_map<uint32_t, uint8_t> kindOf; bool kindsKnown = false;
    bool kindDroneKnown = false; uint64_t kindDroneCount = 0;      // latest list carried a Drone array / its classified count
    // ---- verification ----
    uint64_t matchOk = 0, matchBad = 0, matchBand = 0;
    uint64_t quatHits[kQuatOrders] = {};                           // ordering that matched (argmax |dot|, on a match)
    int quatOrder = 0;                                             // the ordering used for the feed (argmax quatHits, ties low)
    bool dropFed = false;                                          // the fed poses became suspect (K / ordering changed): on_batch drops them
    Diag diag[kDiagRing] = {}; int nDiag = 0, diagHead = 0;
    std::vector<Pend> pending;
    // ---- counters ----
    uint64_t badQuat = 0;
    uint64_t batches = 0, samples = 0, fed = 0, bad = 0, ignored = 0, staleBatches = 0, epChanges = 0, resets = 0;
    uint64_t arrSamples = 0, arrSkipped = 0, voteCount = 0, kindUpdates = 0, kindSkipped = 0;
    uint64_t receiveAtMs = 0;
    bool haveReceiveAt = false;
    bool cfgMissile = true, cfgShip = false, cfgTank = false;
    bool cfgSub = false, cfgAir = false, cfgOther = false, cfgDrone = true;
};

// The feed is used as soon as K is known (the old vpos rule: the arrival K alone is enough; a moving vehicle's match
// corrects K). The matching works on the refusing side: one vehicle that keeps missing (kBadStreak) is not fed, and the
// whole feed is refused while the vehicles that went bad in the last kRecentTicks are at least kRefuseVehicles and
// outnumber the vehicles that matched (the addon's ids / positions / orientation do not fit the game any more).
inline size_t recent(const std::unordered_map<uint32_t, uint32_t>& m, uint32_t now) {
    size_t n = 0; for (auto& [v, t] : m) if ((int32_t)(now - t) <= (int32_t)kRecentTicks) n++;
    return n;
}
inline bool refused(const State& a) {
    size_t bad = recent(a.badRecent, a.nowT);
    return bad >= (size_t)kRefuseVehicles && bad > recent(a.matched, a.nowT);
}
inline bool trusted(const State& a) { return a.kKnown && !refused(a); }
inline const char* source_name(const State& a) {
    switch (a.src) { case 1: return "arrival"; case 2: return "matched"; case 3: return "matched-override"; }
    return "none";
}

// ---- offset ----
inline void choose_offset(State& a) {
    bool wasKnown = a.kKnown; int64_t was = a.k;
    if (a.kMatchKnown) {
        a.k = a.kMatch; a.kKnown = true;
        a.src = (a.kArrKnown && a.kArr != a.kMatch) ? 3 : 2;
    } else if (a.kArrKnown) {
        a.k = a.kArr; a.kKnown = true; a.src = 1;
    } else {
        a.k = 0; a.kKnown = false; a.src = 0;
    }
    if (a.kKnown != wasKnown || a.k != was) { a.matched.clear(); a.matchedMoving.clear(); a.badRecent.clear(); a.dropFed = true; }   // trust is per offset: a new K starts over
}
inline bool arrival_mode(const State& a, int64_t& mode, int& support) {
    mode = 0; support = 0;
    for (int i = 0; i < a.nArr; i++) {
        int c = 0; for (int j = 0; j < a.nArr; j++) if (a.arr[j] == a.arr[i]) c++;
        if (c > support) { support = c; mode = a.arr[i]; }
    }
    return a.nArr > 0;
}
inline void add_arrival(State& a, int64_t k) {
    a.arr[a.arrHead] = k; a.arrHead = (a.arrHead + 1) % kArrRing;
    if (a.nArr < kArrRing) a.nArr++;
    a.arrSamples++;
    int64_t mode; int support;
    arrival_mode(a, mode, support);
    // a clear majority (80 %) of at least kArrMin fl == 0 arrivals
    if (support >= kArrMin && support * 5 >= a.nArr * 4) { a.kArr = mode; a.kArrKnown = true; }
    choose_offset(a);
}
inline void add_vote(State& a, int64_t k) {
    a.votes[a.voteHead] = k; a.voteHead = (a.voteHead + 1) % kVoteRing;
    if (a.nVotes < kVoteRing) a.nVotes++;
    a.voteCount++;
    // mode of the recent votes; adopt it when it has enough support
    int64_t best = 0; int bestN = 0;
    for (int i = 0; i < a.nVotes; i++) {
        int c = 0; for (int j = 0; j < a.nVotes; j++) if (a.votes[j] == a.votes[i]) c++;
        if (c > bestN) { bestN = c; best = a.votes[i]; }
    }
    if (bestN >= kVotesNeeded && bestN * 2 > a.nVotes) { a.kMatch = best; a.kMatchKnown = true; }
    choose_offset(a);
}
inline void reset_offset(State& a) {
    a.kMatchKnown = false; a.kMatch = 0; a.nVotes = 0; a.voteHead = 0;
    a.kArrKnown = false; a.kArr = 0; a.nArr = 0; a.arrHead = 0;
    choose_offset(a);
    a.veh.clear(); a.pending.clear(); a.matched.clear(); a.matchedMoving.clear(); a.badRecent.clear();
    a.dropFed = true;
    a.nDiag = 0; a.diagHead = 0;
    a.resets++;
}
inline void on_world_reset(State& a) {
    reset_offset(a);
    a.anyEp = false; a.lastEp = 0; a.anyTc = false; a.lastTc = 0;
    a.kindOf.clear(); a.kindsKnown = false; a.kindDroneKnown = false; a.kindDroneCount = 0;
    memset(a.quatHits, 0, sizeof a.quatHits); a.quatOrder = 0;
    a.nowT = 0; a.dropFed = true;
}

// ---- the addon track ----
// Addon samples of the vehicle sorted by tc; the interpolated position at tc (linear between the two samples that bracket it,
// at most kTrackGap apart) and the quaternion of the nearer sample. False when no pair brackets tc.
inline bool track_at(const Veh& h, int64_t tc, double pos[3], float q[4], double* step = nullptr) {
    // A moving vehicle's samples bracket tc when at most kCheckGap apart; two equal samples (at rest) up to kRestGap.
    Sample s[kRing]; int n = h.n;
    for (int i = 0; i < n; i++) s[i] = h.s[i];
    std::sort(s, s + n, [](const Sample& x, const Sample& y) { return x.tc < y.tc; });
    for (int i = 0; i + 1 < n; i++) {
        const Sample& x = s[i]; const Sample& y = s[i + 1];
        int64_t gap = (int64_t)y.tc - (int64_t)x.tc;
        if (gap <= 0 || gap > kRestGap) continue;
        if (tc < (int64_t)x.tc || tc > (int64_t)y.tc) continue;
        if (gap > kCheckGap) {
            double m = 0; for (int c = 0; c < 3; c++) { double v = y.pos[c] - x.pos[c]; m += v * v; }
            if (std::sqrt(m) > kRestDist) continue;
        }
        double f = (double)(tc - (int64_t)x.tc) / (double)gap;
        for (int c = 0; c < 3; c++) pos[c] = x.pos[c] + (y.pos[c] - x.pos[c]) * f;
        const Sample& nr = (tc - (int64_t)x.tc <= (int64_t)y.tc - tc) ? x : y;
        for (int c = 0; c < 4; c++) q[c] = nr.q[c];
        if (step) { double m = 0; for (int c = 0; c < 3; c++) { double v = (y.pos[c] - x.pos[c]) / (double)gap; m += v * v; } *step = std::sqrt(m); }
        return true;
    }
    return false;
}

// K vote (old try_vote, the heavy pose instead of body 0). The addon samples are linearly interpolated to every integer tc
// between two consecutive samples; the tc where the track passes through P gives K = T - tc. Accepted only when that is
// unambiguous. Returns true if decided (voted, or can never match), false to retry after more addon samples arrive.
inline bool try_vote(State& a, const Veh& h, uint32_t T, const double P[3]) {
    Sample s[kRing]; int n = h.n;
    for (int i = 0; i < n; i++) s[i] = h.s[i];
    std::sort(s, s + n, [](const Sample& x, const Sample& y) { return x.tc < y.tc; });
    double d1 = 1e300, d2 = 1e300, step1 = 0; int64_t t1 = 0;
    for (int i = 0; i + 1 < n; i++) {
        const Sample& x = s[i]; const Sample& y = s[i + 1];
        uint32_t gap = y.tc - x.tc;
        if (gap == 0 || gap > (uint32_t)kTrackGap) continue;
        double vx = (y.pos[0] - x.pos[0]) / gap, vy = (y.pos[1] - x.pos[1]) / gap, vz = (y.pos[2] - x.pos[2]) / gap;
        double step = std::sqrt(vx * vx + vy * vy + vz * vz);
        for (uint32_t k = (i == 0 ? 0u : 1u); k <= gap; k++) {      // shared endpoints counted once
            double dx = x.pos[0] + vx * k - P[0], dy = x.pos[1] + vy * k - P[1], dz = x.pos[2] + vz * k - P[2];
            double d = std::sqrt(dx * dx + dy * dy + dz * dz);
            if (d < d1) { d2 = d1; d1 = d; t1 = (int64_t)x.tc + k; step1 = step; }
            else if (d < d2) d2 = d;
        }
    }
    if (d1 > kMatchDist) return false;                           // not covered (yet)
    if (step1 < kMinStep || d2 < 2 * kMatchDist) return true;     // too slow to tell ticks apart
    add_vote(a, (int64_t)T - t1);
    return true;
}

// The addon quaternion (qx, qy, qz, qw as sent) in the native layout for ordering o:
//   0: as sent (x, y, z, w)      1: w first (w, x, y, z)
//   2: as sent with xyz negated  3: w first with xyz negated
inline void order_quat(const float q[4], int o, float out[4]) {
    switch (o) {
    case 1:  out[0] = q[3]; out[1] = q[0];  out[2] = q[1];  out[3] = q[2];  break;
    case 2:  out[0] = -q[0]; out[1] = -q[1]; out[2] = -q[2]; out[3] = q[3]; break;
    case 3:  out[0] = q[3]; out[1] = -q[0]; out[2] = -q[1]; out[3] = -q[2]; break;
    default: out[0] = q[0]; out[1] = q[1];  out[2] = q[2];  out[3] = q[3];  break;
    }
}

// Compares one native heavy pose (world tick T, position P, quaternion rot in the native layout) with the addon track at
// tc = T - K. False when no addon pair brackets T - K yet. Counts a match / mismatch / band and updates the vehicle's streak.
inline bool verify(State& a, Veh& h, uint32_t V, uint32_t T, const double P[3], const float rot[4]) {
    double tp[3]; float aq[4];
    double step = 0;
    if (!track_at(h, (int64_t)T - a.k, tp, aq, &step)) return false;
    double dx = P[0] - tp[0], dy = P[1] - tp[1], dz = P[2] - tp[2];
    double d = std::sqrt(dx * dx + dy * dy + dz * dz);
    double rn = std::sqrt((double)rot[0] * rot[0] + (double)rot[1] * rot[1] + (double)rot[2] * rot[2] + (double)rot[3] * rot[3]);
    Diag& g = a.diag[a.diagHead]; a.diagHead = (a.diagHead + 1) % kDiagRing;
    if (a.nDiag < kDiagRing) a.nDiag++;
    g.d = d;
    int best = 0; double bestDot = -1;
    for (int o = 0; o < kQuatOrders; o++) {
        float Q[4]; order_quat(aq, o, Q);
        double qn = std::sqrt((double)Q[0] * Q[0] + (double)Q[1] * Q[1] + (double)Q[2] * Q[2] + (double)Q[3] * Q[3]);
        double dot = 0; for (int c = 0; c < 4; c++) dot += (double)rot[c] * Q[c];
        g.dot[o] = (rn > 0 && qn > 0) ? std::fabs(dot) / (rn * qn) : 0;
        if (g.dot[o] > bestDot) { bestDot = g.dot[o]; best = o; }   // ties keep the lower ordering
    }
    // The ordering counts only when the pose tells them apart (a near-identity or single-axis rotation matches two of them):
    // every other ordering below kBadDot. Once one has been seen, matches are judged with the ordering the feed uses.
    double second = -1; for (int o = 0; o < kQuatOrders; o++) if (o != best && g.dot[o] > second) second = g.dot[o];
    bool clear = bestDot >= kOkDot && second < kBadDot;
    uint64_t hits = 0; for (int o = 0; o < kQuatOrders; o++) hits += a.quatHits[o];
    double useDot = hits > 0 ? g.dot[a.quatOrder] : bestDot;
    if (d <= kOkDist && useDot >= kOkDot) {
        a.matchOk++;
        if (clear) {
            a.quatHits[best]++;
            int top = 0; for (int o = 1; o < kQuatOrders; o++) if (a.quatHits[o] > a.quatHits[top]) top = o;
            if (top != a.quatOrder) { a.quatOrder = top; a.dropFed = true; a.matched.clear(); a.matchedMoving.clear(); a.badRecent.clear(); }
        }
        a.matched[V] = T; a.badRecent.erase(V); h.streak = 0; h.bad = false;
        if (step >= 2 * kOkDist) a.matchedMoving[V] = T;     // a K one tick off would be >= 2 x kOkDist away
    } else if (d > kBadDist || useDot < kBadDot) {
        a.matchBad++;
        if (++h.streak >= kBadStreak) { h.bad = true; a.badRecent[V] = T; }
    } else {
        a.matchBand++;                                             // neither: the streak is left as it was
    }
    return true;
}

inline void push_pending(State& a, uint32_t V, uint32_t T, const double P[3], const float rot[4], bool vote) {
    for (size_t i = 0; i < a.pending.size(); i++)                  // one waiting vote / check per vehicle: the newest pose
        if (a.pending[i].V == V && a.pending[i].vote == vote) { a.pending.erase(a.pending.begin() + static_cast<std::ptrdiff_t>(i)); break; }
    if ((int)a.pending.size() >= kPendingMax) a.pending.erase(a.pending.begin());
    Pend p{ V, T, { P[0], P[1], P[2] }, { rot[0], rot[1], rot[2], rot[3] }, vote, 0 };
    a.pending.push_back(p);
}

// After an addon batch: retry the waiting native poses (K votes and verifications).
inline void retry_pending(State& a) {
    for (size_t i = 0; i < a.pending.size();) {
        Pend& p = a.pending[i];
        auto it = a.veh.find(p.V);
        bool done;
        if (it == a.veh.end() || ++p.tries > kPendingTries) done = true;
        else if (p.vote) done = it->second.n >= 2 && try_vote(a, it->second, p.T, p.pos);
        else done = a.kKnown && verify(a, it->second, p.V, p.T, p.pos, p.rot);
        if (done) a.pending.erase(a.pending.begin() + static_cast<std::ptrdiff_t>(i)); else i++;
    }
}

// One fully walked native pose per original recipient, before relay observation or rewrite.
inline void on_game_pose(State& a, const SwGamePose& e) {
    if (!(e.x_ticks >= 1 && e.x_ticks <= 720)) return;
    auto it = a.veh.find(e.vehicle_id);
    if (it == a.veh.end() || it->second.n == 0) return;
    Veh& h = it->second;
    if (h.hasLast && h.lastTick == e.tick) return;
    if ((int32_t)(e.tick - a.nowT) > 0) a.nowT = e.tick;
    double P[3] = { e.position_m[0], e.position_m[1], e.position_m[2] };
    float rot[4] = { e.native_q[0], e.native_q[1], e.native_q[2], e.native_q[3] };
    h.hasLast = true; h.lastTick = e.tick;
    bool voted = h.n >= 2 && try_vote(a, h, e.tick, P);
    if (!voted) push_pending(a, e.vehicle_id, e.tick, P, rot, true);
    if (a.kKnown && !verify(a, h, e.vehicle_id, e.tick, P, rot)) push_pending(a, e.vehicle_id, e.tick, P, rot, false);
}

// The seven switches as one array, indexed by Kind.
struct Switches { bool on[kKindCount]; };
inline Switches switches(const State& a) {
    Switches s{};
    s.on[kKindOther] = a.cfgOther; s.on[kKindMissile] = a.cfgMissile; s.on[kKindShip] = a.cfgShip;
    s.on[kKindTank] = a.cfgTank;   s.on[kKindSub] = a.cfgSub;         s.on[kKindAir] = a.cfgAir;
    s.on[kKindDrone] = a.cfgDrone;
    return s;
}
inline uint8_t kind_of(const std::unordered_map<uint32_t, uint8_t>& kinds, uint32_t V) {
    // Vehicles in no list are Other (also before the first list: MapViewer not running / old).
    auto it = kinds.find(V);
    return it == kinds.end() ? (uint8_t)kKindOther : it->second;
}
inline bool kind_on(const State& a, uint32_t V) {
    // No list yet: every vehicle is Other, so the switches mean what they say (only addonOther feeds then; the kinds
    // not checked yet stay off).
    return switches(a).on[kind_of(a.kindOf, V)];
}
inline bool any_kind_on(const State& a) {
    return a.cfgMissile || a.cfgShip || a.cfgTank || a.cfgSub || a.cfgAir || a.cfgDrone || a.cfgOther;
}

// IPC `addon.kinds` (MapViewer, via the Bridge): {"cmd":"addon.kinds","Missile":[id,...],"Ship":[...],...,"Drone":[...]}.
// Replaces the whole list. Returns the number of ids read. A vehicle that was on under the old list and is off under the
// new one (Other for ids in neither list) loses its WebMap history at once (drop_external), not at the next batch.
// `kindDroneKnown` is set only when the list carries a Drone array (an omitted key means an older Bridge or MapViewer).
inline int on_kinds(State& a, const SwHostApi* host, void* hostContext, const char* line) {
    std::unordered_map<uint32_t, uint8_t> kinds;
    int n = 0;
    for (int k = kKindMissile; k < kKindCount; k++) {
        const char* p = json::find_value(line, kKindNames[k]);
        if (!p || *p != '[') continue;
        json::for_each_elem(p, [&](const char* e) {
            double v = strtod(e, nullptr);
            if (v >= 0 && v <= 4294967295.0) { kinds[(uint32_t)v] = (uint8_t)k; n++; }
        });
    }
    const Switches sw = switches(a);
    for (const auto& kv : a.kindOf)                                  // ids of the old list (Other when the new one lacks them)
        if (sw.on[kv.second] && !sw.on[kind_of(kinds, kv.first)]) host->drop_external(hostContext, kv.first);
    for (const auto& kv : kinds)                                     // ids new to the list were Other before
        if (!a.kindOf.count(kv.first) && sw.on[kKindOther] && !sw.on[kv.second]) host->drop_external(hostContext, kv.first);
    const char* drone = json::find_value(line, kKindNames[kKindDrone]);
    a.kindDroneKnown = drone && *drone == '[';
    a.kindOf.swap(kinds);
    a.kindsKnown = true;
    a.kindUpdates++;
    a.kindDroneCount = 0;
    for (const auto& kv : a.kindOf) if (kv.second == kKindDrone) a.kindDroneCount++;
    return n;
}

// IPC `addon.poses`: {"cmd":"addon.poses","ep":E,"tc":N,"fl":F,"data":[[id,x,y,z,qx,qy,qz,qw],...]} ("ep", "fl" optional).
// Every record is stored (the matching needs the track even before trust); a record is handed to relay18 only when K is
// known, the addon is trusted, its kind is on and its vehicle is not bad. `nowTick` = the newest
// world tick seen (the arrival clock). Returns the number of records parsed, or -1 for a malformed batch; `fedOut` = the
// records handed to relay18.
inline int on_batch(State& a, const SwHostApi* host, void* hostContext, const char* line, uint32_t nowTick, int& fedOut) {
    fedOut = 0;
    double tcd;
    if (!json::get_num(line, "tc", tcd) || tcd < 0 || tcd > 4294967295.0 || tcd != std::floor(tcd)) { a.bad++; return -1; }
    uint32_t tc = (uint32_t)tcd;
    const char* data = json::find_value(line, "data");
    if (!data || *data != '[') { a.bad++; return -1; }
    double ep;
    if (json::get_num(line, "ep", ep)) {
        if (a.anyEp && ep != a.lastEp) { reset_offset(a); a.anyTc = false; a.epChanges++; }   // new addon generation
        a.anyEp = true; a.lastEp = ep;
        if (a.anyTc && tc < a.lastTc) { a.staleBatches++; return 0; }   // late batch of this generation: ignored
    } else if (a.anyTc && tc < a.lastTc) reset_offset(a);             // older Bridge (no ep): the addon's tc restarted
    a.anyTc = true; a.lastTc = tc;
    a.batches++;
    double fl;
    if (json::get_num(line, "fl", fl) && fl == 0 && nowTick > 0) add_arrival(a, (int64_t)nowTick - (int64_t)tc);
    else a.arrSkipped++;
    // Turret / gun control (`bp`) is still unused. Fake-missile lists are parsed by webmap.cpp.
    if (json::find_value(line, "bp")) a.ignored++;
    if (a.dropFed) { host->drop_all_external(hostContext); a.dropFed = false; }
    int parsed = 0;
    const bool tr = trusted(a);                                     // once per batch (it counts the recent matches)
    json::for_each_elem(data, [&](const char* e) {
        double v[8];
        if (*e != '[' || json::arr_nums(e, v, 8) != 8) { a.bad++; return; }
        for (double c : v) if (!std::isfinite(c)) { a.bad++; return; }
        if (v[0] < 0 || v[0] > 4294967295.0 || v[0] != std::floor(v[0])) { a.bad++; return; }
        if (std::fabs(v[1]) > kPosMax || std::fabs(v[2]) > kPosMax || std::fabs(v[3]) > kPosMax) { a.bad++; return; }
        double qn = std::sqrt(v[4] * v[4] + v[5] * v[5] + v[6] * v[6] + v[7] * v[7]);
        if (qn < kQuatNormMin || qn > kQuatNormMax) { a.badQuat++; return; }   // a failed read (zero quaternion): not a pose
        for (int c = 4; c < 8; c++) v[c] /= qn;                               // the addon rounds: unit length again
        uint32_t V = (uint32_t)v[0];
        parsed++; a.samples++;
        Veh& h = a.veh[V];
        int gap = kGapFirst;                                           // this vehicle's own spacing (its previous sample)
        if (h.n > 0) {
            int64_t d = (int64_t)tc - (int64_t)h.s[(h.head + kRing - 1) % kRing].tc;
            gap = (int)(std::min)((int64_t)kGapMax, (std::max)((int64_t)1, d));
        }
        Sample smp{ tc, { v[1], v[2], v[3] }, { (float)v[4], (float)v[5], (float)v[6], (float)v[7] } };
        h.s[h.head] = smp; h.head = (h.head + 1) % kRing; if (h.n < kRing) h.n++;
        // Not fed (switched off, kind off, vehicle bad, not trusted): what the addon fed before is taken out of relay18's
        // history, so it does not go on predicting from poses no longer vouched for (the native stream takes over).
        if (!tr) { host->drop_external(hostContext, V); return; }
        if (!kind_on(a, V)) { a.kindSkipped++; host->drop_external(hostContext, V); return; }
        if (h.bad) { host->drop_external(hostContext, V); return; }
        int64_t t = (int64_t)tc + a.k;
        if (t <= 0 || t > (int64_t)nowTick + 60) { host->drop_external(hostContext, V); return; }
        float q[4]; order_quat(smp.q, a.quatOrder, q);
        SwExternalPose pose{}; pose.size = sizeof pose; pose.vehicle_id = V; pose.tick = (uint32_t)t; pose.gap_ticks = gap;
        memcpy(pose.position_m, smp.pos, sizeof pose.position_m); memcpy(pose.native_q, q, sizeof pose.native_q);
        host->put_external(hostContext, &pose);
        fedOut++; a.fed++;
    });
    if (!a.pending.empty()) retry_pending(a);
    // Prune: vehicles the addon stopped reporting (despawned) are forgotten once every 256 batches.
    if ((a.batches & 0xFF) == 0) {
        for (auto it = a.veh.begin(); it != a.veh.end();) {
            const Veh& h = it->second;
            const Sample& last = h.s[(h.head + kRing - 1) % kRing];
            if (h.n > 0 && (int64_t)tc > (int64_t)last.tc + 3600) it = a.veh.erase(it); else ++it;
        }
    }
    return parsed;
}

// ---- status data ----
inline double median_of(std::vector<double> v) {
    if (v.empty()) return 0;
    std::nth_element(v.begin(), v.begin() + (long)v.size() / 2, v.end());
    return v[v.size() / 2];
}
inline SwResult write_value(const SwHostApi* host, void* context, SwWriteSink* sink, const char* key, const SwValue* value) {
    SwText t{}; t.size = sizeof t; t.bytes = (uint32_t)strlen(key); t.data = key;
    return host->write_field(context, sink, &t, value);
}
inline void write_status(const State& a, const SwHostApi* host, void* hostContext, SwWriteSink* sink, uint64_t nowMs) {
    std::vector<double> ds; std::vector<double> dots;
    double dMin = 0;
    for (int i = 0; i < a.nDiag; i++) {
        const Diag& g = a.diag[i];
        ds.push_back(g.d); dots.push_back(g.dot[a.quatOrder]);
        if (i == 0 || g.d < dMin) dMin = g.d;
    }
    int vehBad = 0; for (const auto& kv : a.veh) if (kv.second.bad) vehBad++;
    SwExternalCounters c{}; c.size = sizeof c; host->get_external_counters(hostContext, &c);
#define WM_U64(k, x) do { SwValue v{}; v.size = sizeof v; v.type = SWPLUGIN_VALUE_U64; v.u64 = (uint64_t)(x); write_value(host, hostContext, sink, k, &v); } while (0)
#define WM_I64(k, x) do { SwValue v{}; v.size = sizeof v; v.type = SWPLUGIN_VALUE_I64; v.i64 = (int64_t)(x); write_value(host, hostContext, sink, k, &v); } while (0)
#define WM_BOOL(k, x) do { SwValue v{}; v.size = sizeof v; v.type = SWPLUGIN_VALUE_BOOL; v.i64 = (x) ? 1 : 0; write_value(host, hostContext, sink, k, &v); } while (0)
#define WM_F64(k, x) do { SwValue v{}; v.size = sizeof v; v.type = SWPLUGIN_VALUE_F64; v.f64 = (double)(x); write_value(host, hostContext, sink, k, &v); } while (0)
#define WM_TEXT(k, x) do { const char* z = (x); SwValue v{}; v.size = sizeof v; v.type = SWPLUGIN_VALUE_TEXT; v.text = SwText{sizeof(SwText), (uint32_t)strlen(z), z}; write_value(host, hostContext, sink, k, &v); } while (0)
    WM_U64("batches", a.batches); WM_U64("samples", a.samples); WM_U64("fed", a.fed); WM_U64("bad", a.bad); WM_U64("badQuat", a.badQuat); WM_U64("ignored", a.ignored);
    WM_U64("staleBatches", a.staleBatches); WM_U64("epChanges", a.epChanges); WM_U64("resets", a.resets);
    WM_BOOL("offsetKnown", a.kKnown); WM_I64("offset", a.k); WM_TEXT("source", source_name(a));
    WM_U64("arrivalSamples", a.arrSamples); WM_U64("votes", a.voteCount);
    WM_BOOL("trusted", trusted(a)); WM_U64("vehMatched", recent(a.matched, a.nowT)); WM_U64("vehMatchedMoving", a.matchedMoving.size());
    WM_U64("vehBadRecent", recent(a.badRecent, a.nowT));
    WM_I64("quatOrder", a.quatOrder);
    { uint64_t hits[kQuatOrders]; for (int i = 0; i < kQuatOrders; ++i) hits[i] = a.quatHits[i];
      SwValue v{}; v.size = sizeof v; v.type = SWPLUGIN_VALUE_U64_ARRAY; v.u64_items = hits; v.count = kQuatOrders;
      write_value(host, hostContext, sink, "quatHits", &v); }
    WM_U64("matchOk", a.matchOk); WM_U64("matchBad", a.matchBad); WM_U64("matchBand", a.matchBand);
    WM_F64("dMin", dMin); WM_F64("dMedian", median_of(ds)); WM_F64("dotMedian", median_of(dots));
    WM_I64("vehBad", vehBad); WM_U64("pending", a.pending.size());
    WM_BOOL("kindsKnown", a.kindsKnown); WM_U64("kindVehicles", a.kindOf.size()); WM_U64("kindUpdates", a.kindUpdates); WM_U64("kindSkipped", a.kindSkipped);
    if (a.kindDroneKnown) WM_U64("kindDroneVehicles", a.kindDroneCount);   // only after a list that carried a Drone array
    WM_U64("addonSamples", c.samples); WM_U64("addonNoTmpl", c.no_template); WM_U64("addonIdle", c.idle);
    WM_U64("addonHeavy", c.heavy_not_zero); WM_U64("addonOld", c.old); WM_U64("addonDropped", c.dropped); WM_U64("addonGone", c.gone);
    WM_U64("addonStale", c.stale); WM_U64("addonHandback", c.handback); WM_U64("emptyStops", c.empty_stops);
    if (a.haveReceiveAt) WM_U64("receiveAgeMs", nowMs >= a.receiveAtMs ? nowMs - a.receiveAtMs : 0);
    WM_U64("sentEntries", c.sent_entries);
    if (c.last_sent_age_ms != UINT64_MAX) WM_U64("lastSentAgeMs", c.last_sent_age_ms);
#undef WM_U64
#undef WM_I64
#undef WM_BOOL
#undef WM_F64
#undef WM_TEXT
}

} // namespace webmap
