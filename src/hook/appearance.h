// Recipient-specific vehicle appearance rules and the shared msgType 18 editing helpers.
#pragma once
#include <cstdint>
#include <cstring>
#include <cmath>
#include <map>
#include <cstdlib>
#include <string>
#include <utility>
#include <vector>
#include <algorithm>
#include "../pluginapi/swplugin.h"
#include "rec.h"

namespace appearance {

constexpr size_t kRulesPerOwner = 128;
constexpr size_t kRulesTotal = 512;
constexpr size_t kPeersMax = 128;
constexpr size_t kVehiclesPerPeer = 512;
constexpr size_t kTemplateBytesMax = 16 * 1024 * 1024;
constexpr uint32_t kObservationFreshTicks = 746;
constexpr uint32_t kKeepaliveTicks = 26;
constexpr uint32_t kSpeedMaxPerTick = 40;
constexpr int kEntriesMax = 512;

struct Rule {
    uint32_t ownerSlot = 0;
    uint32_t vehicle = 0;
    std::string ownerId;
    uint64_t generation = 0;
    uint64_t revision = 0;
    uint32_t mode = SWPLUGIN_VIEW_CLEAR;
    uint32_t target = 0;
    uint32_t expiresTick = 0;
    double position[3]{};
    float rotation[4] = { 0, 0, 0, 1 };
    double worldOffset[3]{};
    double trail = 0;
};

struct Pose {
    uint32_t tick = 0;
    uint16_t x = 0;
    uint16_t bodyCount = 0, heavy = 0;
    uint8_t flag = 0;
    double position[3]{};
    double rotation[4] = { 0, 0, 0, 1 };
};
struct Track {
    Pose newest{}, previous{};
    uint8_t count = 0;
    uint64_t generation = 0;
};
struct Template {
    std::vector<uint8_t> bytes; // complete original entry, without the enclosing transport header
    Pose pose{};
    uint64_t generation = 0;
    bool idle = false;
    uint32_t epoch = 0;         // Peer::gapEpoch when the template was observed (a partial walk since then cancels the idle hold)
};
struct PairState {
    uint64_t revision = 0;
    uint32_t outputTick = 0;
    Pose output{};
    bool applied = false;
    bool releasePending = false;
    uint8_t releaseReason = 0;
    bool hasCommitted = false;
    bool snapNext = false;     // a native F with the normal pose was accepted while the pair was applied: next output snaps
    uint32_t snapAfter = 0;    // world tick of that native F; only an output after it clears snapNext
};
struct TrackCommit { uint32_t vehicle = 0; Pose pose{}; };
struct PairCommit { uint32_t vehicle = 0; uint64_t revision = 0; Pose pose{}; bool release = false, snap = false; };
struct Transaction {
    uint64_t peer = 0, sequence = 0, generation = 0;
    uint64_t session = 0;      // Peer::session at prepare time; a commit for another session is dropped
    uint32_t tick = 0, channelKind = 0;
    uint32_t interventionCount = 0, snapCount = 0, restoredCount = 0, appendedCount = 0;
    uint64_t reservedBudget = 0;
    uint32_t reservedBudgetWindow = 0;
    bool valid = false, busy = false, intervened = false;
    std::vector<TrackCommit> tracks;
    std::vector<PairCommit> pairs;
    std::vector<uint32_t> normalRules; // applied F sent with its normal pose while a send was in flight (could not intervene)
};
struct Peer {
    std::map<uint32_t, Template> templates;
    std::map<uint32_t, Track> normal;
    std::map<uint32_t, PairState> pairs;
    bool hasCh2Tick = false, hasType8Tick = false;
    uint32_t lastCh2Tick = 0, lastType8Tick = 0, lastInterventionTick = 0;
    bool hasIntervention = false;
    bool inputGap = false;
    uint32_t gapEpoch = 0;    // bumped by every partial walk
    uint64_t session = 0;     // assigned when the peer entry is created
    bool hasPendingAppearance = false;
    uint64_t pendingSequence = 0;
    size_t templateBytes = 0;
};
struct Counters {
    uint64_t rewritten = 0, appended = 0, snaps = 0, restored = 0, expired = 0;
    // skippedNoTemplate: F had to be added, but this recipient has no usable copy of F's record (template).
    // skippedNotInFrame: F is not in this channel-2 frame (a sleeping F mostly is not), so it was not rewritten here;
    // the type-8 path may still add it. Normal and frequent: not a sign of a missing template.
    uint64_t skippedNoTemplate = 0, skippedNotInFrame = 0, skippedNoTarget = 0, skippedBudget = 0, skippedLimit = 0;
    uint64_t sendFailures = 0;
};
struct State {
    std::map<uint32_t, Rule> rules;
    std::map<uint64_t, Peer> peers;
    Counters counters;
    uint32_t tick = 0;
    uint64_t worldGeneration = 0;
    uint64_t nextRevision = 0;
    uint64_t nextSession = 0;
    uint32_t lastOwnerExpired = 0;
    size_t templateBytes = 0;
    bool tickKnown = false;
    bool accepting = true;
};

inline bool finite(double v) { return std::isfinite(v); }
inline bool finite(float v) { return std::isfinite((double)v); }
inline bool bounded(const double* v, double max) {
    return finite(v[0]) && finite(v[1]) && finite(v[2]) &&
        std::fabs(v[0]) <= max && std::fabs(v[1]) <= max && std::fabs(v[2]) <= max;
}
inline bool quat_normalize(const float in[4], float out[4]) {
    double n2 = 0;
    for (int i = 0; i < 4; ++i) { if (!finite(in[i])) return false; n2 += (double)in[i] * in[i]; }
    const double n = std::sqrt(n2);
    if (!finite(n) || std::fabs(n - 1.0) > 0.001 || n < 1e-12) return false;
    for (int i = 0; i < 4; ++i) out[i] = (float)(in[i] / n);
    return true;
}
inline bool pose_quat_normalize(const double in[4], double out[4]) {
    double n2 = 0;
    for (int i = 0; i < 4; ++i) { if (!finite(in[i])) return false; n2 += in[i] * in[i]; }
    const double n = std::sqrt(n2);
    if (!finite(n) || n < 1e-12) return false;
    for (int i = 0; i < 4; ++i) out[i] = in[i] / n;
    return true;
}

inline size_t owner_count(const State& s, uint32_t owner) {
    size_t n = 0; for (const auto& kv : s.rules) if (kv.second.ownerSlot == owner) ++n; return n;
}
inline bool same_rule(const Rule& a, const Rule& b) {
    if (a.mode != b.mode || a.target != b.target || a.trail != b.trail) return false;
    for (int i = 0; i < 3; ++i) if (a.position[i] != b.position[i] || a.worldOffset[i] != b.worldOffset[i]) return false;
    for (int i = 0; i < 4; ++i) if (a.rotation[i] != b.rotation[i]) return false;
    return true;
}
inline bool follow_target(const State& s, uint32_t target, uint32_t exceptVehicle = 0) {
    for (const auto& kv : s.rules)
        if (kv.first != exceptVehicle && kv.second.mode == SWPLUGIN_VIEW_FOLLOW && kv.second.target == target) return true;
    return false;
}
inline bool is_appearance_vehicle(const State& s, uint32_t vehicle) { return s.rules.find(vehicle) != s.rules.end(); }

inline void mark_release(State& s, uint64_t peerId, uint32_t vehicle, uint8_t reason = 1) {
    auto p = s.peers.find(peerId); if (p == s.peers.end()) return;
    auto q = p->second.pairs.find(vehicle); if (q == p->second.pairs.end()) return;
    if (q->second.applied || q->second.releasePending) {
        q->second.releasePending = true; q->second.releaseReason = reason;
    }
}
inline void mark_vehicle_release(State& s, uint32_t vehicle, uint8_t reason = 1) {
    for (auto& p : s.peers) mark_release(s, p.first, vehicle, reason);
}
inline void erase_rule(State& s, uint32_t vehicle, uint8_t reason = 1) {
    auto it = s.rules.find(vehicle); if (it == s.rules.end()) return;
    s.rules.erase(it); mark_vehicle_release(s, vehicle, reason);
}

// Validate and copy a caller-owned rule. A failed call leaves the current rule untouched.
inline SwResult set_rule(State& s, uint32_t ownerSlot, const std::string& ownerId, const SwAppearance* in,
                         bool configPhase = false) {
    if (!s.accepting || !in || in->size < sizeof(SwAppearance)) return SWPLUGIN_E_INVALID;
    if (in->reserved != 0 || in->vehicle_id == 0 || in->vehicle_id == UINT32_MAX) return SWPLUGIN_E_INVALID;
    const uint32_t vehicle = in->vehicle_id;
    if (in->mode == SWPLUGIN_VIEW_CLEAR) {
        auto old = s.rules.find(vehicle);
        if (old != s.rules.end() && old->second.ownerSlot != ownerSlot) return SWPLUGIN_E_CONFLICT;
        if (old != s.rules.end()) erase_rule(s, vehicle);
        return SWPLUGIN_OK;
    }
    if (configPhase) return SWPLUGIN_E_PHASE;
    if (in->mode != SWPLUGIN_VIEW_FOLLOW && in->mode != SWPLUGIN_VIEW_WORLD && in->mode != SWPLUGIN_VIEW_SELF_OFFSET)
        return SWPLUGIN_E_INVALID;
    auto current = s.rules.find(vehicle);
    if (current != s.rules.end() && current->second.ownerSlot != ownerSlot) return SWPLUGIN_E_CONFLICT;
    // A vehicle already used as a FOLLOW source must stay native. Otherwise a later
    // WORLD/SELF_OFFSET rule could turn that source into another appearance rule.
    if (follow_target(s, vehicle, vehicle)) return SWPLUGIN_E_CONFLICT;
    if (!s.tickKnown || s.worldGeneration == 0) return SWPLUGIN_E_OLD;
    const int32_t expiryDelta = (int32_t)(in->expires_tick - s.tick);
    if (expiryDelta <= 0 || expiryDelta > 3601) return SWPLUGIN_E_OLD;
    if (in->mode == SWPLUGIN_VIEW_FOLLOW) {
        if (in->target_id == 0 || in->target_id == UINT32_MAX || in->target_id == vehicle) return SWPLUGIN_E_INVALID;
        if (is_appearance_vehicle(s, in->target_id)) return SWPLUGIN_E_CONFLICT;
    } else if (in->target_id != 0) return SWPLUGIN_E_INVALID;
    if (in->transform.size < sizeof(SwTransform) || in->transform.reserved != 0) return SWPLUGIN_E_INVALID;

    Rule next{}; next.ownerSlot = ownerSlot; next.vehicle = vehicle; next.ownerId = ownerId; next.generation = s.worldGeneration;
    next.mode = in->mode; next.target = in->target_id; next.expiresTick = in->expires_tick;
    const double posLimit = in->mode == SWPLUGIN_VIEW_WORLD ? 10000000.0 : 10000.0;
    if (!bounded(in->transform.position_m, posLimit) || !quat_normalize(in->transform.q_xyzw, next.rotation)) return SWPLUGIN_E_INVALID;
    memcpy(next.position, in->transform.position_m, sizeof next.position);
    if (in->mode == SWPLUGIN_VIEW_FOLLOW) {
        if (!bounded(in->world_offset_m, 10000.0) || !finite(in->trail_m) || in->trail_m < 0 || in->trail_m > 10000.0)
            return SWPLUGIN_E_INVALID;
        memcpy(next.worldOffset, in->world_offset_m, sizeof next.worldOffset); next.trail = in->trail_m;
    } else {
        if (in->world_offset_m[0] != 0 || in->world_offset_m[1] != 0 || in->world_offset_m[2] != 0 || in->trail_m != 0)
            return SWPLUGIN_E_INVALID;
    }
    if (current == s.rules.end()) {
        if (owner_count(s, ownerSlot) >= kRulesPerOwner || s.rules.size() >= kRulesTotal) return SWPLUGIN_E_LIMIT;
        next.revision = ++s.nextRevision;
    } else if (same_rule(current->second, next)) next.revision = current->second.revision;
    else next.revision = ++s.nextRevision;
    s.rules[vehicle] = std::move(next);
    return SWPLUGIN_OK;
}

inline void drop_owner(State& s, uint32_t owner) {
    for (auto it = s.rules.begin(); it != s.rules.end();) {
        if (it->second.ownerSlot == owner) {
            uint32_t vehicle = it->first; it = s.rules.erase(it); mark_vehicle_release(s, vehicle);
        } else ++it;
    }
}
inline void set_world(State& s, uint32_t tick, bool known, uint64_t generation) {
    if (s.worldGeneration != generation) {
        s.rules.clear(); s.peers.clear(); s.templateBytes = 0; s.nextRevision++;
    }
    s.tickKnown = known; s.tick = known ? tick : 0; s.worldGeneration = generation;
}
inline void expire(State& s, uint32_t tick, uint64_t generation) {
    for (auto it = s.rules.begin(); it != s.rules.end();) {
        const Rule& r = it->second;
        if (r.generation != generation || (int32_t)(tick - r.expiresTick) >= 0) {
            uint32_t vehicle = it->first; it = s.rules.erase(it); mark_vehicle_release(s, vehicle); ++s.counters.expired;
        } else ++it;
    }
}
inline uint32_t rule_count(const State& s) { return (uint32_t)s.rules.size(); }
inline uint32_t pair_count(const State& s, bool pendingRelease) {
    uint32_t n = 0;
    for (const auto& p : s.peers) for (const auto& q : p.second.pairs)
        if (pendingRelease ? q.second.releasePending : (q.second.applied && !q.second.releasePending)) ++n;
    return n;
}
inline uint32_t outstanding_count(const State& s) {
    uint32_t n = 0; for (const auto& p : s.peers) if (p.second.hasPendingAppearance) ++n; return n;
}
inline void reset_peer(State& s, uint64_t sid) {
    auto it = s.peers.find(sid); if (it != s.peers.end()) { s.templateBytes -= (std::min)(s.templateBytes, it->second.templateBytes); s.peers.erase(it); }
}
inline void reset_world(State& s, uint64_t generation) {
    s.rules.clear(); s.peers.clear(); s.templateBytes = 0; s.worldGeneration = generation; s.tickKnown = false; s.tick = 0; ++s.nextRevision;
}
inline void close(State& s) {
    s.accepting = false; s.rules.clear();
    for (auto& p : s.peers) for (auto& q : p.second.pairs) if (q.second.applied) q.second.releasePending = true;
}

inline void note_partial(State& s, uint64_t sid) {
    auto it = s.peers.find(sid);
    if (it != s.peers.end()) { it->second.inputGap = true; ++it->second.gapEpoch; }
}
inline Pose read_pose(const uint8_t* body, int bodyBytes, const rec::Entry18& e, uint32_t tick) {
    Pose p{}; p.tick = tick; p.x = e.gap; p.flag = e.flag; p.bodyCount = e.bodyCount; p.heavy = e.heavy;
    int off = rec::t18_body_off(e, e.heavy);
    if (off < 0 || off + 40 > bodyBytes) return p;
    float q[4]{}; memcpy(q, body + off, sizeof q);
    for (int i = 0; i < 4; ++i) p.rotation[i] = q[i];
    memcpy(p.position, body + off + 16, sizeof p.position);
    return p;
}
inline void q_mul(const double a[4], const double b[4], double out[4]) {
    out[3] = a[3]*b[3] - a[0]*b[0] - a[1]*b[1] - a[2]*b[2];
    out[0] = a[3]*b[0] + a[0]*b[3] + a[1]*b[2] - a[2]*b[1];
    out[1] = a[3]*b[1] - a[0]*b[2] + a[1]*b[3] + a[2]*b[0];
    out[2] = a[3]*b[2] + a[0]*b[1] - a[1]*b[0] + a[2]*b[3];
}
inline void rotate(const double q[4], const double v[3], double out[3]) {
    const double u[3] = { q[0], q[1], q[2] };
    const double uv[3] = { u[1]*v[2] - u[2]*v[1], u[2]*v[0] - u[0]*v[2], u[0]*v[1] - u[1]*v[0] };
    const double uuv[3] = { u[1]*uv[2] - u[2]*uv[1], u[2]*uv[0] - u[0]*uv[2], u[0]*uv[1] - u[1]*uv[0] };
    for (int i = 0; i < 3; ++i) out[i] = v[i] + 2.0 * (q[3] * uv[i] + uuv[i]);
}
inline bool valid_pose(const Pose& p) {
    if (!bounded(p.position, 10000000.0)) return false;
    double q[4]; return pose_quat_normalize(p.rotation, q);
}
inline bool fresh(const State& s, const Pose& p, uint32_t tick) {
    const int32_t age = (int32_t)(tick - p.tick);
    return s.tickKnown && age >= 0 && age <= (int32_t)kObservationFreshTicks;
}
// A static (idle) vehicle whose original idle entry was accepted for this recipient, and no partial walk
// has happened since it was observed. Its pose is then usable beyond the 746-tick limit.
inline bool held_idle(const State& s, const Peer& peer, uint32_t id) {
    auto t = peer.templates.find(id); if (t == peer.templates.end()) return false;
    const Template& tp = t->second;
    if (!tp.idle || tp.generation != s.worldGeneration || tp.epoch != peer.gapEpoch) return false;
    auto n = peer.normal.find(id);
    return n != peer.normal.end() && n->second.count > 0 && n->second.generation == s.worldGeneration &&
        n->second.newest.tick == tp.pose.tick;
}
inline bool direction(const State& s, const Peer& peer, uint32_t target, const Pose* current, uint32_t tick, double out[3]) {
    const Track* track = nullptr;
    auto it = peer.normal.find(target); if (it != peer.normal.end()) track = &it->second;
    Pose a{}, b{}; bool have = false;
    if (current && (!track || (int32_t)(current->tick - track->newest.tick) > 0)) {
        if (track && track->count >= 1 && track->generation == s.worldGeneration) { a = track->newest; b = *current; have = true; }
    } else if (track && track->count >= 2 && track->generation == s.worldGeneration) { a = track->previous; b = track->newest; have = true; }
    if (!have) return false;
    const int32_t dt = (int32_t)(b.tick - a.tick);
    if (dt <= 0 || dt > (int32_t)kObservationFreshTicks) return false;
    double delta[3]{}; double d2 = 0;
    for (int i = 0; i < 3; ++i) { delta[i] = b.position[i] - a.position[i]; d2 += delta[i]*delta[i]; }
    const double n = std::sqrt(d2);
    if (!finite(n) || n <= 0.05 || n / dt > kSpeedMaxPerTick) return false;
    for (int i = 0; i < 3; ++i) out[i] = delta[i] / n;
    (void)tick; return true;
}
// Pose of vehicle `id` as recipient `peer` sees it at `tick`: this frame's entry, else the last accepted normal pose.
inline bool lookup_pose(const State& s, const Peer& peer, const std::map<uint32_t, Pose>& current,
                        uint32_t id, uint32_t tick, Pose& p) {
    auto now = current.find(id);
    if (now != current.end()) { p = now->second; return fresh(s, p, tick); }
    auto old = peer.normal.find(id);
    if (old == peer.normal.end() || old->second.count == 0 || old->second.generation != s.worldGeneration) return false;
    p = old->second.newest; return fresh(s, p, tick) || held_idle(s, peer, id);
}
// True when a FOLLOW rule has no usable target for this recipient (the T history was removed or went stale).
inline bool target_lost(const State& s, const Peer& peer, const Rule& rule,
                        const std::map<uint32_t, Pose>& current, uint32_t tick) {
    if (rule.mode != SWPLUGIN_VIEW_FOLLOW) return false;
    Pose t{}; return !lookup_pose(s, peer, current, rule.target, tick, t);
}
// F's layout for a FOLLOW rule when F has no fresh pose for this recipient. FOLLOW places F from T alone, so F's
// own pose only supplies its layout (body count, heavy) and how old it is does not matter: a far-away F gets
// native entries rarely, and a partial walk cancels its idle hold. The template (or the track) is dropped when F is
// removed for this recipient (0x2C) and ignored after a world change. A removal hidden by a partial walk would
// only make the recipient skip the entries (an unknown vehicle id is skipped silently, type18-relay.md).
inline bool follower_layout(const State& s, const Peer& peer, uint32_t id, Pose& p) {
    auto t = peer.templates.find(id);
    if (t != peer.templates.end() && t->second.generation == s.worldGeneration) { p = t->second.pose; return true; }
    auto n = peer.normal.find(id);
    if (n != peer.normal.end() && n->second.count > 0 && n->second.generation == s.worldGeneration) { p = n->second.newest; return true; }
    return false;
}
inline bool calculate(const State& s, const Peer& peer, const Rule& rule,
                      const std::map<uint32_t, Pose>& current, uint32_t tick, Pose& base, Pose& result) {
    auto lookup = [&](uint32_t id, Pose& p) -> bool { return lookup_pose(s, peer, current, id, tick, p); };
    if (!lookup(rule.vehicle, base) &&
        (rule.mode != SWPLUGIN_VIEW_FOLLOW || !follower_layout(s, peer, rule.vehicle, base))) return false;
    result = base;
    if (rule.mode == SWPLUGIN_VIEW_WORLD) {
        memcpy(result.position, rule.position, sizeof result.position);
        for (int i = 0; i < 4; ++i) result.rotation[i] = rule.rotation[i];
    } else if (rule.mode == SWPLUGIN_VIEW_SELF_OFFSET) {
        for (int i = 0; i < 3; ++i) result.position[i] = base.position[i] + rule.position[i];
        double qf[4], ql[4], qo[4];
        for (int i = 0; i < 4; ++i) { qf[i] = base.rotation[i]; ql[i] = rule.rotation[i]; }
        q_mul(qf, ql, qo); if (!pose_quat_normalize(qo, result.rotation)) return false;
    } else if (rule.mode == SWPLUGIN_VIEW_FOLLOW) {
        Pose target{}; if (!lookup(rule.target, target)) return false;
        double qt[4], ql[4], qo[4], local[3], rotated[3], dir[3]{};
        for (int i = 0; i < 4; ++i) { qt[i] = target.rotation[i]; ql[i] = rule.rotation[i]; }
        for (int i = 0; i < 3; ++i) local[i] = rule.position[i];
        rotate(qt, local, rotated);
        const bool hasDir = direction(s, peer, rule.target, current.count(rule.target) ? &current.at(rule.target) : nullptr, tick, dir);
        for (int i = 0; i < 3; ++i) result.position[i] = target.position[i] + rotated[i] + rule.worldOffset[i] - (hasDir ? rule.trail * dir[i] : 0.0);
        q_mul(qt, ql, qo); if (!pose_quat_normalize(qo, result.rotation)) return false;
    } else return false;
    result.tick = tick; result.x = base.x; result.flag = base.flag;
    return valid_pose(result);
}

inline Peer* find_peer(State& s, uint64_t sid) {
    auto it = s.peers.find(sid); if (it != s.peers.end()) return &it->second;
    if (s.peers.size() >= kPeersMax) {
        auto victim = s.peers.end();
        for (auto q = s.peers.begin(); q != s.peers.end(); ++q) {
            bool busy = false;
            for (const auto& p : q->second.pairs) if (p.second.applied || p.second.releasePending) { busy = true; break; }
            if (!busy && (victim == s.peers.end() || (int32_t)(q->second.lastCh2Tick - victim->second.lastCh2Tick) < 0)) victim = q;
        }
        if (victim == s.peers.end()) return nullptr;
        s.templateBytes -= (std::min)(s.templateBytes, victim->second.templateBytes);
        s.peers.erase(victim);
    }
    Peer& created = s.peers[sid];
    created.session = ++s.nextSession;
    return &created;
}
inline bool template_needed(const State& s, const Peer& p, uint32_t vehicle) {
    auto pair = p.pairs.find(vehicle);
    if (pair != p.pairs.end() && (pair->second.applied || pair->second.releasePending)) return true;
    return follow_target(s, vehicle);
}
inline void evict_template(State& s, Peer& p) {
    auto victim = p.templates.end();
    for (auto it = p.templates.begin(); it != p.templates.end(); ++it) {
        if (template_needed(s, p, it->first)) continue;
        if (victim == p.templates.end() || (int32_t)(it->second.pose.tick - victim->second.pose.tick) < 0) victim = it;
    }
    if (victim != p.templates.end()) {
        const size_t bytes = victim->second.bytes.size();
        p.templateBytes -= (std::min)(p.templateBytes, bytes); s.templateBytes -= (std::min)(s.templateBytes, bytes);
        p.templates.erase(victim);
    }
}
inline void observe_templates(State& s, uint64_t sid, uint32_t tick, const uint8_t* body, int bodyBytes,
                              const rec::Entry18* entries, int count) {
    Peer* p = find_peer(s, sid); if (!p) { s.counters.skippedLimit++; return; }
    p->inputGap = false;
    for (int i = 0; i < count; ++i) {
        const rec::Entry18& e = entries[i];
        if (e.off < 0 || e.len <= 0 || e.off > bodyBytes || e.len > bodyBytes - e.off) continue;
        Pose pose = read_pose(body, bodyBytes, e, tick); if (!valid_pose(pose)) continue;
        const size_t bytes = (size_t)e.len;
        auto old = p->templates.find(e.vehicleId);
        const size_t oldBytes = old == p->templates.end() ? 0 : old->second.bytes.size();
        while ((old == p->templates.end() && p->templates.size() >= kVehiclesPerPeer) ||
               s.templateBytes - (std::min)(s.templateBytes, oldBytes) + bytes > kTemplateBytesMax) {
            size_t before = p->templates.size(); evict_template(s, *p);
            if (p->templates.size() == before) break;
            old = p->templates.find(e.vehicleId);
        }
        if ((old == p->templates.end() && p->templates.size() >= kVehiclesPerPeer) ||
            s.templateBytes - (std::min)(s.templateBytes, oldBytes) + bytes > kTemplateBytesMax) {
            ++s.counters.skippedLimit; continue;
        }
        Template t{}; t.bytes.assign(body + e.off, body + e.off + e.len); t.pose = pose;
        t.generation = s.worldGeneration; t.idle = !(e.gap >= 1 && e.gap <= 720); t.epoch = p->gapEpoch;
        if (old != p->templates.end()) {
            p->templateBytes -= (std::min)(p->templateBytes, oldBytes); s.templateBytes -= (std::min)(s.templateBytes, oldBytes);
        }
        p->templateBytes += bytes; s.templateBytes += bytes; p->templates[e.vehicleId] = std::move(t);
    }
}
inline void stage_tracks(State& s, Transaction& tx, const uint8_t* body, int bodyBytes,
                         const rec::Entry18* entries, int count, uint32_t tick) {
    for (int i = 0; i < count; ++i) {
        Pose p = read_pose(body, bodyBytes, entries[i], tick);
        if (valid_pose(p)) tx.tracks.push_back({ entries[i].vehicleId, p });
    }
}
inline void commit_track(State& s, Peer& peer, uint32_t vehicle, const Pose& pose) {
    Track& t = peer.normal[vehicle];
    if (t.generation != s.worldGeneration || t.count == 0) {
        t = Track{}; t.newest = pose; t.count = 1; t.generation = s.worldGeneration; return;
    }
    const int32_t dt = (int32_t)(pose.tick - t.newest.tick);
    if (dt <= 0) return;
    double dist2 = 0;
    for (int i = 0; i < 3; ++i) { double d = pose.position[i] - t.newest.position[i]; dist2 += d*d; }
    const bool sameLayout = pose.bodyCount == t.newest.bodyCount && pose.heavy == t.newest.heavy;
    if (!sameLayout || dt > (int32_t)kObservationFreshTicks || std::sqrt(dist2) / dt > kSpeedMaxPerTick) {
        t.previous = Pose{}; t.newest = pose; t.count = 1; t.generation = s.worldGeneration; return;
    }
    t.previous = t.newest; t.newest = pose; if (t.count < 2) ++t.count;
}
inline void reserve_peer(State& s, Peer& peer, uint64_t sid, uint64_t sequence) {
    peer.hasPendingAppearance = true; peer.pendingSequence = sequence;
    (void)s; (void)sid;
}
inline uint8_t* prepare_ch2(State& s, uint64_t sid, uint32_t tick, const uint8_t* frame, uint32_t cub,
                            uint16_t gap, uint64_t sequence, Transaction& tx, uint32_t& outCub) {
    tx = Transaction{}; tx.peer = sid; tx.sequence = sequence; tx.tick = tick; tx.channelKind = 2;
    tx.generation = s.worldGeneration; outCub = cub;
    if (!frame || cub < 8 + rec::kT18Header + 5 || rec::U32(frame, (int)cub, 0) != 0 ||
        rec::U32(frame, (int)cub, 4) != cub - 8) return nullptr;
    rec::Entry18 entries[kEntriesMax];
    rec::Walk18 w = rec::walk18(frame + 8, (int)cub - 8, entries, kEntriesMax);
    if (!w.full || w.entries > kEntriesMax) return nullptr;
    Peer* p = find_peer(s, sid); if (!p) { ++s.counters.skippedLimit; return nullptr; }
    tx.valid = true; tx.session = p->session;
    std::map<uint32_t, Pose> current;
    std::map<uint32_t, int> index;
    for (int i = 0; i < w.entries; ++i) { current[entries[i].vehicleId] = read_pose(frame + 8, (int)cub - 8, entries[i], tick); index[entries[i].vehicleId] = i; }
    const bool ordered = !p->hasCh2Tick || (int32_t)(tick - p->lastCh2Tick) > 0;
    if (!ordered) return nullptr;
    stage_tracks(s, tx, frame + 8, (int)cub - 8, entries, w.entries, tick);
    const bool canIntervene = ordered && !p->hasPendingAppearance &&
        (!p->hasIntervention || (int32_t)(tick - p->lastInterventionTick) > 0);
    std::vector<std::pair<int, std::pair<uint32_t, PairCommit>>> edits;
    if (ordered && p->hasPendingAppearance) {
        // Another send to this recipient is in flight, so this frame cannot be edited. If it carries an applied
        // F with the normal pose, that pose may overwrite the display when Steam accepts it.
        for (const auto& kv : s.rules) {
            auto ps = p->pairs.find(kv.first);
            if (index.count(kv.first) && ps != p->pairs.end() && ps->second.applied) tx.normalRules.push_back(kv.first);
        }
    }
    if (canIntervene) {
        for (const auto& kv : s.rules) {
            const uint32_t vehicle = kv.first; const Rule& rule = kv.second;
            auto fi = index.find(vehicle); if (fi == index.end()) { ++s.counters.skippedNotInFrame; continue; }
            PairState& old = p->pairs[vehicle];
            if (old.hasCommitted && (int32_t)(tick - old.outputTick) <= 0) continue;
            if (old.applied && (target_lost(s, *p, rule, current, tick) || (old.releasePending && old.releaseReason == 2))) {
                // The FOLLOW target is gone for this recipient: its next native F goes out with flag=1, and the rule
                // keeps driving the other recipients. A later T restarts the pair with snap.
                rec::Entry18& e = entries[fi->second];
                if (e.flag == 1) {
                    tx.pairs.push_back(PairCommit{ vehicle, 0, read_pose(frame + 8, (int)cub - 8, e, tick), true, false });
                    tx.intervened = true; ++tx.restoredCount;
                } else {
                    edits.push_back({ fi->second, { vehicle, PairCommit{ vehicle, 0, read_pose(frame + 8, (int)cub - 8, e, tick), true, false } } });
                }
                continue;
            }
            Pose base{}, desired{};
            if (!calculate(s, *p, rule, current, tick, base, desired)) { ++s.counters.skippedNoTarget; continue; }
            bool snap = !old.applied || old.revision != rule.revision || old.snapNext ||
                old.output.bodyCount != desired.bodyCount || old.output.heavy != desired.heavy;   // layout change: snap (design §2.5)
            if (old.applied && old.outputTick != tick) {
                const int32_t dt = (int32_t)(tick - old.outputTick); double d2 = 0;
                for (int i = 0; i < 3; ++i) { double d = desired.position[i] - old.output.position[i]; d2 += d*d; }
                if (dt > 0 && std::sqrt(d2) / dt > kSpeedMaxPerTick) snap = true;
            }
            desired.x = gap; desired.flag = snap ? 1 : 0;
            edits.push_back({ fi->second, { vehicle, PairCommit{ vehicle, rule.revision, desired, false, snap } } });
        }
        for (const auto& kv : p->pairs) {
            const uint32_t vehicle = kv.first; const PairState& old = kv.second;
            if (!old.releasePending || s.rules.count(vehicle)) continue;
            auto fi = index.find(vehicle); if (fi == index.end()) continue;
            if (old.hasCommitted && (int32_t)(tick - old.outputTick) <= 0) continue;
            rec::Entry18& e = entries[fi->second];
            if (e.flag == 1) {
                tx.pairs.push_back(PairCommit{ vehicle, 0, read_pose(frame + 8, (int)cub - 8, e, tick), true, false });
                tx.intervened = true;
                ++tx.restoredCount;
                continue;
            }
            edits.push_back({ fi->second, { vehicle, PairCommit{ vehicle, 0, read_pose(frame + 8, (int)cub - 8, e, tick), true, false } } });
        }
    }
    if (!edits.empty()) {
        std::vector<uint8_t> out(frame, frame + cub);
        for (const auto& edit : edits) {
            const rec::Entry18& e = entries[edit.first]; const PairCommit& q = edit.second.second;
            uint8_t* at = out.data() + 8 + e.off;
            if (q.release) at[7] = 1;
            else {
                memcpy(at + 5, &q.pose.x, sizeof q.pose.x); at[7] = q.pose.flag;
                int heavy = rec::t18_body_off(e, e.heavy);
                float qf[4]; for (int k = 0; k < 4; ++k) qf[k] = (float)q.pose.rotation[k];
                memcpy(out.data() + 8 + heavy, qf, sizeof qf);
                memcpy(out.data() + 8 + heavy + 16, q.pose.position, sizeof q.pose.position);
            }
            tx.pairs.push_back(q); ++tx.interventionCount; tx.intervened = true;
            if (q.snap) ++tx.snapCount;
            if (q.release) ++tx.restoredCount;
        }
        rec::Entry18 check[kEntriesMax]; rec::Walk18 verified = rec::walk18(out.data() + 8, (int)out.size() - 8, check, kEntriesMax);
        if (!verified.full || verified.entries != w.entries) { ++s.counters.skippedLimit; tx.pairs.clear(); tx.interventionCount = 0; tx.intervened = false; return nullptr; }
        uint8_t* result = (uint8_t*)malloc(cub);
        if (!result) { ++s.counters.skippedLimit; tx.pairs.clear(); tx.interventionCount = 0; tx.intervened = false; return nullptr; }
        memcpy(result, out.data(), cub); outCub = cub;
        tx.busy = true; reserve_peer(s, *p, sid, sequence);
        return result;
    }
    return nullptr;
}

inline bool parse_appended_message(const uint8_t* frame, uint32_t cub, uint32_t offset, uint32_t tick,
                                   std::vector<uint8_t>& message, std::vector<rec::Entry18>& entries) {
    if (offset > cub || cub - offset < 17) return false;
    const uint8_t* p = frame + offset; const int len = (int)(cub - offset);
    const uint32_t blob = rec::U32(p, len, 8);
    if (rec::U32(p, len, 0) != 18 || rec::U32(p, len, 4) != tick || blob < 5 || (uint64_t)blob + 12 != (uint32_t)len) return false;
    message.assign(p, p + len);
    std::vector<uint8_t> wrapped(4 + message.size()); uint32_t one = 1;
    memcpy(wrapped.data(), &one, 4); memcpy(wrapped.data() + 4, message.data(), message.size());
    entries.resize(kEntriesMax);
    rec::Walk18 w = rec::walk18(wrapped.data(), (int)wrapped.size(), entries.data(), kEntriesMax);
    if (!w.full || w.entries > kEntriesMax) { entries.clear(); return false; }
    entries.resize(w.entries); return true;
}
inline void write_pose_to_entry(uint8_t* entry, const rec::Entry18& e, const Pose& p) {
    memcpy(entry + 5, &p.x, sizeof p.x); entry[7] = p.flag;
    (void)e; const int heavy = rec::kT18EntryHeader;
    float q[4]; for (int i = 0; i < 4; ++i) q[i] = (float)p.rotation[i];
    memcpy(entry + heavy, q, sizeof q); memcpy(entry + heavy + 16, p.position, sizeof p.position);
}
inline bool build_message(uint32_t tick, const std::vector<std::vector<uint8_t>>& additions, std::vector<uint8_t>& message) {
    if (additions.empty()) return false;
    size_t entryBytes = 0; for (const auto& e : additions) entryBytes += e.size();
    const uint32_t blob = (uint32_t)(4 + entryBytes + 1), id = 18;
    message.resize(12 + blob); memcpy(message.data(), &id, 4); memcpy(message.data() + 4, &tick, 4);
    memcpy(message.data() + 8, &blob, 4); memcpy(message.data() + 12, &tick, 4);
    size_t at = 16;
    for (const auto& e : additions) { memcpy(message.data() + at, e.data(), e.size()); at += e.size(); }
    message.back() = 0;
    std::vector<uint8_t> wrapped(4 + message.size()); uint32_t one = 1; memcpy(wrapped.data(), &one, 4);
    memcpy(wrapped.data() + 4, message.data(), message.size());
    rec::Walk18 w = rec::walk18(wrapped.data(), (int)wrapped.size()); return w.full && w.entries == (int)additions.size();
}
inline uint8_t* append_message(const uint8_t* frame, uint32_t cub, const std::vector<uint8_t>& message,
                               uint32_t entryCount, uint32_t& outCub) {
    if (!frame || cub < 12 || rec::U32(frame, (int)cub, 0) != 0 || rec::U32(frame, (int)cub, 4) != cub - 8)
        return nullptr;
    uint32_t count = rec::U32(frame, (int)cub, 8);
    if (count < 1 || count >= 16) return nullptr;
    std::vector<uint8_t> wrapped(4 + message.size()); uint32_t one = 1; memcpy(wrapped.data(), &one, 4);
    memcpy(wrapped.data() + 4, message.data(), message.size());
    rec::Walk18 w = rec::walk18(wrapped.data(), (int)wrapped.size());
    if (!w.full || w.entries != (int)entryCount) return nullptr;
    uint8_t* out = (uint8_t*)malloc(cub + message.size()); if (!out) return nullptr;
    memcpy(out, frame, cub); memcpy(out + cub, message.data(), message.size());
    uint32_t bodyLength = cub - 8 + (uint32_t)message.size(); memcpy(out + 4, &bodyLength, 4);
    ++count; memcpy(out + 8, &count, 4); outCub = cub + (uint32_t)message.size(); return out;
}

inline uint8_t* prepare_type8(State& s, uint64_t sid, uint32_t tick, const uint8_t* frame, uint32_t cub,
                              int appendedMessageOffset, uint16_t gap, uint32_t maxAppendBytes,
                              uint64_t budgetAvailable, uint32_t budgetWindow, uint64_t sequence,
                              Transaction& tx, uint32_t& outCub) {
    tx = Transaction{}; tx.peer = sid; tx.sequence = sequence; tx.tick = tick; tx.channelKind = 8;
    tx.generation = s.worldGeneration; outCub = cub;
    if (!frame || cub < 12 || rec::U32(frame, (int)cub, 0) != 0 || rec::U32(frame, (int)cub, 4) != cub - 8)
        return nullptr;
    Peer* peer = find_peer(s, sid); if (!peer) { ++s.counters.skippedLimit; return nullptr; }
    tx.valid = true; tx.session = peer->session;
    std::vector<uint8_t> oldMessage;
    std::vector<rec::Entry18> oldEntries;
    const bool hasRelayMessage = appendedMessageOffset >= 0 &&
        parse_appended_message(frame, cub, (uint32_t)appendedMessageOffset, tick, oldMessage, oldEntries);
    std::map<uint32_t, Pose> current;
    std::map<uint32_t, size_t> msgEntryIndex;
    for (size_t i = 0; i < oldEntries.size(); ++i) {
        Pose p{};
        // Entry offsets above are relative to a temporary count-prefixed wrapper, so decode directly from the raw message.
        const rec::Entry18& e = oldEntries[i];
        int relative = e.off - 4;
        p.tick = tick; p.x = e.gap; p.flag = e.flag; p.bodyCount = e.bodyCount; p.heavy = e.heavy;
        if (relative < 12 || relative + e.len > (int)oldMessage.size()) continue;
        int hrel = relative + rec::kT18EntryHeader;
        float q[4]; memcpy(q, oldMessage.data() + hrel, sizeof q);
        for (int k = 0; k < 4; ++k) p.rotation[k] = q[k];
        memcpy(p.position, oldMessage.data() + hrel + 16, sizeof p.position);
        if (valid_pose(p)) { current[e.vehicleId] = p; msgEntryIndex[e.vehicleId] = i; }
    }
    const bool ordered = !peer->hasType8Tick || (int32_t)(tick - peer->lastType8Tick) > 0;
    if (!ordered) return nullptr;
    for (const auto& kv : current) if (!s.rules.count(kv.first)) tx.tracks.push_back({ kv.first, kv.second });
    const bool canIntervene = ordered && !peer->hasPendingAppearance &&
        (!peer->hasIntervention || (int32_t)(tick - peer->lastInterventionTick) > 0);
    if (!canIntervene) {
        if (peer->hasPendingAppearance) {   // same as prepare_ch2: a native applied F may overwrite the display
            for (const auto& kv : s.rules) {
                auto ps = peer->pairs.find(kv.first);
                if (msgEntryIndex.count(kv.first) && ps != peer->pairs.end() && ps->second.applied) tx.normalRules.push_back(kv.first);
            }
        }
        return nullptr;
    }
    struct Candidate { uint32_t vehicle; bool release; bool urgent; int32_t waited; };
    std::vector<Candidate> candidates;
    for (const auto& kv : s.rules) {
        const uint32_t vehicle = kv.first; const Rule& rule = kv.second;
        auto old = peer->pairs.find(vehicle);
        const PairState blank{}; const PairState& state = old == peer->pairs.end() ? blank : old->second;
        const int32_t waited = state.hasCommitted ? (int32_t)(tick - state.outputTick) : INT32_MAX;
        if (waited <= 0 && state.hasCommitted) continue;
        if (state.applied && (target_lost(s, *peer, rule, current, tick) || (state.releasePending && state.releaseReason == 2))) {
            // FOLLOW target gone for this recipient: restore F's normal pose with flag=1 (release candidate).
            candidates.push_back({ vehicle, true, true, waited });
            continue;
        }
        bool update = false;
        const uint32_t source = rule.mode == SWPLUGIN_VIEW_FOLLOW ? rule.target : vehicle;
        auto now = current.find(source); auto last = peer->normal.find(source);
        if (now != current.end() && (last == peer->normal.end() || last->second.count == 0 ||
            (int32_t)(now->second.tick - last->second.newest.tick) > 0)) update = true;
        bool urgent = !state.applied || state.revision != rule.revision || state.snapNext;
        if (urgent || (update && waited >= gap) || waited >= (int32_t)kKeepaliveTicks)
            candidates.push_back({ vehicle, false, urgent, waited });
    }
    for (const auto& kv : peer->pairs) {
        if (!kv.second.releasePending || s.rules.count(kv.first)) continue;
        int32_t waited = kv.second.hasCommitted ? (int32_t)(tick - kv.second.outputTick) : INT32_MAX;
        if (waited > 0) candidates.push_back({ kv.first, true, true, waited });
    }
    std::sort(candidates.begin(), candidates.end(), [](const Candidate& a, const Candidate& b) {
        if (a.urgent != b.urgent) return a.urgent > b.urgent;
        if (a.waited != b.waited) return a.waited > b.waited;
        return a.vehicle < b.vehicle;
    });
    std::vector<uint8_t> workingMessage = oldMessage;
    std::vector<std::vector<uint8_t>> additions;
    std::vector<std::pair<int, PairCommit>> rewrites;
    uint32_t usedBytes = hasRelayMessage ? 0u : 17u;
    uint64_t usedBudget = hasRelayMessage ? 0u : 17u;
    uint32_t newEntryCount = 0;
    for (const Candidate& c : candidates) {
        auto tpl = peer->templates.find(c.vehicle);
        if (tpl == peer->templates.end() || tpl->second.generation != s.worldGeneration || tpl->second.bytes.size() < rec::kT18EntryHeader + 40) {
            ++s.counters.skippedNoTemplate; continue;
        }
        Pose base{}; Pose output{};
        if (c.release) {
            if (hasRelayMessage) {
                auto idx = msgEntryIndex.find(c.vehicle);
                if (idx != msgEntryIndex.end()) {
                    const rec::Entry18& e = oldEntries[idx->second];
                    if (e.flag != 1) rewrites.push_back({ (int)idx->second, PairCommit{ c.vehicle, 0, current[c.vehicle], true, false } });
                    else {
                        tx.pairs.push_back(PairCommit{ c.vehicle, 0, current[c.vehicle], true, false });
                        tx.intervened = true;
                        ++tx.restoredCount;
                    }
                    continue;
                }
            }
            // The template's age does not matter here: F was placed with it (follower_layout), and an idle F that
            // gets native entries rarely would otherwise stay where the rule left it until its next native entry.
            // Known trade-off (accepted 2026-12-16): if F moved inside a frame that was only partly walked, this
            // template is older than what the recipient shows, and the release puts F back at the older pose until
            // F's next native entry corrects it. Idle F rarely moves; see docs/progress/fake-missile.md §8-7.
            if (!tpl->second.idle || peer->inputGap) continue;
            std::vector<uint8_t> entry = tpl->second.bytes; entry[7] = 1;
            const uint32_t bytes = (uint32_t)entry.size();
            if (usedBytes + bytes > maxAppendBytes || usedBudget + bytes > budgetAvailable) { ++s.counters.skippedBudget; continue; }
            usedBytes += bytes; usedBudget += bytes; ++newEntryCount; additions.push_back(std::move(entry));
            PairCommit q{ c.vehicle, 0, tpl->second.pose, true, false }; tx.pairs.push_back(q); ++tx.interventionCount; ++tx.restoredCount; tx.intervened = true;
            continue;
        }
        auto ruleIt = s.rules.find(c.vehicle); if (ruleIt == s.rules.end()) continue;
        const Rule& rule = ruleIt->second;
        if (!calculate(s, *peer, rule, current, tick, base, output)) { ++s.counters.skippedNoTarget; continue; }
        PairState old{}; auto pi = peer->pairs.find(c.vehicle); if (pi != peer->pairs.end()) old = pi->second;
        bool snap = !old.applied || old.revision != rule.revision || old.snapNext ||
            old.output.bodyCount != output.bodyCount || old.output.heavy != output.heavy;   // layout change: snap (design §2.5)
        if (old.applied && old.hasCommitted && old.outputTick != tick) {
            int32_t dt = (int32_t)(tick - old.outputTick); double d2 = 0;
            for (int k = 0; k < 3; ++k) { double d = output.position[k] - old.output.position[k]; d2 += d*d; }
            if (dt > 0 && std::sqrt(d2) / dt > kSpeedMaxPerTick) snap = true;
        }
        output.x = gap; output.flag = snap ? 1 : 0;
        auto existing = msgEntryIndex.find(c.vehicle);
        if (existing != msgEntryIndex.end()) {
            const rec::Entry18& e = oldEntries[existing->second];
            write_pose_to_entry(workingMessage.data() + (e.off - 4), e, output);
            rewrites.push_back({ (int)existing->second, PairCommit{ c.vehicle, rule.revision, output, false, snap } });
        } else {
            std::vector<uint8_t> entry = tpl->second.bytes; entry[5] = (uint8_t)(gap & 0xff); entry[6] = (uint8_t)(gap >> 8); entry[7] = output.flag;
            const rec::Entry18& t = oldEntries.empty() ? rec::Entry18{} : oldEntries.front();
            rec::Entry18 te{ c.vehicle, gap, output.flag, (uint16_t)rec::U16(entry.data(), (int)entry.size(), 8),
                (uint16_t)rec::U16(entry.data(), (int)entry.size(), 10), 0, (int)entry.size() };
            write_pose_to_entry(entry.data(), te, output);
            const uint32_t bytes = (uint32_t)entry.size();
            if (usedBytes + bytes > maxAppendBytes || usedBudget + bytes > budgetAvailable) { ++s.counters.skippedBudget; continue; }
            usedBytes += bytes; usedBudget += bytes; ++newEntryCount; additions.push_back(std::move(entry));
            (void)t;
        }
        tx.pairs.push_back(PairCommit{ c.vehicle, rule.revision, output, false, snap });
        ++tx.interventionCount; if (snap) ++tx.snapCount; tx.intervened = true;
    }
    for (const auto& rw : rewrites) {
        const Candidate* c = nullptr; for (const Candidate& q : candidates) if (q.vehicle == rw.second.vehicle) { c = &q; break; }
        if (c && c->release) {
            auto idx = msgEntryIndex.find(rw.second.vehicle);
            if (idx != msgEntryIndex.end()) workingMessage[oldEntries[idx->second].off - 4 + 7] = 1;
        }
        tx.pairs.push_back(rw.second); ++tx.interventionCount; tx.intervened = true;
    }
    if (!tx.intervened) return nullptr;
    uint8_t* result = nullptr;
    if (hasRelayMessage && (!additions.empty() || !rewrites.empty())) {
        const size_t rawEntryEnd = workingMessage.size() - 1;
        std::vector<uint8_t> merged; merged.reserve(workingMessage.size() + (usedBytes - (hasRelayMessage ? 0u : 17u)));
        merged.insert(merged.end(), workingMessage.begin(), workingMessage.begin() + (long)rawEntryEnd);
        for (const auto& e : additions) merged.insert(merged.end(), e.begin(), e.end());
        merged.push_back(0);
        uint32_t blob = (uint32_t)(merged.size() - 12); memcpy(merged.data() + 8, &blob, 4);
        std::vector<uint8_t> wrapped(4 + merged.size()); uint32_t one = 1; memcpy(wrapped.data(), &one, 4); memcpy(wrapped.data() + 4, merged.data(), merged.size());
        rec::Walk18 check = rec::walk18(wrapped.data(), (int)wrapped.size());
        if (!check.full || check.entries != (int)oldEntries.size() + (int)newEntryCount) { ++s.counters.skippedLimit; tx = Transaction{}; return nullptr; }
        const uint32_t msgStart = (uint32_t)appendedMessageOffset;
        const uint32_t newCub = cub + (uint32_t)merged.size() - (uint32_t)oldMessage.size();
        result = (uint8_t*)malloc(newCub);
        if (!result) { ++s.counters.skippedLimit; tx = Transaction{}; return nullptr; }
        memcpy(result, frame, msgStart); memcpy(result + msgStart, merged.data(), merged.size());
        const uint32_t bodyLength = newCub - 8; memcpy(result + 4, &bodyLength, 4); outCub = newCub;
        tx.appendedCount = newEntryCount;
    } else if (!hasRelayMessage && !additions.empty()) {
        std::vector<uint8_t> msg;
        if (!build_message(tick, additions, msg)) { ++s.counters.skippedLimit; tx = Transaction{}; return nullptr; }
        result = append_message(frame, cub, msg, newEntryCount, outCub);
        if (!result) { ++s.counters.skippedLimit; tx = Transaction{}; return nullptr; }
        tx.appendedCount = newEntryCount;
    } else if (!additions.empty()) {
        ++s.counters.skippedLimit; tx = Transaction{}; return nullptr;
    } else {
        result = (uint8_t*)malloc(cub);
        if (!result) { ++s.counters.skippedLimit; tx = Transaction{}; return nullptr; }
        memcpy(result, frame, cub); outCub = cub;
        // Rewrites are in the local message; replace it in the output copy.
        if (hasRelayMessage) memcpy(result + appendedMessageOffset, workingMessage.data(), workingMessage.size());
    }
    tx.reservedBudget = usedBudget; tx.reservedBudgetWindow = budgetWindow; tx.busy = true;
    reserve_peer(s, *peer, sid, sequence);
    return result;
}

inline void commit(State& s, Transaction& tx, bool accepted) {
    if (!tx.valid) return;
    auto pi = s.peers.find(tx.peer);
    if (pi == s.peers.end()) { if (!accepted && tx.intervened) ++s.counters.sendFailures; return; }
    Peer& p = pi->second;
    if (p.session != tx.session) {   // a join or disconnect reset this recipient after the frame was prepared
        if (!accepted && tx.intervened) ++s.counters.sendFailures;
        return;
    }
    if (tx.busy && p.hasPendingAppearance && p.pendingSequence == tx.sequence) p.hasPendingAppearance = false;
    if (!accepted || tx.generation != s.worldGeneration) {
        if (!accepted && tx.intervened) ++s.counters.sendFailures;
        return;
    }
    for (const TrackCommit& t : tx.tracks) commit_track(s, p, t.vehicle, t.pose);
    if (tx.channelKind == 2) {
        if (!p.hasCh2Tick || (int32_t)(tx.tick - p.lastCh2Tick) > 0) { p.hasCh2Tick = true; p.lastCh2Tick = tx.tick; }
    } else if (!p.hasType8Tick || (int32_t)(tx.tick - p.lastType8Tick) > 0) {
        p.hasType8Tick = true; p.lastType8Tick = tx.tick;
    }
    // An accepted native frame carried an applied F's normal pose: the recipient's display is no longer ours.
    for (uint32_t v : tx.normalRules) {
        auto ps = p.pairs.find(v); if (ps == p.pairs.end() || !ps->second.applied) continue;
        PairState& pair = ps->second;
        if (!pair.snapNext || (int32_t)(tx.tick - pair.snapAfter) > 0) pair.snapAfter = tx.tick;
        pair.snapNext = true;
    }
    if (!tx.intervened) return;
    p.hasIntervention = true; p.lastInterventionTick = tx.tick;
    for (const PairCommit& q : tx.pairs) {
        auto rule = s.rules.find(q.vehicle);
        PairState& pair = p.pairs[q.vehicle];
        if (q.release) {
            if (rule == s.rules.end()) {
                pair.applied = false; pair.releasePending = false; pair.revision = 0; pair.snapNext = false;
                pair.outputTick = tx.tick; pair.output = q.pose; pair.hasCommitted = true;
                ++s.counters.restored;
            } else {
                pair.applied = false; pair.releasePending = false; pair.revision = 0; pair.snapNext = false;
                pair.outputTick = tx.tick; pair.output = q.pose; pair.hasCommitted = true;
            }
        } else {
            pair.applied = true; pair.releasePending = rule == s.rules.end(); pair.revision = q.revision;
            pair.outputTick = tx.tick; pair.output = q.pose; pair.hasCommitted = true;
            // Only an output sent after the native overwrite (and carrying the snap) consumes the pending snap.
            if (pair.snapNext && q.snap && (int32_t)(tx.tick - pair.snapAfter) > 0) pair.snapNext = false;
            ++s.counters.rewritten; if (q.snap) ++s.counters.snaps;
        }
    }
    s.counters.appended += tx.appendedCount;
}

inline void remove_peer_vehicle(State& s, uint64_t sid, uint32_t vehicle) {
    auto it = s.peers.find(sid); if (it == s.peers.end()) return;
    Peer& p = it->second;
    auto t = p.templates.find(vehicle);
    if (t != p.templates.end()) { size_t bytes = t->second.bytes.size(); p.templateBytes -= (std::min)(p.templateBytes, bytes); s.templateBytes -= (std::min)(s.templateBytes, bytes); p.templates.erase(t); }
    p.normal.erase(vehicle); p.pairs.erase(vehicle);
    for (const auto& kv : s.rules) if (kv.second.mode == SWPLUGIN_VIEW_FOLLOW && kv.second.target == vehicle)
        mark_release(s, sid, kv.first, 2);
}
inline void remove_world_vehicle(State& s, uint32_t vehicle) {
    bool wasRule = s.rules.count(vehicle) != 0;
    for (auto it = s.rules.begin(); it != s.rules.end();) {
        if (it->first == vehicle || (it->second.mode == SWPLUGIN_VIEW_FOLLOW && it->second.target == vehicle)) {
            uint32_t f = it->first; bool removeF = f == vehicle; it = s.rules.erase(it);
            if (!removeF) mark_vehicle_release(s, f);
        } else ++it;
    }
    for (auto& peer : s.peers) {
        Peer& p = peer.second;
        auto t = p.templates.find(vehicle);
        if (t != p.templates.end()) { size_t bytes = t->second.bytes.size(); p.templateBytes -= (std::min)(p.templateBytes, bytes); s.templateBytes -= (std::min)(s.templateBytes, bytes); p.templates.erase(t); }
        p.normal.erase(vehicle); p.pairs.erase(vehicle);
    }
    (void)wasRule;
}

} // namespace appearance
