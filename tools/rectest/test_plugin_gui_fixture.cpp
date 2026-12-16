#include "../../src/pluginapi/swplugin_gui.h"
#include <cstdio>
#include <new>

#ifndef TEST_GUI_VARIANT
#define TEST_GUI_VARIANT 0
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

// Side-effect free, as the offline scan requires (no trace: the GUI's load path never calls it anyway).
SWPLUGIN_EXPORT SwResult SWPLUGIN_CALL swplugin_describe(SwPluginInfo* out) {
    if (!out || out->size < sizeof(SwPluginInfo)) return SWPLUGIN_E_INVALID;
    static const char id[] = TEST_PLUGIN_ID, name[] = "Fixture";
    out->version = SwVersion{ sizeof(SwVersion), 1, 2, 3 };
    out->id = SwText{ sizeof(SwText), (uint32_t)(sizeof(id) - 1), id };
    out->name = SwText{ sizeof(SwText), (uint32_t)(sizeof(name) - 1), name };
    out->dependencies = nullptr; out->dependency_count = 0;
    return SWPLUGIN_OK;
}
SWPLUGIN_EXPORT SwResult SWPLUGIN_CALL swplugin_init(const SwHostApi*, SwPluginApi*) { trace("server.init"); return SWPLUGIN_E_INVALID; }
SWPLUGIN_EXPORT SwResult SWPLUGIN_CALL swplugin_config_table(SwConfigTable* out) {
    if (!out || out->size < sizeof(SwConfigTable)) return SWPLUGIN_E_INVALID;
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
    items[1].default_value = 5; items[1].min_value = 0; items[1].max_value = 100;
    SwConfigTable table{}; table.size = sizeof table; table.count = 2; table.items = items;
    table.id = SwText{ sizeof(SwText), (uint32_t)(sizeof(id) - 1), id };
    table.version = SwVersion{ sizeof(SwVersion), 1, 2, 3 };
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
    api.plugin_version = SwVersion{ sizeof(SwVersion), 1, 2, TEST_GUI_VARIANT == 2 ? 4u : 3u };
    api.create = create; api.layout = layout; api.update = update;
    api.set_visible = visible; api.set_connected = connected; api.destroy = destroy;
    *output = api; return SWPLUGIN_OK;
}
#endif
