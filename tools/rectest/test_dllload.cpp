#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <fstream>
#include "../../src/common/json.h"
#include "../../src/hook/config.h"

static bool send_all(SOCKET s, const char* p, size_t n) {
    while (n) { int r = send(s, p, (int)n, 0); if (r <= 0) return false; p += r; n -= (size_t)r; }
    return true;
}
static std::string call(SOCKET s, const std::string& req) {
    if (!send_all(s, (req + "\n").data(), req.size() + 1)) return {};
    std::string out; char b[4096];
    while (out.find('\n') == std::string::npos) {
        int n = recv(s, b, sizeof b, 0); if (n <= 0) return {};
        out.append(b, (size_t)n);
    }
    out.resize(out.find('\n')); if (!out.empty() && out.back() == '\r') out.pop_back(); return out;
}
static bool ok(const std::string& r) { bool v = false; json::get_bool(r.c_str(), "ok", v); return v; }
static int count(const char* arr) { int n = 0; json::for_each_elem(arr, [&](const char*) { ++n; }); return n; }
static bool check(bool pass, const char* label) {
    printf("%s %s\n", pass ? "CHECK ok" : "CHECK FAIL", label); return pass;
}
static bool read_ini(const char* path, const char* needle) {
    std::ifstream f(path, std::ios::binary); std::string s((std::istreambuf_iterator<char>(f)), {});
    return s.find(needle) != std::string::npos;
}

int main(int argc, char** argv) {
    if (argc != 5) { puts("usage: test_dllload <swhook.dll> <port> <webmap|legacy|bom|nomods|disabled|badmods> <swhook.ini>"); return 2; }
    int port = atoi(argv[2]); std::string mode = argv[3];
    HMODULE hook = LoadLibraryA(argv[1]); if (!hook) { printf("LoadLibrary failed: %lu\n", GetLastError()); return 2; }
    WSADATA wd{}; WSAStartup(MAKEWORD(2, 2), &wd);
    SOCKET s = INVALID_SOCKET;
    for (int i = 0; i < 150 && s == INVALID_SOCKET; ++i) {
        s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        sockaddr_in a{}; a.sin_family = AF_INET; a.sin_port = htons((u_short)port); a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        if (connect(s, (sockaddr*)&a, sizeof a) == SOCKET_ERROR) { closesocket(s); s = INVALID_SOCKET; Sleep(100); }
    }
    if (s == INVALID_SOCKET) { puts("IPC connect failed"); return 2; }
    DWORD timeout = 5000; setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, (const char*)&timeout, sizeof timeout);
    int failures = 0;
    std::string r = call(s, "{\"cmd\":\"ping\"}"); failures += !check(ok(r), "ping responds");
    r = call(s, "{\"cmd\":\"status\"}"); failures += !check(ok(r), "status responds");
    const char* mods = json::find_value(r.c_str(), "mods");
    failures += !check(mods != nullptr, "status has mods array");
    failures += !check(json::find_value(r.c_str(), "addon") == nullptr, "status has no addon field");
    std::string stats = call(s, "{\"cmd\":\"stats.get\"}");
    failures += !check(ok(stats) && json::find_value(stats.c_str(), "mods") != nullptr, "stats.get has mods array");
    int modCount = count(mods);
    if (mode == "nomods" || mode == "disabled") {
        failures += !check(modCount == 0, "disabled or absent folder yields mods:[]");
        r = call(s, "{\"cmd\":\"addon.poses\",\"tc\":1,\"data\":[]}");
        std::string error; json::get_str(r.c_str(), "error", error);
        failures += !check(!ok(r) && error.find("unknown cmd: addon.poses") != std::string::npos, "unregistered addon.poses is unknown");
        failures += !check(ok(call(s, "{\"cmd\":\"relay.set\",\"enabled\":true}")), "built-in relay command works");
        failures += !check(ok(call(s, "{\"cmd\":\"relay.set\",\"enabled\":false}")), "built-in relay command returns OFF");
    } else {
        bool webmapActive = false, failedNoExport = false, failedAbi = false;
        json::for_each_elem(mods, [&](const char* m) {
            std::string id, file, state, error; json::get_str(m, "id", id); json::get_str(m, "file", file);
            json::get_str(m, "state", state); json::get_str(m, "error", error);
            if (id == "webmap" && state == "active") webmapActive = true;
            if (file == "00_noexport.dll" && state == "failed" && error.find("missing swmod_init") != std::string::npos) failedNoExport = true;
            if (file == "01_badabi.dll" && state == "failed" && error.find("ABI major/minor") != std::string::npos) failedAbi = true;
        });
        failures += !check(webmapActive, "webmap appears active");
        if (mode == "badmods") {
            failures += !check(failedNoExport && failedAbi, "broken and ABI-mismatched MODs report failed");
        }
        r = call(s, "{\"cmd\":\"addon.poses\",\"tc\":12000,\"data\":[]}");
        double records = -1, fed = -1; bool offsetKnown = true;
        json::get_num(r.c_str(), "records", records); json::get_num(r.c_str(), "fed", fed); json::get_bool(r.c_str(), "offsetKnown", offsetKnown);
        failures += !check(ok(r) && records == 0 && fed == 0 && !offsetKnown && json::find_value(r.c_str(), "offset") != nullptr,
                           "addon.poses returns expected fields");
        r = call(s, "{\"cmd\":\"addon.kinds\",\"Missile\":[],\"Ship\":[],\"Tank\":[],\"SubMarine\":[],\"AirCraft\":[]}");
        failures += !check(ok(r) && json::find_value(r.c_str(), "vehicles") != nullptr, "addon.kinds returns ok");
        r = call(s, "{\"cmd\":\"config.get\"}"); const char* cfg = json::find_value(r.c_str(), "config"); double tank = -1;
        failures += !check(ok(r) && json::get_num(cfg, "webmap.addonTank", tank), "config.get exposes webmap.addonTank");
        if (mode == "legacy") failures += !check(tank == 1, "legacy root addonTank=1 is read");
        if (mode == "bom") failures += !check(tank == 0, "UTF-8 BOM and MOD section load correctly");
        if (mode == "webmap" || mode == "bom") {
            r = call(s, "{\"cmd\":\"config.set\",\"key\":\"webmap.addonTank\",\"value\":1}");
            failures += !check(ok(r), "config.set accepts webmap.addonTank");
            r = call(s, "{\"cmd\":\"config.save\"}");
            failures += !check(ok(r) && read_ini(argv[4], "[mod.webmap]") && read_ini(argv[4], "addonTank = 1"),
                               "config.save writes [mod.webmap] setting");
            config::g_cfg = config::Cfg(); config::load_config_file(argv[4]); config::set_cfg("relay", 1);
            bool guiSave = config::save_config_file(argv[4]);
            failures += !check(guiSave && read_ini(argv[4], "[mod.webmap]") && read_ini(argv[4], "addonTank = 1"),
                               "GUI-style startup save preserves MOD section");
        }
    }
    r = call(s, "{\"cmd\":\"unload\"}"); failures += !check(ok(r), "unload accepted");
    closesocket(s); s = INVALID_SOCKET;
    bool hookGone = false, webmapGone = false;
    for (int i = 0; i < 150; ++i) {
        hookGone = GetModuleHandleA("swhook.dll") == nullptr;
        webmapGone = GetModuleHandleA("webmap.dll") == nullptr;
        if (hookGone && webmapGone) break;
        Sleep(100);
    }
    failures += !check(hookGone, "host DLL is unmapped after unload");
    if (mode != "nomods" && mode != "disabled") failures += !check(webmapGone, "MOD DLL is unmapped after unload");
    WSACleanup();
    // FreeLibraryAndExitThread has already released the LoadLibrary reference when unload succeeds.
    (void)hook;
    printf("RESULT: %s (%d failures)\n", failures ? "FAIL" : "ok", failures);
    return failures ? 1 : 0;
}
