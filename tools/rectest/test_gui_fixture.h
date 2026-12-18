#pragma once
// The GUI ABI uses a bounded reply buffer even for local configuration requests.
#include "../../src/gui/plugin_gui_host.h"
#include <vector>

namespace test_config {
inline SwResult gui_call(plugin_gui::PluginView& view, const std::string& request, std::string& reply) {
    std::vector<char> buffer(SWPLUGIN_GUI_MAX_REPLY_BYTES);
    uint32_t bytes = 0;
    SwText text{ sizeof(SwText), (uint32_t)request.size(), request.data() };
    SwResult result = view.host.call_ipc(view.host.gui_context, &text, buffer.data(), (uint32_t)buffer.size(), &bytes);
    reply.assign(buffer.data(), result == SWPLUGIN_OK ? bytes : 0);
    return result;
}
}
