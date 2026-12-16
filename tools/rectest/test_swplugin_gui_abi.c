#include "../../src/pluginapi/swplugin_gui.h"
#include <stddef.h>
#include <stdio.h>

typedef char assert_gui_layout_size[(sizeof(SwPluginGuiLayout) == 32) ? 1 : -1];
typedef char assert_gui_layout_offsets[(offsetof(SwPluginGuiLayout, font) == 16 &&
    offsetof(SwPluginGuiLayout, heading_font) == 24) ? 1 : -1];
typedef char assert_gui_snapshot_size[(sizeof(SwPluginGuiSnapshot) == 40) ? 1 : -1];
typedef char assert_gui_snapshot_offsets[(offsetof(SwPluginGuiSnapshot, plugin_status_json) == 8 &&
    offsetof(SwPluginGuiSnapshot, plugin_config_json) == 24) ? 1 : -1];
typedef char assert_gui_host_size[(sizeof(SwPluginGuiHost) == 56) ? 1 : -1];
typedef char assert_gui_host_offsets[(offsetof(SwPluginGuiHost, gui_context) == 16 &&
    offsetof(SwPluginGuiHost, call_ipc) == 24 && offsetof(SwPluginGuiHost, log) == 40 &&
    offsetof(SwPluginGuiHost, confirm) == 48) ? 1 : -1];
typedef char assert_gui_create_size[(sizeof(SwPluginGuiCreate) == 64) ? 1 : -1];
typedef char assert_gui_create_offsets[(offsetof(SwPluginGuiCreate, parent) == 8 &&
    offsetof(SwPluginGuiCreate, module) == 16 && offsetof(SwPluginGuiCreate, layout) == 24 &&
    offsetof(SwPluginGuiCreate, host) == 56) ? 1 : -1];
typedef char assert_gui_view_size[(sizeof(SwPluginGuiView) == 24) ? 1 : -1];
typedef char assert_gui_view_offsets[(offsetof(SwPluginGuiView, child) == 8 &&
    offsetof(SwPluginGuiView, view_context) == 16) ? 1 : -1];
typedef char assert_gui_api_size[(sizeof(SwPluginGuiApi) == 96) ? 1 : -1];
typedef char assert_gui_api_offsets[(offsetof(SwPluginGuiApi, plugin_id) == 16 &&
    offsetof(SwPluginGuiApi, plugin_version) == 32 && offsetof(SwPluginGuiApi, create) == 48 &&
    offsetof(SwPluginGuiApi, destroy) == 88) ? 1 : -1];

int main(void) {
    int ok = sizeof(SwPluginGuiLayout) + sizeof(SwPluginGuiSnapshot) + sizeof(SwPluginGuiHost) +
        sizeof(SwPluginGuiCreate) + sizeof(SwPluginGuiView) + sizeof(SwPluginGuiApi) == 312;
    puts(ok ? "RESULT: ok" : "RESULT: FAIL");
    return ok ? 0 : 1;
}
