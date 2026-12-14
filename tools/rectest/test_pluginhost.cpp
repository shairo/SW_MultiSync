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
}

int main() {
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

    if (failures) { std::printf("RESULT: FAIL (%d checks)\n", failures); return 2; }
    std::puts("RESULT: ok"); return 0;
}
