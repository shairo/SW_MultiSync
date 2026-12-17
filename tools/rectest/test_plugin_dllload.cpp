#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>
#include <fstream>
#include <iterator>
#include <algorithm>
#include "../../src/common/json.h"

namespace {
struct Plugin {
    std::string raw, id, file, state, reason, error;
};
int failures = 0;

bool check(bool pass, const char* label) {
    std::printf("CHECK %s %s\n", pass ? "ok" : "FAIL", label); if (!pass) ++failures; return pass;
}
bool send_all(SOCKET s, const char* p, size_t n) {
    while (n) { int r = send(s, p, (int)n, 0); if (r <= 0) return false; p += r; n -= (size_t)r; }
    return true;
}
std::string call(SOCKET s, const std::string& req) {
    std::string line = req + "\n"; if (!send_all(s, line.data(), line.size())) return {};
    std::string out; char b[4096];
    while (out.find('\n') == std::string::npos) {
        int n = recv(s, b, sizeof b, 0); if (n <= 0) return {};
        out.append(b, (size_t)n);
    }
    out.resize(out.find('\n')); if (!out.empty() && out.back() == '\r') out.pop_back(); return out;
}
bool ok(const std::string& r) { bool v = false; json::get_bool(r.c_str(), "ok", v); return v; }
int count(const char* arr) { int n = 0; if (arr) json::for_each_elem(arr, [&](const char*) { ++n; }); return n; }
double number(const char* obj, const char* key, double fallback = -1) {
    double v = fallback; if (obj) json::get_num(obj, key, v); return v;
}
std::vector<Plugin> plugins(const char* array) {
    std::vector<Plugin> out; if (!array) return out;
    json::for_each_elem(array, [&](const char* p) {
        Plugin q; q.raw = p;
        json::get_str(p, "id", q.id); json::get_str(p, "file", q.file);
        json::get_str(p, "state", q.state); json::get_str(p, "reasonCode", q.reason);
        json::get_str(p, "error", q.error); out.push_back(std::move(q));
    });
    return out;
}
const Plugin* by_id(const std::vector<Plugin>& p, const char* id) {
    for (const Plugin& q : p) if (q.id == id) return &q; return nullptr;
}
const Plugin* by_file(const std::vector<Plugin>& p, const char* file) {
    for (const Plugin& q : p) if (q.file == file) return &q; return nullptr;
}
bool dependency_state(const Plugin& p, const char* id, bool& resolved, std::string& reason) {
    const char* a = json::find_value(p.raw.c_str(), "dependencies"); if (!a) return false;
    bool found = false;
    json::for_each_elem(a, [&](const char* d) {
        std::string dep; json::get_str(d, "id", dep); if (dep == id) {
            found = true; json::get_bool(d, "resolved", resolved); json::get_str(d, "reasonCode", reason);
        }
    });
    return found;
}
bool connect_ipc(int port, SOCKET& s) {
    s = INVALID_SOCKET;
    for (int i = 0; i < 150 && s == INVALID_SOCKET; ++i) {
        s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        sockaddr_in a{}; a.sin_family = AF_INET; a.sin_port = htons((u_short)port); a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        if (connect(s, (sockaddr*)&a, sizeof a) == SOCKET_ERROR) { closesocket(s); s = INVALID_SOCKET; Sleep(100); }
    }
    if (s == INVALID_SOCKET) return false;
    DWORD timeout = 5000; setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, (const char*)&timeout, sizeof timeout);
    return ok(call(s, "{\"cmd\":\"ping\"}"));
}
bool start_host(const char* path, int port, HMODULE& hook, SOCKET& s) {
    hook = LoadLibraryA(path);
    if (!hook) { std::printf("LoadLibrary failed: %lu\n", GetLastError()); return false; }
    if (!connect_ipc(port, s)) { std::puts("IPC connect failed"); return false; }
    return true;
}
bool wait_unmapped(const std::vector<std::string>& moduleNames) {
    bool gone = false;
    for (int i = 0; i < 150; ++i) {
        gone = GetModuleHandleA("swhook.dll") == nullptr;
        for (const std::string& name : moduleNames) if (GetModuleHandleA(name.c_str())) gone = false;
        if (gone) return true;
        Sleep(100);
    }
    return gone;
}
bool stop_host(SOCKET& s, const std::vector<std::string>& modules) {
    bool reply = ok(call(s, "{\"cmd\":\"unload\"}")); closesocket(s); s = INVALID_SOCKET;
    return reply && wait_unmapped(modules);
}
std::string read_bytes(const std::string& path) {
    std::ifstream f(path, std::ios::binary); return std::string((std::istreambuf_iterator<char>(f)), {});
}
bool write_bytes(const std::string& path, const std::string& bytes) {
    std::ofstream f(path, std::ios::binary | std::ios::trunc); f.write(bytes.data(), (std::streamsize)bytes.size()); return (bool)f;
}
std::string parent_path(std::string path) {
    size_t p = path.find_last_of("\\/"); return p == std::string::npos ? "." : path.substr(0, p);
}
bool same_time(const std::string& path, const FILETIME& expected) {
    WIN32_FILE_ATTRIBUTE_DATA d{}; if (!GetFileAttributesExA(path.c_str(), GetFileExInfoStandard, &d)) return false;
    return d.ftLastWriteTime.dwLowDateTime == expected.dwLowDateTime && d.ftLastWriteTime.dwHighDateTime == expected.dwHighDateTime;
}
bool get_time(const std::string& path, FILETIME& out) {
    WIN32_FILE_ATTRIBUTE_DATA d{}; if (!GetFileAttributesExA(path.c_str(), GetFileExInfoStandard, &d)) return false;
    out = d.ftLastWriteTime; return true;
}
int temp_files(const std::string& path) {
    WIN32_FIND_DATAA d{}; HANDLE h = FindFirstFileA((path + ".tmp.*").c_str(), &d);
    if (h == INVALID_HANDLE_VALUE) return 0;
    int n = 0; do { if (!(d.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) ++n; } while (FindNextFileA(h, &d));
    FindClose(h); return n;
}
bool get_config_value(const std::string& response, const char* key, double expected) {
    const char* cfg = json::find_value(response.c_str(), "config"); return number(cfg, key) == expected;
}
bool config_has_key(const std::string& response, const char* key) {
    const char* cfg = json::find_value(response.c_str(), "config");
    return cfg && json::find_value(cfg, key) != nullptr;
}
bool has_plugin_field(const std::string& response, const char* plugin, const char* name) {
    const char* fields = json::find_value(response.c_str(), "fields"); bool found = false;
    if (fields) json::for_each_elem(fields, [&](const char* field) {
        std::string owner, fieldName;
        if (json::get_str(field, "plugin", owner) && json::get_str(field, "name", fieldName) &&
            owner == plugin && fieldName == name) found = true;
    });
    return found;
}
std::string file_state(const Plugin* p) {
    if (!p) return {};
    const char* q = json::find_value(p->raw.c_str(), "configFile"); std::string state;
    if (q) json::get_str(q, "state", state); return state;
}
double data_number(const Plugin* p, const char* key) {
    if (!p) return -1; return number(json::find_value(p->raw.c_str(), "data"), key);
}
bool contains_line(const std::vector<std::string>& lines, const std::string& line) {
    return std::find(lines.begin(), lines.end(), line) != lines.end();
}
std::vector<std::string> read_lines(const std::string& path) {
    std::vector<std::string> out; std::ifstream f(path, std::ios::binary); std::string line;
    while (std::getline(f, line)) { if (!line.empty() && line.back() == '\r') line.pop_back(); out.push_back(line); }
    return out;
}

bool test_order(const std::vector<Plugin>& p, const std::string& tracePath) {
    const Plugin* provider = by_id(p, "provider"), *dependent = by_id(p, "dependent"), *independent = by_id(p, "independent");
    bool good = check(provider && provider->state == "active" && dependent && dependent->state == "active" &&
        independent && independent->state == "active", "provider, dependent, independent are active");
    std::vector<std::string> lines = read_lines(tracePath);
    int lastDescribe = -1, firstInit = (int)lines.size();
    int providerInit = -1, providerConfig = -1, dependentInit = -1;
    for (size_t i = 0; i < lines.size(); ++i) {
        if (lines[i].rfind("describe:", 0) == 0) lastDescribe = (int)i;
        if (lines[i].rfind("init:", 0) == 0 && firstInit == (int)lines.size()) firstInit = (int)i;
        if (lines[i] == "init:provider") providerInit = (int)i;
        if (lines[i] == "config:provider") providerConfig = (int)i;
        if (lines[i] == "init:dependent") dependentInit = (int)i;
    }
    good &= check(firstInit < (int)lines.size() && lastDescribe < firstInit,
                  "every describe completes before any init");
    good &= check(providerInit >= 0 && providerConfig > providerInit && dependentInit > providerConfig,
                  "provider init and initial config precede dependent init");
    size_t providerPos = p.size(), dependentPos = p.size();
    for (size_t i = 0; i < p.size(); ++i) { if (p[i].id == "provider") providerPos = i; if (p[i].id == "dependent") dependentPos = i; }
    good &= check(providerPos < dependentPos, "status array lists provider before dependent");
    return good;
}

int run_config_tests(SOCKET s, const std::string& root, const std::string& iniPath) {
    int before = failures;
    const std::string configIni = root + "\\plugins\\configtest.ini";
    const std::string siblingIni = root + "\\plugins\\sibling.ini";
    const std::string initial = "\xEF\xBB\xBF# keep this heading\r\nenabled = 0 ; keep this note\r\ncount = 2\r\nratio = 0.25\r\nunknown = keep this value\r\n";
    const std::string sibling = "# sibling file\r\nenabled = 0\r\n";
    if (!write_bytes(configIni, initial) || !write_bytes(siblingIni, sibling)) {
        check(false, "prepare plugin configuration fixtures"); return failures - before;
    }
    std::string baseBefore = read_bytes(iniPath), siblingBefore = read_bytes(siblingIni);
    FILETIME baseTime{}, siblingTime{}; get_time(iniPath, baseTime); get_time(siblingIni, siblingTime);
    std::string r = call(s, "{\"cmd\":\"config.reload\"}");
    check(ok(r), "reload reads prepared plugin settings");
    r = call(s, "{\"cmd\":\"config.get\"}");
    check(ok(r) && get_config_value(r, "configtest.enabled", 0) && get_config_value(r, "configtest.count", 2) &&
          get_config_value(r, "configtest.ratio", 0.25), "BOM configuration values load with declared types");
    const char* fields = json::find_value(r.c_str(), "fields");
    bool foundPluginField = false, noOldLabels = true;
    json::for_each_elem(fields, [&](const char* f) {
        std::string id; if (json::get_str(f, "plugin", id) && id == "configtest") {
            foundPluginField = true;
            if (json::find_value(f, "label_en") || json::find_value(f, "help_en")) noOldLabels = false;
        }
    });
    check(foundPluginField && noOldLabels, "config field metadata exposes Japanese-only plugin labels");

    r = call(s, "{\"cmd\":\"config.set\",\"key\":\"configtest.enabled\",\"value\":1}");
    std::string afterSet = read_bytes(configIni);
    FILETIME baseAfterSet{}, siblingAfterSet{}; get_time(iniPath, baseAfterSet); get_time(siblingIni, siblingAfterSet);
    check(ok(r) && afterSet.rfind("\xEF\xBB\xBF", 0) == 0 && afterSet.find("enabled = 1 ; keep this note") != std::string::npos &&
          afterSet.find("# keep this heading") != std::string::npos && afterSet.find("unknown = keep this value") != std::string::npos,
          "config.set persists immediately and retains BOM, comments, and unknown keys");
    check(read_bytes(siblingIni) == siblingBefore && same_time(siblingIni, siblingTime) &&
          read_bytes(iniPath) == baseBefore && same_time(iniPath, baseTime),
          "immediate plugin save leaves sibling and swhook.ini bytes and times unchanged");
    const std::string pluginBeforeRootSave = read_bytes(configIni);
    r = call(s, "{\"cmd\":\"config.save\"}");
    check(ok(r) && read_bytes(configIni) == pluginBeforeRootSave, "config.save does not write plugin configuration");
    check(get_config_value(call(s, "{\"cmd\":\"config.get\"}"), "sibling.enabled", 0),
          "a change to one plug-in's setting leaves the sibling plug-in's effective value unchanged");

    const std::string goodValues = "# hand edited\r\nenabled = 1\r\ncount = 2\r\nratio = 0.25\r\nunknown = keep this value\r\n";
    if (!write_bytes(configIni, goodValues)) check(false, "prepare replacement failure case");
    std::string statusBefore = call(s, "{\"cmd\":\"status\"}");
    const std::vector<Plugin> statusBeforePlugins = plugins(json::find_value(statusBefore.c_str(), "plugins"));
    const Plugin* beforePlugin = by_id(statusBeforePlugins, "configtest");
    double callsBefore = data_number(beforePlugin, "configCalls");
    FILETIME targetTime{}; get_time(configIni, targetTime); std::string targetBytes = read_bytes(configIni);
    std::wstring widePath(configIni.begin(), configIni.end());
    HANDLE lock = CreateFileW(widePath.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    bool locked = lock != INVALID_HANDLE_VALUE;
    r = call(s, "{\"cmd\":\"config.set\",\"key\":\"configtest.count\",\"value\":5}");
    std::string lockedStatus = call(s, "{\"cmd\":\"status\"}");
    const std::vector<Plugin> lockedPlugins = plugins(json::find_value(lockedStatus.c_str(), "plugins"));
    check(locked && !ok(r) && read_bytes(configIni) == targetBytes && same_time(configIni, targetTime) &&
          get_config_value(call(s, "{\"cmd\":\"config.get\"}"), "configtest.count", 2) &&
          data_number(by_id(lockedPlugins, "configtest"), "configCalls") == callsBefore && temp_files(configIni) == 0,
          "failed replace preserves file and memory, sends no config callback, and removes temporary file");
    if (locked) CloseHandle(lock);

    auto reload_state = [&](const char* expected) {
        std::string q = call(s, "{\"cmd\":\"config.reload\"}"); std::string state;
        const char* results = json::find_value(q.c_str(), "pluginResults");
        if (results) json::for_each_elem(results, [&](const char* p) { std::string id; json::get_str(p, "id", id); if (id == "configtest") json::get_str(p, "state", state); });
        return ok(q) && state == expected;
    };
    write_bytes(configIni, "count = wrong\n");
    std::string badTypeReload = call(s, "{\"cmd\":\"config.reload\"}");
    double stableCount = -1; json::get_num(json::find_value(badTypeReload.c_str(), "config"), "configtest.count", stableCount);
    const Plugin* badTypePlugin = nullptr; auto badTypeEntries = plugins(json::find_value(call(s, "{\"cmd\":\"status\"}").c_str(), "plugins"));
    badTypePlugin = by_id(badTypeEntries, "configtest");
    check(ok(badTypeReload) && stableCount == 2 && file_state(badTypePlugin) == "invalid",
          "type mismatch is reported and leaves effective values unchanged");
    write_bytes(configIni, "enabled = 0\nenabled = 1\n");
    check(reload_state("invalid"), "duplicate keys are rejected by reload");
    write_bytes(configIni, std::string("\xEF\xBB\xBF", 3) + "count = 3\n" + char(0xFF));
    check(reload_state("invalid"), "invalid UTF-8 is rejected by reload");
    write_bytes(configIni, "enabled = 1\nthis line is broken\n");
    check(reload_state("invalid"), "malformed setting lines are rejected by reload");

    write_bytes(configIni, "# missing keys use defaults\ncount = 4\n");
    r = call(s, "{\"cmd\":\"config.reload\"}");
    check(ok(r) && get_config_value(r, "configtest.enabled", 0) && get_config_value(r, "configtest.count", 4) &&
          get_config_value(r, "configtest.ratio", 0.5) && reload_state("ok"),
          "missing declared keys load from defaults while present values reload");
    write_bytes(configIni, "enabled = 1\ncount = 7\nratio = 0.75\n");
    r = call(s, "{\"cmd\":\"config.reload\"}");
    check(ok(r) && get_config_value(r, "configtest.enabled", 1) && get_config_value(r, "configtest.count", 7) &&
          get_config_value(r, "configtest.ratio", 0.75), "manual edits become active after config.reload");
    {   // a hand edit not yet reloaded is not overwritten by a change to another key
        const std::string handEdited = "enabled = 1\ncount = 9\nratio = 0.75\n";
        write_bytes(configIni, handEdited);
        r = call(s, "{\"cmd\":\"config.set\",\"key\":\"configtest.enabled\",\"value\":0}");
        std::string code; json::get_str(r.c_str(), "error", code);
        std::string q = call(s, "{\"cmd\":\"config.get\"}");
        check(!ok(r) && code == "config_stale" && read_bytes(configIni) == handEdited &&
              get_config_value(q, "configtest.enabled", 1) && get_config_value(q, "configtest.count", 7),
              "config.set refuses to overwrite an unreloaded hand edit and keeps file and values");
        r = call(s, "{\"cmd\":\"config.reload\"}");
        check(ok(r) && get_config_value(r, "configtest.count", 9), "the hand edit applies after config.reload");
    }
    {   // a value outside the declared range, and a key the plug-in does not declare, are refused before anything is written
        const std::string beforeRefusal = read_bytes(configIni);
        r = call(s, "{\"cmd\":\"config.set\",\"key\":\"configtest.count\",\"value\":11}");
        std::string code; json::get_str(r.c_str(), "error", code);
        check(!ok(r) && code == "config_invalid" && read_bytes(configIni) == beforeRefusal &&
              get_config_value(call(s, "{\"cmd\":\"config.get\"}"), "configtest.count", 9),
              "an out-of-range value is refused and the file and effective value stay unchanged");
        r = call(s, "{\"cmd\":\"config.set\",\"key\":\"configtest.retired\",\"value\":1}");
        code.clear(); json::get_str(r.c_str(), "error", code);
        check(!ok(r) && code == "unknown_key" && read_bytes(configIni) == beforeRefusal,
              "an undeclared key is refused as unknown_key and writes nothing");
    }
    {   // a save that would grow the file past the 64 KiB read limit is refused before replacing it
        const std::string keys = "enabled = 1\ncount = 9\n";   // ratio is missing, so a save appends it
        std::string big = "# " + std::string(65536 - keys.size() - 3, 'x') + "\n" + keys;
        write_bytes(configIni, big);
        bool readable = ok(call(s, "{\"cmd\":\"config.reload\"}")) && reload_state("ok");
        r = call(s, "{\"cmd\":\"config.set\",\"key\":\"configtest.count\",\"value\":8}");
        std::string code; json::get_str(r.c_str(), "error", code);
        check(big.size() == 65536 && readable && !ok(r) && code == "config_too_large" && read_bytes(configIni) == big &&
              get_config_value(call(s, "{\"cmd\":\"config.get\"}"), "configtest.count", 9) && temp_files(configIni) == 0,
              "a save past 64 KiB is refused and leaves file and values unchanged");
        write_bytes(configIni, "enabled = 1\ncount = 7\nratio = 0.75\n");
        call(s, "{\"cmd\":\"config.reload\"}");
    }
    r = call(s, "{\"cmd\":\"config.set\",\"plugin\":\"configtest\",\"defaults\":true}");
    check(ok(r) && get_config_value(r, "configtest.enabled", 0) && get_config_value(r, "configtest.count", 3) &&
          get_config_value(r, "configtest.ratio", 0.5) && read_bytes(configIni).find("enabled = 0") != std::string::npos,
          "defaults command resets all plugin settings in one save");
    DeleteFileA(configIni.c_str());
    r = call(s, "{\"cmd\":\"config.reload\"}");
    std::string finalPluginState; const char* results = json::find_value(r.c_str(), "pluginResults");
    if (results) json::for_each_elem(results, [&](const char* p) { std::string id; json::get_str(p, "id", id); if (id == "configtest") json::get_str(p, "state", finalPluginState); });
    check(ok(r) && finalPluginState == "missing" && GetFileAttributesA(configIni.c_str()) == INVALID_FILE_ATTRIBUTES &&
          get_config_value(r, "configtest.count", 3), "missing file reloads to defaults without creating a file");
    return failures - before;
}

// The consumer (tblcons) checks its own settings file: its shared depth is loaded and
// saved, a retired key stays verbatim in its file, a reload without the key uses the default, one defaults request
// restores all four values, an out-of-range value is refused, and another plug-in's setting does not touch its file.
int run_consumer_config_tests(SOCKET s, const std::string& consumerIni) {
    int before = failures;
    const std::string initial = "# consumer INI fixture\r\n"
        "depth = 437.5\r\nretired = 777\r\ntrail = 12.5\r\nstale = 200\r\n";
    std::string r = call(s, "{\"cmd\":\"config.get\"}");
    int consumerFields = 0; const char* fields = json::find_value(r.c_str(), "fields");
    if (fields) json::for_each_elem(fields, [&](const char* field) {
        std::string owner; if (json::get_str(field, "plugin", owner) && owner == "tblcons") ++consumerFields;
    });
    check(ok(r) && read_bytes(consumerIni) == initial &&
          get_config_value(r, "tblcons.enabled", 1) &&
          get_config_value(r, "tblcons.depth", 437.5) &&
          get_config_value(r, "tblcons.trail", 12.5) &&
          get_config_value(r, "tblcons.stale", 200) &&
          !config_has_key(r, "tblcons.retired") && consumerFields == 4 &&
          has_plugin_field(r, "tblcons", "tblcons.depth") &&
          !has_plugin_field(r, "tblcons", "tblcons.retired"),
          "the consumer loads its shared depth, defaults enabled, and omits the retired key while the file stays unchanged");

    r = call(s, "{\"cmd\":\"config.set\",\"key\":\"tblcons.retired\",\"value\":777}");
    std::string error; json::get_str(r.c_str(), "error", error);
    check(!ok(r) && error == "unknown_key", "IPC rejects the retired tblcons.retired as unknown_key");

    r = call(s, "{\"cmd\":\"config.set\",\"key\":\"tblcons.depth\",\"value\":625.25}");
    std::string saved = read_bytes(consumerIni);
    check(ok(r) && get_config_value(call(s, "{\"cmd\":\"config.get\"}"), "tblcons.depth", 625.25) &&
          saved.find("# consumer INI fixture\r\n") != std::string::npos && saved.find("depth = 625.25") != std::string::npos &&
          saved.find("retired = 777") != std::string::npos && saved.find("trail = 12.5") != std::string::npos,
          "a shared depth change persists while the comment, the retired key, and an unrelated setting stay verbatim");

    const std::string retiredOnly = "# hand edit keeps the retired line opaque\r\n"
        "retired = 777\r\ntrail = 12.5\r\nstale = 200\r\n";
    bool edited = write_bytes(consumerIni, retiredOnly);
    r = call(s, "{\"cmd\":\"config.reload\"}");
    check(edited && ok(r) && get_config_value(r, "tblcons.enabled", 1) && get_config_value(r, "tblcons.depth", 300) &&
          get_config_value(r, "tblcons.trail", 12.5) && get_config_value(r, "tblcons.stale", 200) &&
          !config_has_key(r, "tblcons.retired"),
          "reload ignores the retired key when depth is absent and uses the 300 default");

    r = call(s, "{\"cmd\":\"config.set\",\"plugin\":\"tblcons\",\"defaults\":true}");
    const bool defaultsOk = ok(r) && get_config_value(r, "tblcons.enabled", 1) && get_config_value(r, "tblcons.trail", 5) &&
        get_config_value(r, "tblcons.depth", 300) && get_config_value(r, "tblcons.stale", 300);
    std::string afterDefaults = read_bytes(consumerIni);
    check(defaultsOk && afterDefaults.find("# hand edit keeps the retired line opaque\r\n") != std::string::npos &&
          afterDefaults.find("retired = 777") != std::string::npos && afterDefaults.find("depth = 300") != std::string::npos,
          "one defaults request restores all four values and keeps the old row and comment");
    r = call(s, "{\"cmd\":\"config.reload\"}");
    check(ok(r) && get_config_value(r, "tblcons.enabled", 1) && get_config_value(r, "tblcons.trail", 5) &&
          get_config_value(r, "tblcons.depth", 300) && get_config_value(r, "tblcons.stale", 300) &&
          !config_has_key(r, "tblcons.retired"),
          "all consumer defaults remain effective after config.reload");

    const std::string beforeRangeReject = read_bytes(consumerIni);
    r = call(s, "{\"cmd\":\"config.set\",\"key\":\"tblcons.depth\",\"value\":10001}");
    error.clear(); json::get_str(r.c_str(), "error", error);
    std::string afterReject = call(s, "{\"cmd\":\"config.get\"}");
    check(!ok(r) && error == "config_invalid" && read_bytes(consumerIni) == beforeRangeReject &&
          get_config_value(afterReject, "tblcons.depth", 300),
          "an out-of-range depth is rejected without changing the file or the effective value");

    r = call(s, "{\"cmd\":\"config.set\",\"key\":\"tblprov.enabled\",\"value\":1}");
    check(ok(r) && get_config_value(call(s, "{\"cmd\":\"config.get\"}"), "tblprov.enabled", 1) &&
          read_bytes(consumerIni) == beforeRangeReject && get_config_value(call(s, "{\"cmd\":\"config.get\"}"), "tblcons.depth", 300),
          "a provider setting changes only the provider's own file, not the consumer's");
    return failures - before;
}

// cfgprobe (kind 27) checks the settings, command and status surface of a plug-in: a legacy root or section value is
// ignored, the seven settings are Japanese-only, the command reply carries one reason on failure, and the status
// reports the diagnostics and six Japanese rows.
int run_probe_tests(SOCKET s) {
    std::string r = call(s, "{\"cmd\":\"config.get\"}");
    check(ok(r) && get_config_value(r, "cfgprobe.gamma", 0) &&
          json::find_value(json::find_value(r.c_str(), "config"), "cfgprobe.poses") == nullptr,
          "legacy root and section settings are ignored and a retired key is absent");
    const char* fields = json::find_value(r.c_str(), "fields"); bool japaneseOnly = true; int pluginFields = 0;
    json::for_each_elem(fields, [&](const char* f) {
        std::string id; if (json::get_str(f, "plugin", id) && id == "cfgprobe") {
            ++pluginFields;
            if (!json::find_value(f, "label") || !json::find_value(f, "help") ||
                json::find_value(f, "label_en") || json::find_value(f, "help_en") || json::find_value(f, "labelJa")) japaneseOnly = false;
        }
    });
    check(pluginFields == 7 && japaneseOnly, "the probe registers seven Japanese-only settings");
    check(get_config_value(r, "cfgprobe.alpha", 1) && has_plugin_field(r, "cfgprobe", "cfgprobe.alpha"),
          "alpha defaults to 1 when the INI has no such key");

    r = call(s, "{\"cmd\":\"cfgprobe.frames\",\"tc\":1,\"data\":[]}");
    check(ok(r) && number(r.c_str(), "records") == 0 && number(r.c_str(), "fed") == 0,
          "a plug-in command with its arguments replies with its records and fed counts");
    r = call(s, "{\"cmd\":\"cfgprobe.frames\",\"data\":[]}");
    {   // a failing plug-in command carries the plug-in's reason once, not a second generic "error"
        size_t errors = 0; for (size_t at = r.find("\"error\""); at != std::string::npos; at = r.find("\"error\"", at + 1)) ++errors;
        std::string reason; json::get_str(r.c_str(), "error", reason);
        check(!ok(r) && errors == 1 && reason.find("tc") != std::string::npos,
              "failed plug-in command replies with one error key holding the plug-in's reason");
    }

    r = call(s, "{\"cmd\":\"status\"}"); auto p = plugins(json::find_value(r.c_str(), "plugins"));
    const Plugin* probe = by_id(p, "cfgprobe");
    const char* data = probe ? json::find_value(probe->raw.c_str(), "data") : nullptr;
    bool hasAge = data_number(probe, "receiveAgeMs") >= 0 && data_number(probe, "sentEntries") == 0;
    bool noUnsentAge = data && json::find_value(data, "lastSentAgeMs") == nullptr;
    check(probe && hasAge && noUnsentAge && file_state(probe) == "missing",
          "diagnostics include receive age and sent count, omit unsent age, and report config state");
    bool japaneseRows = true; const char* rows = probe ? json::find_value(probe->raw.c_str(), "rows") : nullptr;
    int rowCount = 0;
    if (rows) json::for_each_elem(rows, [&](const char* row) {
        ++rowCount; std::string label, value; json::get_str(row, "label", label); json::get_str(row, "value", value);
        static const char* labels[] = { "項目一", "項目二", "項目三", "項目四", "項目五", "項目六" };
        bool found = false; for (const char* expected : labels) if (label == expected) found = true;
        if (!found || value.empty()) japaneseRows = false;
    });
    check(rowCount == 6 && japaneseRows, "diagnostic row labels and values are Japanese");
    return failures;
}

// cfgprobe with an explicit alpha = 0 in plugins\cfgprobe.ini is read as 0, saved as 1 by config.set, and the defaults
// button puts alpha and beta back on.
int run_probe_drone_zero(SOCKET s, const std::string& probeIni) {
    int before = failures;
    std::string r = call(s, "{\"cmd\":\"config.get\"}");
    check(ok(r) && get_config_value(r, "cfgprobe.alpha", 0) && get_config_value(r, "cfgprobe.beta", 1),
          "an explicit alpha = 0 in cfgprobe.ini is read as 0");
    r = call(s, "{\"cmd\":\"config.set\",\"key\":\"cfgprobe.alpha\",\"value\":1}");
    check(ok(r) && read_bytes(probeIni).find("alpha = 1") != std::string::npos &&
          get_config_value(call(s, "{\"cmd\":\"config.get\"}"), "cfgprobe.alpha", 1),
          "config.set alpha = 1 is applied and saved");
    r = call(s, "{\"cmd\":\"config.set\",\"plugin\":\"cfgprobe\",\"defaults\":true}");
    r = call(s, "{\"cmd\":\"config.get\"}");
    check(ok(r) && get_config_value(r, "cfgprobe.alpha", 1) && get_config_value(r, "cfgprobe.beta", 1),
          "the defaults button turns alpha and beta back on");
    return failures - before;
}

// config.reload with "plugin" re-reads that plug-in's ini only: swhook.ini and the runtime values of the main
// settings stay as they are, and the plug-in's next config.set is accepted (the file and the values agree again).
int run_plugin_reload_tests(SOCKET s, const std::string& root, const std::string& iniPath) {
    int before = failures;
    const std::string configIni = root + "\\plugins\\configtest.ini";
    check(ok(call(s, "{\"cmd\":\"config.set\",\"key\":\"budgetWindow\",\"value\":7}")), "a main runtime setting is changed in memory");
    const std::string baseBefore = read_bytes(iniPath);
    check(write_bytes(configIni, "count = 6\r\n"), "write a hand-edited plug-in INI for the single-plug-in reload");
    std::string r = call(s, "{\"cmd\":\"config.reload\",\"plugin\":\"configtest\"}");
    check(ok(r) && get_config_value(r, "configtest.count", 6) && get_config_value(r, "budgetWindow", 7),
          "config.reload with plugin applies that plug-in's file and keeps the runtime main settings");
    check(read_bytes(iniPath) == baseBefore, "single-plug-in reload does not read or rewrite swhook.ini");
    r = call(s, "{\"cmd\":\"config.set\",\"key\":\"configtest.count\",\"value\":4}");
    check(ok(r) && read_bytes(configIni).find("count = 4") != std::string::npos,
          "config.set after the single-plug-in reload is accepted and saved (not config_stale)");
    r = call(s, "{\"cmd\":\"config.reload\",\"plugin\":\"nosuchplugin\"}");
    std::string err; json::get_str(r.c_str(), "error", err);
    check(!ok(r) && err == "unknown_plugin", "config.reload for an unknown plug-in is refused");
    return failures - before;
}

}

// Stats (stats.get) gives the same reason for a plug-in as its status item does.
bool stats_reason(SOCKET s, const char* id, const char* reason) {
    std::string st = call(s, "{\"cmd\":\"stats.get\"}");
    std::vector<Plugin> sp = plugins(json::find_value(st.c_str(), "plugins"));
    const Plugin* q = by_id(sp, id);
    return q && q->reason == reason;
}

int main(int argc, char** argv) {
    if (argc != 5) {
        std::puts("usage: test_plugin_dllload <swhook.dll> <port> <case> <swhook.ini>"); return 2;
    }
    std::string hookPath = argv[1], mode = argv[3], iniPath = argv[4], root = parent_path(iniPath);
    int port = std::atoi(argv[2]); WSADATA wd{};
    if (WSAStartup(MAKEWORD(2, 2), &wd) != 0) { std::puts("WSAStartup failed"); return 2; }
    const std::string consumerIni = root + "\\plugins\\tblcons.ini";
    if (mode == "tbl_both")
        check(write_bytes(consumerIni, "# consumer INI fixture\r\ndepth = 437.5\r\nretired = 777\r\ntrail = 12.5\r\nstale = 200\r\n"),
              "write the consumer's INI before loading the host");
    const std::string probeIni = root + "\\plugins\\cfgprobe.ini";
    if (mode == "probe_drone_zero")
        check(write_bytes(probeIni, "alpha = 0\r\n"), "write the probe's INI with an explicit alpha = 0 before loading the host");
    HMODULE hook = nullptr; SOCKET s = INVALID_SOCKET;
    if (!start_host(hookPath.c_str(), port, hook, s)) { WSACleanup(); return 2; }
    check(ok(call(s, "{\"cmd\":\"ping\"}")), "IPC ping responds");
    std::string status = call(s, "{\"cmd\":\"status\"}"); bool statusOk = ok(status);
    const bool hasPlugins = json::find_value(status.c_str(), "plugins") != nullptr;
    if (!statusOk || !hasPlugins) std::printf("STATUS RAW: %s\n", status.c_str());
    check(statusOk && hasPlugins && json::find_value(status.c_str(), "mods") == nullptr,
          "status exposes plugins and no old mods array");
    std::vector<Plugin> p = plugins(json::find_value(status.c_str(), "plugins"));
    std::string stats = call(s, "{\"cmd\":\"stats.get\"}");
    if (!ok(stats) || !json::find_value(stats.c_str(), "plugins")) std::printf("STATS RAW: %s\n", stats.c_str());
    check(ok(stats) && json::find_value(stats.c_str(), "plugins") != nullptr, "stats.get exposes plugins array");
    std::vector<std::string> mapped;
    for (const Plugin& q : p) if (!q.file.empty()) mapped.push_back(q.file);
    std::string tracePath = root + "\\plugin_trace.txt";

    if (mode == "disabled" || mode == "empty") {
        check(p.empty(), "disabled loader or empty folder yields plugins:[]");
        if (mode == "disabled") check(GetFileAttributesA(tracePath.c_str()) == INVALID_FILE_ATTRIBUTES,
                                       "pluginsEnabled=0 does not inspect candidate DLLs");
        std::string addon = call(s, "{\"cmd\":\"cfgprobe.frames\",\"tc\":1,\"data\":[]}"); std::string err;
        json::get_str(addon.c_str(), "error", err);
        check(!ok(addon) && err.find("unknown cmd: cfgprobe.frames") != std::string::npos,
              "unregistered plug-in command is rejected");
        check(ok(call(s, "{\"cmd\":\"relay.set\",\"enabled\":true}")) &&
              ok(call(s, "{\"cmd\":\"relay.set\",\"enabled\":false}")), "built-in relay IPC remains available");
    } else if (mode == "order") {
        test_order(p, tracePath);
    } else if (mode == "missing") {
        const Plugin* missing = by_id(p, "missingdep");
        check(missing && missing->reason == "missing_dependency" && by_id(p, "independent") &&
              by_id(p, "independent")->state == "active", "missing required dependency fails only its dependent");
    } else if (mode == "version") {
        const Plugin* low = by_id(p, "lowdep");
        check(low && low->reason == "dependency_version" && by_id(p, "provider") && by_id(p, "provider")->state == "active",
              "provider below required product version is reported");
    } else if (mode == "initfail") {
        const Plugin* bad = by_id(p, "initfail"), *dependent = by_id(p, "dependent_on_initfail");
        check(bad && bad->reason == "init_failed" && dependent && dependent->reason == "dependency_failed" &&
              by_id(p, "independent") && by_id(p, "independent")->state == "active",
              "init failure blocks required dependent while independent plugin stays active");
    } else if (mode == "abi") {
        const Plugin* bad = by_id(p, "badabi"); check(bad && bad->reason == "abi_mismatch", "server ABI mismatch is reported");
    } else if (mode == "exports") {
        const Plugin* noDescribe = by_file(p, "00_no_describe.dll"), *noInit = by_file(p, "01_no_init.dll");
        check(noDescribe && noDescribe->reason == "missing_export" && noDescribe->error.find("swplugin_describe") != std::string::npos &&
              noInit && noInit->reason == "missing_export" && noInit->error.find("swplugin_init") != std::string::npos,
              "missing describe and init exports are identified");
    } else if (mode == "duplicate") {
        int n = 0; for (const Plugin& q : p) if (q.id == "duplicate" && q.reason == "duplicate_id") ++n;
        check(n == 2 && by_id(p, "independent") && by_id(p, "independent")->state == "active",
              "all candidates sharing an ID fail without file-order winner");
    } else if (mode == "selfcycle") {
        const Plugin* q = by_id(p, "selfcycle");
        check(q && q->reason == "dependency_cycle" && json::find_value(q->raw.c_str(), "cycle") != nullptr,
              "self dependency is reported as a cycle");
    } else if (mode == "cycles") {
        const Plugin* a = by_id(p, "cycle_a"), *b = by_id(p, "cycle_b"), *tail = by_id(p, "cycle_tail");
        check(a && a->reason == "dependency_cycle" && b && b->reason == "dependency_cycle" &&
              tail && tail->reason == "dependency_failed" && by_id(p, "independent") &&
              by_id(p, "independent")->state == "active", "multi-node cycle and its dependent are isolated");
    } else if (mode == "optional") {
        const Plugin* a = by_id(p, "optional_a"), *b = by_id(p, "optional_b"), *missing = by_id(p, "optional_missing");
        bool ar = false, br = false, mr = true; std::string ae, be, me;
        bool ah = a && dependency_state(*a, "optional_b", ar, ae), bh = b && dependency_state(*b, "optional_a", br, be);
        bool mh = missing && dependency_state(*missing, "absent", mr, me);
        check(a && a->state == "active" && b && b->state == "active" && ah && bh && ar != br &&
              ((!ar && ae == "optional_cycle") || (!br && be == "optional_cycle")) &&
              missing && missing->state == "active" && mh && !mr && me == "missing_dependency",
              "optional cycle edge and unresolved optional dependency stay non-fatal");
        const Plugin* low = by_id(p, "optional_low"); bool lr = true; std::string le;
        bool lh = low && dependency_state(*low, "provider", lr, le);
        check(low && low->state == "active" && lh && !lr && le == "dependency_version",
              "an optional provider below the minimum version stays unresolved even if it initialized first");
    } else if (mode == "probe_drone_zero") {
        run_probe_drone_zero(s, probeIni);
    } else if (mode == "probe_legacy") {
        run_probe_tests(s);
    } else if (mode == "tbl_missing") {
        // the consumer's provider is absent: only the consumer fails
        const Plugin* cons = by_id(p, "tblcons"); bool resolved = true; std::string reason;
        bool dependency = cons && dependency_state(*cons, "tblprov", resolved, reason);
        check(cons && cons->reason == "missing_dependency" && dependency && !resolved && reason == "missing_dependency",
              "the consumer stays disabled when its required provider is absent");
        check(by_id(p, "independent") && by_id(p, "independent")->state == "active", "an independent plug-in stays active");
        check(stats_reason(s, "tblcons", "missing_dependency"), "stats.get gives the same reason as status");
    } else if (mode == "tbl_legacy") {
        // the provider is at the required version but has no table: the consumer's init gets NOT_FOUND
        const Plugin* prov = by_id(p, "tblprov"), *cons = by_id(p, "tblcons"); bool resolved = false; std::string reason;
        bool dependency = cons && dependency_state(*cons, "tblprov", resolved, reason);
        check(prov && prov->state == "active" && cons && cons->reason == "missing_dependency" && dependency && resolved,
              "a provider at the required version without the table fails the consumer's initialization");
        check(by_id(p, "independent") && by_id(p, "independent")->state == "active", "an independent plug-in stays active");
        check(stats_reason(s, "tblcons", "missing_dependency"), "stats.get gives the same reason as status");
    } else if (mode == "tbl_mismatch") {
        // the table is offered at 0.9 where the consumer needs 1.0: the host returns ABI
        const Plugin* prov = by_id(p, "tblprov"), *cons = by_id(p, "tblcons"); bool resolved = false; std::string reason;
        bool dependency = cons && dependency_state(*cons, "tblprov", resolved, reason);
        check(prov && prov->state == "active" && cons && cons->reason == "abi_mismatch" && dependency && resolved,
              "an incompatible table version is rejected for the consumer");
        check(by_id(p, "independent") && by_id(p, "independent")->state == "active", "an independent plug-in stays active");
        check(stats_reason(s, "tblcons", "abi_mismatch"), "stats.get gives the same reason as status");
    } else if (mode == "tbl_initfail") {
        const Plugin* prov = by_id(p, "tblprov"), *cons = by_id(p, "tblcons"); bool resolved = false; std::string reason;
        bool dependency = cons && dependency_state(*cons, "tblprov", resolved, reason);
        check(prov && prov->state == "active" && cons && cons->reason == "init_failed" && dependency && resolved,
              "consumer initialization failure leaves its resolved provider active");
        check(by_id(p, "independent") && by_id(p, "independent")->state == "active", "an independent plug-in stays active");
        check(stats_reason(s, "tblcons", "init_failed"), "stats.get gives the same reason as status");
    } else if (mode == "tbl_both" || mode == "tbl_unload") {
        const Plugin* prov = by_id(p, "tblprov"), *cons = by_id(p, "tblcons");
        check(prov && prov->state == "active" && cons && cons->state == "active",
              "provider and consumer load together in dependency order");
        if (mode == "tbl_both") run_consumer_config_tests(s, consumerIni);
    } else if (mode == "config") {
        check(by_id(p, "configtest") && by_id(p, "configtest")->state == "active" &&
              by_id(p, "sibling") && by_id(p, "sibling")->state == "active", "config test plugins are active");
        run_config_tests(s, root, iniPath);
        run_plugin_reload_tests(s, root, iniPath);
        check(ok(call(s, "{\"cmd\":\"config.set\",\"key\":\"configtest.enabled\",\"value\":1}")),
              "final setting is committed before re-injection");
    } else if (mode == "config_table") {
        const Plugin* mismatch = by_id(p, "cfgmismatch"), *notable = by_file(p, "01_notable.dll");
        check(mismatch && mismatch->reason == "config_table_mismatch" && mismatch->state != "active",
              "registered settings that differ from swplugin_config_table fail the load");
        check(notable && notable->reason == "missing_export" && notable->error.find("swplugin_config_table") != std::string::npos,
              "a plug-in without swplugin_config_table export is reported and not loaded");
        check(by_id(p, "provider") && by_id(p, "provider")->state == "active",
              "a plug-in whose table matches still loads next to the refused ones");
    } else if (mode != "reload") {
        check(false, "known test case requested");
    }

    bool unmapped = stop_host(s, mapped);
    check(unmapped, "host and candidate DLLs are unmapped after unload");
    if (mode == "order") {
        std::vector<std::string> lines = read_lines(tracePath);
        int sd = -1, sp = -1; for (size_t i = 0; i < lines.size(); ++i) {
            if (lines[i] == "shutdown:dependent") sd = (int)i;
            if (lines[i] == "shutdown:provider") sp = (int)i;
        }
        check(sd >= 0 && sp > sd, "dependent shutdown precedes provider shutdown");
    }
    if (mode == "tbl_both" || mode == "tbl_unload") {
        std::vector<std::string> lines = read_lines(tracePath);
        int initProv = -1, initCons = -1, shutCons = -1, shutProv = -1;
        for (size_t i = 0; i < lines.size(); ++i) {
            if (lines[i] == "init:tblprov") initProv = (int)i;
            if (lines[i] == "init:tblcons") initCons = (int)i;
            if (lines[i] == "shutdown:tblcons") shutCons = (int)i;
            if (lines[i] == "shutdown:tblprov") shutProv = (int)i;
        }
        check(initProv >= 0 && initCons > initProv, "the provider initializes before the consumer although the consumer's file sorts first");
        check(shutCons >= 0 && shutProv > shutCons, "consumer shutdown precedes provider shutdown");
    }
    if (mode == "reload" || mode == "config") {
        check(start_host(hookPath.c_str(), port, hook, s), "same process reloads host after unload");
        if (s != INVALID_SOCKET) {
            status = call(s, "{\"cmd\":\"status\"}"); p = plugins(json::find_value(status.c_str(), "plugins"));
            if (mode == "reload") check(by_id(p, "provider") && by_id(p, "provider")->state == "active",
                                          "reloaded host initializes plugins again");
            else {
                std::string q = call(s, "{\"cmd\":\"config.get\"}");
                check(ok(q) && get_config_value(q, "configtest.enabled", 1), "immediate setting survives unload and reload");
            }
            mapped.clear(); for (const Plugin& q : p) if (!q.file.empty()) mapped.push_back(q.file);
            check(stop_host(s, mapped), "second unload succeeds after same-process reload");
        }
    }
    WSACleanup();
    std::printf("RESULT: %s (%d failures)\n", failures ? "FAIL" : "ok", failures);
    return failures ? 1 : 0;
}
