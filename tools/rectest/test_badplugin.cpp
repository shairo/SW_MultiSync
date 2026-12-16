// Test plug-ins for the host's loader, configuration and screen checks. Each TEST_PLUGIN_KIND is one small DLL
// that test_plugin_dllload.cpp loads through the real swhook.dll. No product plug-in is built or linked here.
#include "../../src/pluginapi/swplugin.h"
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
#elif TEST_PLUGIN_KIND == 26
#define PLUGIN_ID "cfgmismatch"
#define PLUGIN_NAME "Config table mismatch"
#define DEP_ID nullptr
#define DEP_OPTIONAL 0
#define DEP_MAJOR 1
#elif TEST_PLUGIN_KIND == 27
#define PLUGIN_ID "cfgprobe"
#define PLUGIN_NAME "Config and command probe"
#define DEP_ID nullptr
#define DEP_OPTIONAL 0
#define DEP_MAJOR 1
#elif TEST_PLUGIN_KIND == 28
#define PLUGIN_ID "tblcons"
#define PLUGIN_NAME "Table consumer"
#define DEP_ID "tblprov"
#define DEP_OPTIONAL 0
#define DEP_MAJOR 1
#elif TEST_PLUGIN_KIND == 29
#define PLUGIN_ID "tblprov"
#define PLUGIN_NAME "Table provider"
#define DEP_ID nullptr
#define DEP_OPTIONAL 0
#define DEP_MAJOR 1
#elif TEST_PLUGIN_KIND == 30
#define PLUGIN_ID "tblprov"
#define PLUGIN_NAME "Table provider without the table"
#define DEP_ID nullptr
#define DEP_OPTIONAL 0
#define DEP_MAJOR 1
#elif TEST_PLUGIN_KIND == 31
#define PLUGIN_ID "tblprov"
#define PLUGIN_NAME "Table provider with an old table version"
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

// The interface table that kind 29 (and the old-version kind 31) provides and kind 28 requires. Its layout is local to
// this test; the host only copies the pointer and the size.
struct TblTableV1 {
    uint32_t size;
    uint32_t reserved;
    SwResult (SWPLUGIN_CALL *ping)(uint32_t value);
};
SwResult SWPLUGIN_CALL ping_impl(uint32_t value) { return value == 0 ? SWPLUGIN_OK : SWPLUGIN_E_INVALID; }
const TblTableV1 g_orders = { sizeof(TblTableV1), 0, ping_impl };
SwResult SWPLUGIN_CALL visit_orders(void*, const SwInterfaceView* view) {
    if (!view || !view->table || view->table_bytes < sizeof(TblTableV1)) return SWPLUGIN_E_INVALID;
    return SWPLUGIN_OK;
}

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
// The settings of this fixture: swplugin_config_table exports them and swplugin_init registers the same items.
std::vector<SwConfigDef> g_table;
const std::vector<SwConfigDef>& config_table() {
    if (g_table.empty()) {
        if (TEST_PLUGIN_KIND == 27) {
            // seven Japanese-only switches: alpha and beta start on, the rest off
            static const char* keys[] = { "alpha", "beta", "gamma", "delta", "epsilon", "zeta", "eta" };
            static const char* labels[] = { "設定一", "設定二", "設定三", "設定四", "設定五", "設定六", "設定七" };
            for (int i = 0; i < 7; ++i)
                g_table.push_back(make_config(SWPLUGIN_CFG_BOOL, keys[i], labels[i], "試験用の設定です。",
                                              i < 2 ? 1 : 0, 0, 1));
        } else if (TEST_PLUGIN_KIND == 28) {
            g_table.push_back(make_config(SWPLUGIN_CFG_BOOL, "enabled", "検査設定", "テスト用の設定です。", 1, 0, 1));
            g_table.push_back(make_config(SWPLUGIN_CFG_F64, "depth", "深さ", "0 から 10000 の小数です。", 300, 0, 10000));
            g_table.push_back(make_config(SWPLUGIN_CFG_F64, "trail", "尾の長さ", "0 から 100 の小数です。", 5, 0, 100));
            g_table.push_back(make_config(SWPLUGIN_CFG_I32, "stale", "期限", "1 から 100000 の整数です。", 300, 1, 100000));
        } else {
            g_table.push_back(make_config(SWPLUGIN_CFG_BOOL, "enabled", "検査設定", "テスト用の設定です。", 0, 0, 1));
            if (TEST_PLUGIN_KIND == 21) {
                g_table.push_back(make_config(SWPLUGIN_CFG_I32, "count", "件数", "0 から 10 の整数です。", 3, 0, 10));
                g_table.push_back(make_config(SWPLUGIN_CFG_F64, "ratio", "割合", "0 から 1 の小数です。", 0.5, 0, 1));
            }
        }
    }
    return g_table;
}
// The status rows of kind 27: Japanese labels, values written on every status request.
const char* const kRowKeys[] = { "row1", "row2", "row3", "row4", "row5", "row6" };
const char* const kRowLabels[] = { "項目一", "項目二", "項目三", "項目四", "項目五", "項目六" };

void SWPLUGIN_CALL shutdown(void* p) {
    Context* c = static_cast<Context*>(p); if (c) { trace("shutdown"); delete c; }
}
void SWPLUGIN_CALL on_config(void* p, const SwConfigChange* change) {
    Context* c = static_cast<Context*>(p); if (!c || !change) return;
    ++c->configCalls; c->lastReason = change->reason; trace("config");
}
SwResult SWPLUGIN_CALL on_ipc(void* p, const SwIpcRequest* req) {
    Context* c = static_cast<Context*>(p); if (!c || !req) return SWPLUGIN_E_INVALID;
    const std::string line(req->line.data ? req->line.data : "", req->line.bytes);
    if (line.find("\"tc\"") == std::string::npos) {
        // the plug-in's own reason, written once: the host replies with this single "error" key
        SwValue reason{}; reason.size = sizeof reason; reason.type = SWPLUGIN_VALUE_TEXT;
        static const char message[] = "tc が必要です";
        reason.text = text(message);
        SwText key = text("error");
        c->host->write_field(c->host->host_context, req->reply, &key, &reason);
        return SWPLUGIN_E_INVALID;
    }
    SwValue zero{}; zero.size = sizeof zero; zero.type = SWPLUGIN_VALUE_U64; zero.u64 = 0;
    SwText records = text("records"), fed = text("fed");
    if (c->host->write_field(c->host->host_context, req->reply, &records, &zero) != SWPLUGIN_OK) return SWPLUGIN_E_INTERNAL;
    if (c->host->write_field(c->host->host_context, req->reply, &fed, &zero) != SWPLUGIN_OK) return SWPLUGIN_E_INTERNAL;
    return SWPLUGIN_OK;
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
    if (TEST_PLUGIN_KIND == 27) {
        // the diagnostics a screen shows: a receive age and a sent count, but no "unsent age" field
        SwValue age{}; age.size = sizeof age; age.type = SWPLUGIN_VALUE_U64; age.u64 = 0;
        SwText ageKey = text("receiveAgeMs"); c->host->write_field(c->host->host_context, sink, &ageKey, &age);
        SwText sentKey = text("sentEntries"); c->host->write_field(c->host->host_context, sink, &sentKey, &age);
        for (int i = 0; i < 6; ++i) {
            SwText rowKey = text(kRowKeys[i]), rowValue = text("0");
            c->host->write_row(c->host->host_context, sink, &rowKey, &rowValue);
        }
    }
}
SwResult describe_impl(SwPluginInfo* out) {
    if (!out || out->size < sizeof(SwPluginInfo)) return SWPLUGIN_E_INVALID;
    setup_dependency(); trace("describe");
    SwPluginInfo info{}; info.size = sizeof info; info.required_major = SWPLUGIN_ABI_MAJOR;
    info.required_minor = SWPLUGIN_ABI_MINOR; info.version = SwVersion{ sizeof(SwVersion), 1, 0, 0 };
    info.id = text(PLUGIN_ID); info.name = text(PLUGIN_NAME);
    if (TEST_PLUGIN_KIND == 5) info.required_major = SWPLUGIN_ABI_MAJOR + 1;
    if (TEST_PLUGIN_KIND == 30) info.required_minor = 0;   // an older ABI minor, as an old provider reports it
    if (DEP_ID) { info.dependency_count = 1; info.dependencies = &g_dependency; }
    *out = info; return SWPLUGIN_OK;
}
SwResult init_impl(const SwHostApi* h, SwPluginApi* out) {
    if (!h || !out || out->size < sizeof(SwPluginApi)) return SWPLUGIN_E_ABI;
    trace("init");
    if (TEST_PLUGIN_KIND == 4) return SWPLUGIN_E_INTERNAL;
#if TEST_PLUGIN_KIND == 28 && defined(TEST_TBL_INITFAIL)
    return SWPLUGIN_E_INTERNAL;   // the consumer fails after its dependency is active
#endif
#if TEST_PLUGIN_KIND == 28
    {
        // the required table: a missing or too-old one is returned as the host's own result (NOT_FOUND or ABI)
        SwText provider = text("tblprov"), name = text("orders");
        SwVersion minimum{ sizeof(SwVersion), 1, 0, 0 };
        SwResult ir = h->with_interface(h->host_context, &provider, &name, &minimum, sizeof(TblTableV1), visit_orders, nullptr);
        if (ir != SWPLUGIN_OK) return ir;
    }
#endif
#if TEST_PLUGIN_KIND == 29 || TEST_PLUGIN_KIND == 31
    {
        SwInterfaceDef d{}; d.size = sizeof d; d.table_bytes = sizeof g_orders;
#if TEST_PLUGIN_KIND == 31
        d.version = SwVersion{ sizeof(SwVersion), 0, 9, 0 };
#else
        d.version = SwVersion{ sizeof(SwVersion), 1, 0, 0 };
#endif
        d.name = text("orders"); d.table = &g_orders; d.provider_context = nullptr;
        SwResult ir = h->register_interface(h->host_context, &d); if (ir != SWPLUGIN_OK) return ir;
    }
#endif
    Context* c = new Context(); c->host = h; c->id = PLUGIN_ID;
    SwResult r = SWPLUGIN_OK;
    for (const SwConfigDef& d : config_table()) if (r == SWPLUGIN_OK) r = h->register_config(h->host_context, &d);
    if (r != SWPLUGIN_OK) { delete c; return r; }
    if (TEST_PLUGIN_KIND == 27) {
        SwText command = text("cfgprobe.frames");
        r = h->register_command(h->host_context, &command);
        if (r != SWPLUGIN_OK) { delete c; return r; }
        for (int i = 0; i < 6; ++i) {
            SwStatusRow row{}; row.size = sizeof row; row.key = text(kRowKeys[i]); row.label = text(kRowLabels[i]);
            r = h->register_status_row(h->host_context, &row);
            if (r != SWPLUGIN_OK) { delete c; return r; }
        }
    }
    SwPluginApi api{}; api.size = sizeof api; api.plugin_context = c; api.shutdown = shutdown;
    api.on_config = on_config; api.on_status = on_status; api.on_ipc = on_ipc; *out = api; return SWPLUGIN_OK;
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
    table.id = text(PLUGIN_ID); table.version = SwVersion{ sizeof(SwVersion), 1, 0, 0 };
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
