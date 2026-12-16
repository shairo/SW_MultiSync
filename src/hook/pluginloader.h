// Runtime plug-in discovery, dependency ordering, initialization and DLL lifetime. Called by Worker.
#pragma once
#include <windows.h>
#include <string>
#include <vector>
#include <algorithm>
#include <unordered_map>
#include <unordered_set>
#include "pluginhost.h"

namespace pluginloader {

struct Failed {
    std::string file, id, name, version, reasonCode, error, reasonDependency;
    uint32_t abiMajor = 0, abiMinor = 0;
    bool haveMetadata = false;
    std::vector<pluginhost::Dependency> dependencies;
    std::vector<std::string> cycle;
};
struct Candidate {
    std::wstring fileWide;
    std::string file;
    HMODULE module = nullptr;
    SwPluginDescribe describe = nullptr;
    SwPluginInit init = nullptr;
    pluginhost::Metadata meta;
    bool haveMetadata = false, eligible = false, active = false;
    std::string reasonCode, error, reasonDependency;
    std::vector<std::string> cycle;
    std::vector<pluginconfig::Spec> configTable;   // swplugin_config_table, read before any init
};
using SwPluginConfigTableFn = SwResult (SWPLUGIN_CALL *)(SwConfigTable*);

inline std::string utf8(const std::wstring& s) {
    if (s.empty()) return {};
    int n = WideCharToMultiByte(CP_UTF8, 0, s.c_str(), (int)s.size(), nullptr, 0, nullptr, nullptr);
    std::string out((size_t)n, 0);
    if (n) WideCharToMultiByte(CP_UTF8, 0, s.c_str(), (int)s.size(), &out[0], n, nullptr, nullptr);
    return out;
}
inline std::wstring utf16(const std::string& s) {
    if (s.empty()) return {};
    int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s.data(), (int)s.size(), nullptr, 0);
    if (n <= 0) return {};
    std::wstring out((size_t)n, 0); MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s.data(), (int)s.size(), &out[0], n);
    return out;
}
inline const char* result_reason(SwResult rc) {
    switch (rc) {
    case SWPLUGIN_E_ABI: return "plugin ABI or function table mismatch";
    case SWPLUGIN_E_CONFLICT: return "duplicate command, setting, or interface";
    case SWPLUGIN_E_LIMIT: return "host registration limit reached";
    case SWPLUGIN_E_INVALID: return "invalid plugin metadata or registration";
    case SWPLUGIN_E_UNSUPPORTED: return "required host capability is unsupported";
    case SWPLUGIN_E_NOT_FOUND: return "required dependency or interface was not found";
    case SWPLUGIN_E_INTERNAL: return "plugin initialization failed";
    case pluginhost::kConfigTableMismatch: return "registered settings differ from swplugin_config_table";
    default: return "plugin initialization failed";
    }
}
inline const char* result_code(SwResult rc) {
    switch (rc) {
    case SWPLUGIN_E_ABI: return "abi_mismatch";
    case SWPLUGIN_E_CONFLICT: return "host_conflict";
    case SWPLUGIN_E_LIMIT: return "plugin_limit";
    case SWPLUGIN_E_INVALID: return "invalid_metadata";
    case SWPLUGIN_E_UNSUPPORTED: return "unsupported_capability";
    case SWPLUGIN_E_NOT_FOUND: return "missing_dependency";
    case pluginhost::kConfigTableMismatch: return "config_table_mismatch";
    default: return "init_failed";
    }
}
inline bool read_text(const SwText* t, uint32_t maxBytes, std::string& out, bool allowEmpty = false) {
    if (!t || t->size < sizeof(SwText) || t->bytes > maxBytes || (!allowEmpty && !t->bytes) ||
        (t->bytes && !t->data) || (t->bytes && memchr(t->data, 0, t->bytes))) return false;
    out.assign(t->data ? t->data : "", t->bytes); return pluginconfig::valid_utf8(out);
}
inline bool valid_id(const std::string& s) { return pluginconfig::valid_id(s); }
inline bool read_version(const SwVersion& in, pluginhost::Version& out) {
    if (in.size < sizeof(SwVersion)) return false;
    out = { in.major, in.minor, in.patch }; return true;
}
inline void copy_failure(Candidate& c, const std::string& code, const std::string& message) {
    c.reasonCode = code; c.error = message;
}
inline bool copy_metadata(Candidate& c, const SwPluginInfo& raw, std::string& error) {
    if (raw.size < sizeof(SwPluginInfo)) { error = "swplugin_describe returned a short SwPluginInfo"; return false; }
    pluginhost::Metadata m;
    m.requiredMajor = raw.required_major; m.requiredMinor = raw.required_minor; m.requiredCapabilities = raw.required_capabilities;
    if (!read_text(&raw.id, 32, m.id) || !valid_id(m.id) || !read_text(&raw.name, 128, m.name) || m.name.empty() ||
        !read_version(raw.version, m.version) || raw.dependency_count > SWPLUGIN_MAX_DEPENDENCIES ||
        (raw.dependency_count && !raw.dependencies)) { error = "invalid plug-in ID, name, version, or dependency list"; return false; }
    m.versionText = pluginhost::version_text(m.version); m.file = c.file;
    std::unordered_set<std::string> dependencyIds;
    for (uint32_t i = 0; i < raw.dependency_count; ++i) {
        const SwPluginDependency& r = raw.dependencies[i]; pluginhost::Dependency d; std::string id;
        if (r.size < sizeof(SwPluginDependency) || (r.flags & ~SWPLUGIN_DEP_OPTIONAL) || !read_text(&r.id, 32, id) || !valid_id(id) ||
            !read_version(r.minimum_version, d.minimum) || dependencyIds.count(id)) {
            error = "invalid or duplicate dependency declaration"; return false;
        }
        dependencyIds.insert(id); d.id = id; d.optional = (r.flags & SWPLUGIN_DEP_OPTIONAL) != 0;
        m.dependencies.push_back(std::move(d));
    }
    c.meta = std::move(m); c.haveMetadata = true; return true;
}

// Reads swplugin_config_table without starting the plug-in. Missing, malformed or mismatched tables make the
// candidate ineligible: a plug-in whose settings the host cannot show is not loaded.
inline bool read_config_table(Candidate& c) {
    auto table = reinterpret_cast<SwPluginConfigTableFn>(GetProcAddress(c.module, "swplugin_config_table"));
    if (!table) { copy_failure(c, "missing_export", "missing swplugin_config_table export"); return false; }
    SwConfigTable raw{}; raw.size = sizeof raw; SwResult rc = SWPLUGIN_E_INTERNAL;
    try { rc = table(&raw); } catch (...) { rc = SWPLUGIN_E_INTERNAL; }
    std::string error;
    if (rc != SWPLUGIN_OK || !pluginconfig::read_table(&raw, c.configTable, error)) {
        copy_failure(c, "invalid_metadata", rc != SWPLUGIN_OK ? "swplugin_config_table returned " + std::to_string(rc) : error);
        return false;
    }
    std::string id; pluginhost::Version version;
    if (!read_text(&raw.id, 32, id) || id != c.meta.id || !read_version(raw.version, version) ||
        pluginhost::compare_version(version, c.meta.version) != 0) {
        copy_failure(c, "config_table_mismatch", "swplugin_config_table declares another plug-in ID or version");
        return false;
    }
    return true;
}

struct Manager {
    pluginhost::Host host;
    std::vector<HMODULE> modules;                  // successful initialization order
    std::vector<Failed> failed;                    // candidate enumeration order
    std::vector<Candidate> candidates;
    explicit Manager(relay18::State& relay, void (*logfn)(uint32_t, const char*) = nullptr) : host(relay, logfn) {}

    void log_failure(const Candidate& c) {
        if (host.logger) host.logger(SWPLUGIN_LOG_ERROR,
            ("plugin " + c.file + " failed [" + c.reasonCode + "]: " + c.error).c_str());
    }
    void remember_failure(const Candidate& c) {
        Failed f; f.file = c.file; f.reasonCode = c.reasonCode; f.error = c.error; f.reasonDependency = c.reasonDependency;
        f.haveMetadata = c.haveMetadata;
        if (c.haveMetadata) {
            f.id = c.meta.id; f.name = c.meta.name; f.version = c.meta.versionText;
            f.abiMajor = c.meta.requiredMajor; f.abiMinor = c.meta.requiredMinor; f.dependencies = c.meta.dependencies;
            f.cycle = c.cycle;
        }
        failed.push_back(std::move(f)); log_failure(c);
    }

    void load(const std::wstring& dllDirectory, bool enabled) {
        candidates.clear(); failed.clear(); modules.clear();
        if (!enabled) return;
        const std::wstring folder = dllDirectory + L"\\plugins";
        const std::wstring mask = folder + L"\\*.dll";
        WIN32_FIND_DATAW fd{}; HANDLE find = FindFirstFileW(mask.c_str(), &fd);
        std::vector<std::wstring> files;
        if (find != INVALID_HANDLE_VALUE) {
            do { if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) files.emplace_back(fd.cFileName); }
            while (FindNextFileW(find, &fd));
            FindClose(find);
        }
        std::sort(files.begin(), files.end(), [](const std::wstring& a, const std::wstring& b) {
            int c = CompareStringOrdinal(a.c_str(), (int)a.size(), b.c_str(), (int)b.size(), TRUE);
            if (c != CSTR_EQUAL) return c == CSTR_LESS_THAN;
            return CompareStringOrdinal(a.c_str(), (int)a.size(), b.c_str(), (int)b.size(), FALSE) == CSTR_LESS_THAN;
        });
        candidates.reserve(files.size());
        for (const std::wstring& file : files) {
            Candidate c; c.fileWide = file; c.file = utf8(file);
            std::wstring full = folder + L"\\" + file;
            c.module = LoadLibraryExW(full.c_str(), nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
            if (!c.module) {
                copy_failure(c, "load_failed", "LoadLibraryExW failed (" + std::to_string(GetLastError()) + ")");
                candidates.push_back(std::move(c)); continue;
            }
            c.describe = reinterpret_cast<SwPluginDescribe>(GetProcAddress(c.module, "swplugin_describe"));
            c.init = reinterpret_cast<SwPluginInit>(GetProcAddress(c.module, "swplugin_init"));
            if (!c.describe || !c.init) {
                copy_failure(c, "missing_export", std::string("missing ") + (!c.describe ? "swplugin_describe" : "swplugin_init") + " export");
                FreeLibrary(c.module); c.module = nullptr; candidates.push_back(std::move(c)); continue;
            }
            SwPluginInfo info{}; info.size = sizeof info; SwResult rc = SWPLUGIN_E_INTERNAL;
            try { rc = c.describe(&info); } catch (...) { rc = SWPLUGIN_E_INTERNAL; }
            if (rc != SWPLUGIN_OK) {
                copy_failure(c, "invalid_metadata", "swplugin_describe returned " + std::to_string(rc));
            } else {
                std::string error;
                if (!copy_metadata(c, info, error)) copy_failure(c, "invalid_metadata", error);
                else if (c.meta.requiredMajor != SWPLUGIN_ABI_MAJOR || c.meta.requiredMinor > SWPLUGIN_ABI_MINOR)
                    copy_failure(c, "abi_mismatch", "required server ABI is not supported");
                else if ((c.meta.requiredCapabilities & ~(SWPLUGIN_CAP_EXTERNAL |
                         (c.meta.requiredMinor >= 1 ? SWPLUGIN_CAP_APPEARANCE : 0))) != 0)
                    copy_failure(c, "unsupported_capability", "required host capabilities are unavailable");
                else c.eligible = read_config_table(c);
            }
            candidates.push_back(std::move(c));
        }
        resolve_and_initialize(dllDirectory);
    }

    void resolve_and_initialize(const std::wstring& dllDirectory) {
        std::unordered_map<std::string, std::vector<size_t>> byId;
        for (size_t i = 0; i < candidates.size(); ++i) if (candidates[i].haveMetadata) byId[candidates[i].meta.id].push_back(i);
        for (auto& pair : byId) if (pair.second.size() > 1) for (size_t i : pair.second) {
            candidates[i].eligible = false; copy_failure(candidates[i], "duplicate_id", "another candidate declares the same plug-in ID");
        }

        auto unique_provider = [&](const std::string& id) -> int {
            auto it = byId.find(id); return it == byId.end() || it->second.size() != 1 ? -1 : (int)it->second.front();
        };
        auto provider_exists = [&](const std::string& id) { return byId.find(id) != byId.end(); };
        std::vector<std::vector<int>> requiredProviders(candidates.size());
        for (size_t i = 0; i < candidates.size(); ++i) if (candidates[i].eligible) {
            Candidate& c = candidates[i];
            for (pluginhost::Dependency& d : c.meta.dependencies) if (!d.optional) {
                int provider = unique_provider(d.id);
                if (provider < 0) {
                    const bool ambiguous = provider_exists(d.id);
                    d.reasonCode = ambiguous ? "dependency_failed" : "missing_dependency"; c.eligible = false;
                    copy_failure(c, d.reasonCode, ambiguous ? "required dependency " + d.id + " has duplicate plug-in IDs" :
                                 "required dependency " + d.id + " was not found"); c.reasonDependency = d.id; break;
                }
                Candidate& p = candidates[(size_t)provider]; d.actualVersion = p.meta.versionText;
                if (pluginhost::compare_version(p.meta.version, d.minimum) < 0) {
                    d.reasonCode = "dependency_version"; c.eligible = false;
                    copy_failure(c, "dependency_version", "required dependency " + d.id + " is older than " + pluginhost::version_text(d.minimum));
                    c.reasonDependency = d.id; break;
                }
                if (!p.eligible) {
                    d.reasonCode = "dependency_failed"; c.eligible = false;
                    copy_failure(c, "dependency_failed", "required dependency " + d.id + " is not loadable");
                    c.reasonDependency = d.id; break;
                }
                requiredProviders[i].push_back(provider);
            }
        }

        // Tarjan SCC over required edges. Each candidate points to its required providers.
        std::vector<int> index(candidates.size(), -1), low(candidates.size(), -1), stack;
        std::vector<bool> onStack(candidates.size(), false); int next = 0;
        std::function<void(int)> visit = [&](int v) {
            index[(size_t)v] = low[(size_t)v] = next++; stack.push_back(v); onStack[(size_t)v] = true;
            for (int w : requiredProviders[(size_t)v]) if (candidates[(size_t)w].eligible) {
                if (index[(size_t)w] < 0) { visit(w); low[(size_t)v] = (std::min)(low[(size_t)v], low[(size_t)w]); }
                else if (onStack[(size_t)w]) low[(size_t)v] = (std::min)(low[(size_t)v], index[(size_t)w]);
            }
            if (low[(size_t)v] != index[(size_t)v]) return;
            std::vector<int> component;
            for (;;) { int w = stack.back(); stack.pop_back(); onStack[(size_t)w] = false; component.push_back(w); if (w == v) break; }
            bool self = component.size() == 1 && std::find(requiredProviders[(size_t)v].begin(), requiredProviders[(size_t)v].end(), v) != requiredProviders[(size_t)v].end();
            if (component.size() > 1 || self) {
                std::sort(component.begin(), component.end()); std::vector<std::string> ids;
                for (int n : component) ids.push_back(candidates[(size_t)n].meta.id);
                for (int n : component) {
                    Candidate& c = candidates[(size_t)n]; c.eligible = false; c.reasonCode = "dependency_cycle";
                    c.error = "required dependency cycle"; c.cycle = ids;
                    for (pluginhost::Dependency& d : c.meta.dependencies) if (!d.optional && std::find(ids.begin(), ids.end(), d.id) != ids.end()) d.reasonCode = "dependency_cycle";
                }
            }
        };
        for (size_t i = 0; i < candidates.size(); ++i) if (candidates[i].eligible && index[i] < 0) visit((int)i);

        // Propagate required dependency failures after direct failures and SCCs are known.
        bool changed = true;
        while (changed) {
            changed = false;
            for (size_t i = 0; i < candidates.size(); ++i) if (candidates[i].eligible) {
                Candidate& c = candidates[i];
                for (pluginhost::Dependency& d : c.meta.dependencies) if (!d.optional) {
                    int provider = unique_provider(d.id);
                    if (provider < 0 || !candidates[(size_t)provider].eligible) {
                        d.reasonCode = "dependency_failed"; c.eligible = false; c.reasonDependency = d.id;
                        copy_failure(c, "dependency_failed", "required dependency " + d.id + " failed to initialize");
                        changed = true; break;
                    }
                }
            }
        }

        // Required edges provider -> dependent; optional edges are accepted in declaration order unless they close a cycle.
        std::vector<std::vector<int>> edges(candidates.size()); std::vector<int> indegree(candidates.size(), 0);
        auto add_edge = [&](int provider, int dependent) { edges[(size_t)provider].push_back(dependent); ++indegree[(size_t)dependent]; };
        for (size_t i = 0; i < candidates.size(); ++i) if (candidates[i].eligible) {
            Candidate& c = candidates[i];
            for (pluginhost::Dependency& d : c.meta.dependencies) if (!d.optional) {
                int p = unique_provider(d.id); if (p >= 0) add_edge(p, (int)i);
            }
        }
        auto reaches = [&](int from, int target) {
            std::vector<int> todo(1, from); std::vector<bool> seen(candidates.size(), false);
            while (!todo.empty()) { int n = todo.back(); todo.pop_back(); if (n == target) return true;
                if (seen[(size_t)n]) continue; seen[(size_t)n] = true;
                for (int q : edges[(size_t)n]) todo.push_back(q);
            }
            return false;
        };
        for (size_t i = 0; i < candidates.size(); ++i) if (candidates[i].eligible) {
            Candidate& c = candidates[i];
            for (pluginhost::Dependency& d : c.meta.dependencies) if (d.optional) {
                int p = unique_provider(d.id);
                if (p < 0) { d.reasonCode = provider_exists(d.id) ? "dependency_failed" : "missing_dependency"; continue; }
                Candidate& provider = candidates[(size_t)p]; d.actualVersion = provider.meta.versionText;
                if (pluginhost::compare_version(provider.meta.version, d.minimum) < 0) { d.reasonCode = "dependency_version"; continue; }
                if (!provider.eligible) { d.reasonCode = "dependency_failed"; continue; }
                if (reaches((int)i, p)) { d.reasonCode = "optional_cycle"; continue; }
                add_edge(p, (int)i); d.reasonCode.clear();
            }
        }

        std::vector<int> order; std::vector<bool> emitted(candidates.size(), false);
        for (;;) {
            int pick = -1;
            for (size_t i = 0; i < candidates.size(); ++i)
                if (candidates[i].eligible && !emitted[i] && indegree[i] == 0) { pick = (int)i; break; }
            if (pick < 0) break;
            emitted[(size_t)pick] = true; order.push_back(pick);
            for (int q : edges[(size_t)pick]) --indegree[(size_t)q];
        }
        for (size_t i = 0; i < candidates.size(); ++i) if (candidates[i].eligible && !emitted[i]) {
            candidates[i].eligible = false; candidates[i].reasonCode = "dependency_cycle"; candidates[i].error = "dependency cycle";
        }

        for (int indexInOrder : order) {
            Candidate& c = candidates[(size_t)indexInOrder]; if (!c.eligible) continue;
            bool dependenciesReady = true;
            for (pluginhost::Dependency& d : c.meta.dependencies) {
                int p = unique_provider(d.id);
                if (d.optional) {
                    // only an edge accepted above (reason cleared) may resolve; a too-old or cycle-cut provider
                    // that happens to be active already keeps its reason
                    if (d.reasonCode.empty() && p >= 0 && candidates[(size_t)p].active && candidates[(size_t)p].reasonCode.empty()) {
                        d.resolved = true; d.reasonCode.clear();
                    } else if (d.reasonCode.empty()) d.reasonCode = "dependency_failed";
                } else if (p < 0 || !candidates[(size_t)p].active) {
                    d.resolved = false; d.reasonCode = "dependency_failed"; dependenciesReady = false;
                    c.reasonDependency = d.id; break;
                } else { d.resolved = true; d.reasonCode.clear(); }
            }
            if (!dependenciesReady) {
                c.eligible = false; c.reasonCode = "dependency_failed";
                c.error = "required dependency " + c.reasonDependency + " failed to initialize"; continue;
            }
            std::wstring iniPath = dllDirectory + L"\\plugins\\" + utf16(c.meta.id) + L".ini";
            SwResult rc = host.load(c.meta, c.init, iniPath, &c.configTable);
            if (rc != SWPLUGIN_OK) {
                c.eligible = false; c.reasonCode = result_code(rc); c.error = std::string(result_reason(rc)) + " (" + std::to_string(rc) + ")";
                if (c.module) { FreeLibrary(c.module); c.module = nullptr; }
                continue;
            }
            c.active = true; modules.push_back(c.module); c.module = nullptr;
        }

        for (Candidate& c : candidates) if (!c.active && !c.reasonCode.empty()) {
            if (c.module) { FreeLibrary(c.module); c.module = nullptr; }
            remember_failure(c);
        }
    }

    void write_status_items(json::JsonW& w) {
        host.write_status_items(w);
        for (const Failed& f : failed) write_failure(w, f);
        w.end();
    }
    void write_failed(json::JsonW& w) const {
        for (const Failed& f : failed) write_failure(w, f);
    }
    static void write_failure(json::JsonW& w, const Failed& f) {
        w.obj().kv("file", f.file);
        if (f.haveMetadata) w.kv("id", f.id).kv("name", f.name).kv("version", f.version)
                            .kv("abiMajor", f.abiMajor).kv("abiMinor", f.abiMinor);
        w.kv("state", "failed").kv("reasonCode", f.reasonCode).kv("error", f.error);
        if (!f.reasonDependency.empty()) w.kv("reasonDependency", f.reasonDependency);
        if (!f.cycle.empty()) { w.key("cycle").arr(); for (const std::string& id : f.cycle) w.str(id); w.end(); }
        if (f.haveMetadata) {
            w.key("dependencies").arr();
            for (const pluginhost::Dependency& d : f.dependencies) {
                w.obj().kv("id", d.id).kv("minimumVersion", pluginhost::version_text(d.minimum)).kvb("optional", d.optional)
                 .kvb("resolved", d.resolved).kv("reasonCode", d.reasonCode);
                if (!d.actualVersion.empty()) w.kv("actualVersion", d.actualVersion);
                w.end();
            }
            w.end();
        }
        w.end();
    }
    void shutdown() { host.shutdown_all(); }
    void unload() {
        for (auto it = modules.rbegin(); it != modules.rend(); ++it) if (*it) FreeLibrary(*it);
        modules.clear();
        for (Candidate& c : candidates) if (c.module) { FreeLibrary(c.module); c.module = nullptr; }
    }
};

} // namespace pluginloader
