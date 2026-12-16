// What the GUI knows about the server from one poll. Everything is cleared when the server does not answer, so a
// stopped server never leaves "running" flags behind (they would reach the plug-in screens as HOOKED / RELAY).
#pragma once
#include <cstdint>
#include <string>
#include <windows.h>
#include "../common/json.h"
#include "../pluginapi/swplugin_gui.h"

namespace link_state {

struct Flags {
    bool dllUp = false, hooked = false, relay = false, capturing = false;
};

// statusOk: the server answered "status" with ok. Without an answer every flag is false.
inline Flags from_status(bool statusOk, const std::string& status) {
    Flags f;
    if (!statusOk) return f;
    f.dllUp = true;
    json::get_bool(status.c_str(), "hooked", f.hooked);
    json::get_bool(status.c_str(), "relay", f.relay);
    json::get_bool(status.c_str(), "capturing", f.capturing);
    return f;
}

// The plug-in screens' snapshot flags (plugin-api.md): HOOKED means the server is running and answering.
inline uint32_t snapshot_flags(const Flags& f) {
    return (f.hooked ? SWPLUGIN_GUI_SNAPSHOT_HOOKED : 0u) | (f.relay ? SWPLUGIN_GUI_SNAPSHOT_RELAY : 0u);
}

// Whether this GUI's folder is the server's settings folder (config.root), from one poll's status.
//  unsupported: the DLL predates config.root (no configDir in its status); teaching would only get "unknown cmd".
//  teach: this server instance has not confirmed this GUI's folder yet, so the GUI teaches it now (once per instance).
//  foreign: confirmed before, but the server now reports another folder (a second GUI taught it). The GUI then saves
//           nothing and does not teach again, so two GUIs do not take the folder from each other on every poll.
struct Root {
    bool unsupported = false, teach = false, foreign = false;
};
inline std::wstring wide_utf8(const std::string& s) {
    if (s.empty()) return std::wstring();
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0);
    std::wstring w(n > 0 ? n : 0, L'\0');
    if (n > 0) MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), &w[0], n);
    return w;
}
inline Root root_state(const std::string& statusInstance, const std::string& statusDir, const std::string& rootedInstance,
                       const std::wstring& guiFolder) {
    Root r;
    r.unsupported = statusDir.empty();
    if (statusInstance.empty() || r.unsupported) return r;
    if (rootedInstance != statusInstance) { r.teach = true; return r; }
    r.foreign = _wcsicmp(wide_utf8(statusDir).c_str(), guiFolder.c_str()) != 0;
    return r;
}

} // namespace link_state
