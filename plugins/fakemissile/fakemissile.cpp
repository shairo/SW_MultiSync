// FakeMissile policy plug-in. WebMap owns addon parsing; this DLL owns precedence and expiry.
#include <windows.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <memory>
#include <map>
#include <string>
#include <vector>
#include "../../src/pluginapi/swplugin.h"
#include "../webmap/fake_orders_api.h"

namespace {
const char* kId = "fakemissile";
const SwText kProvider = { sizeof(SwText), 6, "webmap" };
const SwText kInterface = { sizeof(SwText), 11, "fake_orders" };
const SwVersion kInterfaceVersion = { sizeof(SwVersion), 1, 0, 0 };

struct Order { uint32_t kind = 0, vehicle = 0, target = 0; };
struct SnapshotCopy {
    WmFakeOrdersSnapshotV1 snapshot{};
    std::vector<Order> orders;
    uint64_t afterSerial = UINT64_MAX;
    bool valid = false;
};
struct Context {
    const SwHostApi* host = nullptr;
    std::vector<Order> orders;
    std::vector<uint32_t> owned;
    uint64_t serial = UINT64_MAX;
    uint64_t generation = 0;
    uint32_t receivedTick = 0;
    uint32_t enabled = 1, staleTicks = 300;
    double trailM = 5, parkDepthM = 300, standbyDepthM = 500;
    uint32_t retryTick = 0;
    uint32_t errors = 0, selectedAlias = 0, selectedPark = 0, selectedStandby = 0;
    uint32_t lastTick = 0;
    bool received = false, dirty = true, expired = false, providerReady = true, configReady = false;
};

SwText text(const char* s) { return SwText{ sizeof(SwText), (uint32_t)std::strlen(s), s }; }
void log_interface_failure(const SwHostApi* host, SwResult result) {
    if (!host || !host->log) return;
    const char* message = result == SWPLUGIN_E_NOT_FOUND ?
        "FakeMissile: 必須表 webmap.fake_orders v1.0.0 が見つかりません。WebMap 1.1.0 以降を配置してください。" :
        "FakeMissile: 必須表 webmap.fake_orders v1.0.0 の版または ABI サイズが一致しません。";
    SwText value = text(message); host->log(host->host_context, SWPLUGIN_LOG_ERROR, &value);
}
void write_row(const SwHostApi* h, SwWriteSink* sink, const char* key, const char* value) {
    SwText k = text(key), v = text(value); h->write_row(h->host_context, sink, &k, &v);
}
SwResult register_cfg(const SwHostApi* h, const char* key, uint32_t type, double def,
                      double min, double max, const char* label, const char* help) {
    SwConfigDef d{}; d.size = sizeof d; d.type = type; d.flags = SWPLUGIN_CFG_SHOW;
    d.key = text(key); d.label = text(label); d.help = text(help);
    d.default_value = def; d.min_value = min; d.max_value = max;
    return h->register_config(h->host_context, &d);
}
bool get_config(const SwHostApi* h, const char* key, double& value) {
    SwText k = text(key); return h->get_config(h->host_context, &k, &value) == SWPLUGIN_OK && std::isfinite(value);
}

SwResult verify_interface(void*, const SwInterfaceView* view) {
    if (!view || view->size < sizeof(SwInterfaceView) || view->table_bytes < sizeof(WmFakeOrdersApiV1) || !view->table)
        return SWPLUGIN_E_ABI;
    const WmFakeOrdersApiV1* api = static_cast<const WmFakeOrdersApiV1*>(view->table);
    if (api->size < sizeof(WmFakeOrdersApiV1) || api->reserved != 0 || !api->read) return SWPLUGIN_E_ABI;
    return SWPLUGIN_OK;
}

SwResult collect_orders(void* user, const SwInterfaceView* view) {
    SnapshotCopy& copy = *static_cast<SnapshotCopy*>(user);
    if (!view || view->size < sizeof(SwInterfaceView) || view->table_bytes < sizeof(WmFakeOrdersApiV1) || !view->table)
        return SWPLUGIN_E_ABI;
    const WmFakeOrdersApiV1* api = static_cast<const WmFakeOrdersApiV1*>(view->table);
    if (api->size < sizeof(WmFakeOrdersApiV1) || api->reserved != 0 || !api->read) return SWPLUGIN_E_ABI;
    WmFakeOrdersSnapshotV1 out{}; out.size = sizeof out;
    WmFakeOrderV1 orders[WM_FAKE_MAX_ORDERS]{};
    SwResult rc = api->read(view->provider_context, copy.afterSerial, &out, orders, WM_FAKE_MAX_ORDERS);
    if (rc != SWPLUGIN_OK) return rc;
    if (out.size < sizeof out || out.reserved || out.count > WM_FAKE_MAX_ORDERS ||
        out.received_tick_known > 1 || out.k_known > 1) return SWPLUGIN_E_ABI;
    copy.snapshot = out; copy.orders.clear();
    if (out.serial == copy.afterSerial) { copy.valid = true; return SWPLUGIN_OK; }
    copy.orders.reserve(out.count);
    for (uint32_t i = 0; i < out.count; ++i) {
        if (orders[i].size < sizeof(WmFakeOrderV1) || orders[i].vehicle_id == 0 || orders[i].vehicle_id == UINT32_MAX ||
            (orders[i].kind != WM_FAKE_ALIAS && orders[i].kind != WM_FAKE_PARK && orders[i].kind != WM_FAKE_STANDBY) ||
            (orders[i].kind == WM_FAKE_STANDBY ? orders[i].target_id != 0 :
                (orders[i].target_id == 0 || orders[i].target_id == UINT32_MAX ||
                 (orders[i].kind == WM_FAKE_ALIAS && orders[i].vehicle_id == orders[i].target_id))))
            return SWPLUGIN_E_ABI;
        copy.orders.push_back(Order{ orders[i].kind, orders[i].vehicle_id, orders[i].target_id });
    }
    copy.valid = true; return SWPLUGIN_OK;
}

SwResult with_orders(Context& c, SwInterfaceVisit visitor, void* user) {
    return c.host->with_interface(c.host->host_context, &kProvider, &kInterface,
        &kInterfaceVersion, sizeof(WmFakeOrdersApiV1), visitor, user);
}

SwAppearance make_rule(const Context& c, const Order& order, uint32_t expiry) {
    SwAppearance a{}; a.size = sizeof a; a.vehicle_id = order.vehicle; a.expires_tick = expiry;
    a.transform.size = sizeof(SwTransform); a.transform.q_xyzw[3] = 1.0f;
    if (order.kind == WM_FAKE_ALIAS) {
        a.mode = SWPLUGIN_VIEW_FOLLOW; a.target_id = order.target; a.trail_m = c.trailM;
    } else if (order.kind == WM_FAKE_PARK) {
        a.mode = SWPLUGIN_VIEW_FOLLOW; a.target_id = order.target; a.world_offset_m[1] = -c.parkDepthM;
    } else {
        a.mode = SWPLUGIN_VIEW_SELF_OFFSET; a.transform.position_m[1] = -c.standbyDepthM;
    }
    return a;
}
SwResult clear_one(Context& c, uint32_t id) {
    SwAppearance a{}; a.size = sizeof a; a.vehicle_id = id; a.mode = SWPLUGIN_VIEW_CLEAR;
    return c.host->set_appearance(c.host->host_context, &a);
}
void clear_owned(Context& c) {
    std::vector<uint32_t> remaining;
    for (uint32_t id : c.owned) {
        SwResult rc = clear_one(c, id);
        if (rc != SWPLUGIN_OK) { ++c.errors; remaining.push_back(id); }
    }
    c.owned = std::move(remaining); c.selectedAlias = c.selectedPark = c.selectedStandby = 0;
}
void update_config(Context& c) {
    double enabled, trail, park, standby, stale;
    if (!get_config(c.host, "enabled", enabled) || !get_config(c.host, "trailM", trail) ||
        !get_config(c.host, "parkDepthM", park) || !get_config(c.host, "standbyDepthM", standby) ||
        !get_config(c.host, "staleTicks", stale)) return;
    uint32_t old = c.enabled; c.enabled = enabled == 1 ? 1u : 0u;
    c.trailM = trail; c.parkDepthM = park; c.standbyDepthM = standby; c.staleTicks = (uint32_t)stale;
    c.configReady = true; c.dirty = true;
    if (old && !c.enabled) clear_owned(c);
}

void reconcile(Context& c, uint32_t tick, uint64_t generation, bool force) {
    if (!c.enabled) { if (!c.owned.empty()) clear_owned(c); c.dirty = false; return; }
    const int32_t age = c.received ? (int32_t)(tick - c.receivedTick) : INT32_MAX;
    const bool usable = c.providerReady && c.received && c.generation == generation &&
        c.orders.size() <= WM_FAKE_MAX_ORDERS && age >= 0 && age <= (int32_t)c.staleTicks;
    c.expired = c.received && !usable;
    std::map<uint32_t, Order> desired;
    if (usable) {
        for (const Order& order : c.orders) {
            auto it = desired.find(order.vehicle);
            if (it == desired.end() || order.kind < it->second.kind) desired[order.vehicle] = order;
        }
    }
    c.selectedAlias = c.selectedPark = c.selectedStandby = 0;
    for (const auto& q : desired) {
        if (q.second.kind == WM_FAKE_ALIAS) ++c.selectedAlias;
        else if (q.second.kind == WM_FAKE_PARK) ++c.selectedPark;
        else ++c.selectedStandby;
    }
    if (!force) return;
    // Remove stale or no-longer-selected owned rows before acquiring in F order.
    std::vector<uint32_t> remove;
    for (uint32_t id : c.owned) if (!desired.count(id)) remove.push_back(id);
    for (uint32_t id : remove) {
        if (clear_one(c, id) == SWPLUGIN_OK) c.owned.erase(std::remove(c.owned.begin(), c.owned.end(), id), c.owned.end());
        else ++c.errors;
    }
    const uint32_t expiry = usable ? c.receivedTick + c.staleTicks + 1 : 0;
    bool retry = false;
    for (const auto& q : desired) {
        Order order = q.second;
        SwAppearance a = make_rule(c, order, expiry);
        SwResult rc = c.host->set_appearance(c.host->host_context, &a);
        if (rc == SWPLUGIN_OK) {
            if (std::find(c.owned.begin(), c.owned.end(), order.vehicle) == c.owned.end()) c.owned.push_back(order.vehicle);
        } else {
            ++c.errors;
            if (rc == SWPLUGIN_E_CONFLICT || rc == SWPLUGIN_E_LIMIT) retry = true;
            if (std::find(c.owned.begin(), c.owned.end(), order.vehicle) != c.owned.end()) {
                if (clear_one(c, order.vehicle) == SWPLUGIN_OK)
                    c.owned.erase(std::remove(c.owned.begin(), c.owned.end(), order.vehicle), c.owned.end());
            }
        }
    }
    std::sort(c.owned.begin(), c.owned.end());
    c.retryTick = retry ? tick + 15 : 0; c.dirty = false;
}

void SWPLUGIN_CALL shutdown(void* p) {
    if (!p) return;
#if defined(FAKEMISSILE_TEST_TRACE_SHUTDOWN)
    std::FILE* trace = std::fopen("plugin_trace.txt", "ab");
    if (trace) { std::fputs("shutdown:fakemissile\n", trace); std::fclose(trace); }
#endif
    delete static_cast<Context*>(p);
}
void SWPLUGIN_CALL tick(void* p, const SwWorldTick* world) {
    if (!p || !world || world->size < sizeof(SwWorldTick)) return;
    Context& c = *static_cast<Context*>(p); c.lastTick = world->tick;
    if (!world->known) { if (!c.owned.empty()) clear_owned(c); c.dirty = true; return; }
    SnapshotCopy copy{}; copy.afterSerial = c.serial;
    SwResult rc = with_orders(c, collect_orders, &copy);
    if (rc != SWPLUGIN_OK || !copy.valid) {
        c.providerReady = false; c.orders.clear(); c.received = false; c.dirty = true;
        clear_owned(c); return;
    }
    c.providerReady = true;
    if (copy.snapshot.serial != c.serial) {
        c.serial = copy.snapshot.serial; c.orders = std::move(copy.orders);
        c.generation = copy.snapshot.world_generation; c.receivedTick = copy.snapshot.received_tick;
        c.received = copy.snapshot.received_tick_known != 0; c.dirty = true;
    }
    // Recheck generation and phase after the borrowed provider function has returned.
    SwWorldTick current{}; current.size = sizeof current;
    if (c.host->get_world_tick(c.host->host_context, &current) != SWPLUGIN_OK || !current.known ||
        current.generation != world->generation) {
        c.providerReady = false; c.orders.clear(); c.received = false; c.dirty = true; clear_owned(c); return;
    }
    const int32_t orderAge = (int32_t)(world->tick - c.receivedTick);
    const bool expiredNow = c.received && (c.generation != world->generation || orderAge < 0 ||
        orderAge > (int32_t)c.staleTicks);
    const bool expiredBefore = c.expired;
    if (expiredNow != expiredBefore) c.dirty = true;
    reconcile(c, world->tick, world->generation, c.dirty || expiredNow != expiredBefore ||
        (c.retryTick && (int32_t)(world->tick - c.retryTick) >= 0));
}
void SWPLUGIN_CALL config(void* p, const SwConfigChange* change) {
    if (!p || !change || change->size < sizeof(SwConfigChange)) return;
    update_config(*static_cast<Context*>(p));
}
void SWPLUGIN_CALL world_reset(void* p, const SwWorldReset* event) {
    if (!p) return;
    Context& c = *static_cast<Context*>(p); c.orders.clear(); c.owned.clear(); c.serial = UINT64_MAX;
    c.generation = event ? event->generation : 0; c.received = false; c.providerReady = true;
    c.expired = false; c.retryTick = 0; c.dirty = true;
}
void SWPLUGIN_CALL removed(void* p, const SwVehicleRemoved* event) {
    if (!p || !event || event->scope != SWPLUGIN_REMOVE_WORLD) return;
    Context& c = *static_cast<Context*>(p);
    c.orders.erase(std::remove_if(c.orders.begin(), c.orders.end(), [&](const Order& q) {
        return q.vehicle == event->vehicle_id || q.target == event->vehicle_id;
    }), c.orders.end());
    c.owned.erase(std::remove(c.owned.begin(), c.owned.end(), event->vehicle_id), c.owned.end());
    c.dirty = true;
}
void SWPLUGIN_CALL status(void* p, SwWriteSink* sink) {
    if (!p || !sink) return;
    Context& c = *static_cast<Context*>(p); char value[160];
    const char* state = !c.enabled ? "停止（設定で無効）" : !c.providerReady ? "WebMap の接続待ち" : !c.received ? "アドオンの命令待ち" :
        c.expired ? "命令の期限切れ" : c.owned.empty() ? "命令あり・補正する車両なし" : "補正中";
    write_row(c.host, sink, "state", state);
    std::snprintf(value, sizeof value, "追従 %u 件・船の下で待機 %u 件・自分の下で待機 %u 件",
        c.selectedAlias, c.selectedPark, c.selectedStandby);
    write_row(c.host, sink, "orders", value);
    std::snprintf(value, sizeof value, "%zu 台", c.owned.size()); write_row(c.host, sink, "applied", value);
    if (!c.received) std::snprintf(value, sizeof value, "未受信");
    else if (c.expired) std::snprintf(value, sizeof value, "期限切れ（世界 tick %u）", c.receivedTick);
    else std::snprintf(value, sizeof value, "%u tick 前（世界 tick %u）", c.lastTick - c.receivedTick, c.receivedTick);
    write_row(c.host, sink, "lastBatch", value);
    std::snprintf(value, sizeof value, "%u 回", c.errors); write_row(c.host, sink, "errors", value);
}

} // namespace

extern "C" SWPLUGIN_EXPORT SwResult SWPLUGIN_CALL swplugin_describe(SwPluginInfo* out) {
    if (!out || out->size < sizeof(SwPluginInfo)) return SWPLUGIN_E_INVALID;
    static const SwPluginDependency dependencies[] = {
        { sizeof(SwPluginDependency), 0, { sizeof(SwText), 6, "webmap" }, { sizeof(SwVersion), 1, 0, 0 } }
    };
    SwPluginInfo info{}; info.size = sizeof info;
    info.required_major = SWPLUGIN_ABI_MAJOR; info.required_minor = 1;
    info.required_capabilities = SWPLUGIN_CAP_APPEARANCE;
    info.version = SwVersion{ sizeof(SwVersion), 1, 0, 0 };
    info.id = text(kId); info.name = text("ミサイル噴煙補正");
    info.dependency_count = 1; info.dependencies = dependencies;
    *out = info; return SWPLUGIN_OK;
}

extern "C" SWPLUGIN_EXPORT SwResult SWPLUGIN_CALL swplugin_init(const SwHostApi* host, SwPluginApi* out) {
    if (!host || !out || host->size < sizeof(SwHostApi) || out->size < sizeof(SwPluginApi) ||
        host->abi_major != SWPLUGIN_ABI_MAJOR || host->abi_minor < 1 ||
        (host->capabilities & SWPLUGIN_CAP_APPEARANCE) == 0 || !host->set_appearance ||
        !host->with_interface || !host->get_config || !host->register_config || !host->register_status_row ||
        !host->get_world_tick || !host->write_row)
        return SWPLUGIN_E_ABI;
#if defined(FAKEMISSILE_TEST_INITFAIL)
    return SWPLUGIN_E_INTERNAL;
#endif
    try {
        std::unique_ptr<Context> context(new Context()); Context* c = context.get(); c->host = host;
        SwResult r = host->with_interface(host->host_context, &kProvider, &kInterface,
            &kInterfaceVersion, sizeof(WmFakeOrdersApiV1), verify_interface, nullptr);
        if (r != SWPLUGIN_OK) { log_interface_failure(host, r); return r; }
        const SwResult cfgs[] = {
            register_cfg(host, "enabled", SWPLUGIN_CFG_BOOL, 1, 0, 1, "有効", "アドオンの命令に従って、ミサイルの噴煙の位置を補正します。"),
            register_cfg(host, "trailM", SWPLUGIN_CFG_F64, 5, 0, 1000, "後ろへ引く距離", "追従先の進行方向と逆へ引く距離です。単位はメートルです。"),
            register_cfg(host, "parkDepthM", SWPLUGIN_CFG_F64, 300, 0, 10000, "船の下の待機深さ", "船の位置から真下へ離す距離です。"),
            register_cfg(host, "standbyDepthM", SWPLUGIN_CFG_F64, 500, 0, 10000, "自分の下の待機深さ", "元の位置から真下へ離す距離です。"),
            register_cfg(host, "staleTicks", SWPLUGIN_CFG_I32, 300, 1, 3600, "命令の有効期間", "最後の束を受け取ってから命令を使う期間です。単位は世界 tick です。")
        };
        for (SwResult q : cfgs) if (q != SWPLUGIN_OK) return q;
        const SwResult rows[] = {
            [&] { SwStatusRow row{}; row.size = sizeof row; row.key = text("state"); row.label = text("補正の状態"); return host->register_status_row(host->host_context, &row); }(),
            [&] { SwStatusRow row{}; row.size = sizeof row; row.key = text("orders"); row.label = text("アドオンからの命令"); return host->register_status_row(host->host_context, &row); }(),
            [&] { SwStatusRow row{}; row.size = sizeof row; row.key = text("applied"); row.label = text("補正中の車両"); return host->register_status_row(host->host_context, &row); }(),
            [&] { SwStatusRow row{}; row.size = sizeof row; row.key = text("lastBatch"); row.label = text("最後に命令を受け取った時刻"); return host->register_status_row(host->host_context, &row); }(),
            [&] { SwStatusRow row{}; row.size = sizeof row; row.key = text("errors"); row.label = text("補正の設定・解除に失敗した回数"); return host->register_status_row(host->host_context, &row); }()
        };
        for (SwResult q : rows) if (q != SWPLUGIN_OK) return q;
        SwPluginApi api{}; api.size = sizeof api; api.plugin_context = context.release();
        api.shutdown = shutdown; api.on_tick = tick; api.on_config = config; api.on_status = status;
        api.on_world_reset = world_reset; api.on_vehicle_removed = removed;
        *out = api; return SWPLUGIN_OK;
    } catch (...) { return SWPLUGIN_E_INTERNAL; }
}
