#include <cstdio>
#include <cstring>
#include <stdexcept>
#include <string>
#include <vector>
#include "../../src/hook/pluginhost.h"

namespace {
struct ProbeTable { uint32_t size; SwResult (SWPLUGIN_CALL *read)(void*, int64_t*); };
struct Probe {
    const SwHostApi* host = nullptr;
    std::string id;
    int initConfigCalls = 0, configCalls = 0, gameCalls = 0, shutdownCalls = 0;
    int64_t interfaceValue = 0;
    SwResult initInterfaceResult = SWPLUGIN_E_INTERNAL, visitorReentryResult = SWPLUGIN_E_INTERNAL;
    SwResult statusPhaseResult = SWPLUGIN_E_INTERNAL, externalResult = SWPLUGIN_E_INTERNAL;
    SwResult appearanceResult = SWPLUGIN_E_INTERNAL, visitorAppearanceResult = SWPLUGIN_E_INTERNAL;
    uint32_t minInterfaceMajor = 1, minInterfaceMinor = 0, minInterfacePatch = 1;
    uint32_t minInterfaceBytes = sizeof(ProbeTable);
    double seenA = -1, seenB = -1;
    uint64_t capabilities = 0;
    bool throwOnPose = false, interfaceAttempt = false, addExternal = false, setAppearanceOnIpc = false;
    bool clearAppearanceOnIpc = false;
    bool tryReservedRoot = false;
    SwResult reservedResult = SWPLUGIN_E_INTERNAL;
};
struct VisitContext { Probe* probe; };
Probe provider, dependent, independent, noDependency, optionalMissing, wrongVersion, shortTable;
Probe* g_candidate = nullptr;
std::vector<std::string> shutdownOrder;
int failures = 0;

void check(bool ok, const char* what) {
    std::printf("  %-54s %s\n", what, ok ? "ok" : "FAIL"); if (!ok) ++failures;
}
SwText text(const char* s) { return SwText{ sizeof(SwText), (uint32_t)std::strlen(s), s }; }
SwVersion version(uint32_t major, uint32_t minor, uint32_t patch) {
    return SwVersion{ sizeof(SwVersion), major, minor, patch };
}
pluginhost::Metadata metadata(const char* id) {
    pluginhost::Metadata m; m.id = id; m.name = id; m.versionText = "1.0.0"; m.version = { 1, 0, 0 };
    m.file = std::string(id) + ".dll"; m.requiredMajor = SWPLUGIN_ABI_MAJOR; m.requiredMinor = SWPLUGIN_ABI_MINOR;
    return m;
}
pluginhost::Dependency dependency(const char* id, bool optional = false, bool resolved = true) {
    pluginhost::Dependency d; d.id = id; d.minimum = { 1, 0, 0 }; d.optional = optional; d.resolved = resolved;
    d.actualVersion = resolved ? "1.0.2" : ""; return d;
}
SwResult read_provider(void* p, int64_t* out) {
    if (!p || !out) return SWPLUGIN_E_INVALID;
    *out = static_cast<Probe*>(p)->interfaceValue; return SWPLUGIN_OK;
}
ProbeTable providerTable{ sizeof(ProbeTable), read_provider };
void SWPLUGIN_CALL shutdown_probe(void* p) {
    Probe* q = static_cast<Probe*>(p); ++q->shutdownCalls; shutdownOrder.push_back(q->id);
}
void SWPLUGIN_CALL config_probe(void* p, const SwConfigChange*) {
    Probe* q = static_cast<Probe*>(p); ++q->configCalls;
    SwText a = text("first"), b = text("second");
    double av = -1, bv = -1;
    if (q->host->get_config(q->host->host_context, &a, &av) == SWPLUGIN_OK) q->seenA = av;
    if (q->host->get_config(q->host->host_context, &b, &bv) == SWPLUGIN_OK) q->seenB = bv;
}
void SWPLUGIN_CALL pose_probe(void* p, const SwGamePose*) {
    Probe* q = static_cast<Probe*>(p); ++q->gameCalls;
    if (q->throwOnPose) throw std::runtime_error("probe callback failure");
}
SwResult visit_read(void* user, const SwInterfaceView* view) {
    VisitContext* c = static_cast<VisitContext*>(user); Probe* q = c->probe;
    SwWorldTick t{}; t.size = sizeof t;
    q->visitorReentryResult = q->host->get_world_tick(q->host->host_context, &t);
    SwAppearance blocked{}; blocked.size = sizeof blocked; blocked.vehicle_id = 909; blocked.mode = SWPLUGIN_VIEW_CLEAR;
    q->visitorAppearanceResult = q->host->set_appearance(q->host->host_context, &blocked);
    if (!view || view->size < sizeof(SwInterfaceView) || view->table_bytes < sizeof(ProbeTable) || !view->table)
        return SWPLUGIN_E_ABI;
    const ProbeTable* table = static_cast<const ProbeTable*>(view->table);
    q->interfaceValue = -1;
    return table->read(view->provider_context, &q->interfaceValue);
}
SwResult try_interface(const SwHostApi* host, const char* providerId,
                       const SwVersion& min, uint32_t minBytes, SwInterfaceVisit visit, void* user) {
    SwText providerText = text(providerId), name = text("sample.read");
    return host->with_interface(host->host_context, &providerText, &name, &min, minBytes, visit, user);
}
void SWPLUGIN_CALL status_probe(void* p, SwWriteSink* sink) {
    Probe* q = static_cast<Probe*>(p);
    if (q->interfaceAttempt) {
        SwText providerText = text("provider"), name = text("sample.read"); SwVersion min = version(1, 0, 0);
        q->statusPhaseResult = q->host->with_interface(q->host->host_context, &providerText, &name,
            &min, sizeof(ProbeTable), visit_read, q);
    }
    SwValue v{}; v.size = sizeof v; v.type = SWPLUGIN_VALUE_I64; v.i64 = q->gameCalls;
    SwText k = text("calls"); q->host->write_field(q->host->host_context, sink, &k, &v);
}
SwResult SWPLUGIN_CALL ipc_probe(void* p, const SwIpcRequest* req) {
    Probe* q = static_cast<Probe*>(p);
    SwResult rc = SWPLUGIN_OK;
    if (q->addExternal) {
        SwExternalPose pose{}; pose.size = sizeof pose; pose.vehicle_id = 77; pose.tick = 12; pose.gap_ticks = 5;
        pose.position_m[0] = 12; pose.native_q[3] = 1;
        rc = q->host->put_external(q->host->host_context, &pose);
    }
    if (q->setAppearanceOnIpc || q->clearAppearanceOnIpc) {
        SwAppearance a{}; a.size = sizeof a; a.vehicle_id = 707;
        if (q->clearAppearanceOnIpc) a.mode = SWPLUGIN_VIEW_CLEAR;
        else {
            a.mode = SWPLUGIN_VIEW_WORLD; a.expires_tick = 30; a.transform.size = sizeof(SwTransform);
            a.transform.q_xyzw[3] = 1; a.transform.position_m[0] = 11;
        }
        q->appearanceResult = q->host->set_appearance(q->host->host_context, &a);
        rc = q->appearanceResult;
    }
    SwValue v{}; v.size = sizeof v; v.type = SWPLUGIN_VALUE_I64; v.i64 = rc;
    SwText k = text("result"); return q->host->write_field(q->host->host_context, req->reply, &k, &v);
}
SwResult register_probe_config(const SwHostApi* h, const char* key, double value) {
    SwConfigDef d{}; d.size = sizeof d; d.type = SWPLUGIN_CFG_BOOL; d.flags = SWPLUGIN_CFG_SHOW;
    d.key = text(key); d.label = text("検査設定"); d.help = text("テスト用の設定です。");
    d.default_value = value; d.min_value = 0; d.max_value = 1;
    return h->register_config(h->host_context, &d);
}
SwResult init_provider(const SwHostApi* h, SwPluginApi* out) {
    if (!h || !out || out->size < sizeof(SwPluginApi)) return SWPLUGIN_E_ABI;
    provider.host = h; provider.id = "provider"; provider.interfaceValue = 42;
    SwInterfaceDef d{}; d.size = sizeof d; d.table_bytes = sizeof providerTable; d.version = version(1, 0, 2);
    d.name = text("sample.read"); d.table = &providerTable; d.provider_context = &provider;
    SwResult r = h->register_interface(h->host_context, &d); if (r != SWPLUGIN_OK) return r;
    SwExternalPose pose{}; pose.size = sizeof pose; pose.vehicle_id = 77; pose.tick = 11; pose.native_q[3] = 1;
    provider.initInterfaceResult = h->put_external(h->host_context, &pose);
    SwPluginApi api{}; api.size = sizeof api; api.plugin_context = &provider; api.shutdown = shutdown_probe;
    api.on_game_pose = pose_probe; *out = api; return SWPLUGIN_OK;
}
SwResult init_client(const SwHostApi* h, SwPluginApi* out) {
    if (!h || !out || out->size < sizeof(SwPluginApi) || !g_candidate) return SWPLUGIN_E_ABI;
    Probe& q = *g_candidate; q.host = h; q.capabilities = h->capabilities;
    if (q.tryReservedRoot) {
        SwText command = text("config.root");
        q.reservedResult = h->register_command(h->host_context, &command);
    }
    if (q.interfaceAttempt) {
        VisitContext user{ &q };
        q.initInterfaceResult = try_interface(h, "provider",
            version(q.minInterfaceMajor, q.minInterfaceMinor, q.minInterfacePatch),
            q.minInterfaceBytes, visit_read, &user);
    }
    if (q.id == "dependent") {
        SwText command = text("dep.pose"); SwResult r = h->register_command(h->host_context, &command);
        if (r != SWPLUGIN_OK) return r;
        if ((r = register_probe_config(h, "first", 0)) != SWPLUGIN_OK) return r;
        if ((r = register_probe_config(h, "second", 0)) != SWPLUGIN_OK) return r;
        SwStatusRow row{}; row.size = sizeof row; row.key = text("state"); row.label = text("状態");
        if ((r = h->register_status_row(h->host_context, &row)) != SWPLUGIN_OK) return r;
    }
    if (q.setAppearanceOnIpc || q.clearAppearanceOnIpc) {
        std::string commandName = "appearance." + q.id;
        SwText command = text(commandName.c_str()); SwResult r = h->register_command(h->host_context, &command);
        if (r != SWPLUGIN_OK) return r;
    }
    SwPluginApi api{}; api.size = sizeof api; api.plugin_context = &q; api.shutdown = shutdown_probe;
    api.on_game_pose = pose_probe; api.on_config = config_probe; api.on_status = status_probe;
    if (q.addExternal || q.setAppearanceOnIpc || q.clearAppearanceOnIpc) api.on_ipc = ipc_probe;
    *out = api; return SWPLUGIN_OK;
}
void prime_native(relay18::State& relay, uint32_t tick) {
    uint8_t body[52] = {}; body[0] = 1; uint32_t id = 77; std::memcpy(body + 1, &id, 4);
    uint16_t x = 5, bodyCount = 1, heavy = 0; std::memcpy(body + 5, &x, 2);
    std::memcpy(body + 8, &bodyCount, 2); std::memcpy(body + 10, &heavy, 2);
    float q[4] = { 0, 0, 0, 1 }; std::memcpy(body + 12, q, 16);
    double pos[3] = { (double)tick, 0, 0 }; std::memcpy(body + 28, pos, 24);
    rec::Entry18 e{ 77, 5, 0, 1, 0, 0, 52 }; relay18::observe(relay, 123, tick, body, &e, 1);
}
bool load(pluginhost::Host& host, const pluginhost::Metadata& m, Probe& q) {
    g_candidate = &q; return host.load(m, init_client, L"build\\r1\\pluginhost_missing\\plugin.ini") == SWPLUGIN_OK;
}

// ---------- compatibility matrix: the plug-in API as the real plug-ins use it (see plugin-api.md, 互換性を守るテスト) ----------
// One fixture plug-in ("compat") makes each host call and receives each callback the real plug-ins depend on. The test
// sets `action`, then runs the plug-in's command "compat.run" through the IPC, so each call is made in its real phase.
struct Compat {
    const SwHostApi* host = nullptr;
    uint32_t abiMajor = 0, abiMinor = 0; size_t tableSize = 0; uint64_t caps = 0; void* context = nullptr;
    std::string action;                        // what the next compat.run does
    uint32_t poseTick = 0; double poseX = 0;   // the external pose the "external" action puts
    SwResult lastResult = SWPLUGIN_E_INTERNAL;
    SwExternalCounters counters{};
    int tickCalls = 0; uint32_t tickSeen = 0; uint64_t tickGeneration = 0;
    int resetCalls = 0; uint32_t resetReason = 0, resetNewTick = 0; uint64_t resetGeneration = 0;
    int removedCalls = 0; uint32_t removedVehicle = 0, removedScope = 0;
    int shutdownCalls = 0;
    SwWorldTick worldTick{};                   // what get_world_tick returned
    SwResult worldRc = SWPLUGIN_E_INTERNAL;
    int gamePoseCalls = 0; uint32_t gpVid = 0, gpTick = 0; uint16_t gpX = 0; uint8_t gpFlag = 9; double gpPx = 0;
    uint64_t gpPeer = 0; uint16_t gpBodies = 0; uint8_t gpIdle = 9; float gpQw = 0;
    int configCalls = 0; std::string configKey; uint32_t configReason = 0; double configValue = -1;
};
Compat compat;
std::vector<std::pair<uint32_t, std::string>> hostLogs;
void host_logger(uint32_t level, const char* msg) { hostLogs.push_back({ level, msg }); }

void SWPLUGIN_CALL shutdown_compat(void* p) { static_cast<Compat*>(p)->shutdownCalls++; }
void SWPLUGIN_CALL tick_compat(void* p, const SwWorldTick* t) {
    Compat* q = static_cast<Compat*>(p); q->tickCalls++; q->tickSeen = t->tick; q->tickGeneration = t->generation;
}
void SWPLUGIN_CALL reset_compat(void* p, const SwWorldReset* e) {
    Compat* q = static_cast<Compat*>(p); q->resetCalls++;
    q->resetReason = e->reason; q->resetNewTick = e->new_tick; q->resetGeneration = e->generation;
}
void SWPLUGIN_CALL removed_compat(void* p, const SwVehicleRemoved* e) {
    Compat* q = static_cast<Compat*>(p); q->removedCalls++; q->removedVehicle = e->vehicle_id; q->removedScope = e->scope;
}
void SWPLUGIN_CALL game_pose_compat(void* p, const SwGamePose* pose) {
    Compat* q = static_cast<Compat*>(p); q->gamePoseCalls++;
    q->gpVid = pose->vehicle_id; q->gpTick = pose->tick; q->gpX = pose->x_ticks; q->gpFlag = pose->flag; q->gpPx = pose->position_m[0];
    q->gpPeer = pose->peer_id; q->gpBodies = pose->body_count; q->gpIdle = pose->idle; q->gpQw = pose->native_q[3];
}
void SWPLUGIN_CALL config_compat(void* p, const SwConfigChange* c) {
    Compat* q = static_cast<Compat*>(p); q->configCalls++;
    q->configKey.assign(c->key.data, c->key.bytes); q->configReason = c->reason; q->configValue = c->value;
}
void SWPLUGIN_CALL status_compat(void* p, SwWriteSink* sink) {
    Compat* q = static_cast<Compat*>(p);
    SwText key = text("state"), value = text("running");
    q->host->write_row(q->host->host_context, sink, &key, &value);
    SwValue v{}; v.size = sizeof v; v.type = SWPLUGIN_VALUE_I64; v.i64 = 3;
    SwText k = text("calls"); q->host->write_field(q->host->host_context, sink, &k, &v);
}
SwResult SWPLUGIN_CALL ipc_compat(void* p, const SwIpcRequest* req) {
    Compat* q = static_cast<Compat*>(p);
    const SwHostApi* h = q->host; void* ctx = h->host_context;
    SwResult rc = SWPLUGIN_OK;
    if (q->action == "external") {
        SwExternalPose pose{}; pose.size = sizeof pose; pose.vehicle_id = 88; pose.tick = q->poseTick; pose.gap_ticks = 5;
        pose.position_m[0] = q->poseX; pose.native_q[3] = 1;
        rc = h->put_external(ctx, &pose);
    } else if (q->action == "drop") {
        rc = h->drop_external(ctx, 88);
    } else if (q->action == "counters") {
        std::memset(&q->counters, 0, sizeof q->counters); q->counters.size = sizeof q->counters;
        rc = h->get_external_counters(ctx, &q->counters);
    } else if (q->action == "drop_all") {
        rc = h->drop_all_external(ctx);
    } else if (q->action == "world_tick") {
        std::memset(&q->worldTick, 0, sizeof q->worldTick); q->worldTick.size = sizeof q->worldTick;
        rc = h->get_world_tick(ctx, &q->worldTick); q->worldRc = rc;
    } else if (q->action == "log") {
        SwText m = text("compat log line"); rc = h->log(ctx, SWPLUGIN_LOG_WARNING, &m);
    } else if (q->action == "follow" || q->action == "self_offset" || q->action == "clear") {
        SwAppearance a{}; a.size = sizeof a; a.vehicle_id = 707;
        if (q->action == "clear") a.mode = SWPLUGIN_VIEW_CLEAR;
        else {
            a.expires_tick = 3000; a.transform.size = sizeof(SwTransform); a.transform.q_xyzw[3] = 1;
            if (q->action == "follow") { a.mode = SWPLUGIN_VIEW_FOLLOW; a.target_id = 708; }
            else { a.mode = SWPLUGIN_VIEW_SELF_OFFSET; a.transform.position_m[0] = 1.0; }
        }
        rc = h->set_appearance(ctx, &a);
    }
    q->lastResult = rc;
    SwValue v{}; v.size = sizeof v; v.type = SWPLUGIN_VALUE_I64; v.i64 = rc;
    SwText k = text("result"); return h->write_field(ctx, req->reply, &k, &v);
}
SwResult SWPLUGIN_CALL init_compat(const SwHostApi* h, SwPluginApi* out) {
    if (!h || !out || out->size < sizeof(SwPluginApi)) return SWPLUGIN_E_ABI;
    compat.host = h; compat.abiMajor = h->abi_major; compat.abiMinor = h->abi_minor; compat.tableSize = h->size;
    compat.caps = h->capabilities; compat.context = h->host_context;
    SwText command = text("compat.run"); SwResult r = h->register_command(h->host_context, &command);
    if (r != SWPLUGIN_OK) return r;
    SwStatusRow row{}; row.size = sizeof row; row.key = text("state"); row.label = text("状態");
    if ((r = h->register_status_row(h->host_context, &row)) != SWPLUGIN_OK) return r;
    SwConfigDef cfg{}; cfg.size = sizeof cfg; cfg.type = SWPLUGIN_CFG_I32; cfg.flags = SWPLUGIN_CFG_SHOW;
    cfg.key = text("level"); cfg.label = text("段階"); cfg.help = text(""); cfg.default_value = 3; cfg.min_value = 0; cfg.max_value = 10;
    if ((r = h->register_config(h->host_context, &cfg)) != SWPLUGIN_OK) return r;
    SwPluginApi api{}; api.size = sizeof api; api.plugin_context = &compat;
    api.shutdown = shutdown_compat; api.on_tick = tick_compat; api.on_world_reset = reset_compat;
    api.on_vehicle_removed = removed_compat; api.on_ipc = ipc_compat; api.on_status = status_compat;
    api.on_game_pose = game_pose_compat; api.on_config = config_compat;
    *out = api; return SWPLUGIN_OK;
}

// Wire builders (rec.h layout), as in tools/rectest/test_relay18.cpp.
std::vector<uint8_t> wire_entry(uint32_t vid, uint16_t x, uint8_t flag, double px) {
    std::vector<uint8_t> e(rec::t18_entry_len(1), 0);
    e[0] = 1; std::memcpy(&e[1], &vid, 4); std::memcpy(&e[5], &x, 2); e[7] = flag;
    uint16_t bc = 1, h = 0; std::memcpy(&e[8], &bc, 2); std::memcpy(&e[10], &h, 2);
    float rot[4] = { 0, 0, 0, 1 }; std::memcpy(&e[12], rot, 16);
    double pos[3] = { px, 0, 0 }; std::memcpy(&e[28], pos, 24);
    return e;
}
std::vector<uint8_t> wire_ch2(uint32_t tick, const std::vector<uint8_t>& ent) {
    uint32_t blobLen = 4 + (uint32_t)ent.size() + 1, bodyLen = 16 + blobLen, z = 0, one = 1, id = 18;
    std::vector<uint8_t> f(8 + bodyLen, 0);
    std::memcpy(&f[0], &z, 4); std::memcpy(&f[4], &bodyLen, 4); std::memcpy(&f[8], &one, 4); std::memcpy(&f[12], &id, 4);
    std::memcpy(&f[16], &tick, 4); std::memcpy(&f[20], &blobLen, 4); std::memcpy(&f[24], &tick, 4);
    std::memcpy(&f[28], ent.data(), ent.size());
    return f;
}
std::vector<uint8_t> wire_type8(uint32_t tick) {
    std::vector<uint8_t> f(20, 0);
    uint32_t z = 0, bl = 12, one = 1, id = 8;
    std::memcpy(&f[0], &z, 4); std::memcpy(&f[4], &bl, 4); std::memcpy(&f[8], &one, 4); std::memcpy(&f[12], &id, 4); std::memcpy(&f[16], &tick, 4);
    return f;
}
// The entries relay18 appended to a type-8 frame (bytes of each entry, in order).
std::vector<std::vector<uint8_t>> appended_entries(const std::vector<uint8_t>& frame, uint8_t* out, uint32_t nc) {
    std::vector<std::vector<uint8_t>> result;
    if (!out) return result;
    std::vector<uint8_t> m(4 + (nc - (uint32_t)frame.size())); uint32_t one = 1; std::memcpy(m.data(), &one, 4);
    std::memcpy(m.data() + 4, out + frame.size(), nc - frame.size());
    rec::Entry18 es[16]; rec::Walk18 w = rec::walk18(m.data(), (int)m.size(), es, 16);
    for (int i = 0; i < w.entries; i++) result.push_back(std::vector<uint8_t>(m.begin() + es[i].off, m.begin() + es[i].off + es[i].len));
    return result;
}
uint16_t entry_x(const std::vector<uint8_t>& e) { uint16_t x = 0; std::memcpy(&x, e.data() + 5, 2); return x; }
uint32_t entry_vid(const std::vector<uint8_t>& e) { uint32_t v = 0; std::memcpy(&v, e.data() + 1, 4); return v; }
// A native entry of `vid` from peer `sid` at `tick` (X `x`), observed by relay18 as the server's own.
void observe_native(relay18::State& relay, uint64_t sid, uint32_t vid, uint32_t tick, uint16_t x, double px) {
    std::vector<uint8_t> e = wire_entry(vid, x, 0, px);
    rec::Entry18 ee{ vid, x, 0, 1, 0, 0, (int)e.size() };
    relay18::observe(relay, sid, tick, e.data(), &ee, 1);
}
}

int main() {
    {
        relay18::State relay; pluginhost::Host host(relay);
        Probe probe; probe.id = "reserved"; probe.tryReservedRoot = true;
        const bool loaded = load(host, metadata("reserved"), probe);
        check(!loaded && probe.reservedResult == SWPLUGIN_E_CONFLICT,
              "a plug-in cannot register the host's config.root command");
    }
    {
        // A double written to IPC JSON reads back as the same double (config.get feeds the GUI's stale check).
        const double vals[] = { 0.123456789, 0.1, 1.0 / 3.0, 2.5e-7, 12345.678901234, -0.000123456789 };
        bool same = true;
        for (double v : vals) {
            json::JsonW w; w.obj().kv("v", v).end(); double back = 0;
            if (!json::get_num(w.out.c_str(), "v", back) || back != v) { same = false; std::printf("  %.17g -> %s\n", v, w.out.c_str()); }
        }
        json::JsonW six; six.obj().kv("v", 0.25).end();
        check(same && six.out == "{\"v\":0.25}", "IPC JSON doubles round-trip exactly; short values stay short");
    }
    {
        relay18::State relay; pluginhost::Host host(relay); host.set_world_tick(10, true, 1);
        Probe legacy; legacy.id = "legacy10"; legacy.setAppearanceOnIpc = true;
        pluginhost::Metadata m10 = metadata("legacy10"); m10.requiredMinor = 0;
        check(load(host, m10, legacy), "ABI 1.0 plug-in initializes");
        check((legacy.capabilities & SWPLUGIN_CAP_APPEARANCE) == 0,
              "ABI 1.0 host table hides CAP_APPEARANCE");
        std::string legacyReply = host.ipc("{\"cmd\":\"appearance.legacy10\"}");
        check(legacy.appearanceResult == SWPLUGIN_E_UNSUPPORTED && relay.appearances.rules.empty(),
              "ABI 1.0 appearance call keeps the reserved UNSUPPORTED behavior");

        Probe modern; modern.id = "modern11"; modern.setAppearanceOnIpc = true;
        pluginhost::Metadata m11 = metadata("modern11"); m11.requiredMinor = 1;
        m11.requiredCapabilities = SWPLUGIN_CAP_APPEARANCE;
        check(load(host, m11, modern), "ABI 1.1 plug-in initializes with appearance capability");
        std::string modernReply = host.ipc("{\"cmd\":\"appearance.modern11\"}");
        check((modern.capabilities & SWPLUGIN_CAP_APPEARANCE) != 0 && modern.appearanceResult == SWPLUGIN_OK &&
              relay.appearances.rules.count(707) == 1,
              "ABI 1.1 owner registers and stores an appearance rule");

        Probe other; other.id = "other11"; other.clearAppearanceOnIpc = true;
        pluginhost::Metadata mo = metadata("other11"); mo.requiredMinor = 1;
        check(load(host, mo, other), "second ABI 1.1 owner initializes");
        host.ipc("{\"cmd\":\"appearance.other11\"}");
        check(other.appearanceResult == SWPLUGIN_E_CONFLICT && relay.appearances.rules.at(707).ownerId == "modern11",
              "a different owner cannot replace or clear the rule");
        (void)legacyReply; (void)modernReply;
        host.shutdown_all();
    }
    {
        relay18::State relay; pluginhost::Host host(relay);
        pluginhost::Metadata p = metadata("provider");
        check(host.load(p, init_provider, L"build\\r1\\pluginhost_missing\\provider.ini") == SWPLUGIN_OK,
              "provider registers an interface before dependents initialize");
        check(provider.initInterfaceResult == SWPLUGIN_E_PHASE, "external mutation during init is rejected");

        dependent = Probe{}; dependent.id = "dependent"; dependent.interfaceAttempt = true;
        dependent.addExternal = true;
        pluginhost::Metadata d = metadata("dependent"); d.dependencies.push_back(dependency("provider"));
        check(load(host, d, dependent), "required dependent initializes after provider");
        check(dependent.initInterfaceResult == SWPLUGIN_OK && dependent.interfaceValue == 42,
              "declared interface is borrowed and called during init");
        check(dependent.visitorReentryResult == SWPLUGIN_E_PHASE, "host API reentry from interface visitor is rejected");
        check(dependent.visitorAppearanceResult == SWPLUGIN_E_PHASE,
              "appearance mutation from interface visitor is rejected");
        check(dependent.configCalls == 2 && dependent.seenA == 0 && dependent.seenB == 0,
              "initial config callbacks see every registered value");

        noDependency = Probe{}; noDependency.id = "undeclared"; noDependency.interfaceAttempt = true;
        pluginhost::Metadata n = metadata("undeclared");
        check(load(host, n, noDependency) && noDependency.initInterfaceResult == SWPLUGIN_E_NOT_FOUND,
              "interface lookup without a declared dependency is rejected");
        optionalMissing = Probe{}; optionalMissing.id = "optional_missing"; optionalMissing.interfaceAttempt = true;
        pluginhost::Metadata o = metadata("optional_missing"); o.dependencies.push_back(dependency("absent", true, false));
        check(load(host, o, optionalMissing) && optionalMissing.initInterfaceResult == SWPLUGIN_E_NOT_FOUND,
              "unresolved optional dependency keeps plugin active but cannot be borrowed");
        wrongVersion = Probe{}; wrongVersion.id = "wrong_version"; wrongVersion.interfaceAttempt = true;
        wrongVersion.minInterfaceMinor = 1;
        pluginhost::Metadata v = metadata("wrong_version"); v.dependencies.push_back(dependency("provider"));
        check(load(host, v, wrongVersion) && wrongVersion.initInterfaceResult == SWPLUGIN_E_ABI,
              "interface version mismatch is rejected");
        shortTable = Probe{}; shortTable.id = "short_table"; shortTable.interfaceAttempt = true;
        shortTable.minInterfaceBytes = sizeof(ProbeTable) + 4;
        pluginhost::Metadata s = metadata("short_table"); s.dependencies.push_back(dependency("provider"));
        check(load(host, s, shortTable) && shortTable.initInterfaceResult == SWPLUGIN_E_ABI,
              "interface table smaller than requested is rejected");

        SwText pid = text("provider"), name = text("sample.read"); SwVersion min = version(1, 0, 0);
        check(host.api.with_interface(host.api.host_context, &pid, &name, &min, sizeof(ProbeTable), visit_read, &dependent) == SWPLUGIN_E_PHASE,
              "interface lookup outside a plugin callback is rejected");
        pluginhost::Slot* slot = nullptr; for (auto& q : host.slots) if (q->meta.id == "dependent") slot = q.get();
        pluginhost::StatusOutput state = host.status(*slot);
        check(state.valid && dependent.statusPhaseResult == SWPLUGIN_E_PHASE,
              "interface lookup from status callback is rejected");
        std::vector<double> values{ 1, 1 };
        check(host.apply_config_values(*slot, values, SWPLUGIN_CFG_SET) && dependent.configCalls == 4 &&
              dependent.seenA == 1 && dependent.seenB == 1,
              "config callback sees the complete new value set");
        check(state.data.find("\"calls\"") != std::string::npos, "status sink accepts a declared data field");
        host.shutdown_all();
    }

    {
        shutdownOrder.clear(); provider = Probe{}; dependent = Probe{}; independent = Probe{};
        relay18::State relay; pluginhost::Host host(relay);
        pluginhost::Metadata p = metadata("provider");
        check(host.load(p, init_provider, L"build\\r1\\pluginhost_missing\\provider.ini") == SWPLUGIN_OK,
              "quarantine provider loads");
        dependent.id = "dependent"; dependent.addExternal = true;
        pluginhost::Metadata d = metadata("dependent"); d.dependencies.push_back(dependency("provider"));
        check(load(host, d, dependent), "dependent loads for quarantine test");
        independent.id = "independent";
        pluginhost::Metadata i = metadata("independent");
        check(load(host, i, independent), "unrelated plugin loads");
        prime_native(relay, 10);
        std::string reply = host.ipc("{\"cmd\":\"dep.pose\"}");
        check(reply.find("\"result\":0") != std::string::npos && relay.srcs[77].extOwner == 2,
              "dependent external source is accepted before failure");
        provider.throwOnPose = true; SwGamePose pose{}; pose.size = sizeof pose;
        host.dispatch_game_pose(pose);
        check(!host.slots[0]->active && !host.slots[1]->active && host.slots[2]->active,
              "provider callback failure disables its dependent and keeps unrelated plugin active");
        check(provider.gameCalls == 1 && dependent.gameCalls == 0 && independent.gameCalls == 1,
              "dependent receives no later callback in the failed dispatch");
        check(shutdownOrder.size() == 2 && shutdownOrder[0] == "dependent" && shutdownOrder[1] == "provider" &&
              dependent.shutdownCalls == 1 && provider.shutdownCalls == 1,
              "quarantine drains borrowed callbacks and shuts down in reverse dependency order once");
        check(relay.srcs[77].extTick == 0 && relay.srcs[77].extOwner == 0 && relay.srcs[77].hist.n == 0,
              "quarantine removes the dependent external history");
        host.shutdown_all();
        check(dependent.shutdownCalls == 1 && provider.shutdownCalls == 1 && independent.shutdownCalls == 1,
              "unload does not call shutdown twice");
    }

    {
        // compatibility matrix: each host call and callback the real plug-ins use, made in its phase (see plugin-api.md)
        compat = Compat{}; hostLogs.clear();
        relay18::State relay; pluginhost::Host host(relay, host_logger);
        host.set_world_tick(100, true, 1);
        relay18::Params rp; rp.enabled = true; rp.budgetWindow = 60; rp.capKbpsPerPeer = 2000;
        pluginhost::Metadata m = metadata("compat"); m.requiredMinor = 1;
        check(host.load(m, init_compat, L"build\\r1\\pluginhost_missing\\compat.ini") == SWPLUGIN_OK, "compat: the fixture plug-in loads");
        check(compat.abiMajor == SWPLUGIN_ABI_MAJOR && compat.abiMinor == SWPLUGIN_ABI_MINOR && compat.tableSize == sizeof(SwHostApi) &&
              (compat.caps & SWPLUGIN_CAP_EXTERNAL) != 0 && compat.context == static_cast<void*>(&host),
              "host table at init: ABI version, table size, CAP_EXTERNAL, host context");

        compat.action = "log"; host.ipc("{\"cmd\":\"compat.run\"}");
        bool logged = false;
        for (const auto& l : hostLogs) if (l.first == SWPLUGIN_LOG_WARNING && l.second == "compat log line") logged = true;
        check(compat.lastResult == SWPLUGIN_OK && logged, "log: the plug-in's line reaches the host log at its level");

        compat.action = "world_tick"; host.ipc("{\"cmd\":\"compat.run\"}");
        check(compat.worldRc == SWPLUGIN_OK && compat.worldTick.known == 1 && compat.worldTick.tick == 100 && compat.worldTick.generation == 1,
              "get_world_tick: the plug-in reads the known tick and its generation");
        check(compat.configCalls >= 1 && compat.configKey == "level" && compat.configReason == SWPLUGIN_CFG_INITIAL && compat.configValue == 3,
              "on_config: the initial value of each setting reaches the plug-in");

        // vehicle 88 (external source), B = sid 321 with its own native sample at tick 100 (X 294)
        observe_native(relay, 321, 88, 100, 294, 0);
        compat.action = "external"; compat.poseTick = 110; compat.poseX = 30; host.ipc("{\"cmd\":\"compat.run\"}");
        check(compat.lastResult == SWPLUGIN_OK && relay.srcs[88].extTick == 110,
              "put_external: the pose becomes the vehicle's newest sample");
        compat.action = "counters"; host.ipc("{\"cmd\":\"compat.run\"}");
        check(compat.counters.samples == 1 && compat.counters.dropped == 0 && compat.counters.stale == 0,
              "get_external_counters: the accepted sample is counted");

        // A2 on the bytes B gets: the first entry of the run is flag 1 at X 5, the next one flag 0 at X 5, nothing bridged
        uint32_t nc = 0;
        std::vector<uint8_t> f110 = wire_type8(110);
        uint8_t* c = relay18::apply_type8(relay, rp, 321, 110, f110.data(), (uint32_t)f110.size(), nc);
        std::vector<std::vector<uint8_t>> added = appended_entries(f110, c, nc); free(c);
        check(added.size() == 1 && entry_vid(added[0]) == 88 && entry_x(added[0]) == 5 && added[0][7] == 1,
              "A2 (bytes): the source's first entry to B is flag 1 at X 5");
        compat.action = "external"; compat.poseTick = 115; compat.poseX = 31; host.ipc("{\"cmd\":\"compat.run\"}");
        std::vector<uint8_t> f115 = wire_type8(115);
        c = relay18::apply_type8(relay, rp, 321, 115, f115.data(), (uint32_t)f115.size(), nc);
        added = appended_entries(f115, c, nc); free(c);
        check(added.size() == 1 && entry_x(added[0]) == 5 && added[0][7] == 0,
              "A2 (bytes): the rest of the run is flag 0 at X 5");

        // A3 on the bytes B gets: the source is dropped; B's next native entry of V is flag 1 at its own X (D goes back at once)
        compat.action = "drop"; host.ipc("{\"cmd\":\"compat.run\"}");
        check(compat.lastResult == SWPLUGIN_OK && relay.srcs[88].extTick == 0, "drop_external: the source's history is gone");
        const uint64_t stopsBefore = compat.counters.empty_stops;
        compat.action = "counters"; host.ipc("{\"cmd\":\"compat.run\"}");
        check(stopsBefore == 0 && compat.counters.empty_stops == 1,
              "get_external_counters: empty_stops counts the run that ended with its source");
        // a new source before B's stop went out, dropped again: B's run still owes the same one stop (not counted twice)
        observe_native(relay, 555, 88, 116, 294, 0);   // the drop emptied the history: a native sample (to another peer) first
        compat.action = "external"; compat.poseTick = 118; compat.poseX = 30; host.ipc("{\"cmd\":\"compat.run\"}");
        const bool reheld = compat.lastResult == SWPLUGIN_OK && relay.srcs[88].extTick == 118;
        compat.action = "drop"; host.ipc("{\"cmd\":\"compat.run\"}");
        compat.action = "counters"; host.ipc("{\"cmd\":\"compat.run\"}");
        check(reheld && relay.srcs[88].extTick == 0 && compat.counters.empty_stops == 1,
              "get_external_counters: a run that already owes its stop is counted once");
        std::vector<uint8_t> nat = wire_ch2(120, wire_entry(88, 294, 0, 0));
        rec::Entry18 es[4]; rec::Walk18 w = rec::walk18(nat.data() + 8, (int)nat.size() - 8, es, 4);
        uint32_t cub = 0;
        uint8_t* copy = relay18::on_ch2(relay, rp, 321, nat.data(), (uint32_t)nat.size(), es, w.entries, cub);
        bool flagged = false; uint16_t gapOut = 0;
        if (copy) {
            rec::Entry18 e2[4]; rec::Walk18 w2 = rec::walk18(copy + 8, (int)cub - 8, e2, 4);
            flagged = w2.full && w2.entries == 1 && e2[0].flag == 1; gapOut = e2[0].gap;
            free(copy);
        }
        check(flagged && gapOut == 294, "A3 (bytes): B's next native entry of V is flag 1 at its own X");

        // drop_all_external: a fresh source for vehicle 88 (its history was emptied by the drop above), then drop all
        observe_native(relay, 321, 88, 130, 294, 0);
        compat.action = "external"; compat.poseTick = 140; compat.poseX = 32; host.ipc("{\"cmd\":\"compat.run\"}");
        check(compat.lastResult == SWPLUGIN_OK && relay.srcs[88].extTick == 140, "put_external again after the drop: a new source is accepted");
        compat.action = "drop_all"; host.ipc("{\"cmd\":\"compat.run\"}");
        check(compat.lastResult == SWPLUGIN_OK && relay.srcs[88].extTick == 0 && relay.srcs[88].extOwner == 0,
              "drop_all_external: every external source is dropped");

        // on_game_pose: the host passes the original msgType 18 fields of a pose (before any relay change)
        SwGamePose gp{}; gp.size = sizeof gp; gp.vehicle_id = 99; gp.peer_id = 321; gp.tick = 300; gp.x_ticks = 294; gp.body_count = 1;
        gp.position_m[0] = 1.5; gp.native_q[3] = 1;
        host.dispatch_game_pose(gp);
        check(compat.gamePoseCalls == 1 && compat.gpVid == 99 && compat.gpTick == 300 && compat.gpX == 294 && compat.gpFlag == 0 && compat.gpPx == 1.5,
              "on_game_pose: the plug-in gets the original pose fields");

        // A real ch2 frame through on_ch2_frame (what dllmain.cpp calls): the plug-in gets the fields as the server sent
        // them, while the copy that goes to B has X lowered to the smallest X another peer got (50).
        observe_native(relay, 555, 99, 310, 50, 0);
        std::vector<uint8_t> f320 = wire_ch2(320, wire_entry(99, 294, 0, 2.5));
        rec::Entry18 e320[4]; rec::Walk18 w320 = rec::walk18(f320.data() + 8, (int)f320.size() - 8, e320, 4);
        uint32_t c320 = 0; const int callsBefore = compat.gamePoseCalls;
        uint8_t* copy320 = pluginhost::on_ch2_frame(&host, relay, rp, 321, 320, f320.data(), (uint32_t)f320.size(), e320, w320.entries, c320, true);
        uint16_t x320 = 0;
        if (copy320) { rec::Entry18 o[4]; rec::Walk18 wo = rec::walk18(copy320 + 8, (int)c320 - 8, o, 4); if (wo.full && wo.entries == 1) x320 = o[0].gap; free(copy320); }
        check(w320.full && x320 == 50, "on_ch2_frame: the copy to B carries the relay's X");
        check(compat.gamePoseCalls == callsBefore + 1 && compat.gpVid == 99 && compat.gpPeer == 321 && compat.gpTick == 320 &&
              compat.gpX == 294 && compat.gpFlag == 0 && compat.gpIdle == 0 && compat.gpBodies == 1 && compat.gpPx == 2.5 && compat.gpQw == 1.0f,
              "on_game_pose from a ch2 frame: the server's own X, flag, pose and recipient, not the relay's copy");

        // set_appearance: FOLLOW, then SELF_OFFSET replaces it; a vehicle under a rule is not relayed; WORLD removal ends it
        compat.action = "follow"; host.ipc("{\"cmd\":\"compat.run\"}");
        check(compat.lastResult == SWPLUGIN_OK && relay.appearances.rules.count(707) == 1 &&
              relay.appearances.rules.at(707).mode == SWPLUGIN_VIEW_FOLLOW,
              "set_appearance FOLLOW: the rule is stored with its mode");
        compat.action = "self_offset"; host.ipc("{\"cmd\":\"compat.run\"}");
        check(compat.lastResult == SWPLUGIN_OK && relay.appearances.rules.at(707).mode == SWPLUGIN_VIEW_SELF_OFFSET,
              "set_appearance SELF_OFFSET replaces the rule");
        observe_native(relay, 321, 707, 150, 294, 0);
        observe_native(relay, 555, 707, 200, 294, 0.5);
        std::vector<uint8_t> f210 = wire_type8(210);
        c = relay18::apply_type8(relay, rp, 321, 210, f210.data(), (uint32_t)f210.size(), nc);
        int relayed707 = 0; for (const auto& e : appended_entries(f210, c, nc)) if (entry_vid(e) == 707) relayed707++;
        free(c);
        check(relayed707 == 0, "a vehicle under an appearance rule is not relayed");
        SwVehicleRemoved gone{}; gone.size = sizeof gone; gone.vehicle_id = 707; gone.scope = SWPLUGIN_REMOVE_WORLD; gone.tick = 220; gone.peer_id = 321;
        host.dispatch_removed(gone);
        check(compat.removedCalls == 1 && compat.removedVehicle == 707 && compat.removedScope == SWPLUGIN_REMOVE_WORLD &&
              relay.appearances.rules.count(707) == 0,
              "on_vehicle_removed (WORLD): the plug-in is told and the vehicle's rule ends");
        compat.action = "self_offset"; host.ipc("{\"cmd\":\"compat.run\"}");
        compat.action = "clear"; host.ipc("{\"cmd\":\"compat.run\"}");
        check(compat.lastResult == SWPLUGIN_OK && relay.appearances.rules.count(707) == 0, "set_appearance CLEAR removes the rule");

        // status: the row's key, label and value, and the data field, keep their names
        json::JsonW js; js.obj(); host.write_status_items(js); js.end();
        check(js.out.find("\"rows\":[{\"key\":\"state\",\"label\":\"状態\",\"value\":\"running\"}]") != std::string::npos,
              "status rows: key, label and value keep their names");
        check(js.out.find("\"data\":{\"calls\":3}") != std::string::npos, "status data: the written field keeps its name and value");

        // Unload: close_external ends every source while the send hook is still there, so B's stop goes out (flag 1 at
        // its own X) on its next native entry; new poses are refused meanwhile.
        observe_native(relay, 555, 88, 330, 294, 0);
        compat.action = "external"; compat.poseTick = 335; compat.poseX = 30; host.ipc("{\"cmd\":\"compat.run\"}");
        const bool heldAgain = compat.lastResult == SWPLUGIN_OK && relay.srcs[88].extTick == 335;
        std::vector<uint8_t> f335 = wire_type8(335);
        uint8_t* c335 = relay18::apply_type8(relay, rp, 321, 335, f335.data(), (uint32_t)f335.size(), nc); free(c335);
        const uint32_t runningBefore = relay18::pending_ext_stops(relay);
        host.close_external();
        check(heldAgain && runningBefore == 1 && relay.srcs[88].extTick == 0 && relay18::pending_ext_stops(relay) == 1,
              "close_external: every source ends; the run on B still owes its stop");
        compat.action = "external"; compat.poseTick = 340; compat.poseX = 30; host.ipc("{\"cmd\":\"compat.run\"}");
        check(compat.lastResult == SWPLUGIN_E_PHASE && relay.srcs[88].extTick == 0, "close_external: a new pose is refused");
        std::vector<uint8_t> n345 = wire_ch2(345, wire_entry(88, 294, 0, 0));
        rec::Entry18 e345[4]; rec::Walk18 w345 = rec::walk18(n345.data() + 8, (int)n345.size() - 8, e345, 4);
        uint32_t c345n = 0; bool stopOut = false;
        if (uint8_t* c345 = relay18::on_ch2(relay, rp, 321, n345.data(), (uint32_t)n345.size(), e345, w345.entries, c345n)) {
            rec::Entry18 e2[4]; rec::Walk18 w2 = rec::walk18(c345 + 8, (int)c345n - 8, e2, 4);
            stopOut = w2.full && w2.entries == 1 && e2[0].flag == 1 && e2[0].gap == 294; free(c345);
        }
        check(stopOut && relay18::pending_ext_stops(relay) == 0,
              "close_external: B's next native entry carries the stop, and nothing is pending after it");

        SwWorldTick tk{}; tk.size = sizeof tk; tk.known = 1; tk.tick = 500; tk.generation = 2;
        host.dispatch_tick(tk);
        check(compat.tickCalls == 1 && compat.tickSeen == 500 && compat.tickGeneration == 2,
              "on_tick: the plug-in gets the tick and its generation");
        SwWorldReset rs{}; rs.size = sizeof rs; rs.reason = SWPLUGIN_RESET_REWIND; rs.previous_tick = 500; rs.new_tick = 3; rs.generation = 3;
        host.dispatch_reset(rs);
        check(compat.resetCalls == 1 && compat.resetReason == SWPLUGIN_RESET_REWIND && compat.resetNewTick == 3 && compat.resetGeneration == 3,
              "on_world_reset: the plug-in gets the reason, the new tick and the generation");
        host.shutdown_all();
        check(compat.shutdownCalls == 1, "shutdown: the fixture is shut down once");
    }

    if (failures) { std::printf("RESULT: FAIL (%d checks)\n", failures); return 2; }
    std::puts("RESULT: ok"); return 0;
}
