#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <cstdio>
#include <cstdint>
#include <cstring>
#include <cmath>
#include <vector>
#include <tuple>
#include <algorithm>
#include "../../src/hook/relay18.h"

namespace {
int failures = 0;
void check(const char* name, bool good) {
    std::printf("  %-62s %s\n", name, good ? "ok" : "FAIL");
    if (!good) ++failures;
}
void u16(std::vector<uint8_t>& b, size_t o, uint16_t v) { std::memcpy(b.data() + o, &v, 2); }
void u32(std::vector<uint8_t>& b, size_t o, uint32_t v) { std::memcpy(b.data() + o, &v, 4); }
void f32(std::vector<uint8_t>& b, size_t o, float v) { std::memcpy(b.data() + o, &v, 4); }
void f64(std::vector<uint8_t>& b, size_t o, double v) { std::memcpy(b.data() + o, &v, 8); }
uint32_t read32(const uint8_t* p, int n, int o) { return rec::U32(p, n, o); }

std::vector<uint8_t> entry(uint32_t id, uint16_t x, uint8_t flag, uint16_t bodies, uint16_t heavy,
                           const double pos[3], const float q[4]) {
    std::vector<uint8_t> b((size_t)rec::t18_entry_len(bodies), 0);
    b[0] = 1; std::memcpy(b.data() + 1, &id, 4); u16(b, 5, x); b[7] = flag;
    u16(b, 8, bodies); u16(b, 10, heavy);
    for (size_t i = 12; i < b.size(); ++i) b[i] = (uint8_t)(0x31 + (i % 83));
    for (int i = 0; i < 4; ++i) f32(b, 12 + i * 4, q[i]);
    for (int i = 0; i < 3; ++i) f64(b, 28 + i * 8, pos[i]);
    return b;
}
std::vector<uint8_t> entry(uint32_t id, double x, double y = 0, double z = 0,
                           uint16_t bodies = 1, uint16_t heavy = 0, uint16_t gap = 5, uint8_t flag = 0,
                           const float q[4] = nullptr) {
    const double pos[3] = { x, y, z }; const float identity[4] = { 0, 0, 0, 1 };
    return entry(id, gap, flag, bodies, heavy, pos, q ? q : identity);
}
std::vector<uint8_t> ch2(uint32_t tick, const std::vector<std::vector<uint8_t>>& entries) {
    size_t n = 0; for (const auto& e : entries) n += e.size();
    const uint32_t blob = (uint32_t)(4 + n + 1), body = 16 + blob, zero = 0, one = 1, type = 18;
    std::vector<uint8_t> f(8 + body, 0); u32(f, 0, zero); u32(f, 4, body); u32(f, 8, one);
    u32(f, 12, type); u32(f, 16, tick); u32(f, 20, blob); u32(f, 24, tick);
    size_t at = 28; for (const auto& e : entries) { std::memcpy(f.data() + at, e.data(), e.size()); at += e.size(); }
    f.back() = 0; return f;
}
std::vector<uint8_t> type8(uint32_t tick) {
    const uint32_t zero = 0, body = 12, one = 1, type = 8;
    std::vector<uint8_t> f(20, 0); u32(f, 0, zero); u32(f, 4, body); u32(f, 8, one);
    u32(f, 12, type); u32(f, 16, tick); return f;
}
std::vector<rec::Entry18> walk_entries(const std::vector<uint8_t>& f) {
    std::vector<rec::Entry18> es(512);
    rec::Walk18 w = rec::walk18(f.data() + 8, (int)f.size() - 8, es.data(), (int)es.size());
    if (!w.full || w.entries > (int)es.size()) return {};
    es.resize(w.entries); return es;
}
const rec::Entry18* find_entry(const std::vector<rec::Entry18>& es, uint32_t id) {
    for (const auto& e : es) if (e.vehicleId == id) return &e; return nullptr;
}
void native_observe(appearance::State& s, uint64_t sid, const std::vector<uint8_t>& f) {
    auto es = walk_entries(f); if (es.empty()) return;
    uint32_t tick = read32(f.data() + 8, (int)f.size() - 8, 8);
    appearance::observe_templates(s, sid, tick, f.data() + 8, (int)f.size() - 8, es.data(), (int)es.size());
}
std::vector<uint8_t> send_ch2(appearance::State& s, uint64_t sid, uint32_t tick,
                              const std::vector<uint8_t>& f, uint64_t seq, bool accept = true) {
    appearance::set_world(s, tick, true, s.worldGeneration ? s.worldGeneration : 1);
    native_observe(s, sid, f);
    uint32_t outCub = 0; appearance::Transaction tx{};
    uint8_t* p = appearance::prepare_ch2(s, sid, tick, f.data(), (uint32_t)f.size(), 5, seq, tx, outCub);
    std::vector<uint8_t> out;
    if (p) { out.assign(p, p + outCub); std::free(p); }
    if (tx.valid) appearance::commit(s, tx, accept);
    return out;
}
SwAppearance world_rule(uint32_t f, uint32_t expiry, double x, double y = 0, double z = 0) {
    SwAppearance a{}; a.size = sizeof a; a.vehicle_id = f; a.mode = SWPLUGIN_VIEW_WORLD; a.expires_tick = expiry;
    a.transform.size = sizeof(SwTransform); a.transform.position_m[0] = x; a.transform.position_m[1] = y;
    a.transform.position_m[2] = z; a.transform.q_xyzw[3] = 1; return a;
}
bool pose_at(const std::vector<uint8_t>& f, const rec::Entry18& e, double p[3], float q[4]) {
    int off = 8 + rec::t18_body_off(e, e.heavy); if (off < 8 || off + 40 > (int)f.size()) return false;
    std::memcpy(q, f.data() + off, 16); std::memcpy(p, f.data() + off + 16, 24); return true;
}
bool same_nonheavy(const std::vector<uint8_t>& input, const rec::Entry18& ie,
                   const std::vector<uint8_t>& output, const rec::Entry18& oe) {
    if (ie.bodyCount != oe.bodyCount || ie.heavy != oe.heavy || ie.len != oe.len) return false;
    int ib = 8 + ie.off + rec::kT18EntryHeader + 40, ob = 8 + oe.off + rec::kT18EntryHeader + 40;
    return std::memcmp(input.data() + ib, output.data() + ob, (size_t)(ie.len - rec::kT18EntryHeader - 40)) == 0;
}
std::vector<uint8_t> appended_message(const std::vector<uint8_t>& frame, uint32_t offset) {
    if (offset >= frame.size()) return {};
    return std::vector<uint8_t>(frame.begin() + offset, frame.end());
}
bool message_walk(const std::vector<uint8_t>& frame, uint32_t offset, std::vector<rec::Entry18>& entries) {
    auto msg = appended_message(frame, offset); if (msg.size() < 17) return false;
    std::vector<uint8_t> wrapped(msg.size() + 4); uint32_t one = 1; std::memcpy(wrapped.data(), &one, 4);
    std::memcpy(wrapped.data() + 4, msg.data(), msg.size()); entries.resize(512);
    rec::Walk18 w = rec::walk18(wrapped.data(), (int)wrapped.size(), entries.data(), (int)entries.size());
    if (!w.full || w.entries > (int)entries.size()) return false;
    entries.resize(w.entries); return true;
}

void rule_validation() {
    std::puts("[ABI and ownership]"); appearance::State s; appearance::set_world(s, 100, true, 1);
    SwAppearance a = world_rule(7, 200, 10); SwResult first = appearance::set_rule(s, 1, "one", &a);
    uint64_t revision = s.rules[7].revision;
    a.expires_tick = 250; SwResult expiry = appearance::set_rule(s, 1, "one", &a);
    check("valid registration and expiry-only update preserve ownership/revision", first == SWPLUGIN_OK && expiry == SWPLUGIN_OK && s.rules[7].revision == revision);
    a.transform.position_m[0] = 20; SwResult update = appearance::set_rule(s, 1, "one", &a);
    check("transform update advances rule revision", update == SWPLUGIN_OK && s.rules[7].revision > revision);
    double nan = std::nan(""); a.transform.position_m[0] = nan; uint64_t before = s.rules[7].revision;
    check("invalid NaN update leaves the previous rule intact", appearance::set_rule(s, 1, "one", &a) == SWPLUGIN_E_INVALID && s.rules[7].revision == before);
    a = world_rule(7, 250, 21);
    check("another owner cannot update or clear", appearance::set_rule(s, 2, "two", &a) == SWPLUGIN_E_CONFLICT &&
        ([&] { SwAppearance c{}; c.size = sizeof c; c.vehicle_id = 7; c.mode = SWPLUGIN_VIEW_CLEAR; return appearance::set_rule(s, 2, "two", &c); })() == SWPLUGIN_E_CONFLICT);
    check("config phase rejects registration but permits CLEAR", appearance::set_rule(s, 1, "one", &a, true) == SWPLUGIN_E_PHASE &&
        ([&] { SwAppearance c{}; c.size = sizeof c; c.vehicle_id = 7; c.mode = SWPLUGIN_VIEW_CLEAR; return appearance::set_rule(s, 1, "one", &c, true); })() == SWPLUGIN_OK);
    SwAppearance clear{}; clear.size = sizeof clear; clear.vehicle_id = 99; clear.mode = SWPLUGIN_VIEW_CLEAR;
    check("CLEAR of an absent rule succeeds", appearance::set_rule(s, 1, "one", &clear) == SWPLUGIN_OK);
    SwAppearance expired = world_rule(8, 100, 1);
    check("expired-at-now and overlong deadlines are rejected", appearance::set_rule(s, 1, "one", &expired) == SWPLUGIN_E_OLD &&
        ([&] { expired.expires_tick = 3802; return appearance::set_rule(s, 1, "one", &expired); })() == SWPLUGIN_E_OLD);

    appearance::State chain; appearance::set_world(chain, 100, true, 1);
    SwAppearance f{}; f.size = sizeof f; f.vehicle_id = 10; f.target_id = 11; f.mode = SWPLUGIN_VIEW_FOLLOW; f.expires_tick = 200;
    f.transform.size = sizeof(SwTransform); f.transform.q_xyzw[3] = 1;
    const bool installed = appearance::set_rule(chain, 1, "one", &f) == SWPLUGIN_OK;
    SwAppearance nested = world_rule(11, 200, 20);
    check("a later rule cannot turn a FOLLOW source into a chain", installed && appearance::set_rule(chain, 2, "two", &nested) == SWPLUGIN_E_CONFLICT);
}

void ch2_rewrite_and_order() {
    std::puts("[ch2 transaction]"); appearance::State s; appearance::set_world(s, 10, true, 1);
    auto f = ch2(10, { entry(77, 1, 2, 3, 2, 1), entry(88, 7) });
    auto original = f; native_observe(s, 100, f);
    SwAppearance a = world_rule(77, 100, 100, 200, 300);
    check("WORLD rule starts from a full native template", appearance::set_rule(s, 1, "one", &a) == SWPLUGIN_OK);
    uint32_t cub = 0; appearance::Transaction tx{};
    uint8_t* raw = appearance::prepare_ch2(s, 100, 10, f.data(), (uint32_t)f.size(), 5, 1, tx, cub);
    std::vector<uint8_t> edited; if (raw) { edited.assign(raw, raw + cub); std::free(raw); }
    auto ei = walk_entries(f), eo = walk_entries(edited);
    const auto* inF = find_entry(ei, 77); const auto* outF = find_entry(eo, 77);
    double p[3]{}; float q[4]{};
    check("start snap edits X/flag and heavy pose on a copy", outF && outF->gap == 5 && outF->flag == 1 && pose_at(edited, *outF, p, q) &&
        p[0] == 100 && p[1] == 200 && p[2] == 300 && edited.size() == f.size() && f == original);
    check("body count, heavy index, non-heavy body, and other vehicle are preserved", inF && outF && same_nonheavy(f, *inF, edited, *outF) &&
        find_entry(eo, 88) && find_entry(eo, 88)->off == find_entry(ei, 88)->off &&
        std::memcmp(edited.data() + 8 + find_entry(eo, 88)->off, f.data() + 8 + find_entry(ei, 88)->off, (size_t)find_entry(ei, 88)->len) == 0);
    appearance::commit(s, tx, true);
    appearance::set_world(s, 15, true, 1); auto f15 = ch2(15, { entry(77, 4, 5, 6, 2, 1) });
    native_observe(s, 100, f15); raw = appearance::prepare_ch2(s, 100, 15, f15.data(), (uint32_t)f15.size(), 5, 2, tx, cub);
    edited.clear(); if (raw) { edited.assign(raw, raw + cub); std::free(raw); }
    eo = walk_entries(edited);
    check("continuous same revision uses flag zero and retains configured X", !eo.empty() && eo[0].flag == 0 && eo[0].gap == 5);
    appearance::commit(s, tx, true);
    appearance::set_world(s, 20, true, 1); auto f20 = ch2(20, { entry(77, 6) }); native_observe(s, 100, f20);
    raw = appearance::prepare_ch2(s, 100, 20, f20.data(), (uint32_t)f20.size(), 5, 3, tx, cub);
    appearance::commit(s, tx, false); if (raw) std::free(raw);
    check("Steam refusal leaves pair tick unchanged and clears in-flight reservation", s.peers[100].pairs[77].outputTick == 15 &&
        !s.peers[100].hasPendingAppearance && s.counters.sendFailures == 1);
    raw = appearance::prepare_ch2(s, 100, 20, f20.data(), (uint32_t)f20.size(), 5, 4, tx, cub);
    check("refused frame can be retried at the same world tick", raw != nullptr);
    appearance::commit(s, tx, true); if (raw) std::free(raw);
    raw = appearance::prepare_ch2(s, 100, 20, f20.data(), (uint32_t)f20.size(), 5, 5, tx, cub);
    check("same-tick duplicate has no second appearance edit", raw == nullptr);
    if (raw) std::free(raw); appearance::commit(s, tx, true);
    raw = appearance::prepare_ch2(s, 100, 19, f20.data(), (uint32_t)f20.size(), 5, 6, tx, cub);
    check("reverse tick is ignored", raw == nullptr && s.peers[100].pairs[77].outputTick == 20);
    if (raw) std::free(raw); appearance::commit(s, tx, true);
}

void follow_same_frame() {
    std::puts("[FOLLOW pose math]"); appearance::State s; appearance::set_world(s, 10, true, 1);
    const float yaw90[4] = { 0, 0, 0.70710678118f, 0.70710678118f };
    auto first = ch2(10, { entry(20, 4, 5, 6, 2, 1), entry(10, 0) });
    native_observe(s, 200, first); appearance::Transaction tx{}; uint32_t cub = 0;
    uint8_t* raw = appearance::prepare_ch2(s, 200, 10, first.data(), (uint32_t)first.size(), 5, 1, tx, cub);
    appearance::commit(s, tx, true); if (raw) std::free(raw);
    SwAppearance rule{}; rule.size = sizeof rule; rule.vehicle_id = 20; rule.target_id = 10; rule.mode = SWPLUGIN_VIEW_FOLLOW; rule.expires_tick = 100;
    rule.transform.size = sizeof(SwTransform); rule.transform.position_m[0] = 1; rule.transform.position_m[1] = 2;
    rule.transform.q_xyzw[3] = 1;
    rule.trail_m = 5;
    check("FOLLOW accepts an observed target with nonzero heavy index", appearance::set_rule(s, 3, "follow", &rule) == SWPLUGIN_OK);
    appearance::set_world(s, 20, true, 1);
    auto now = ch2(20, { entry(20, 4, 5, 6, 2, 1), entry(10, 10, 0, 0, 1, 0, 5, 0, yaw90) });
    auto before = now; native_observe(s, 200, now);
    raw = appearance::prepare_ch2(s, 200, 20, now.data(), (uint32_t)now.size(), 5, 2, tx, cub);
    std::vector<uint8_t> changed; if (raw) { changed.assign(raw, raw + cub); std::free(raw); }
    auto in = walk_entries(now), out = walk_entries(changed); const auto* fi = find_entry(in, 20); const auto* fo = find_entry(out, 20);
    double p[3]{}; float q[4]{}; pose_at(changed, *fo, p, q);
    check("same-frame target after F in the entry order uses T, trail, and local rotation", fo && fo->gap == 5 && fo->flag == 1 &&
        std::fabs(p[0] - 3.0) < 1e-5 && std::fabs(p[1] - 1.0) < 1e-5 && std::fabs(p[2]) < 1e-5 &&
        std::fabs(q[2] - yaw90[2]) < 1e-5 && std::fabs(q[3] - yaw90[3]) < 1e-5);
    check("F non-heavy bytes and T bytes survive; source buffer is unchanged", fi && fo && same_nonheavy(now, *fi, changed, *fo) &&
        now == before && std::memcmp(changed.data() + 8 + find_entry(out, 10)->off, now.data() + 8 + find_entry(in, 10)->off,
                                     (size_t)find_entry(in, 10)->len) == 0);
    appearance::commit(s, tx, true);
    appearance::set_world(s, 30, true, 1); auto missingT = ch2(30, { entry(20, 6, 5, 6, 2, 1) });
    native_observe(s, 200, missingT); raw = appearance::prepare_ch2(s, 200, 30, missingT.data(), (uint32_t)missingT.size(), 5, 3, tx, cub);
    check("missing T uses B's fresh last normal T pose", raw != nullptr);
    if (raw) std::free(raw); appearance::commit(s, tx, true);
}

void type8_append_and_merge() {
    std::puts("[type-8 append and merge]");
    for (bool merge : { false, true }) {
        appearance::State s; appearance::set_world(s, 50, true, 1);
        auto sample = ch2(50, { entry(30, 1, 2, 3, 2, 1), entry(40, 10) });
        native_observe(s, 300, sample); appearance::Transaction st{}; uint32_t sc = 0;
        uint8_t* src = appearance::prepare_ch2(s, 300, 50, sample.data(), (uint32_t)sample.size(), 5, 1, st, sc);
        appearance::commit(s, st, true); if (src) std::free(src);
        SwAppearance a{}; a.size = sizeof a; a.vehicle_id = 30; a.target_id = 40; a.mode = SWPLUGIN_VIEW_FOLLOW;
        a.expires_tick = 100; a.transform.size = sizeof(SwTransform); a.transform.q_xyzw[3] = 1;
        check(merge ? "merge rule registration" : "append rule registration", appearance::set_rule(s, 1, "fm", &a) == SWPLUGIN_OK);
        appearance::set_world(s, 55, true, 1);
        auto base = type8(55); uint32_t msgOffset = UINT32_MAX;
        if (merge) {
            std::vector<uint8_t> msg; std::vector<std::vector<uint8_t>> relayEntries{ entry(40, 15) };
            check("relay message construction for merge case", appearance::build_message(55, relayEntries, msg));
            uint32_t addedCub = 0; uint8_t* appended = appearance::append_message(base.data(), (uint32_t)base.size(), msg, 1, addedCub);
            if (appended) { base.assign(appended, appended + addedCub); std::free(appended); msgOffset = 20; }
        }
        const uint32_t oldSize = (uint32_t)base.size(); uint32_t outCub = 0; appearance::Transaction tx{};
        uint8_t* out = appearance::prepare_type8(s, 300, 55, base.data(), (uint32_t)base.size(),
            merge ? (int)msgOffset : -1, 5, 4096, 4096, 60, 2, tx, outCub);
        std::vector<uint8_t> result; if (out) { result.assign(out, out + outCub); std::free(out); }
        std::vector<rec::Entry18> es; const uint32_t readOffset = merge ? msgOffset : oldSize;
        const bool walked = !result.empty() && message_walk(result, readOffset, es);
        const auto* f = find_entry(es, 30);
        check(merge ? "F merges into relay's existing msgType 18" : "type-8 receives one new msgType 18",
            walked && f && read32(result.data(), (int)result.size(), 8) == 2 && result.size() > oldSize &&
            (merge ? (result.size() - oldSize == (size_t)rec::t18_entry_len(2)) : true));
        check(merge ? "merged T and F are fully walked" : "new appended message has matching transport, tick, and entry walk",
            walked && es.size() == (merge ? 2u : 1u) && f->gap == 5 && f->flag == 1 &&
            read32(result.data(), (int)result.size(), 4) == result.size() - 8);
        check("type-8 budget is reserved for headers and appended entry", tx.reservedBudget ==
            (merge ? rec::t18_entry_len(2) : 17 + rec::t18_entry_len(2)));
        appearance::commit(s, tx, true);
        check("accepted append commits pair and telemetry", s.peers[300].pairs[30].applied &&
            (merge ? s.counters.rewritten == 1 : s.counters.appended == 1));
    }
}

void lifecycle_and_limits() {
    std::puts("[lifecycle, budgets, and owner shutdown]");
    appearance::State s; appearance::set_world(s, 100, true, 1);
    auto base = ch2(100, { entry(70, 1) }); native_observe(s, 700, base);
    SwAppearance a = world_rule(70, 110, 90);
    appearance::set_rule(s, 1, "owner", &a); appearance::Transaction tx{}; uint32_t cub = 0;
    uint8_t* raw = appearance::prepare_ch2(s, 700, 100, base.data(), (uint32_t)base.size(), 5, 1, tx, cub);
    appearance::commit(s, tx, true); if (raw) std::free(raw);
    appearance::set_world(s, 109, true, 1); appearance::expire(s, 109, 1);
    check("expiration is exclusive at the requested world tick", s.rules.count(70) == 1);
    appearance::set_world(s, 110, true, 1); appearance::expire(s, 110, 1);
    check("expiry marks an applied pair for normal restoration", !s.rules.count(70) && s.peers[700].pairs[70].releasePending && s.counters.expired == 1);
    auto restored = ch2(111, { entry(70, 4) });
    appearance::set_world(s, 111, true, 1); native_observe(s, 700, restored);
    raw = appearance::prepare_ch2(s, 700, 111, restored.data(), (uint32_t)restored.size(), 5, 2, tx, cub);
    std::vector<uint8_t> out; if (raw) { out.assign(raw, raw + cub); std::free(raw); }
    auto es = walk_entries(out);
    check("normal restoration uses original pose and X with a single flag=1", !es.empty() && es[0].gap == 5 && es[0].flag == 1);
    appearance::commit(s, tx, true);
    check("successful restoration clears applied and release state", !appearance::pair_count(s, false) && !appearance::pair_count(s, true));

    appearance::State removals; appearance::set_world(removals, 30, true, 1);
    SwAppearance follow{}; follow.size = sizeof follow; follow.vehicle_id = 80; follow.target_id = 81; follow.mode = SWPLUGIN_VIEW_FOLLOW;
    follow.expires_tick = 100; follow.transform.size = sizeof(SwTransform); follow.transform.q_xyzw[3] = 1;
    appearance::set_rule(removals, 1, "owner", &follow);
    removals.peers[1].pairs[80].applied = true; removals.peers[2].pairs[80].applied = true;
    appearance::remove_peer_vehicle(removals, 1, 81);
    check("0x2C target removal releases only its recipient", removals.rules.count(80) == 1 && removals.peers[1].pairs[80].releasePending && !removals.peers[2].pairs[80].releasePending);
    appearance::remove_world_vehicle(removals, 81);
    check("0x38 target removal deletes its rule and schedules existing F restore", !removals.rules.count(80) && removals.peers[2].pairs[80].releasePending);
    removals.rules[80] = appearance::Rule{}; removals.rules[80].ownerSlot = 1;
    removals.peers[1].pairs[80].applied = true; appearance::remove_world_vehicle(removals, 80);
    check("0x38 F removal drops the rule and all peer state without restoring a dead F", !removals.rules.count(80) &&
        !removals.peers[1].pairs.count(80) && !removals.peers[2].pairs.count(80));
    removals.peers[1].pairs[90].applied = true; removals.peers[2].pairs[90].applied = true;
    appearance::reset_peer(removals, 1);
    check("disconnect and rejoin reset one peer only", !removals.peers.count(1) && removals.peers.count(2));
    appearance::reset_world(removals, 2);
    check("world generation reset clears rules, peers, and tick knowledge", removals.rules.empty() && removals.peers.empty() && !removals.tickKnown && removals.worldGeneration == 2);

    // A ruled F that is not in a channel-2 frame (it is asleep) is counted apart from a missing template.
    appearance::State absent; appearance::set_world(absent, 10, true, 1);
    SwAppearance absentRule = world_rule(95, 100, 100);
    appearance::set_rule(absent, 1, "absent", &absentRule);
    auto otherFrame = ch2(10, { entry(96, 12, 2, 4, 1, 0, 16447, 1) });
    native_observe(absent, 950, otherFrame);
    raw = appearance::prepare_ch2(absent, 950, 10, otherFrame.data(), (uint32_t)otherFrame.size(), 5, 1, tx, cub);
    appearance::commit(absent, tx, raw != nullptr); if (raw) std::free(raw);
    check("an F missing from a channel-2 frame counts as not in frame, not as a missing template",
        absent.counters.skippedNotInFrame == 1 && absent.counters.skippedNoTemplate == 0);
    appearance::set_world(absent, 11, true, 1); auto absent8 = type8(11); uint32_t absentCub = 0;
    raw = appearance::prepare_type8(absent, 950, 11, absent8.data(), (uint32_t)absent8.size(), -1, 5, 4096, 4096, 60, 2, tx, absentCub);
    check("an F that must be added without a template counts as a missing template",
        raw == nullptr && absent.counters.skippedNoTemplate == 1);
    if (raw) std::free(raw); appearance::commit(absent, tx, true);

    appearance::State idle; appearance::set_world(idle, 10, true, 1);
    auto idleFrame = ch2(10, { entry(90, 12, 2, 4, 1, 0, 16447, 1) });
    native_observe(idle, 900, idleFrame); SwAppearance idleRule = world_rule(90, 100, 100);
    appearance::set_rule(idle, 1, "idle", &idleRule);
    raw = appearance::prepare_ch2(idle, 900, 10, idleFrame.data(), (uint32_t)idleFrame.size(), 5, 1, tx, cub);
    appearance::commit(idle, tx, true); if (raw) std::free(raw);
    SwAppearance clear{}; clear.size = sizeof clear; clear.vehicle_id = 90; clear.mode = SWPLUGIN_VIEW_CLEAR;
    appearance::set_rule(idle, 1, "idle", &clear);
    appearance::note_partial(idle, 900); appearance::set_world(idle, 11, true, 1);
    auto empty = type8(11); uint32_t nc = 0;
    raw = appearance::prepare_type8(idle, 900, 11, empty.data(), (uint32_t)empty.size(), -1, 5, 4096, 4096, 60, 2, tx, nc);
    check("partial walk cancels idle-template release extension", raw == nullptr);
    if (raw) std::free(raw); appearance::commit(idle, tx, true);
    appearance::set_world(idle, 12, true, 1); auto idle12 = ch2(12, { entry(90, 12, 2, 4, 1, 0, 16447, 1) });
    native_observe(idle, 900, idle12); appearance::set_world(idle, 13, true, 1);
    raw = appearance::prepare_type8(idle, 900, 13, type8(13).data(), 20, -1, 5, 4096, 4096, 60, 3, tx, nc);
    std::vector<uint8_t> idleOut; if (raw) { idleOut.assign(raw, raw + nc); std::free(raw); }
    std::vector<rec::Entry18> idleEntries; bool idleWalk = message_walk(idleOut, 20, idleEntries);
    check("confirmed idle template restores once with original idle X", idleWalk && idleEntries.size() == 1 && idleEntries[0].gap == 16447 && idleEntries[0].flag == 1);
    appearance::commit(idle, tx, true);

    appearance::State limited; appearance::set_world(limited, 1, true, 1);
    auto templateFrame = ch2(1, { entry(5, 0) }); native_observe(limited, 5, templateFrame);
    uint32_t nativeCub = 0; appearance::Transaction nativeTx{};
    uint8_t* nativeCopy = appearance::prepare_ch2(limited, 5, 1, templateFrame.data(), (uint32_t)templateFrame.size(), 5, 1, nativeTx, nativeCub);
    appearance::commit(limited, nativeTx, true); if (nativeCopy) std::free(nativeCopy);
    SwAppearance limitRule = world_rule(5, 100, 10); appearance::set_rule(limited, 1, "limit", &limitRule);
    uint32_t ln = 0; auto lf = type8(2);
    raw = appearance::prepare_type8(limited, 5, 2, lf.data(), (uint32_t)lf.size(), -1, 5, 0, 0, 60, 1, tx, ln);
    check("byte and bandwidth limits defer candidates without output", raw == nullptr && limited.counters.skippedBudget > 0 && !limited.peers[5].pairs[5].applied);
    if (raw) std::free(raw); appearance::commit(limited, tx, true);
    appearance::close(limited);
    check("unload closes registration and leaves restoration state in the host", !limited.accepting &&
        appearance::set_rule(limited, 1, "limit", &limitRule) == SWPLUGIN_E_INVALID);
}
}

// ---- review round: T loss, held idle pose, rejoin, concurrent overwrite ----
namespace {
SwAppearance follow_rule(uint32_t f, uint32_t t, uint32_t expiry) {
    SwAppearance a{}; a.size = sizeof a; a.vehicle_id = f; a.mode = SWPLUGIN_VIEW_FOLLOW; a.target_id = t; a.expires_tick = expiry;
    a.transform.size = sizeof(SwTransform); a.transform.q_xyzw[3] = 1; return a;
}
// Flag of entry `id` in a ch2 frame (-1 when the frame is empty, i.e. no edit was made).
int flag_of(const std::vector<uint8_t>& f, uint32_t id) {
    if (f.size() < 28) return -1;
    auto es = walk_entries(f); const rec::Entry18* e = find_entry(es, id);
    return e ? e->flag : -1;
}
}

void lost_target_releases_once() {
    appearance::State s; appearance::set_world(s, 10, true, 1);
    SwAppearance rule = follow_rule(20, 21, 3000); appearance::set_rule(s, 1, "fm", &rule);
    auto both = [](uint32_t tick) { return ch2(tick, { entry(21, 100.0), entry(20, 50.0) }); };
    auto onlyF = [](uint32_t tick) { return ch2(tick, { entry(20, 50.0) }); };
    auto s1 = send_ch2(s, 1, 11, both(11), 1);
    auto s2 = send_ch2(s, 2, 11, both(11), 2);
    check("start snap on both recipients while T is present", flag_of(s1, 20) == 1 && flag_of(s2, 20) == 1 &&
        s.peers[1].pairs[20].applied && s.peers[2].pairs[20].applied);
    appearance::remove_peer_vehicle(s, 1, 21);   // 0x2C(T,1): recipient 1 no longer has T
    auto s1b = send_ch2(s, 1, 12, onlyF(12), 3);
    check("lost T: next native F goes out with flag=1 and the pair stops being applied",
          flag_of(s1b, 20) == 1 && !s.peers[1].pairs[20].applied);
    check("the rule stays for the other recipient, whose pair keeps following", s.rules.count(20) == 1 &&
          flag_of(send_ch2(s, 2, 12, both(12), 4), 20) == 0 && s.peers[2].pairs[20].applied);
    auto s1c = send_ch2(s, 1, 13, both(13), 5);
    check("T returns: recipient 1 restarts following with flag=1", flag_of(s1c, 20) == 1 && s.peers[1].pairs[20].applied);
    // Stale T (no removal event): T's last observation is 747 ticks old when F is next sent.
    auto t3 = send_ch2(s, 3, 20, both(20), 6);
    check("stale T on recipient 3 starts following at tick 20", flag_of(t3, 20) == 1 && s.peers[3].pairs[20].applied);
    auto s3 = send_ch2(s, 3, 767, onlyF(767), 7);
    check("stale T (747 ticks old): F goes out with flag=1 and the pair stops being applied",
          flag_of(s3, 20) == 1 && !s.peers[3].pairs[20].applied);
}

void held_idle_pose_outlives_746_ticks() {
    // The original idle entry (X=16447, flag=1) is observed and accepted by recipient 5 before the rule exists.
    auto idleFrame = ch2(10, { entry(90, 12, 2, 4, 1, 0, 16447, 1) });
    appearance::State s; appearance::set_world(s, 10, true, 1);
    send_ch2(s, 5, 10, idleFrame, 1);
    SwAppearance r = world_rule(90, 3000, 100); appearance::set_rule(s, 1, "idle", &r);
    uint32_t nc = 0; appearance::Transaction tx{};
    uint8_t* raw = appearance::prepare_type8(s, 5, 11, type8(11).data(), 20, -1, 5, 4096, 4096, 60, 2, tx, nc);
    const bool startEdited = raw != nullptr;
    if (raw) std::free(raw);
    appearance::commit(s, tx, true);
    check("idle start appends the rule's pose on recipient 5", startEdited);
    // Static F, no native output and no partial walk: keepalive output must continue past 746 ticks.
    appearance::set_world(s, 800, true, 1);
    raw = appearance::prepare_type8(s, 5, 800, type8(800).data(), 20, -1, 5, 4096, 4096, 60, 3, tx, nc);
    std::vector<uint8_t> keep; if (raw) { keep.assign(raw, raw + nc); std::free(raw); }
    std::vector<rec::Entry18> ke; bool keepWalk = message_walk(keep, 20, ke);
    check("held idle pose keeps the rule alive past 746 ticks (26-tick keepalive)", keepWalk && find_entry(ke, 90) != nullptr);
    appearance::commit(s, tx, true);
    // Rule released: the idle original is re-sent once with flag=1 and its own X.
    SwAppearance clear{}; clear.size = sizeof clear; clear.vehicle_id = 90; clear.mode = SWPLUGIN_VIEW_CLEAR;
    appearance::set_rule(s, 1, "idle", &clear);
    appearance::set_world(s, 801, true, 1);
    raw = appearance::prepare_type8(s, 5, 801, type8(801).data(), 20, -1, 5, 4096, 4096, 60, 4, tx, nc);
    std::vector<uint8_t> back; if (raw) { back.assign(raw, raw + nc); std::free(raw); }
    std::vector<rec::Entry18> be; bool backWalk = message_walk(back, 20, be);
    check("released held idle pose restores once with original idle X and flag=1",
          backWalk && be.size() == 1 && be[0].gap == 16447 && be[0].flag == 1);
    appearance::commit(s, tx, true);

    // Guard: a partial walk after the idle original cancels the extension (passes before and after the fix).
    appearance::State g; appearance::set_world(g, 10, true, 1);
    send_ch2(g, 5, 10, idleFrame, 1);
    SwAppearance gr = world_rule(90, 3000, 100); appearance::set_rule(g, 1, "idle", &gr);
    raw = appearance::prepare_type8(g, 5, 11, type8(11).data(), 20, -1, 5, 4096, 4096, 60, 2, tx, nc);
    appearance::commit(g, tx, true); if (raw) std::free(raw);
    appearance::note_partial(g, 5);
    appearance::set_world(g, 800, true, 1);
    raw = appearance::prepare_type8(g, 5, 800, type8(800).data(), 20, -1, 5, 4096, 4096, 60, 3, tx, nc);
    check("guard: after a partial walk the idle pose is not extended past 746 ticks", raw == nullptr);
    if (raw) std::free(raw);
}

void rejoin_discards_old_session_commit() {
    appearance::State s; appearance::set_world(s, 10, true, 1);
    SwAppearance r = world_rule(30, 3000, 100); appearance::set_rule(s, 1, "fm", &r);
    auto f = ch2(11, { entry(30, 50.0) });
    native_observe(s, 7, f);
    uint32_t cub = 0; appearance::Transaction old{};
    uint8_t* raw = appearance::prepare_ch2(s, 7, 11, f.data(), (uint32_t)f.size(), 5, 1, old, cub);
    check("old session prepares an edited frame", raw != nullptr && old.valid);
    appearance::reset_peer(s, 7);                       // join request while the old frame is in flight
    native_observe(s, 7, ch2(12, { entry(30, 50.0) })); // the new session starts
    appearance::commit(s, old, true);                   // the old frame is accepted late
    if (raw) std::free(raw);
    auto pit = s.peers.find(7);
    check("late commit of the old session does not enter the new session",
          pit != s.peers.end() && !pit->second.hasIntervention && pit->second.normal.empty() &&
          (!pit->second.pairs.count(30) || !pit->second.pairs.at(30).applied));
}

void concurrent_overwrite_forces_snap(bool nativeCommitFirst) {
    appearance::State s; appearance::set_world(s, 10, true, 1);
    SwAppearance r = world_rule(40, 3000, 100); appearance::set_rule(s, 1, "fm", &r);
    send_ch2(s, 8, 11, ch2(11, { entry(40, 50.0) }), 1);
    check("concurrent case starts applied at tick 11", s.peers[8].pairs[40].applied);
    auto f12 = ch2(12, { entry(40, 50.0) });
    uint32_t c1 = 0; appearance::Transaction inflight{};
    uint8_t* raw1 = appearance::prepare_ch2(s, 8, 12, f12.data(), (uint32_t)f12.size(), 5, 2, inflight, c1);
    check("in-flight edited copy holds the recipient", raw1 != nullptr && s.peers[8].hasPendingAppearance);
    auto f13 = ch2(13, { entry(40, 50.0) });
    uint32_t c2 = 0; appearance::Transaction native{};
    uint8_t* raw2 = appearance::prepare_ch2(s, 8, 13, f13.data(), (uint32_t)f13.size(), 5, 3, native, c2);
    check("second send cannot intervene and goes out native", raw2 == nullptr && native.valid);
    if (nativeCommitFirst) { appearance::commit(s, native, true); appearance::commit(s, inflight, true); }
    else { appearance::commit(s, inflight, true); appearance::commit(s, native, true); }
    if (raw1) std::free(raw1);
    auto f14 = ch2(14, { entry(40, 50.0) });
    uint32_t c3 = 0; appearance::Transaction next{};
    uint8_t* raw3 = appearance::prepare_ch2(s, 8, 14, f14.data(), (uint32_t)f14.size(), 5, 4, next, c3);
    const int snapFlag = raw3 ? flag_of(std::vector<uint8_t>(raw3, raw3 + c3), 40) : -1;
    check(nativeCommitFirst ? "native-first commit order: next output is snapped (flag=1)"
                            : "in-flight-first commit order: next output is snapped (flag=1)", snapFlag == 1);
    appearance::commit(s, next, true); if (raw3) std::free(raw3);
    auto f15 = ch2(15, { entry(40, 50.0) });
    uint32_t c4 = 0; appearance::Transaction after{};
    uint8_t* raw4 = appearance::prepare_ch2(s, 8, 15, f15.data(), (uint32_t)f15.size(), 5, 5, after, c4);
    check("the snap is consumed once it is committed", raw4 != nullptr && flag_of(std::vector<uint8_t>(raw4, raw4 + c4), 40) == 0);
    if (raw4) std::free(raw4);
}

void layout_change_forces_snap() {
    appearance::State s; appearance::set_world(s, 10, true, 1);
    SwAppearance r = world_rule(40, 3000, 100); appearance::set_rule(s, 1, "fm", &r);
    send_ch2(s, 8, 11, ch2(11, { entry(40, 50.0) }), 1);
    auto steady = send_ch2(s, 8, 12, ch2(12, { entry(40, 50.0) }), 2);
    check("layout case: same layout continues with flag=0", !steady.empty() && flag_of(steady, 40) == 0);
    auto changed = send_ch2(s, 8, 13, ch2(13, { entry(40, 50.0, 0, 0, 2, 1) }), 3);
    check("F's body layout changed: the output snaps (flag=1)", !changed.empty() && flag_of(changed, 40) == 1);
    auto after = send_ch2(s, 8, 14, ch2(14, { entry(40, 50.0, 0, 0, 2, 1) }), 4);
    check("after the layout snap, the new layout continues with flag=0", !after.empty() && flag_of(after, 40) == 0);
}

// A far-away F (a FakeMissile fake ~20 km away) gets native entries rarely, and partial walks cancel its idle hold.
// FOLLOW places F from T alone, so F's stale pose must not stop the rule while T is fresh.
void follow_with_stale_far_follower() {
    auto run = [](bool removeF) {
        appearance::State s; appearance::set_world(s, 10, true, 1);
        send_ch2(s, 5, 10, ch2(10, { entry(20, 8.0, 5.0, 37.0, 1, 0, 17347, 1) }), 1);   // F once, idle X, far away
        SwAppearance r = follow_rule(20, 21, 3000); r.world_offset_m[1] = -10;
        if (appearance::set_rule(s, 1, "fm", &r) != SWPLUGIN_OK) return std::make_tuple(false, true, false);
        appearance::note_partial(s, 5);
        if (removeF) appearance::remove_peer_vehicle(s, 5, 20);
        send_ch2(s, 5, 799, ch2(799, { entry(21, 18800.0, 1.5, -6000.0) }), 2);          // T fresh, F not in the frame
        appearance::set_world(s, 800, true, 1);
        uint32_t nc = 0; appearance::Transaction tx{};
        uint8_t* raw = appearance::prepare_type8(s, 5, 800, type8(800).data(), 20, -1, 5, 4096, 4096, 60, 3, tx, nc);
        std::vector<uint8_t> out; if (raw) { out.assign(raw, raw + nc); std::free(raw); }
        if (tx.valid) appearance::commit(s, tx, true);
        std::vector<rec::Entry18> es; double p[3]{}; float q[4]{};
        const rec::Entry18* e = message_walk(out, 20, es) ? find_entry(es, 20) : nullptr;
        bool placed = e && out.size() > 8 && pose_at(std::vector<uint8_t>(out.begin() + 8, out.end()), *e, p, q) &&
            p[0] == 18800.0 && p[1] == 1.5 - 10 && p[2] == -6000.0 && e->flag == 1 && e->gap == 5;
        const bool applied = s.peers[5].pairs.count(20) && s.peers[5].pairs[20].applied;
        // End the rule (CLEAR) and look for the restore: F back at its last native pose, snapped, within a few frames.
        bool restored = false;
        if (placed) {
            SwAppearance c{}; c.size = sizeof c; c.vehicle_id = 20; c.mode = SWPLUGIN_VIEW_CLEAR;
            appearance::set_rule(s, 1, "fm", &c);
            for (uint32_t t = 801; t <= 810 && !restored; ++t) {
                appearance::set_world(s, t, true, 1);
                uint32_t n2 = 0; appearance::Transaction t2{};
                uint8_t* r2 = appearance::prepare_type8(s, 5, t, type8(t).data(), 20, -1, 5, 4096, 4096, 60, 10 + t, t2, n2);
                std::vector<uint8_t> o2; if (r2) { o2.assign(r2, r2 + n2); std::free(r2); }
                if (t2.valid) appearance::commit(s, t2, true);
                std::vector<rec::Entry18> e2; double p2[3]{}; float q2[4]{};
                const rec::Entry18* f = message_walk(o2, 20, e2) ? find_entry(e2, 20) : nullptr;
                restored = f && pose_at(std::vector<uint8_t>(o2.begin() + 8, o2.end()), *f, p2, q2) &&
                    p2[0] == 8.0 && p2[1] == 5.0 && p2[2] == 37.0 && f->flag == 1;
            }
            restored = restored && !(s.peers[5].pairs.count(20) && s.peers[5].pairs[20].applied);
        }
        return std::make_tuple(placed, applied, restored);
    };
    auto kept = run(false);
    check("stale far F (790 ticks, partial walk since): FOLLOW still places it under T with snap", std::get<0>(kept) && std::get<1>(kept));
    check("stale far F placed by FOLLOW: CLEAR snaps it back to its last native pose", std::get<2>(kept));
    auto gone = run(true);
    check("guard: F removed for the recipient (0x2C) is not placed", !std::get<0>(gone) && !std::get<1>(gone));
}

// The relay must not send a fake's real pose: with a rule on F, F is neither appended to the type-8 frame nor rewritten
// on ch2, while a vehicle without a rule still is. Without the rule F is appended (the setup really makes F due).
void relay_leaves_appearance_vehicles() {
    auto run = [](bool ruled, bool& fAppended, bool& otherAppended, bool& fRewritten, bool& fActive) {
        relay18::State st; relay18::Params p; p.enabled = true; const uint64_t sid = 9;
        if (ruled) { st.appearances.rules[50] = appearance::Rule{}; st.appearances.rules[50].ownerSlot = 1; }
        // F = 50 and V = 51 move, the server sends them to this recipient every 720 ticks (far)
        for (uint32_t t : { 100u, 105u }) {
            auto f = ch2(t, { entry(50, (double)t, 0, 0, 1, 0, 720), entry(51, (double)t, 5, 0, 1, 0, 720) });
            auto es = walk_entries(f); uint32_t oc = 0;
            uint8_t* c = relay18::on_ch2(st, p, sid, f.data(), (uint32_t)f.size(), es.data(), (int)es.size(), oc);
            if (c) std::free(c);
        }
        auto t8 = type8(140); std::vector<relay18::Added> log; uint32_t nc = 0;
        uint8_t* c = relay18::apply_type8(st, p, sid, 140, t8.data(), (uint32_t)t8.size(), nc, &log);
        if (c) { relay18::sent(st, sid, 140, 0); std::free(c); }
        fAppended = otherAppended = false;
        for (const auto& a : log) { if (a.vid == 50) fAppended = true; if (a.vid == 51) otherAppended = true; }
        // the next native entry of F: a running pair would have its X rewritten to gap
        auto f = ch2(150, { entry(50, 150.0, 0, 0, 1, 0, 720), entry(51, 150.0, 5, 0, 1, 0, 720) });
        auto es = walk_entries(f); uint32_t oc = 0;
        uint8_t* e = relay18::on_ch2(st, p, sid, f.data(), (uint32_t)f.size(), es.data(), (int)es.size(), oc);
        fRewritten = false;
        if (e) { const rec::Entry18* fe = find_entry(es, 50); fRewritten = fe && std::memcmp(e + 8 + fe->off + 5, f.data() + 8 + fe->off + 5, 2) != 0; std::free(e); }
        fActive = st.peers[sid].pairs[50].active;
    };
    bool fa, oa, fr, fact;
    run(false, fa, oa, fr, fact);
    check("relay appends a far moving vehicle without a rule (setup)", fa && oa && fr && fact);
    run(true, fa, oa, fr, fact);
    check("relay appends no real pose of a vehicle with an appearance rule", !fa && oa);
    check("relay leaves the native entries of a ruled vehicle as they are", !fr && !fact);
    // A rule that comes and goes during a run: the run is left as it was, so its stop snap is still owed afterwards.
    {
        relay18::State st; relay18::Params p; p.enabled = true; const uint64_t sid = 9;
        auto feed = [&](uint32_t t) {
            auto f = ch2(t, { entry(50, (double)t, 0, 0, 1, 0, 720) });
            auto es = walk_entries(f); uint32_t oc = 0;
            uint8_t* c = relay18::on_ch2(st, p, sid, f.data(), (uint32_t)f.size(), es.data(), (int)es.size(), oc);
            bool rewritten = c != nullptr; if (c) std::free(c); return rewritten;
        };
        auto t8 = [&](uint32_t t) {
            auto f = type8(t); std::vector<relay18::Added> log; uint32_t nc = 0;
            uint8_t* c = relay18::apply_type8(st, p, sid, t, f.data(), (uint32_t)f.size(), nc, &log);
            if (c) { relay18::sent(st, sid, t, 0); std::free(c); }
            return !log.empty();
        };
        feed(100); feed(105); const bool started = t8(140) && st.peers[sid].pairs[50].active;
        st.appearances.rules[50] = appearance::Rule{}; st.appearances.rules[50].ownerSlot = 1;
        const bool quiet = !t8(170) && !feed(175) && st.peers[sid].pairs[50].active;
        st.appearances.rules.erase(50);
        p.enabled = false;   // the relay stops: the run still ends with its stop snap on F's next native entry
        uint64_t stops = st.cnt.pairsStopped; feed(800);
        check("a rule during a run leaves the run, which still ends with its own stop", started && quiet &&
              st.cnt.pairsStopped == stops + 1 && !st.peers[sid].pairs[50].active);
    }
}

int main() {
    rule_validation(); ch2_rewrite_and_order(); follow_same_frame(); type8_append_and_merge(); lifecycle_and_limits();
    lost_target_releases_once(); held_idle_pose_outlives_746_ticks(); follow_with_stale_far_follower(); rejoin_discards_old_session_commit();
    concurrent_overwrite_forces_snap(true); concurrent_overwrite_forces_snap(false);
    layout_change_forces_snap(); relay_leaves_appearance_vehicles();
    if (failures) { std::printf("RESULT: FAIL (%d checks)\n", failures); return 2; }
    std::puts("RESULT: ok"); return 0;
}
