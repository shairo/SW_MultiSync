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

constexpr int kMaxPerSend = 24;   // hard cap on Cfg::maxPerSend (buffer sizing in relay18.h)

// Runtime-tunable knobs (loaded from swhook.ini; see set_cfg below).
struct Cfg {
    int    lag         = 5;    // relay cadence and X of the added entries (ticks): the relayed vehicle renders this far behind
    int    relayMinGap = 10;   // relay a vehicle only while its native X to the recipient is at least this (start: 2x)
    double srcRatio    = 0.5;  // relay only when I_src <= native X x this
    int    maxPerSend  = 24;   // entries added to one frame (clamped to kMaxPerSend)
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
    int    lagAuto     = 1;    // 1 = per vehicle, relay at its finest native cadence when finer than lag (follows the game: 5 today, 2 if it sends every 2 ticks)
};
inline Cfg g_cfg;

struct CfgField {
    const char* name;
    bool   isInt;
    int    Cfg::*ip;
    double Cfg::*dp;
    bool   startupOnly;   // applied only at DLL init (reload/set changes the value but not behaviour until restart)
    const char* help;
};
inline const CfgField kCfgFields[] = {
    {"lag",             true,  &Cfg::lag,             nullptr, false, "relay cadence and X of the added entries (ticks)"},
    {"relayMinGap",     true,  &Cfg::relayMinGap,     nullptr, false, "relay a vehicle only while its native X to the recipient is at least this (start: 2x)"},
    {"srcRatio",        false, nullptr, &Cfg::srcRatio,         false, "relay only when source gap <= native gap x this"},
    {"maxPerSend",      true,  &Cfg::maxPerSend,      nullptr, false, "max entries added per frame (<=24)"},
    {"budgetWindow",    true,  &Cfg::budgetWindow,    nullptr, false, "bandwidth window (ticks)"},
    {"capKbpsPerPeer",  true,  &Cfg::capKbpsPerPeer,  nullptr, false, "per-peer relay bandwidth cap (kbit/s)"},
    {"relay",           true,  &Cfg::relay,           nullptr, true,  "1 = relay ON at startup"},
    {"capture",         true,  &Cfg::capture,         nullptr, true,  "1 = start .swcap capture at startup"},
    {"ipcPort",         true,  &Cfg::ipcPort,         nullptr, true,  "control-plane TCP port (127.0.0.1)"},
    {"autoInject",      true,  &Cfg::autoInject,      nullptr, true,  "GUI: 1 = inject automatically when server64.exe starts"},
    {"debugUi",         true,  &Cfg::debugUi,         nullptr, true,  "GUI: 1 = show the developer debug tab (experiments; not for normal use)"},
    {"log",             true,  &Cfg::log,             nullptr, false, "1 = write the session .log file"},
    {"dumpWalkFail",    true,  &Cfg::dumpWalkFail,    nullptr, false, "1 = record undecodable type=8 frames to walkfail_*.swcap"},
    {"dumpWalkFailMax", true,  &Cfg::dumpWalkFailMax, nullptr, false, "max walk-fail frames per session"},
    {"lagAuto",         true,  &Cfg::lagAuto,         nullptr, false, "1 = per vehicle, relay at its finest native cadence when finer than lag (lag = upper bound)"},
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
    if (!f) {
        if (!strcmp(k, "hotkeys")) return true;   // removed in 0.2: accepted and ignored for old ini files
        if (!strcmp(k, "lagRatio") || !strcmp(k, "lagMin")) return true;   // pre-I_src model: accepted and ignored
        if (!strcmp(k, "horizonMax")) return true;
        if (!strcmp(k, "relay18")) return true;      // 0.2.5-webmap test builds: one switch (`relay`) now; accepted and ignored
        if (!strcmp(k, "relay18LagAuto")) return set_cfg("lagAuto", v);   // 0.2.5-webmap test builds' name of lagAuto
        // removed in 0.3.0 with the 0x81 relay and the freeze detector: accepted and ignored for old ini files
        static const char* const kGone[] = { "intervalMin", "intervalMax", "lodDenser", "distLod", "stale", "gapOutlier",
                                             "freezePoseMs", "freezeDefMs" };
        for (const char* g : kGone) if (!strcmp(k, g)) return true;
        return false;
    }
    if (f->isInt) g_cfg.*f->ip = ci(v); else g_cfg.*f->dp = v;
    // clamps
    if (g_cfg.lag < 0) g_cfg.lag = 0;
    if (g_cfg.srcRatio < 0) g_cfg.srcRatio = 0; if (g_cfg.srcRatio > 1) g_cfg.srcRatio = 1;
    if (g_cfg.maxPerSend > kMaxPerSend) g_cfg.maxPerSend = kMaxPerSend;
    if (g_cfg.maxPerSend < 1) g_cfg.maxPerSend = 1;
    if (g_cfg.budgetWindow < 1) g_cfg.budgetWindow = 1;
    if (g_cfg.relay)   g_cfg.relay = 1;
    if (g_cfg.capture) g_cfg.capture = 1;
    if (g_cfg.ipcPort < 1 || g_cfg.ipcPort > 65535) g_cfg.ipcPort = 28215;
    if (g_cfg.autoInject) g_cfg.autoInject = 1;
    if (g_cfg.log) g_cfg.log = 1;
    if (g_cfg.dumpWalkFail) g_cfg.dumpWalkFail = 1;
    if (g_cfg.dumpWalkFailMax < 0) g_cfg.dumpWalkFailMax = 0;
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
inline void fmt_cfg(const CfgField& f, char* out, size_t n) {
    if (f.isInt) snprintf(out, n, "%d", g_cfg.*f.ip);
    else         snprintf(out, n, "%g", g_cfg.*f.dp);
}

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
