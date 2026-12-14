#include "../../src/pluginapi/swplugin_gui.h"
#include <cstdio>
#include <new>

#ifndef TEST_GUI_VARIANT
#define TEST_GUI_VARIANT 0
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

SWPLUGIN_EXPORT SwResult SWPLUGIN_CALL swplugin_describe(SwPluginInfo*) { trace("server.describe"); return SWPLUGIN_E_INVALID; }
SWPLUGIN_EXPORT SwResult SWPLUGIN_CALL swplugin_init(const SwHostApi*, SwPluginApi*) { trace("server.init"); return SWPLUGIN_E_INVALID; }

#if !defined(TEST_MISSING_GUI)
SWPLUGIN_GUI_EXPORT SwResult SWPLUGIN_CALL swplugin_gui_init(SwPluginGuiApi* output) {
    if (!output) return SWPLUGIN_E_INVALID;
    SwPluginGuiApi api{}; api.size = sizeof api;
    api.required_major = TEST_GUI_VARIANT == 3 ? 99u : SWPLUGIN_GUI_ABI_MAJOR;
    api.required_minor = SWPLUGIN_GUI_ABI_MINOR;
#if TEST_GUI_VARIANT == 1
    static const char id[] = "other";
#else
    static const char id[] = "fixture";
#endif
    api.plugin_id = SwText{ sizeof(SwText), (uint32_t)(sizeof(id) - 1), id };
    api.plugin_version = SwVersion{ sizeof(SwVersion), 1, 2, TEST_GUI_VARIANT == 2 ? 4u : 3u };
    api.create = create; api.layout = layout; api.update = update;
    api.set_visible = visible; api.set_connected = connected; api.destroy = destroy;
    *output = api; return SWPLUGIN_OK;
}
#endif
