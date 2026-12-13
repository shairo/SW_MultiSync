// config.h — the swhook.ini / IPC config table, shared by the DLL, the GUI and swctl (header-only).
// Knobs are table-driven: adding one = a Cfg member + one kCfgFields row; ini load/save, IPC config.get /
// config.set and the startup log pick it up. All DLL calls run under g_cs.
#pragma once
#include <cstdint>
#include <cstring>
#include <cstdio>
#include <string>
#include <vector>
#include "../common/u8path.h"

namespace config {

// Runtime-tunable knobs (loaded from swhook.ini; see set_cfg below).
struct Cfg {
    int    gap         = 5;    // least spacing (ticks) of the entries the relay adds and their X: the relayed vehicle renders about this far behind (1..30)
    int    budgetWindow    = 60;   // per-recipient budget window (ticks ≈ 1s)
    int    capKbpsPerPeer  = 2000; // per-recipient relay bandwidth cap (kbit/s) — safety valve
    // startup behaviour (read once at init by the DLL; a later config.reload does not re-apply them)
    int    relay   = 0;   // 1 = relay ON at startup
    int    capture = 0;   // 1 = auto-start .swcap capture at startup (default off: capture is for diagnosis)
    int    ipcPort = 28215; // localhost TCP port of the control-plane (GUI/CLI/other tools)
    int    autoInject = 1; // GUI only: inject as soon as server64.exe appears (the DLL ignores this key)
    int    debugUi    = 0; // GUI only: show the developer debug tab (hold / nudge experiments)
    // logging (hot-reloadable)
    int    log          = 1;   // 1 = write the session .log (event lines: startup, config, relay stats, hook status)
    int    dumpWalkFail = 0;   // 1 = record every type=8 frame the walker could not fully decode (walkfail_*.swcap)
    int    dumpWalkFailMax = 200; // cap on walk-fail frames per session (disk safety)
    // WebMap addon poses (addon.h): a source for the relay of far vehicles. Per vehicle kind (IPC addon.kinds).
    int    addonPoses  = 1;    // 1 = feed the addon's poses (IPC addon.poses) to relay18 once they match the native stream
    int    addonMissile = 1;   // kinds switched on for the addon source (the others stay native)
    int    addonShip   = 0;
    int    addonTank   = 0;
    int    addonSub    = 0;
    int    addonAir    = 0;
    int    addonOther  = 0;
};
inline Cfg g_cfg;

struct CfgField {
    const char* name;
    bool   isInt;
    int    Cfg::*ip;
    double Cfg::*dp;
    bool   startupOnly;   // applied only at DLL init (reload/set changes the value but not behaviour until restart)
    const char* help;     // English: ini comments, IPC config.get, swctl
    const char* helpJa;   // Japanese: the GUI settings tab
};
inline const CfgField kCfgFields[] = {
    {"gap",             true,  &Cfg::gap,             nullptr, false, "least spacing of added entries and their X (ticks, 1..30); the relayed vehicle renders about this far behind", "中継で足す位置の最小間隔（tick、1〜30）。遠くの車両がだいたいこの分だけ遅れて表示される。小さいほど滑らかになるが通信量が増える"},
    {"budgetWindow",    true,  &Cfg::budgetWindow,    nullptr, false, "bandwidth window (ticks)", "通信量の上限を数える区間（tick。60 ≒ 1 秒）"},
    {"capKbpsPerPeer",  true,  &Cfg::capKbpsPerPeer,  nullptr, false, "per-peer relay bandwidth cap (kbit/s)", "1人あたりの中継で増やす通信量の上限（kbit/s）。安全弁"},
    {"relay",           true,  &Cfg::relay,           nullptr, true,  "1 = relay ON at startup", "1 = 注入した時点で同期改善を ON にする"},
    {"capture",         true,  &Cfg::capture,         nullptr, true,  "1 = start .swcap capture at startup", "1 = 注入した時点で .swcap の記録を始める"},
    {"ipcPort",         true,  &Cfg::ipcPort,         nullptr, true,  "control-plane TCP port (127.0.0.1)", "GUI や swctl がつなぐ制御ポート（127.0.0.1）"},
    {"autoInject",      true,  &Cfg::autoInject,      nullptr, true,  "GUI: 1 = inject automatically when server64.exe starts", "GUI: 1 = server64.exe が起動したら自動で注入する"},
    {"debugUi",         true,  &Cfg::debugUi,         nullptr, true,  "GUI: 1 = show the developer debug tab (experiments; not for normal use)", "GUI: 1 = 開発者向けの「デバッグ」タブを表示する（実験用。通常は 0）"},
    {"log",             true,  &Cfg::log,             nullptr, false, "1 = write the session .log file", "1 = セッションの .log を書く"},
    {"dumpWalkFail",    true,  &Cfg::dumpWalkFail,    nullptr, false, "1 = record undecodable type=8 frames to walkfail_*.swcap", "1 = 読み取れなかった type=8 の送信を walkfail_*.swcap に記録する"},
    {"dumpWalkFailMax", true,  &Cfg::dumpWalkFailMax, nullptr, false, "max walk-fail frames per session", "1セッションで記録する読み取り失敗の上限"},
    {"addonPoses",      true,  &Cfg::addonPoses,      nullptr, false, "1 = feed the WebMap addon's poses (addon.poses) to the relay as a source for far vehicles, once they match the native stream", "1 = WebMap アドオンの車両の姿勢（addon.poses）を、遠い車両の中継の元データに使う（ゲームの送信と照合が取れてから）"},
    {"addonMissile",    true,  &Cfg::addonMissile,    nullptr, false, "addon source on for missiles (addon.kinds)", "ミサイルの車両に、アドオンの姿勢を元データとして使う（addon.kinds の種類）"},
    {"addonShip",       true,  &Cfg::addonShip,       nullptr, false, "addon source on for ships (addon.kinds)", "船の車両に、アドオンの姿勢を元データとして使う"},
    {"addonTank",       true,  &Cfg::addonTank,       nullptr, false, "addon source on for tanks (addon.kinds)", "戦車の車両に、アドオンの姿勢を元データとして使う"},
    {"addonSub",        true,  &Cfg::addonSub,        nullptr, false, "addon source on for submarines (addon.kinds)", "潜水艦の車両に、アドオンの姿勢を元データとして使う"},
    {"addonAir",        true,  &Cfg::addonAir,        nullptr, false, "addon source on for aircraft (addon.kinds)", "航空機の車両に、アドオンの姿勢を元データとして使う"},
    {"addonOther",      true,  &Cfg::addonOther,      nullptr, false, "addon source on for vehicles of no listed kind (addon.kinds); every vehicle until a kind list arrives", "どの種類にも入らない車両に、アドオンの姿勢を元データとして使う（種類の一覧が届くまでは全部の車両。MapViewer なしで使うときは 1）"},
};
constexpr int kCfgFieldCount = (int)(sizeof(kCfgFields) / sizeof(kCfgFields[0]));

inline const CfgField* find_field(const char* k) {
    for (const CfgField& f : kCfgFields) if (!strcmp(f.name, k)) return &f;
    return nullptr;
}
inline double get_cfg(const CfgField& f) { return f.isInt ? (double)(g_cfg.*f.ip) : g_cfg.*f.dp; }
inline bool   get_cfg(const char* k, double& v) { const CfgField* f = find_field(k); if (!f) return false; v = get_cfg(*f); return true; }

// Apply one "key value" pair to g_cfg. Returns true if the key was recognized. Values that size
// buffers or must be sane are clamped here (the only place clamps live).
inline bool set_cfg(const char* k, double v) {
    auto ci = [](double x){ return (int)(x + 0.5); };
    const CfgField* f = find_field(k);
    if (!f) return false;
    if (f->isInt) g_cfg.*f->ip = ci(v); else g_cfg.*f->dp = v;
    // clamps
    if (g_cfg.gap < 1) g_cfg.gap = 1; if (g_cfg.gap > 30) g_cfg.gap = 30;
    if (g_cfg.budgetWindow < 1) g_cfg.budgetWindow = 1;
    if (g_cfg.relay)   g_cfg.relay = 1;
    if (g_cfg.capture) g_cfg.capture = 1;
    if (g_cfg.ipcPort < 1 || g_cfg.ipcPort > 65535) g_cfg.ipcPort = 28215;
    if (g_cfg.autoInject) g_cfg.autoInject = 1;
    if (g_cfg.log) g_cfg.log = 1;
    if (g_cfg.dumpWalkFail) g_cfg.dumpWalkFail = 1;
    if (g_cfg.dumpWalkFailMax < 0) g_cfg.dumpWalkFailMax = 0;
    if (g_cfg.addonPoses) g_cfg.addonPoses = 1;
    if (g_cfg.addonMissile) g_cfg.addonMissile = 1;
    if (g_cfg.addonShip) g_cfg.addonShip = 1;
    if (g_cfg.addonTank) g_cfg.addonTank = 1;
    if (g_cfg.addonSub) g_cfg.addonSub = 1;
    if (g_cfg.addonAir) g_cfg.addonAir = 1;
    if (g_cfg.addonOther) g_cfg.addonOther = 1;
    return true;
}

// Load "key = value" lines from an INI-style config file (blank lines and '#'/';' comments ignored;
// '=' or whitespace separates key and value). Returns the number of keys applied, or -1 if the file
// could not be opened (caller keeps defaults). Safe to call again at runtime to hot-reload.
inline int load_config_file(const std::string& path) {   // UTF-8 path
    FILE* f = u8path::fopen(path, "rb");
    if (!f) return -1;
    char line[256]; int applied = 0;
    while (fgets(line, sizeof(line), f)) {
        char* p = line;
        while (*p == ' ' || *p == '\t') p++;
        if (*p == '#' || *p == ';' || *p == '\r' || *p == '\n' || *p == 0) continue;
        char key[64]; double val;
        // accept "key = value", "key=value", or "key value"
        if (sscanf(p, "%63[^=# \t] = %lf", key, &val) == 2 ||
            sscanf(p, "%63[^=# \t]=%lf",   key, &val) == 2 ||
            sscanf(p, "%63s %lf",          key, &val) == 2) {
            if (set_cfg(key, val)) applied++;
        }
    }
    fclose(f);
    return applied;
}

// Format a config value the way the ini expects it (ints plain, doubles via %g).
inline void fmt_cfg(const CfgField& f, char* out, size_t n, const Cfg& c = g_cfg) {
    if (f.isInt) snprintf(out, n, "%d", c.*f.ip);
    else         snprintf(out, n, "%g", c.*f.dp);
}
// The built-in default of a key (the Cfg member initializer), formatted like fmt_cfg.
inline void fmt_default(const CfgField& f, char* out, size_t n) { static const Cfg d; fmt_cfg(f, out, n, d); }
inline double default_cfg(const CfgField& f) { static const Cfg d; return f.isInt ? (double)(d.*f.ip) : d.*f.dp; }

// Write g_cfg back to `path`, preserving the file's comments and layout: every existing "key = value"
// line whose key we know gets its value rewritten in place (trailing comment kept); keys absent from
// the file are appended at the end. Written via a temp file + rename so a crash never truncates the
// ini. Returns true on success.
inline bool save_config_file(const std::string& path) {  // UTF-8 path
    std::vector<std::string> out;
    bool seen[kCfgFieldCount] = {false};
    FILE* f = u8path::fopen(path, "rb");
    if (f) {
        char line[512];
        while (fgets(line, sizeof line, f)) {
            std::string L(line);
            while (!L.empty() && (L.back() == '\n' || L.back() == '\r')) L.pop_back();
            const char* p = line; while (*p == ' ' || *p == '\t') p++;
            char key[64] = {0};
            bool comment = (*p == '#' || *p == ';' || *p == 0 || *p == '\r' || *p == '\n');
            if (!comment && sscanf(p, "%63[^=# \t]", key) == 1) {
                const CfgField* fd = find_field(key);
                if (fd) {
                    int idx = (int)(fd - kCfgFields); seen[idx] = true;
                    // keep everything from the first '#' (trailing comment) on this line
                    size_t hash = L.find('#');
                    std::string tail = hash == std::string::npos ? "" : L.substr(hash);
                    char val[64]; fmt_cfg(*fd, val, sizeof val);
                    // pad to the original comment column when possible for a tidy file
                    std::string head = std::string(fd->name) + " = " + val;
                    if (!tail.empty()) { while (head.size() < hash) head += ' '; if (head.back() != ' ') head += ' '; }
                    L = head + tail;
                }
            }
            out.push_back(L);
        }
        fclose(f);
    }
    bool anyMissing = false;
    for (int i = 0; i < kCfgFieldCount; i++) if (!seen[i]) anyMissing = true;
    if (anyMissing) {
        if (!out.empty() && !out.back().empty()) out.push_back("");
        out.push_back("# --- added by swhook (config.save) ---");
        for (int i = 0; i < kCfgFieldCount; i++) if (!seen[i]) {
            char val[64]; fmt_cfg(kCfgFields[i], val, sizeof val);
            out.push_back(std::string(kCfgFields[i].name) + " = " + val + "   # " + kCfgFields[i].help);
        }
    }
    std::string tmp = path + ".tmp";
    FILE* w = u8path::fopen(tmp, "wb");
    if (!w) return false;
    for (const std::string& L : out) { fputs(L.c_str(), w); fputs("\r\n", w); }
    fclose(w);
    return u8path::replace(tmp, path);
}

} // namespace config
