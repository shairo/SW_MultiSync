// Runtime MOD DLL discovery and lifetime. Called by Worker, never from DllMain.
#pragma once
#include <windows.h>
#include <string>
#include <vector>
#include <algorithm>
#include "modhost.h"

namespace modloader {

struct Failed {
    std::string file, error;
};

inline std::string utf8(const std::wstring& s) {
    if (s.empty()) return {};
    int n = WideCharToMultiByte(CP_UTF8, 0, s.c_str(), (int)s.size(), nullptr, 0, nullptr, nullptr);
    std::string out((size_t)n, 0);
    if (n) WideCharToMultiByte(CP_UTF8, 0, s.c_str(), (int)s.size(), &out[0], n, nullptr, nullptr);
    return out;
}
inline const char* reason(SwResult rc) {
    switch (rc) {
    case SWMOD_E_ABI: return "ABI major/minor or function-table size mismatch";
    case SWMOD_E_CONFLICT: return "duplicate MOD ID, command, or setting";
    case SWMOD_E_LIMIT: return "host registration limit reached";
    case SWMOD_E_INVALID: return "invalid MOD metadata or registration";
    case SWMOD_E_UNSUPPORTED: return "required host capability is unsupported";
    default: return "swmod_init or host registration failed";
    }
}

struct Manager {
    modhost::Host host;
    std::vector<HMODULE> modules;
    std::vector<Failed> failed;
    explicit Manager(relay18::State& relay, void (*logfn)(uint32_t, const char*) = nullptr) : host(relay, logfn) {
        host.deferInitialConfig = true;
    }
    void log_failure(const std::wstring& file, const std::string& why) {
        std::string msg = "MOD " + utf8(file) + " failed: " + why;
        if (host.logger) host.logger(SWMOD_LOG_ERROR, msg.c_str());
    }
    void load(const std::wstring& dllDirectory, bool enabled, const std::string& iniPath) {
        if (enabled) {
            std::wstring folder = dllDirectory + L"\\mods";
            std::wstring mask = folder + L"\\*.dll";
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
            for (const auto& file : files) {
                std::wstring full = folder + L"\\" + file;
                HMODULE h = LoadLibraryExW(full.c_str(), nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
                if (!h) {
                    Failed f{ utf8(file), "LoadLibraryExW failed (" + std::to_string(GetLastError()) + ")" };
                    failed.push_back(f); log_failure(file, f.error); continue;
                }
                auto init = reinterpret_cast<SwModInit>(GetProcAddress(h, "swmod_init"));
                if (!init) {
                    Failed f{ utf8(file), "missing swmod_init export" };
                    failed.push_back(f); log_failure(file, f.error); FreeLibrary(h); continue;
                }
                SwResult rc = host.load(init);
                if (rc != SWMOD_OK) {
                    Failed f{ utf8(file), std::string(reason(rc)) + " (" + std::to_string(rc) + ")" };
                    failed.push_back(f); log_failure(file, f.error); FreeLibrary(h); continue;
                }
                host.slots.back()->file = utf8(file);
                modules.push_back(h);
                if (host.logger) host.logger(SWMOD_LOG_INFO, ("MOD " + utf8(file) + " active").c_str());
            }
        }
        int n = host.load_config_file(iniPath, true);
        if (n < 0 && host.logger) host.logger(SWMOD_LOG_WARNING, "MOD settings: swhook.ini unavailable; defaults retained");
        host.notify_initial_configs();
    }
    void write_failed(json::JsonW& w) const {
        for (const auto& f : failed)
            w.obj().kv("file", f.file).kv("state", "failed").kv("error", f.error).end();
    }
    void shutdown() { host.shutdown_all(); }
    void unload() {
        for (auto it = modules.rbegin(); it != modules.rend(); ++it) if (*it) FreeLibrary(*it);
        modules.clear();
    }
};

} // namespace modloader
