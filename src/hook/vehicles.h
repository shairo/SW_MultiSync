// vehicles.h — the vehicle table behind IPC `vehicles.get` and `peers[].vehicles` (header-only, passive).
//
// Fed from what the server itself sends; nothing here changes a byte:
//   - ch2 msgType 18 (transform_stream, game v1.15.28+): every fully walked entry, to any peer, gives the vehicle's
//     newest pose (the heavy body: the one with absolute f64 coordinates) and that peer's cadence X.
//   - type-8 records: 0x2B spawn placement (spawn group id), 0x2C remove (the vehicle is gone for that peer),
//     0x38 despawn (gone for good). See protocol/lifecycle.md.
// A vehicle is dropped once no peer has it. All calls run under the DLL's g_cs.
#pragma once
#include <cstdint>
#include <cstring>
#include <map>
#include "rec.h"

namespace vehs {

constexpr uint16_t kIdleX   = 720;   // X above this = the vehicle is idle for that peer (the server sends 16447)
constexpr int32_t  kSeenTicks = 125; // a peer's X counts for srcGap this long (2 s), as relay18's I_src

struct Feed { uint16_t x = 0; uint32_t tick = 0; };          // last native entry to that peer: X and frame tick
struct Veh {
    uint32_t tick = 0;                                         // frame tick of the newest entry (any peer)
    double   pos[3] = { 0, 0, 0 };                             // heavy body, world coordinates
    float    rot[4] = { 0, 0, 0, 1 };                          // heavy body quaternion (x, y, z, w)
    uint16_t bodies = 0, heavy = 0;
    std::map<uint64_t, Feed> feeds;                            // peer -> its last native entry
};
inline std::map<uint32_t, Veh>      g_veh;
inline std::map<uint32_t, uint32_t> g_group;                   // vehId -> spawn group id (0x2B; spawned while hooked only)

// Every native entry of a fully walked ch2 msgType 18 frame to peer `sid` (frame tick `tick`).
inline void on_t18(uint64_t sid, uint32_t tick, const uint8_t* body, int blen, const rec::Entry18* es, int n) {
    for (int i = 0; i < n; i++) {
        const rec::Entry18& e = es[i];
        int o = rec::t18_body_off(e, e.heavy);
        if (o + 40 > blen) continue;
        Veh& v = g_veh[e.vehicleId];
        if (v.feeds.empty() || (int32_t)(tick - v.tick) >= 0) {
            v.tick = tick;
            memcpy(v.rot, body + o, 16); memcpy(v.pos, body + o + 16, 24);
            v.bodies = e.bodyCount; v.heavy = e.heavy;
        }
        Feed& f = v.feeds[sid]; f.x = e.gap; f.tick = tick;
    }
}

inline void drop_feed(uint64_t sid, uint32_t vid) {
    auto it = g_veh.find(vid);
    if (it == g_veh.end()) return;
    it->second.feeds.erase(sid);
    if (it->second.feeds.empty()) g_veh.erase(it);
}

// One fully walked type-8 body to peer `sid`: spawn groups and removals.
inline void on_type8(uint64_t sid, const uint8_t* body, int blen) {
    int count = (int)rec::U32(body, blen, 16), off = 20;
    for (int i = 0; i < count && off < blen; i++) {
        uint32_t tag = rec::server_tag(rec::U32(body, blen, off));
        int L = rec::decode_len(body, blen, off);
        if (L <= 0) break;
        if (tag == 0x2C) drop_feed(sid, rec::U32(body, blen, off + 4));              // gone for this peer (unload/despawn/destroy)
        else if (tag == 0x38) g_group.erase(rec::U32(body, blen, off + 4));          // despawned for good
        else if (tag == 0x2B) {
            // Spawn placement: ... + double[3] + u32 groupId + u32 vehId + ... (lifecycle.md). A multi-body
            // spawn emits one 0x2B per vehicle, all carrying the group's id (= the first vehicle's id).
            int nA = (int)rec::U16(body, blen, off + 44), nB = (int)rec::U16(body, blen, off + 46 + nA);
            int tl = off + 48 + nA + nB + 24;
            if (tl + 8 <= off + L) g_group[rec::U32(body, blen, tl + 4)] = rec::U32(body, blen, tl);
        }
        off += L;
    }
}

// The peer left or started a new session: it has no vehicles any more.
inline void reset_peer(uint64_t sid) {
    for (auto it = g_veh.begin(); it != g_veh.end(); ) {
        it->second.feeds.erase(sid);
        if (it->second.feeds.empty()) it = g_veh.erase(it); else ++it;
    }
}

// Finest recent cadence of the vehicle across peers (relay18's I_src); 0 = none (idle everywhere / not seen lately).
inline uint16_t src_gap(const Veh& v) {
    uint16_t best = 0;
    for (auto& [sid, f] : v.feeds)
        if (f.x >= 1 && f.x <= kIdleX && (int32_t)(v.tick - f.tick) <= kSeenTicks && (best == 0 || f.x < best)) best = f.x;
    return best;
}

inline int count_for(uint64_t sid) {
    int n = 0;
    for (auto& [vid, v] : g_veh) if (v.feeds.count(sid)) n++;
    return n;
}

inline void clear() { g_veh.clear(); g_group.clear(); }

} // namespace vehs
