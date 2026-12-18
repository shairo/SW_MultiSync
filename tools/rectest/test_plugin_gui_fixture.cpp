#include "../../src/pluginapi/swplugin_gui.h"
#include <cstdio>
#include <cstring>
#include <new>

#ifndef TEST_GUI_VARIANT
#define TEST_GUI_VARIANT 0
#endif
// The product version of the whole DLL (describe, config table and screen): 1.TEST_FIX_MINOR.TEST_FIX_PATCH.
#ifndef TEST_FIX_MINOR
#define TEST_FIX_MINOR 2u
#endif
#ifndef TEST_FIX_PATCH
#define TEST_FIX_PATCH 3u
#endif
#ifndef TEST_FIX_LEVEL_DEFAULT   // a patch release that (against the rule) changed a default
#define TEST_FIX_LEVEL_DEFAULT 5
#endif
#ifndef TEST_PLUGIN_ID
#define TEST_PLUGIN_ID "fixture"
#endif

namespace {
void trace(const char* event) {
    char path[2048]{}; DWORD n = GetEnvironmentVariableA("PLUGIN_GUI_TRACE", path, sizeof path);
    if (!n || n >= sizeof path) return;
    FILE* f = nullptr; if (fopen_s(&f, path, "ab") || !f) return;
    fprintf(f, "%s|%lu\r\n", event, (unsigned long)GetCurrentThreadId()); fclose(f);
}
struct Context { HWND child = nullptr; };
SwResult SWPLUGIN_CALL create(const SwPluginGuiCreate* input, SwPluginGuiView* output) {
    if (!input || !output) return SWPLUGIN_E_INVALID;
    trace("create");
    Context* context = new (std::nothrow) Context(); if (!context) return SWPLUGIN_E_INTERNAL;
    context->child = CreateWindowExW(0, L"STATIC", L"test view", WS_CHILD, 0, 0, 10, 10,
        input->parent, nullptr, input->module, nullptr);
    if (!context->child) { delete context; return SWPLUGIN_E_INTERNAL; }
    output->child = context->child; output->view_context = context; return SWPLUGIN_OK;
}
void SWPLUGIN_CALL layout(void*, const SwPluginGuiLayout*) { trace("layout"); }
void SWPLUGIN_CALL update(void*, const SwPluginGuiSnapshot*) { trace("update"); }
void SWPLUGIN_CALL visible(void*, uint32_t value) { trace(value ? "visible:1" : "visible:0"); }
void SWPLUGIN_CALL connected(void*, uint32_t value) { trace(value ? "connected:1" : "connected:0"); }
void SWPLUGIN_CALL destroy(void* raw) {
    trace("destroy"); Context* context = static_cast<Context*>(raw);
    if (context) { if (context->child) DestroyWindow(context->child); delete context; }
}
}

#if defined(TEST_GUI_SERVER)
// The server-loadable variant: five switches the settings-screen test changes. The screen and the server register
// the same table, in the same order, from this one definition.
const char* const kServerKeys[5] = { "keyA", "keyB", "keyC", "keyD", "keyE" };
const char* const kServerLabels[5] = { "切替A", "切替B", "切替C", "切替D", "切替E" };
SwConfigDef* server_items() {
    static SwConfigDef items[5]{};
    for (int i = 0; i < 5; ++i) {
        items[i].size = sizeof(SwConfigDef); items[i].type = SWPLUGIN_CFG_BOOL; items[i].flags = SWPLUGIN_CFG_SHOW;
        items[i].key = SwText{ sizeof(SwText), (uint32_t)std::strlen(kServerKeys[i]), kServerKeys[i] };
        items[i].label = SwText{ sizeof(SwText), (uint32_t)std::strlen(kServerLabels[i]), kServerLabels[i] };
        items[i].help = SwText{ sizeof(SwText), 0, nullptr };
        items[i].default_value = 0; items[i].min_value = 0; items[i].max_value = 1;
    }
    return items;
}
void SWPLUGIN_CALL server_shutdown(void*) { trace("server.shutdown"); }
#endif

// Side-effect free, as the offline scan requires (no trace: the GUI's load path never calls it anyway).
SWPLUGIN_EXPORT SwResult SWPLUGIN_CALL swplugin_describe(SwPluginInfo* out) {
    if (!out || out->size < sizeof(SwPluginInfo)) return SWPLUGIN_E_INVALID;
    static const char id[] = TEST_PLUGIN_ID, name[] = "Fixture";
    out->version = SwVersion{ sizeof(SwVersion), 1, TEST_FIX_MINOR, TEST_FIX_PATCH };
    out->id = SwText{ sizeof(SwText), (uint32_t)(sizeof(id) - 1), id };
    out->name = SwText{ sizeof(SwText), (uint32_t)(sizeof(name) - 1), name };
    out->dependencies = nullptr; out->dependency_count = 0;
#if defined(TEST_GUI_SERVER)
    out->required_major = SWPLUGIN_ABI_MAJOR; out->required_minor = SWPLUGIN_ABI_MINOR;
#endif
    return SWPLUGIN_OK;
}
SWPLUGIN_EXPORT SwResult SWPLUGIN_CALL swplugin_init(const SwHostApi* h, SwPluginApi* out) {
#if defined(TEST_GUI_SERVER)
    if (!h || !out || out->size < sizeof(SwPluginApi)) return SWPLUGIN_E_INVALID;
    SwConfigDef* items = server_items();
    for (int i = 0; i < 5; ++i) {
        SwResult r = h->register_config(h->host_context, &items[i]);
        if (r != SWPLUGIN_OK) return r;
    }
    SwPluginApi api{}; api.size = sizeof api; api.shutdown = server_shutdown;
    *out = api; return SWPLUGIN_OK;
#else
    (void)h; (void)out; trace("server.init"); return SWPLUGIN_E_INVALID;
#endif
}
SWPLUGIN_EXPORT SwResult SWPLUGIN_CALL swplugin_config_table(SwConfigTable* out) {
    if (!out || out->size < sizeof(SwConfigTable)) return SWPLUGIN_E_INVALID;
#if defined(TEST_GUI_SERVER)
    SwConfigTable server{}; server.size = sizeof server; server.count = 5; server.items = server_items();
    static const char serverId[] = TEST_PLUGIN_ID;
    server.id = SwText{ sizeof(SwText), (uint32_t)(sizeof(serverId) - 1), serverId };
    server.version = SwVersion{ sizeof(SwVersion), 1, TEST_FIX_MINOR, TEST_FIX_PATCH };
    *out = server; return SWPLUGIN_OK;
#endif
    static const char id[] = TEST_PLUGIN_ID;
    static const char key[] = "enabled", label[] = "有効", help[] = "";
    static const char key2[] = "level", label2[] = "段階";
    static SwConfigDef items[2]{};
    items[0].size = sizeof(SwConfigDef); items[0].type = SWPLUGIN_CFG_BOOL; items[0].flags = SWPLUGIN_CFG_SHOW;
    items[0].key = SwText{ sizeof(SwText), (uint32_t)(sizeof(key) - 1), key };
    items[0].label = SwText{ sizeof(SwText), (uint32_t)(sizeof(label) - 1), label };
    items[0].help = SwText{ sizeof(SwText), 0, nullptr };
    items[0].default_value = 1; items[0].min_value = 0; items[0].max_value = 1;
    items[1].size = sizeof(SwConfigDef); items[1].type = SWPLUGIN_CFG_I32; items[1].flags = SWPLUGIN_CFG_SHOW;
    items[1].key = SwText{ sizeof(SwText), (uint32_t)(sizeof(key2) - 1), key2 };
    items[1].label = SwText{ sizeof(SwText), (uint32_t)(sizeof(label2) - 1), label2 };
    items[1].help = SwText{ sizeof(SwText), 0, nullptr };
    items[1].default_value = TEST_FIX_LEVEL_DEFAULT; items[1].min_value = 0; items[1].max_value = 100;
    SwConfigTable table{}; table.size = sizeof table; table.count = 2; table.items = items;
    table.id = SwText{ sizeof(SwText), (uint32_t)(sizeof(id) - 1), id };
    table.version = SwVersion{ sizeof(SwVersion), 1, TEST_FIX_MINOR, TEST_FIX_PATCH };
    *out = table; return SWPLUGIN_OK;
}

#if !defined(TEST_MISSING_GUI)
SWPLUGIN_GUI_EXPORT SwResult SWPLUGIN_CALL swplugin_gui_init(SwPluginGuiApi* output) {
    if (!output) return SWPLUGIN_E_INVALID;
    SwPluginGuiApi api{}; api.size = sizeof api;
    api.required_major = TEST_GUI_VARIANT == 3 ? 99u : SWPLUGIN_GUI_ABI_MAJOR;
    api.required_minor = SWPLUGIN_GUI_ABI_MINOR;
#if TEST_GUI_VARIANT == 1
    static const char id[] = "other";
#else
    static const char id[] = TEST_PLUGIN_ID;
#endif
    api.plugin_id = SwText{ sizeof(SwText), (uint32_t)(sizeof(id) - 1), id };
    api.plugin_version = SwVersion{ sizeof(SwVersion), 1, TEST_FIX_MINOR, TEST_GUI_VARIANT == 2 ? 4u : TEST_FIX_PATCH };
    api.create = create; api.layout = layout; api.update = update;
    api.set_visible = visible; api.set_connected = connected; api.destroy = destroy;
    *output = api; return SWPLUGIN_OK;
}
#endif
