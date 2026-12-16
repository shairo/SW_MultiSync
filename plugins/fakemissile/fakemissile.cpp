// FakeMissile policy plug-in. WebMap owns addon parsing; this DLL owns precedence and expiry.
#define NOMINMAX
#include <windows.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <memory>
#include <map>
#include <set>
#include <string>
#include <vector>
#include "../../src/pluginapi/swplugin.h"
#include "../webmap/fake_orders_api.h"

#include "fakemissile_gui_logic.h"

namespace {
using namespace fakemissile;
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
    struct Owned { uint32_t target, expiry; uint64_t generation; };
    std::map<uint32_t, Owned> owned;
    SwWorldTick world{};
    enum Provider { waiting, ready, error } provider = waiting;
    bool applyFailed = false, retryScheduled = false;
    uint64_t serial = UINT64_MAX;
    uint64_t generation = 0;
    uint32_t receivedTick = 0;
    uint32_t enabled = 1, staleTicks = 300;
    double trailM = 5, parkDepthM = 300, parkUnderShip = 1;
    uint32_t retryTick = 0;
    uint64_t errors = 0;
    bool received = false, dirty = true, expired = false, configReady = false;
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
// The one table of FakeMissile's settings (fakemissile_settings.h): swplugin_config_table exports it and
// swplugin_init registers it, so the GUI-side table and the server registration cannot drift apart.
const std::vector<SwConfigDef>& config_table() {
    static const std::vector<SwConfigDef> items = [] {
        std::vector<SwConfigDef> out;
        for (const auto& s : settings) {
            SwConfigDef d{}; d.size = sizeof d; d.type = s.type; d.flags = SWPLUGIN_CFG_SHOW;
            d.key = text(s.key); d.label = text(s.label); d.help = text(s.help);
            d.default_value = s.initial; d.min_value = s.min; d.max_value = s.max;
            out.push_back(d);
        }
        return out;
    }();
    return items;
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
    std::set<uint32_t> vehicles;
    std::set<std::pair<uint32_t, uint32_t>> vehicleKinds;
    for (uint32_t i = 0; i < out.count; ++i) {
        if (orders[i].size < sizeof(WmFakeOrderV1) || orders[i].vehicle_id == 0 || orders[i].vehicle_id == UINT32_MAX ||
            (orders[i].kind != WM_FAKE_ALIAS && orders[i].kind != WM_FAKE_PARK && orders[i].kind != WM_FAKE_STANDBY) ||
            (orders[i].kind == WM_FAKE_STANDBY ? orders[i].target_id != 0 :
                (orders[i].target_id == 0 || orders[i].target_id == UINT32_MAX ||
                 (orders[i].kind == WM_FAKE_ALIAS && orders[i].vehicle_id == orders[i].target_id))))
            return SWPLUGIN_E_ABI;
        vehicles.insert(orders[i].vehicle_id);
        if (vehicles.size() > 128 || !vehicleKinds.emplace(orders[i].vehicle_id, orders[i].kind).second)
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
        a.mode = SWPLUGIN_VIEW_SELF_OFFSET; a.transform.position_m[1] = -c.parkDepthM;
    }
    return a;
}
SwResult clear_one(Context& c, uint32_t id) {
    SwAppearance a{}; a.size = sizeof a; a.vehicle_id = id; a.mode = SWPLUGIN_VIEW_CLEAR;
    return c.host->set_appearance(c.host->host_context, &a);
}

struct Attempts {
    Context& c;
    bool tried = false, failed = false;
    bool settled = false;   // nothing is wanted and nothing is held: an old failure no longer applies
    SwResult record(SwResult result) {
        tried = true;
        if (result != SWPLUGIN_OK) {
            failed = true;
            if (c.errors != UINT64_MAX) ++c.errors;
        }
        return result;
    }
    ~Attempts() {
        if (settled) c.applyFailed = false;
        else if (tried) c.applyFailed = failed;
    }
};
void clear_owned(Context& c) {
    Attempts attempts{c};
    for (auto it = c.owned.begin(); it != c.owned.end();) {
        if (attempts.record(clear_one(c, it->first)) == SWPLUGIN_OK) it = c.owned.erase(it);
        else ++it;
    }
    attempts.settled = c.owned.empty();
}
void update_config(Context& c) {
    double values[settingCount];
    for (unsigned i = 0; i < settingCount; ++i)
        if (!get_config(c.host, settings[i].key, values[i])) return;
    const bool wasEnabled = c.enabled != 0;
    c.enabled = values[enabled] == 1;
    c.trailM = values[trail]; c.parkDepthM = values[depth];
    c.parkUnderShip = values[underShip]; c.staleTicks = (uint32_t)values[stale];
    c.configReady = true; c.dirty = true;
    if (wasEnabled && !c.enabled) clear_owned(c);
}
int32_t order_age(const Context& c) {
    if (!c.world.known || !c.received || c.world.generation != c.generation) return -1;
    return (int32_t)(c.world.tick - c.receivedTick);
}
bool usable(const Context& c) {
    const int32_t age = order_age(c);
    return c.provider == Context::ready && age >= 0 && age <= (int32_t)c.staleTicks;
}
std::map<uint32_t, Order> select_orders(const Context& c) {
    std::map<uint32_t, Order> desired;
    if (!usable(c)) return desired;
    for (const Order& order : c.orders) {
        if (!c.parkUnderShip && order.kind == WM_FAKE_PARK) continue;
        auto it = desired.find(order.vehicle);
        if (it == desired.end() || order.kind < it->second.kind) desired[order.vehicle] = order;
    }
    return desired;
}
void reconcile(Context& c) {
    if (!c.enabled) { clear_owned(c); c.dirty = false; return; }
    const auto desired = select_orders(c);
    Attempts attempts{c};
    bool retry = false;
    for (auto it = c.owned.begin(); it != c.owned.end();) {
        if (desired.count(it->first)) { ++it; continue; }
        if (attempts.record(clear_one(c, it->first)) == SWPLUGIN_OK) it = c.owned.erase(it);
        else { ++it; retry = true; }
    }
    const uint32_t expiry = c.receivedTick + c.staleTicks + 1;
    for (const auto& entry : desired) {
        const Order& order = entry.second;
        const SwAppearance rule = make_rule(c, order, expiry);
        const auto rc = attempts.record(c.host->set_appearance(c.host->host_context, &rule));
        if (rc == SWPLUGIN_OK) {
            c.owned[order.vehicle] = {order.target, expiry, c.world.generation};
            continue;
        }
        retry |= rc == SWPLUGIN_E_CONFLICT || rc == SWPLUGIN_E_LIMIT;
        if (c.owned.count(order.vehicle)) {
            if (attempts.record(clear_one(c, order.vehicle)) == SWPLUGIN_OK) c.owned.erase(order.vehicle);
            else retry = true;
        }
    }
    attempts.settled = desired.empty() && c.owned.empty();
    c.retryTick = c.world.tick + 15;
    c.retryScheduled = retry;
    c.dirty = false;
}
void discard_orders(Context& c, Context::Provider provider) {
    c.provider = provider;
    c.serial = UINT64_MAX;
    c.orders.clear();
    c.received = false;
    c.dirty = true;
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

    Context& c = *static_cast<Context*>(p);
    c.world = *world;
    if (!world->known) { discard_orders(c, Context::waiting); clear_owned(c); return; }
    for (auto it = c.owned.begin(); it != c.owned.end();) {
        if (it->second.generation != world->generation || (int32_t)(world->tick - it->second.expiry) >= 0)
            it = c.owned.erase(it);
        else ++it;
    }
    SnapshotCopy copy{}; copy.afterSerial = c.serial;
    const SwResult rc = with_orders(c, collect_orders, &copy);
    SwWorldTick current{}; current.size = sizeof current;
    if (c.host->get_world_tick(c.host->host_context, &current) != SWPLUGIN_OK || !current.known ||
        current.generation != world->generation) {
        c.world.known = 0;
        discard_orders(c, Context::waiting); clear_owned(c); return;
    }
    if (rc != SWPLUGIN_OK || !copy.valid) {
        discard_orders(c, Context::error); clear_owned(c); return;
    }
    c.provider = Context::ready;
    if (copy.snapshot.serial != c.serial) {
        c.serial = copy.snapshot.serial; c.orders = std::move(copy.orders);
        c.generation = copy.snapshot.world_generation; c.receivedTick = copy.snapshot.received_tick;
        c.received = copy.snapshot.received_tick_known != 0; c.dirty = true;
    }
    const bool expiredNow = c.received && !usable(c);
    if (c.dirty || expiredNow != c.expired || (!c.enabled && !c.owned.empty()) ||
        (c.retryScheduled && (int32_t)(world->tick - c.retryTick) >= 0)) reconcile(c);
    c.expired = expiredNow;
}
void SWPLUGIN_CALL config(void* p, const SwConfigChange* change) {
    if (!p || !change || change->size < sizeof(SwConfigChange)) return;
    update_config(*static_cast<Context*>(p));
}
void SWPLUGIN_CALL world_reset(void* p, const SwWorldReset* event) {
    if (!p) return;

    Context& c = *static_cast<Context*>(p);
    discard_orders(c, Context::waiting);
    c.owned.clear();
    c.world = {};
    c.world.generation = event ? event->generation : 0;
    c.expired = c.retryScheduled = c.applyFailed = false;
}
void SWPLUGIN_CALL removed(void* p, const SwVehicleRemoved* event) {
    if (!p || !event || event->size < sizeof(SwVehicleRemoved) || event->scope != SWPLUGIN_REMOVE_WORLD) return;
    Context& c = *static_cast<Context*>(p);
    c.orders.erase(std::remove_if(c.orders.begin(), c.orders.end(), [&](const Order& q) {
        return q.vehicle == event->vehicle_id || q.target == event->vehicle_id;
    }), c.orders.end());
    for (auto it = c.owned.begin(); it != c.owned.end();) {
        if (it->first == event->vehicle_id || it->second.target == event->vehicle_id) it = c.owned.erase(it);
        else ++it;
    }
    c.dirty = true;
}
void SWPLUGIN_CALL status(void* p, SwWriteSink* sink) {
    if (!p || !sink) return;
    const Context& c = *static_cast<Context*>(p);
    const auto field = [&](const char* key, uint32_t type, uint64_t n, const char* string = "") {
        SwValue value{}; value.size = sizeof value; value.type = type;
        value.u64 = n; value.i64 = type == SWPLUGIN_VALUE_BOOL ? (int64_t)n : 0;
        value.text = text(string);
        SwText name = text(key);
        c.host->write_field(c.host->host_context, sink, &name, &value);
    };
    const bool active = usable(c);
    const char* provider = c.provider == Context::ready ? "ready" : c.provider == Context::error ? "error" : "waiting";
    const char* order = active ? "current" : c.provider == Context::ready && c.received ? "expired" : "waiting";
    uint64_t counts[3]{};
    for (const auto& item : select_orders(c)) ++counts[item.second.kind - 1];
    const auto age = order_age(c);
    field("providerState", SWPLUGIN_VALUE_TEXT, 0, provider);
    field("orderState", SWPLUGIN_VALUE_TEXT, 0, order);
    if (age >= 0) field("lastOrderAgeTicks", SWPLUGIN_VALUE_U64, age);
    field("followOrders", SWPLUGIN_VALUE_U64, counts[0]);
    field("parkOrders", SWPLUGIN_VALUE_U64, counts[1]);
    field("standbyOrders", SWPLUGIN_VALUE_U64, counts[2]);
    if (c.configReady) field("enabled", SWPLUGIN_VALUE_BOOL, c.enabled);
    field("appliedVehicles", SWPLUGIN_VALUE_U64, c.owned.size());
    field("applyFailed", SWPLUGIN_VALUE_BOOL, c.applyFailed);
    field("errors", SWPLUGIN_VALUE_U64, c.errors);

    using namespace fakemissile_gui;
    const auto state = c.applyFailed ? failed : c.configReady && !c.enabled ? stopped :
        !c.configReady || c.provider == Context::error ? unavailable :
        c.provider == Context::waiting ? connecting : !c.received ? waiting :
        !active ? expired : c.owned.empty() ? empty : applying;
    write_row(c.host, sink, "state", badges[state].label);
    write_row(c.host, sink, "orders", order_text({count_text(counts[0]), count_text(counts[1]), count_text(counts[2])}).c_str());
    write_row(c.host, sink, "applied", (count_text(c.owned.size()) + " 台").c_str());
    const std::string last = age >= 0 ? count_text(age) + " tick 前（世界 tick " + count_text(c.receivedTick) + "）" :
        !c.received && c.provider != Context::error ? "未受信" : dash;
    write_row(c.host, sink, "lastBatch", last.c_str());
    write_row(c.host, sink, "errors", (count_text(c.errors) + " 回").c_str());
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
    info.version = version;
    info.id = text(id); info.name = text("ミサイル噴煙補正");
    info.dependency_count = 1; info.dependencies = dependencies;
    *out = info; return SWPLUGIN_OK;
}

extern "C" SWPLUGIN_EXPORT SwResult SWPLUGIN_CALL swplugin_config_table(SwConfigTable* out) {
    if (!out || out->size < sizeof(SwConfigTable)) return SWPLUGIN_E_INVALID;
    SwConfigTable table{}; table.size = sizeof table;
    const std::vector<SwConfigDef>& items = config_table();
    table.count = (uint32_t)items.size(); table.items = items.data();
    table.id = text(id); table.version = version;
    *out = table; return SWPLUGIN_OK;
}

extern "C" SWPLUGIN_EXPORT SwResult SWPLUGIN_CALL swplugin_init(const SwHostApi* host, SwPluginApi* out) {
    if (!host || !out || host->size < sizeof(SwHostApi) || out->size < sizeof(SwPluginApi) ||
        host->abi_major != SWPLUGIN_ABI_MAJOR || host->abi_minor < 1 ||
        (host->capabilities & SWPLUGIN_CAP_APPEARANCE) == 0 || !host->set_appearance ||
        !host->with_interface || !host->get_config || !host->register_config || !host->register_status_row ||
        !host->get_world_tick || !host->write_row || !host->write_field)
        return SWPLUGIN_E_ABI;
#if defined(FAKEMISSILE_TEST_INITFAIL)
    return SWPLUGIN_E_INTERNAL;
#endif
    try {
        std::unique_ptr<Context> context(new Context()); Context* c = context.get(); c->host = host;
        SwResult r = host->with_interface(host->host_context, &kProvider, &kInterface,
            &kInterfaceVersion, sizeof(WmFakeOrdersApiV1), verify_interface, nullptr);
        if (r != SWPLUGIN_OK) { log_interface_failure(host, r); return r; }
        for (const SwConfigDef& def : config_table()) {
            r = host->register_config(host->host_context, &def);
            if (r != SWPLUGIN_OK) return r;
        }
        const SwResult rows[] = {
            [&] { SwStatusRow row{}; row.size = sizeof row; row.key = text("state"); row.label = text("補正の状態"); return host->register_status_row(host->host_context, &row); }(),
            [&] { SwStatusRow row{}; row.size = sizeof row; row.key = text("orders"); row.label = text("アドオンからの命令"); return host->register_status_row(host->host_context, &row); }(),
            [&] { SwStatusRow row{}; row.size = sizeof row; row.key = text("applied"); row.label = text("補正中の車両"); return host->register_status_row(host->host_context, &row); }(),
            [&] { SwStatusRow row{}; row.size = sizeof row; row.key = text("lastBatch"); row.label = text("最後の命令"); return host->register_status_row(host->host_context, &row); }(),
            [&] { SwStatusRow row{}; row.size = sizeof row; row.key = text("errors"); row.label = text("補正の設定・解除に失敗した回数"); return host->register_status_row(host->host_context, &row); }()
        };
        for (SwResult q : rows) if (q != SWPLUGIN_OK) return q;
        SwPluginApi api{}; api.size = sizeof api; api.plugin_context = context.release();
        api.shutdown = shutdown; api.on_tick = tick; api.on_config = config; api.on_status = status;
        api.on_world_reset = world_reset; api.on_vehicle_removed = removed;
        *out = api; return SWPLUGIN_OK;
    } catch (...) { return SWPLUGIN_E_INTERNAL; }
}

extern "C" SWPLUGIN_GUI_EXPORT SwResult SWPLUGIN_CALL swplugin_gui_init(SwPluginGuiApi* out) {
    return fakemissile_gui::init(out);
}
