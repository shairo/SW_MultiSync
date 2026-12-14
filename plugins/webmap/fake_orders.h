// Strict addon.poses parser and immutable-by-copy WebMap -> FakeMissile interface.
#pragma once
#include <cstdint>
#include <cstring>
#include <vector>
#include <algorithm>
#include <set>
#include "fake_orders_api.h"
#include "../../src/common/json.h"

namespace webmap {

struct FakeOrder {
    uint32_t kind = 0, vehicle = 0, target = 0;
};
struct FakeOrdersState {
    std::vector<FakeOrder> orders;
    uint64_t serial = 0, generation = 0;
    uint32_t receivedTick = 0;
    int64_t kTicks = 0;
    uint64_t acceptedBatches = 0, invalidBatches = 0, despawns = 0;
    bool receivedTickKnown = false, kKnown = false;
};

inline void skip_ws(const char*& p) {
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') ++p;
}
inline bool parse_id(const char*& p, uint32_t& out) {
    skip_ws(p); if (*p < '0' || *p > '9') return false;
    const char* start = p; uint64_t v = 0;
    while (*p >= '0' && *p <= '9') {
        const uint32_t digit = (uint32_t)(*p - '0');
        if (v > (UINT32_MAX - 1ull - digit) / 10ull) return false;
        v = v * 10 + digit; ++p;
    }
    if (p - start > 1 && *start == '0') return false;
    skip_ws(p); out = (uint32_t)v; return out != 0;
}
inline bool parse_one_order(const char*& p, uint32_t kind, FakeOrder& out) {
    skip_ws(p);
    if (kind == WM_FAKE_STANDBY) {
        out.kind = kind; out.target = 0; return parse_id(p, out.vehicle);
    }
    if (*p++ != '[') return false;
    out.kind = kind;
    if (!parse_id(p, out.vehicle)) return false;
    skip_ws(p); if (*p++ != ',') return false;
    if (!parse_id(p, out.target)) return false;
    skip_ws(p); if (*p++ != ']') return false;
    return kind != WM_FAKE_ALIAS || out.vehicle != out.target;
}
inline bool parse_order_list(const char* p, uint32_t kind, std::vector<FakeOrder>& out) {
    if (!p) return true; // omitted means an empty list
    skip_ws(p); if (*p++ != '[') return false;
    size_t itemCount = 0;
    skip_ws(p); if (*p == ']') { ++p; skip_ws(p); return *p == ',' || *p == '}' || *p == 0; }
    for (;;) {
        FakeOrder order{};
        if (!parse_one_order(p, kind, order)) return false;
        if (++itemCount > 128) return false;
        auto old = std::find_if(out.begin(), out.end(), [&](const FakeOrder& q) {
            return q.kind == kind && q.vehicle == order.vehicle;
        });
        if (old != out.end()) {
            if (old->target != order.target) return false;
        } else out.push_back(order);
        skip_ws(p);
        if (*p == ']') { ++p; skip_ws(p); return *p == ',' || *p == '}' || *p == 0; }
        if (*p++ != ',') return false;
        skip_ws(p); if (*p == ']') return false;
    }
}
inline void sort_orders(std::vector<FakeOrder>& orders) {
    std::sort(orders.begin(), orders.end(), [](const FakeOrder& a, const FakeOrder& b) {
        if (a.vehicle != b.vehicle) return a.vehicle < b.vehicle;
        if (a.kind != b.kind) return a.kind < b.kind;
        return a.target < b.target;
    });
}
inline bool replace_fake_orders(FakeOrdersState& s, const char* line, uint32_t tick,
                                bool tickKnown, uint64_t generation, bool kKnown, int64_t k) {
    std::vector<FakeOrder> next;
    const bool valid = parse_order_list(json::find_value(line, "al"), WM_FAKE_ALIAS, next) &&
        parse_order_list(json::find_value(line, "fk"), WM_FAKE_STANDBY, next) &&
        parse_order_list(json::find_value(line, "pk"), WM_FAKE_PARK, next);
    std::set<uint32_t> vehicles;
    for (const FakeOrder& q : next) vehicles.insert(q.vehicle);
    if (!valid || next.size() > WM_FAKE_MAX_ORDERS || vehicles.size() > 128) {
        next.clear(); ++s.invalidBatches;
    }
    std::sort(next.begin(), next.end(), [](const FakeOrder& a, const FakeOrder& b) {
        if (a.vehicle != b.vehicle) return a.vehicle < b.vehicle;
        if (a.kind != b.kind) return a.kind < b.kind;
        return a.target < b.target;
    });
    // A batch cannot establish a world-tick-based expiry until the host has seen a tick.
    if (!tickKnown) next.clear();
    s.orders = std::move(next); s.generation = generation;
    s.receivedTick = tickKnown ? tick : 0; s.receivedTickKnown = tickKnown;
    s.kKnown = kKnown; s.kTicks = kKnown ? k : 0;
    ++s.acceptedBatches; ++s.serial; if (s.serial == 0) ++s.serial;
    return valid;
}
inline void reset_fake_orders(FakeOrdersState& s, uint64_t generation) {
    s.orders.clear(); s.generation = generation; s.receivedTick = 0; s.receivedTickKnown = false;
    s.kKnown = false; s.kTicks = 0; ++s.serial; if (s.serial == 0) ++s.serial;
}
inline void remove_fake_vehicle(FakeOrdersState& s, uint32_t vehicle) {
    size_t before = s.orders.size();
    s.orders.erase(std::remove_if(s.orders.begin(), s.orders.end(), [&](const FakeOrder& q) {
        return q.vehicle == vehicle || q.target == vehicle;
    }), s.orders.end());
    if (before != s.orders.size()) {
        s.despawns += before - s.orders.size(); ++s.serial; if (s.serial == 0) ++s.serial;
    }
}

inline SwResult SWPLUGIN_CALL read_fake_orders(void* context, uint64_t afterSerial,
        WmFakeOrdersSnapshotV1* out, WmFakeOrderV1* orders, uint32_t capacity) {
    if (!context || !out || out->size < sizeof(WmFakeOrdersSnapshotV1)) return SWPLUGIN_E_INVALID;
    FakeOrdersState& s = *static_cast<FakeOrdersState*>(context);
    WmFakeOrdersSnapshotV1 result{}; result.size = sizeof result;
    result.count = (uint32_t)s.orders.size(); result.serial = s.serial; result.world_generation = s.generation;
    result.received_tick = s.receivedTick; result.received_tick_known = s.receivedTickKnown ? 1u : 0u;
    result.k_known = s.kKnown ? 1u : 0u; result.k_ticks = s.kTicks;
    *out = result;
    if (afterSerial == s.serial) return SWPLUGIN_OK;
    if (capacity < s.orders.size()) return SWPLUGIN_E_LIMIT;
    if (!s.orders.empty() && !orders) return SWPLUGIN_E_INVALID;
    for (size_t i = 0; i < s.orders.size(); ++i) {
        const FakeOrder& q = s.orders[i];
        orders[i] = WmFakeOrderV1{ sizeof(WmFakeOrderV1), q.kind, q.vehicle, q.target };
    }
    return SWPLUGIN_OK;
}

} // namespace webmap
