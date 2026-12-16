// WebMap 連携プラグインの ABI 境界。
#include "webmap_version.h"
#include <windows.h>
#include <cstring>
#include <cstdio>
#include <memory>
#include <string>
#include "feed.h"
#include "webmap_gui.h"
#include "fake_orders.h"

namespace {
struct Context { const SwHostApi* host = nullptr; webmap::State state; webmap::FakeOrdersState fakeOrders; bool configInitialized = false; };
static const WmFakeOrdersApiV1 fakeOrdersApi{ sizeof(WmFakeOrdersApiV1), 0, webmap::read_fake_orders };

SwText text(const char* s) { return SwText{ sizeof(SwText), (uint32_t)std::strlen(s), s }; }
SwResult field(const SwHostApi* h, void* c, SwWriteSink* sink, const char* key, uint32_t type,
               int64_t i = 0, uint64_t u = 0, double d = 0, const char* str = nullptr) {
    SwValue v{}; v.size = sizeof v; v.type = type; v.i64 = i; v.u64 = u; v.f64 = d;
    if (str) v.text = text(str);
    SwText k = text(key); return h->write_field(c, sink, &k, &v);
}
SwConfigDef config_bool(const char* key, const char* label, const char* help, double value) {
    SwConfigDef d{}; d.size = sizeof d; d.type = SWPLUGIN_CFG_BOOL; d.flags = SWPLUGIN_CFG_SHOW;
    d.key = text(key); d.label = text(label); d.help = text(help);
    d.default_value = value; d.min_value = 0; d.max_value = 1;
    return d;
}
// The one table of WebMap's settings: swplugin_config_table exports it and swplugin_init registers it.
const SwConfigDef* config_items(uint32_t& count) {
    static const SwConfigDef items[] = {
        config_bool("addonMissile", "ミサイル", "ミサイルと判定された車両に外部の位置を使います。", 1),
        config_bool("addonDrone", "無人機", "座席があり、誰も乗っていない航空機に WebMap の位置を使います。", 1),
        config_bool("addonShip", "船", "船に外部の位置を使います。", 0),
        config_bool("addonTank", "戦車", "戦車に外部の位置を使います。現在は車体の姿勢が対象です。", 0),
        config_bool("addonSub", "潜水艦", "潜水艦に外部の位置を使います。", 0),
        config_bool("addonAir", "航空機", "WebMap の種類一覧で『航空機』に分類された車両に外部の位置を使います。", 0),
        config_bool("addonOther", "そのほか", "種類の一覧が届くまでは全車両を「そのほか」として扱います。MapViewer を使わない場合は有効にしてください。", 0)
    };
    count = (uint32_t)(sizeof items / sizeof items[0]);
    return items;
}
SwVersion plugin_version() { return SwVersion{ sizeof(SwVersion), WEBMAP_VERSION_MAJOR, WEBMAP_VERSION_MINOR, WEBMAP_VERSION_PATCH }; }
SwResult status_row(const SwHostApi* h, const char* key, const char* label) {
    SwStatusRow r{}; r.size = sizeof r; r.key = text(key); r.label = text(label);
    return h->register_status_row(h->host_context, &r);
}
bool get_bool(const SwHostApi* h, const char* key, bool& value) {
    double v = 0; SwText k = text(key);
    if (h->get_config(h->host_context, &k, &v) != SWPLUGIN_OK || (v != 0 && v != 1)) return false;
    value = v != 0; return true;
}
void write_row(const SwHostApi* h, SwWriteSink* sink, const char* key, const char* value) {
    SwText k = text(key), v = text(value); h->write_row(h->host_context, sink, &k, &v);
}

void SWPLUGIN_CALL shutdown(void* p) {
#if defined(WEBMAP_TEST_TRACE_SHUTDOWN)
    FILE* trace = std::fopen("plugin_trace.txt", "ab");
    if (trace) { std::fputs("shutdown:webmap\n", trace); std::fclose(trace); }
#endif
    delete static_cast<Context*>(p);
}
void SWPLUGIN_CALL game_pose(void* p, const SwGamePose* pose) {
    if (p && pose && pose->size >= sizeof(SwGamePose)) webmap::on_game_pose(static_cast<Context*>(p)->state, *pose);
}
void SWPLUGIN_CALL removed(void* p, const SwVehicleRemoved* event) {
    // 受け手だけで削除された車両の履歴は保持し、照合と信頼判定に従って自然に失効させる。
    if (p && event && event->scope == SWPLUGIN_REMOVE_WORLD)
        webmap::remove_fake_vehicle(static_cast<Context*>(p)->fakeOrders, event->vehicle_id);
}
void SWPLUGIN_CALL world_reset(void* p, const SwWorldReset* event) {
    if (p) {
        Context& c = *static_cast<Context*>(p);
        webmap::on_world_reset(c.state);
        webmap::reset_fake_orders(c.fakeOrders, event ? event->generation : 0);
    }
}
void SWPLUGIN_CALL tick(void*, const SwWorldTick*) {}

SwResult SWPLUGIN_CALL ipc(void* p, const SwIpcRequest* req) {
    if (!p || !req || req->size < sizeof(SwIpcRequest) || !req->line.data || req->line.bytes > SWPLUGIN_MAX_IPC_BYTES)
        return SWPLUGIN_E_INVALID;
    Context& c = *static_cast<Context*>(p); const SwHostApi* h = c.host;
    std::string command(req->command.data, req->command.bytes), line(req->line.data, req->line.bytes);
    if (command == "addon.poses") {
        SwWorldTick world{}; world.size = sizeof world;
        int fed = 0; uint32_t now = 0; uint64_t batchesBefore = c.state.batches;
        SwResult gr = h->get_world_tick(h->host_context, &world);
        if (gr != SWPLUGIN_OK) return gr;
        if (world.known) now = world.tick;
        int n = webmap::on_batch(c.state, h, h->host_context, line.c_str(), now, fed);
        if (n < 0) {
            field(h, h->host_context, req->reply, "error", SWPLUGIN_VALUE_TEXT, 0, 0, 0,
                  "tc と data[[id,x,y,z,qx,qy,qz,qw],...] が必要です");
            return SWPLUGIN_E_INVALID;
        }
        if (c.state.batches != batchesBefore) {
            c.state.receiveAtMs = GetTickCount64(); c.state.haveReceiveAt = true;
            webmap::replace_fake_orders(c.fakeOrders, line.c_str(), world.tick, world.known != 0,
                world.generation, c.state.kKnown, c.state.k);
        }
        field(h, h->host_context, req->reply, "records", SWPLUGIN_VALUE_I64, n);
        field(h, h->host_context, req->reply, "fed", SWPLUGIN_VALUE_I64, fed);
        field(h, h->host_context, req->reply, "offsetKnown", SWPLUGIN_VALUE_BOOL, c.state.kKnown ? 1 : 0);
        field(h, h->host_context, req->reply, "offset", SWPLUGIN_VALUE_I64, c.state.k);
        return SWPLUGIN_OK;
    }
    if (command == "addon.kinds") {
        int n = webmap::on_kinds(c.state, h, h->host_context, line.c_str());
        field(h, h->host_context, req->reply, "vehicles", SWPLUGIN_VALUE_I64, n);
        return SWPLUGIN_OK;
    }
    return SWPLUGIN_E_NOT_FOUND;
}

void SWPLUGIN_CALL status(void* p, SwWriteSink* sink) {
    if (!p) return;
    Context& c = *static_cast<Context*>(p); const SwHostApi* h = c.host; webmap::State& s = c.state;
    webmap::write_status(s, h, h->host_context, sink, GetTickCount64());
    char value[512];
    std::snprintf(value, sizeof value, "受信 %llu 回、記録 %llu 件、中継への受け渡し %llu 件",
        (unsigned long long)s.batches, (unsigned long long)s.samples, (unsigned long long)s.fed);
    write_row(h, sink, "receive", value);
    const char* source = s.src == 1 ? "受信時刻から推定" : s.src == 2 ? "姿勢照合" :
        s.src == 3 ? "姿勢照合で補正" : "未確定";
    std::snprintf(value, sizeof value, "%s、時差 %lld", source, (long long)s.k);
    write_row(h, sink, "alignment", value);
    const char* trust = webmap::trusted(s) ? "使用中" : !s.kKnown ? "時刻差の確定待ち" : "車両姿勢が一致せず停止";
    std::snprintf(value, sizeof value, "%s、照合一致 %u 件、不一致 %u 件、移動中 %zu 台", trust,
        (unsigned)webmap::recent(s.matched, s.nowT), (unsigned)webmap::recent(s.badRecent, s.nowT), s.matchedMoving.size());
    write_row(h, sink, "trust", value);
    std::snprintf(value, sizeof value, "一致 %llu 件、不一致 %llu 件、保留 %llu 件",
        (unsigned long long)s.matchOk, (unsigned long long)s.matchBad, (unsigned long long)s.matchBand);
    write_row(h, sink, "verification", value);
    SwExternalCounters ext{}; ext.size = sizeof ext; h->get_external_counters(h->host_context, &ext);
    std::snprintf(value, sizeof value, "受理 %llu 件、期限切れ %llu 件、ゲーム側へ返却 %llu 件",
        (unsigned long long)ext.samples, (unsigned long long)ext.stale, (unsigned long long)ext.handback);
    write_row(h, sink, "relay", value);
    if (s.kindDroneKnown)
        std::snprintf(value, sizeof value, "%u 台、無人機 %llu 台、種類一覧%s", (unsigned)s.kindOf.size(),
            (unsigned long long)s.kindDroneCount, s.kindsKnown ? "受信済み" : "未受信");
    else
        std::snprintf(value, sizeof value, "%u 台、種類一覧%s", (unsigned)s.kindOf.size(), s.kindsKnown ? "受信済み" : "未受信");
    write_row(h, sink, "kinds", value);
    field(h, h->host_context, sink, "fakeOrdersBatches", SWPLUGIN_VALUE_U64, 0, c.fakeOrders.acceptedBatches);
    field(h, h->host_context, sink, "fakeOrdersInvalid", SWPLUGIN_VALUE_U64, 0, c.fakeOrders.invalidBatches);
    field(h, h->host_context, sink, "fakeOrdersDespawn", SWPLUGIN_VALUE_U64, 0, c.fakeOrders.despawns);
}

void SWPLUGIN_CALL config(void* p, const SwConfigChange* change) {
    if (!p || !change || change->size < sizeof(SwConfigChange)) return;
    Context& c = *static_cast<Context*>(p); webmap::State& s = c.state;
    const bool wasAny = webmap::any_kind_on(s);
    const webmap::Switches before = webmap::switches(s);
    bool missile = false, drone = false, ship = false, tank = false, sub = false, air = false, other = false;
    const SwHostApi* h = c.host;
    if (!get_bool(h, "addonMissile", missile) || !get_bool(h, "addonDrone", drone) || !get_bool(h, "addonShip", ship) ||
        !get_bool(h, "addonTank", tank) || !get_bool(h, "addonSub", sub) ||
        !get_bool(h, "addonAir", air) || !get_bool(h, "addonOther", other)) return;
    s.cfgMissile = missile; s.cfgDrone = drone; s.cfgShip = ship; s.cfgTank = tank; s.cfgSub = sub; s.cfgAir = air; s.cfgOther = other;
    const bool nowAny = webmap::any_kind_on(s);
    if (c.configInitialized && wasAny && !nowAny) {
        h->drop_all_external(h->host_context);
    } else if (c.configInitialized) {
        // A switch that went from on to off drops the tracked vehicles of that kind now (not at their next batch).
        const webmap::Switches after = webmap::switches(s);
        for (const auto& kv : s.veh) {
            const uint8_t k = webmap::kind_of(s.kindOf, kv.first);
            if (before.on[k] && !after.on[k]) h->drop_external(h->host_context, kv.first);
        }
    }
    c.configInitialized = true;
}
}

extern "C" SWPLUGIN_EXPORT SwResult SWPLUGIN_CALL swplugin_describe(SwPluginInfo* out) {
    if (!out || out->size < sizeof(SwPluginInfo)) return SWPLUGIN_E_INVALID;
    SwPluginInfo info{}; info.size = sizeof info;
    info.required_major = SWPLUGIN_ABI_MAJOR; info.required_minor = 0;
    info.required_capabilities = SWPLUGIN_CAP_EXTERNAL;
    info.version = plugin_version();
    info.id = text("webmap"); info.name = text("WebMap");
    *out = info; return SWPLUGIN_OK;
}

extern "C" SWPLUGIN_EXPORT SwResult SWPLUGIN_CALL swplugin_config_table(SwConfigTable* out) {
    if (!out || out->size < sizeof(SwConfigTable)) return SWPLUGIN_E_INVALID;
    SwConfigTable table{}; table.size = sizeof table;
    table.items = config_items(table.count);
    table.id = text("webmap"); table.version = plugin_version();
    *out = table; return SWPLUGIN_OK;
}

extern "C" SWPLUGIN_EXPORT SwResult SWPLUGIN_CALL swplugin_init(const SwHostApi* host, SwPluginApi* out) {
    if (!host || !out || host->size < sizeof(SwHostApi) || out->size < sizeof(SwPluginApi) ||
        host->abi_major != SWPLUGIN_ABI_MAJOR ||
        (host->capabilities & SWPLUGIN_CAP_EXTERNAL) == 0 ||
        !host->register_command || !host->register_config || !host->register_status_row ||
        !host->get_config || !host->get_world_tick || !host->put_external ||
        !host->drop_external || !host->drop_all_external || !host->write_field || !host->write_row)
        return SWPLUGIN_E_ABI;
    try {
        std::unique_ptr<Context> context(new Context()); Context* c = context.get(); c->host = host;
        SwInterfaceDef interfaceDef{}; interfaceDef.size = sizeof interfaceDef;
        interfaceDef.table_bytes = sizeof fakeOrdersApi;
        interfaceDef.version = SwVersion{ sizeof(SwVersion), 1, 0, 0 };
        interfaceDef.name = text("fake_orders"); interfaceDef.table = &fakeOrdersApi;
        interfaceDef.provider_context = &c->fakeOrders;
        SwResult interfaceResult = host->register_interface(host->host_context, &interfaceDef);
        if (interfaceResult != SWPLUGIN_OK) return interfaceResult;
        const char* commands[] = { "addon.poses", "addon.kinds" };
        for (const char* q : commands) {
            SwText t = text(q); SwResult r = host->register_command(host->host_context, &t);
            if (r != SWPLUGIN_OK) return r;
        }
        uint32_t configCount = 0; const SwConfigDef* configItems = config_items(configCount);
        for (uint32_t i = 0; i < configCount; ++i) {
            SwResult r = host->register_config(host->host_context, &configItems[i]);
            if (r != SWPLUGIN_OK) return r;
        }
        const SwResult rows[] = {
            status_row(host, "receive", "受信"), status_row(host, "alignment", "時刻合わせ"),
            status_row(host, "trust", "信頼状態"), status_row(host, "verification", "照合"),
            status_row(host, "relay", "中継元"), status_row(host, "kinds", "車両の種類")
        };
        for (SwResult r : rows) if (r != SWPLUGIN_OK) return r;
        SwPluginApi api{}; api.size = sizeof api;
        api.plugin_context = c; api.shutdown = shutdown; api.on_game_pose = game_pose;
        api.on_vehicle_removed = removed; api.on_world_reset = world_reset; api.on_tick = tick;
        api.on_ipc = ipc; api.on_status = status; api.on_config = config;
        api.plugin_context = context.release(); *out = api; return SWPLUGIN_OK;
    } catch (...) { return SWPLUGIN_E_INTERNAL; }
}

extern "C" SWPLUGIN_GUI_EXPORT SwResult SWPLUGIN_CALL swplugin_gui_init(SwPluginGuiApi* out) {
    return webmap_gui::init(out);
}
