#include "../../src/pluginapi/swplugin.h"
#include "../../plugins/webmap/fake_orders_api.h"
#include <windows.h>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#if TEST_PLUGIN_KIND == 1
#define PLUGIN_ID "provider"
#define PLUGIN_NAME "Provider"
#define DEP_ID nullptr
#define DEP_OPTIONAL 0
#define DEP_MAJOR 1
#elif TEST_PLUGIN_KIND == 2
#define PLUGIN_ID "dependent"
#define PLUGIN_NAME "Dependent"
#define DEP_ID "provider"
#define DEP_OPTIONAL 0
#define DEP_MAJOR 1
#elif TEST_PLUGIN_KIND == 3
#define PLUGIN_ID "independent"
#define PLUGIN_NAME "Independent"
#define DEP_ID nullptr
#define DEP_OPTIONAL 0
#define DEP_MAJOR 1
#elif TEST_PLUGIN_KIND == 4
#define PLUGIN_ID "initfail"
#define PLUGIN_NAME "Init failure"
#define DEP_ID nullptr
#define DEP_OPTIONAL 0
#define DEP_MAJOR 1
#elif TEST_PLUGIN_KIND == 5
#define PLUGIN_ID "badabi"
#define PLUGIN_NAME "Bad ABI"
#define DEP_ID nullptr
#define DEP_OPTIONAL 0
#define DEP_MAJOR 1
#elif TEST_PLUGIN_KIND == 6
#define PLUGIN_ID "provider"
#define PLUGIN_NAME "Old provider"
#define DEP_ID nullptr
#define DEP_OPTIONAL 0
#define DEP_MAJOR 1
#elif TEST_PLUGIN_KIND == 7
#define PLUGIN_ID "lowdep"
#define PLUGIN_NAME "Version dependent"
#define DEP_ID "provider"
#define DEP_OPTIONAL 0
#define DEP_MAJOR 2
#elif TEST_PLUGIN_KIND == 8
#define PLUGIN_ID "missingdep"
#define PLUGIN_NAME "Missing dependency"
#define DEP_ID "absent"
#define DEP_OPTIONAL 0
#define DEP_MAJOR 1
#elif TEST_PLUGIN_KIND == 9
#define PLUGIN_ID "selfcycle"
#define PLUGIN_NAME "Self cycle"
#define DEP_ID "selfcycle"
#define DEP_OPTIONAL 0
#define DEP_MAJOR 1
#elif TEST_PLUGIN_KIND == 10
#define PLUGIN_ID "cycle_a"
#define PLUGIN_NAME "Cycle A"
#define DEP_ID "cycle_b"
#define DEP_OPTIONAL 0
#define DEP_MAJOR 1
#elif TEST_PLUGIN_KIND == 11
#define PLUGIN_ID "cycle_b"
#define PLUGIN_NAME "Cycle B"
#define DEP_ID "cycle_a"
#define DEP_OPTIONAL 0
#define DEP_MAJOR 1
#elif TEST_PLUGIN_KIND == 12
#define PLUGIN_ID "cycle_tail"
#define PLUGIN_NAME "Cycle tail"
#define DEP_ID "cycle_a"
#define DEP_OPTIONAL 0
#define DEP_MAJOR 1
#elif TEST_PLUGIN_KIND == 13
#define PLUGIN_ID "optional_a"
#define PLUGIN_NAME "Optional A"
#define DEP_ID "optional_b"
#define DEP_OPTIONAL 1
#define DEP_MAJOR 1
#elif TEST_PLUGIN_KIND == 14
#define PLUGIN_ID "optional_b"
#define PLUGIN_NAME "Optional B"
#define DEP_ID "optional_a"
#define DEP_OPTIONAL 1
#define DEP_MAJOR 1
#elif TEST_PLUGIN_KIND == 15
#define PLUGIN_ID "optional_missing"
#define PLUGIN_NAME "Optional missing"
#define DEP_ID "absent"
#define DEP_OPTIONAL 1
#define DEP_MAJOR 1
#elif TEST_PLUGIN_KIND == 16
#define PLUGIN_ID "duplicate"
#define PLUGIN_NAME "Duplicate A"
#define DEP_ID nullptr
#define DEP_OPTIONAL 0
#define DEP_MAJOR 1
#elif TEST_PLUGIN_KIND == 17
#define PLUGIN_ID "duplicate"
#define PLUGIN_NAME "Duplicate B"
#define DEP_ID nullptr
#define DEP_OPTIONAL 0
#define DEP_MAJOR 1
#elif TEST_PLUGIN_KIND == 18
#define PLUGIN_ID "dependent_on_initfail"
#define PLUGIN_NAME "Dependent on failed init"
#define DEP_ID "initfail"
#define DEP_OPTIONAL 0
#define DEP_MAJOR 1
#elif TEST_PLUGIN_KIND == 21
#define PLUGIN_ID "configtest"
#define PLUGIN_NAME "Config test"
#define DEP_ID nullptr
#define DEP_OPTIONAL 0
#define DEP_MAJOR 1
#elif TEST_PLUGIN_KIND == 25
#define PLUGIN_ID "optional_low"
#define PLUGIN_NAME "Optional too-old provider"
#define DEP_ID "provider"
#define DEP_OPTIONAL 1
#define DEP_MAJOR 2
#elif TEST_PLUGIN_KIND == 22
#define PLUGIN_ID "sibling"
#define PLUGIN_NAME "Sibling config"
#define DEP_ID nullptr
#define DEP_OPTIONAL 0
#define DEP_MAJOR 1
#elif TEST_PLUGIN_KIND == 23
#define PLUGIN_ID "webmap"
#define PLUGIN_NAME "Legacy WebMap"
#define DEP_ID nullptr
#define DEP_OPTIONAL 0
#define DEP_MAJOR 1
#elif TEST_PLUGIN_KIND == 24
#define PLUGIN_ID "webmap"
#define PLUGIN_NAME "Mismatched WebMap"
#define DEP_ID nullptr
#define DEP_OPTIONAL 0
#define DEP_MAJOR 1
#elif TEST_PLUGIN_KIND == 26
#define PLUGIN_ID "cfgmismatch"
#define PLUGIN_NAME "Config table mismatch"
#define DEP_ID nullptr
#define DEP_OPTIONAL 0
#define DEP_MAJOR 1
#else
#error Unsupported TEST_PLUGIN_KIND
#endif

namespace {
struct Context { const SwHostApi* host = nullptr; std::string id; uint32_t configCalls = 0, lastReason = 0; };
SwText text(const char* s) { return SwText{ sizeof(SwText), s ? (uint32_t)std::strlen(s) : 0, s }; }
void trace(const char* event) {
    FILE* f = std::fopen("plugin_trace.txt", "ab"); if (!f) return;
    std::fprintf(f, "%s:%s\n", event, PLUGIN_ID); std::fclose(f);
}
SwPluginDependency g_dependency{};
SwResult SWPLUGIN_CALL fake_orders_read(void*, uint64_t, WmFakeOrdersSnapshotV1*, WmFakeOrderV1*, uint32_t) {
    return SWPLUGIN_E_INTERNAL;
}
WmFakeOrdersApiV1 g_badFakeOrders{ sizeof(WmFakeOrdersApiV1), 0, fake_orders_read };
void setup_dependency() {
    g_dependency = SwPluginDependency{}; g_dependency.size = sizeof g_dependency;
    g_dependency.flags = DEP_OPTIONAL ? SWPLUGIN_DEP_OPTIONAL : 0;
    g_dependency.id = text(DEP_ID);
    g_dependency.minimum_version = SwVersion{ sizeof(SwVersion), DEP_MAJOR, 0, 0 };
}
SwConfigDef make_config(uint32_t type, const char* key, const char* label, const char* help,
                        double def, double min, double max) {
    SwConfigDef d{}; d.size = sizeof d; d.type = type;
    d.key = text(key); d.label = text(label); d.help = text(help);
    d.default_value = def; d.min_value = min; d.max_value = max;
    return d;
}
// This fixture's settings: swplugin_config_table exports them and swplugin_init registers the same items.
std::vector<SwConfigDef> g_table;
const std::vector<SwConfigDef>& config_table() {
    if (g_table.empty()) {
        g_table.push_back(make_config(SWPLUGIN_CFG_BOOL, "enabled", "検査設定", "テスト用の設定です。", 0, 0, 1));
        if (TEST_PLUGIN_KIND == 21) {
            g_table.push_back(make_config(SWPLUGIN_CFG_I32, "count", "件数", "0 から 10 の整数です。", 3, 0, 10));
            g_table.push_back(make_config(SWPLUGIN_CFG_F64, "ratio", "割合", "0 から 1 の小数です。", 0.5, 0, 1));
        }
    }
    return g_table;
}
void SWPLUGIN_CALL shutdown(void* p) {
    Context* c = static_cast<Context*>(p); if (c) { trace("shutdown"); delete c; }
}
void SWPLUGIN_CALL on_config(void* p, const SwConfigChange* change) {
    Context* c = static_cast<Context*>(p); if (!c || !change) return;
    ++c->configCalls; c->lastReason = change->reason; trace("config");
}
void SWPLUGIN_CALL on_status(void* p, SwWriteSink* sink) {
    Context* c = static_cast<Context*>(p); if (!c) return;
    trace("status_enter");
    SwValue calls{}; calls.size = sizeof calls; calls.type = SWPLUGIN_VALUE_U64; calls.u64 = c->configCalls;
    SwText key = text("configCalls"); SwResult first = c->host->write_field(c->host->host_context, sink, &key, &calls);
    trace(first == SWPLUGIN_OK ? "status_first_ok" : "status_first_fail");
    SwValue reason{}; reason.size = sizeof reason; reason.type = SWPLUGIN_VALUE_U64; reason.u64 = c->lastReason;
    key = text("lastReason"); SwResult second = c->host->write_field(c->host->host_context, sink, &key, &reason);
    trace(second == SWPLUGIN_OK ? "status_second_ok" : "status_second_fail");
}
SwResult describe_impl(SwPluginInfo* out) {
    if (!out || out->size < sizeof(SwPluginInfo)) return SWPLUGIN_E_INVALID;
    setup_dependency(); trace("describe");
    SwPluginInfo info{}; info.size = sizeof info; info.required_major = SWPLUGIN_ABI_MAJOR;
    info.required_minor = SWPLUGIN_ABI_MINOR; info.version = SwVersion{ sizeof(SwVersion), 1, 0, 0 };
    if (TEST_PLUGIN_KIND == 23) { info.required_minor = 0; info.version.minor = 0; }
    if (TEST_PLUGIN_KIND == 24) { info.required_minor = 0; info.version.minor = 1; }
    info.id = text(PLUGIN_ID); info.name = text(PLUGIN_NAME);
    if (TEST_PLUGIN_KIND == 5) info.required_major = SWPLUGIN_ABI_MAJOR + 1;
    if (DEP_ID) { info.dependency_count = 1; info.dependencies = &g_dependency; }
    *out = info; return SWPLUGIN_OK;
}
SwResult init_impl(const SwHostApi* h, SwPluginApi* out) {
    if (!h || !out || out->size < sizeof(SwPluginApi)) return SWPLUGIN_E_ABI;
    trace("init");
    if (TEST_PLUGIN_KIND == 4) return SWPLUGIN_E_INTERNAL;
    if (TEST_PLUGIN_KIND == 24) {
        SwInterfaceDef d{}; d.size = sizeof d; d.table_bytes = sizeof g_badFakeOrders;
        d.version = SwVersion{ sizeof(SwVersion), 0, 9, 0 }; d.name = text("fake_orders");
        d.table = &g_badFakeOrders;
        SwResult ir = h->register_interface(h->host_context, &d); if (ir != SWPLUGIN_OK) return ir;
    }
    Context* c = new Context(); c->host = h; c->id = PLUGIN_ID;
    SwResult r = SWPLUGIN_OK;
    for (const SwConfigDef& d : config_table()) if (r == SWPLUGIN_OK) r = h->register_config(h->host_context, &d);
    if (r != SWPLUGIN_OK) { delete c; return r; }
    SwPluginApi api{}; api.size = sizeof api; api.plugin_context = c; api.shutdown = shutdown;
    api.on_config = on_config; api.on_status = on_status; *out = api; return SWPLUGIN_OK;
}

SwResult table_impl(SwConfigTable* out) {
    if (!out || out->size < sizeof(SwConfigTable)) return SWPLUGIN_E_INVALID;
    static std::vector<SwConfigDef> exported;
    exported = config_table();
#if TEST_PLUGIN_KIND == 26
    exported[0].default_value = 1;   // disagrees with the registration in init: the host must refuse this plug-in
#endif
    SwConfigTable table{}; table.size = sizeof table;
    table.count = (uint32_t)exported.size(); table.items = exported.data();
    table.id = text(PLUGIN_ID); table.version = SwVersion{ sizeof(SwVersion), 1, TEST_PLUGIN_KIND == 24 ? 1u : 0u, 0 };
    *out = table; return SWPLUGIN_OK;
}
}

#if defined(TEST_MISSING_DESCRIBE)
extern "C" __declspec(dllexport) SwResult SWPLUGIN_CALL swplugin_init(const SwHostApi* h, SwPluginApi* o) { return init_impl(h, o); }
#elif defined(TEST_MISSING_INIT)
extern "C" __declspec(dllexport) SwResult SWPLUGIN_CALL swplugin_describe(SwPluginInfo* o) { return describe_impl(o); }
#else
extern "C" __declspec(dllexport) SwResult SWPLUGIN_CALL swplugin_describe(SwPluginInfo* o) { return describe_impl(o); }
extern "C" __declspec(dllexport) SwResult SWPLUGIN_CALL swplugin_init(const SwHostApi* h, SwPluginApi* o) { return init_impl(h, o); }
#endif
#if !defined(TEST_MISSING_TABLE)
extern "C" __declspec(dllexport) SwResult SWPLUGIN_CALL swplugin_config_table(SwConfigTable* o) { return table_impl(o); }
#endif

extern "C" BOOL WINAPI DllMain(HINSTANCE, DWORD, LPVOID) { return TRUE; }
