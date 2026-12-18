// Owned copies of plug-in declarations shared by the server and GUI hosts.
#pragma once
#include <cstring>
#include <string>
#include <unordered_set>
#include <vector>
#include "../pluginapi/swplugin.h"
#include "../common/json.h"
#include "pluginconfig.h"

namespace plugindecl {

// Windows paths and UTF-8 names used by both hosts.
inline std::wstring from_utf8(const std::string& s) {
    if (s.empty()) return {};
    int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s.data(), (int)s.size(), nullptr, 0);
    if (n <= 0) return {};
    std::wstring out((size_t)n, L'\0');
    MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s.data(), (int)s.size(), &out[0], n);
    return out;
}
inline std::string to_utf8(const std::wstring& s) {
    if (s.empty()) return {};
    int n = WideCharToMultiByte(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0, nullptr, nullptr);
    if (n <= 0) return {};
    std::string out((size_t)n, 0);
    WideCharToMultiByte(CP_UTF8, 0, s.data(), (int)s.size(), &out[0], n, nullptr, nullptr);
    return out;
}

struct Version { uint32_t major = 0, minor = 0, patch = 0; };
struct Dependency {
    std::string id;
    Version minimum;
    bool optional = false, resolved = false;
    std::string reasonCode, actualVersion;
};
struct Metadata {
    std::string id, name, versionText, file;
    Version version;
    uint32_t requiredMajor = 0, requiredMinor = 0;
    uint64_t requiredCapabilities = 0;
    std::vector<Dependency> dependencies;
};
inline std::string version_text(const Version& v) {
    return std::to_string(v.major) + "." + std::to_string(v.minor) + "." + std::to_string(v.patch);
}
inline int compare_version(const Version& a, const Version& b) {
    if (a.major != b.major) return a.major < b.major ? -1 : 1;
    if (a.minor != b.minor) return a.minor < b.minor ? -1 : 1;
    if (a.patch != b.patch) return a.patch < b.patch ? -1 : 1;
    return 0;
}
inline bool read_version(const SwVersion& in, Version& out) {
    if (in.size < sizeof(SwVersion)) return false;
    out = { in.major, in.minor, in.patch }; return true;
}
inline SwResult describe(SwPluginDescribe fn, SwPluginInfo& info) {
    info = {}; info.size = sizeof info;
    if (!fn) return SWPLUGIN_E_INTERNAL;
    try { return fn(&info); } catch (...) { return SWPLUGIN_E_INTERNAL; }
}
inline bool read_metadata(const SwPluginInfo& raw, const std::string& file, Metadata& out, std::string& error) {
    if (raw.size < sizeof(SwPluginInfo)) { error = "swplugin_describe returned a short SwPluginInfo"; return false; }
    Metadata m;
    m.requiredMajor = raw.required_major; m.requiredMinor = raw.required_minor; m.requiredCapabilities = raw.required_capabilities;
    if (!pluginconfig::read_sw_text(&raw.id, 32, m.id) || !pluginconfig::valid_id(m.id) ||
        !pluginconfig::read_sw_text(&raw.name, 128, m.name) || m.name.empty() ||
        !read_version(raw.version, m.version) || raw.dependency_count > SWPLUGIN_MAX_DEPENDENCIES ||
        (raw.dependency_count && !raw.dependencies)) { error = "invalid plug-in ID, name, version, or dependency list"; return false; }
    m.versionText = version_text(m.version); m.file = file;
    std::unordered_set<std::string> ids;
    for (uint32_t i = 0; i < raw.dependency_count; ++i) {
        const SwPluginDependency& r = raw.dependencies[i]; Dependency d;
        if (r.size < sizeof(SwPluginDependency) || (r.flags & ~SWPLUGIN_DEP_OPTIONAL) ||
            !pluginconfig::read_sw_text(&r.id, 32, d.id) || !pluginconfig::valid_id(d.id) ||
            !read_version(r.minimum_version, d.minimum) || !ids.insert(d.id).second) {
            error = "invalid or duplicate dependency declaration"; return false;
        }
        d.optional = (r.flags & SWPLUGIN_DEP_OPTIONAL) != 0; m.dependencies.push_back(std::move(d));
    }
    out = std::move(m); return true;
}

using ConfigTableFn = SwResult (SWPLUGIN_CALL *)(SwConfigTable*);
enum class TableResult { ok, missing, call_failed, invalid, mismatch };
// Copies all settings while the DLL is still loaded. The caller owns the returned specs.
inline TableResult read_config(ConfigTableFn table, const std::string& id, const std::string& version,
                               std::vector<pluginconfig::Spec>& specs, std::string& error, bool checkVersionSize) {
    specs.clear();
    if (!table) return TableResult::missing;
    SwConfigTable raw{}; raw.size = sizeof raw; SwResult rc = SWPLUGIN_E_INTERNAL;
    try { rc = table(&raw); } catch (...) { rc = SWPLUGIN_E_INTERNAL; }
    if (rc != SWPLUGIN_OK) { error = "swplugin_config_table returned " + std::to_string(rc); return TableResult::call_failed; }
    if (!pluginconfig::read_table(&raw, specs, error)) return TableResult::invalid;
    std::string tableId;
    if (!pluginconfig::read_sw_text(&raw.id, 32, tableId) || tableId != id ||
        (checkVersionSize && raw.version.size < sizeof(SwVersion)) ||
        version_text({ raw.version.major, raw.version.minor, raw.version.patch }) != version) {
        specs.clear(); return TableResult::mismatch;
    }
    return TableResult::ok;
}
inline void write_dependencies(json::JsonW& w, const std::vector<Dependency>& dependencies) {
    w.key("dependencies").arr();
    for (const Dependency& d : dependencies) {
        w.obj().kv("id", d.id).kv("minimumVersion", version_text(d.minimum)).kvb("optional", d.optional)
         .kvb("resolved", d.resolved).kv("reasonCode", d.reasonCode);
        if (!d.actualVersion.empty()) w.kv("actualVersion", d.actualVersion);
        w.end();
    }
    w.end();
}

} // namespace plugindecl
