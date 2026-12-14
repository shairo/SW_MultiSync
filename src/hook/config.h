// swhook.ini and base IPC configuration. MOD settings are kept in [mod.<id>] sections.
#pragma once
#include <cstdint>
#include <cstring>
#include <cstdio>
#include <cstdlib>
#include <cmath>
#include <string>
#include <vector>
#include <map>
#include "../common/u8path.h"

namespace config {

struct Cfg {
    int gap = 5, budgetWindow = 60, capKbpsPerPeer = 2000;
    int relay = 0, capture = 0, ipcPort = 28215, autoInject = 1, debugUi = 0;
    int modsEnabled = 1;
    int log = 1, dumpWalkFail = 0, dumpWalkFailMax = 200;
};
inline Cfg g_cfg;

struct CfgField {
    const char* name; bool isInt; int Cfg::*ip; double Cfg::*dp; bool startupOnly;
    const char* help; const char* helpJa;
};
inline const CfgField kCfgFields[] = {
    {"gap", true, &Cfg::gap, nullptr, false, "least spacing of added entries and their X (ticks, 1..30)", "中継で足す位置の最小間隔（tick、1〜30）"},
    {"budgetWindow", true, &Cfg::budgetWindow, nullptr, false, "bandwidth window (ticks)", "通信量の上限を数える区間（tick）"},
    {"capKbpsPerPeer", true, &Cfg::capKbpsPerPeer, nullptr, false, "per-peer relay bandwidth cap (kbit/s)", "1人あたりの中継帯域上限（kbit/s）"},
    {"relay", true, &Cfg::relay, nullptr, true, "1 = relay ON at startup", "1 = 注入時に同期改善を ON"},
    {"capture", true, &Cfg::capture, nullptr, true, "1 = start .swcap capture at startup", "1 = 注入時に記録を開始"},
    {"ipcPort", true, &Cfg::ipcPort, nullptr, true, "control-plane TCP port (127.0.0.1)", "GUI や swctl がつなぐ制御ポート"},
    {"autoInject", true, &Cfg::autoInject, nullptr, true, "GUI: inject automatically when server64.exe starts", "GUI: server64.exe 起動時に自動注入"},
    {"debugUi", true, &Cfg::debugUi, nullptr, true, "GUI: show the developer debug tab", "GUI: 開発者向けデバッグタブを表示"},
    {"modsEnabled", true, &Cfg::modsEnabled, nullptr, true, "1 = load DLLs from mods\\ at startup", "1 = 起動時に mods\\ の DLL を読み込む"},
    {"log", true, &Cfg::log, nullptr, false, "1 = write the session .log file", "1 = セッションの .log を書く"},
    {"dumpWalkFail", true, &Cfg::dumpWalkFail, nullptr, false, "1 = record undecodable type=8 frames", "1 = 読み取り失敗フレームを記録"},
    {"dumpWalkFailMax", true, &Cfg::dumpWalkFailMax, nullptr, false, "max walk-fail frames per session", "1セッションで記録する読み取り失敗の上限"},
};
constexpr int kCfgFieldCount = (int)(sizeof(kCfgFields) / sizeof(kCfgFields[0]));

inline const CfgField* find_field(const char* k) { for (const auto& f : kCfgFields) if (!strcmp(f.name, k)) return &f; return nullptr; }
inline double get_cfg(const CfgField& f) { return f.isInt ? (double)(g_cfg.*f.ip) : g_cfg.*f.dp; }
inline bool get_cfg(const char* k, double& v) { const auto* f = find_field(k); if (!f) return false; v = get_cfg(*f); return true; }
inline bool set_cfg(const char* k, double v) {
    if (!std::isfinite(v)) return false;
    auto ci = [](double x) { return (int)(x + 0.5); };
    const auto* f = find_field(k); if (!f) return false;
    if (f->isInt) g_cfg.*f->ip = ci(v); else g_cfg.*f->dp = v;
    if (g_cfg.gap < 1) g_cfg.gap = 1; if (g_cfg.gap > 30) g_cfg.gap = 30;
    if (g_cfg.budgetWindow < 1) g_cfg.budgetWindow = 1;
    if (g_cfg.relay) g_cfg.relay = 1; if (g_cfg.capture) g_cfg.capture = 1;
    if (g_cfg.ipcPort < 1 || g_cfg.ipcPort > 65535) g_cfg.ipcPort = 28215;
    if (g_cfg.autoInject) g_cfg.autoInject = 1; if (g_cfg.debugUi) g_cfg.debugUi = 1;
    if (g_cfg.modsEnabled) g_cfg.modsEnabled = 1; if (g_cfg.log) g_cfg.log = 1;
    if (g_cfg.dumpWalkFail) g_cfg.dumpWalkFail = 1; if (g_cfg.dumpWalkFailMax < 0) g_cfg.dumpWalkFailMax = 0;
    return true;
}
inline void fmt_cfg(const CfgField& f, char* out, size_t n, const Cfg& c = g_cfg) { if (f.isInt) snprintf(out, n, "%d", c.*f.ip); else snprintf(out, n, "%g", c.*f.dp); }
inline void fmt_default(const CfgField& f, char* out, size_t n) { static const Cfg d; fmt_cfg(f, out, n, d); }
inline double default_cfg(const CfgField& f) { static const Cfg d; return f.isInt ? (double)(d.*f.ip) : d.*f.dp; }

struct IniEntry { std::string section, key; double value = 0; };
inline bool parse_line(const std::string& line, std::string& key, double& value) {
    const char* p = line.c_str(); while (*p == ' ' || *p == '\t') ++p;
    if (!*p || *p == '#' || *p == ';' || *p == '[') return false;
    char* e = nullptr; value = strtod(p, &e); if (e == p || !std::isfinite(value)) {
        const char* sep = strpbrk(p, "= \t"); if (!sep) return false;
        key.assign(p, sep); p = sep; while (*p == ' ' || *p == '\t' || *p == '=') ++p;
        value = strtod(p, &e); if (e == p || !std::isfinite(value)) return false;
    } else {
        const char* sep = strpbrk(p, "= \t"); if (!sep) return false;
        key.assign(p, sep);
    }
    return !key.empty();
}
inline std::vector<IniEntry> read_ini(const std::string& path, bool& opened) {
    std::vector<IniEntry> entries; opened = false;
    FILE* f = u8path::fopen(path, "rb"); if (!f) return entries; opened = true;
    char buf[2048]; std::string section;
    while (fgets(buf, sizeof buf, f)) {
        std::string line(buf); if (entries.empty() && line.size() >= 3 && (unsigned char)line[0] == 0xEF && (unsigned char)line[1] == 0xBB && (unsigned char)line[2] == 0xBF) line.erase(0, 3);
        size_t a = line.find_first_not_of(" \t\r\n"); if (a == std::string::npos) continue;
        size_t b = line.find_first_not_of(" \t\r\n", a);
        if (line[a] == '[') { size_t close = line.find(']', a + 1); if (close != std::string::npos) section = line.substr(a + 1, close - a - 1); continue; }
        std::string key; double val;
        if (parse_line(line, key, val)) entries.push_back({section, key, val});
    }
    fclose(f); return entries;
}
inline int load_config_file(const std::string& path) {
    bool opened; auto entries = read_ini(path, opened); if (!opened) return -1;
    int n = 0; for (const auto& e : entries) if (e.section.empty() && set_cfg(e.key.c_str(), e.value)) ++n; return n;
}

struct IniValue { std::string section, key; double value = 0; std::string help; };
inline bool save_config_file(const std::string& path, const std::vector<IniValue>& mods = {}) {
    std::vector<std::string> lines; FILE* f = u8path::fopen(path, "rb");
    if (f) { char buf[2048]; while (fgets(buf, sizeof buf, f)) { std::string s(buf); while (!s.empty() && (s.back() == '\r' || s.back() == '\n')) s.pop_back(); lines.push_back(s); } fclose(f); }
    const std::string bom = "\xEF\xBB\xBF";
    bool hadBom = !lines.empty() && lines[0].compare(0, bom.size(), bom) == 0;
    if (hadBom) lines[0].erase(0, bom.size());
    bool baseSeen[kCfgFieldCount] = {}; std::map<std::string, bool> modSeen;
    for (const auto& m : mods) modSeen[m.section + "\n" + m.key] = false;
    std::string section; size_t firstSection = lines.size();
    auto rewrite = [](std::string& line, const std::string& key, double value) {
        size_t hash = line.find_first_of("#;"); std::string tail = hash == std::string::npos ? "" : line.substr(hash);
        std::string head = key + " = "; char b[64]; snprintf(b, sizeof b, "%g", value); head += b;
        if (!tail.empty()) { while (head.size() < hash) head += ' '; head += ' '; }
        line = head + tail;
    };
    for (std::string& line : lines) {
        size_t a = line.find_first_not_of(" \t"); if (a == std::string::npos) continue;
        if (line[a] == '[') { size_t e = line.find(']', a + 1); if (e != std::string::npos) { section = line.substr(a + 1, e - a - 1); if (firstSection == lines.size()) firstSection = (size_t)(&line - lines.data()); } continue; }
        std::string key; double ignored; if (!parse_line(line, key, ignored)) continue;
        if (section.empty()) {
            const CfgField* fd = find_field(key.c_str()); if (fd) { baseSeen[fd - kCfgFields] = true; rewrite(line, fd->name, get_cfg(*fd)); }
        } else for (const auto& m : mods) if (m.section == section && m.key == key) { modSeen[m.section + "\n" + m.key] = true; rewrite(line, m.key, m.value); break; }
    }
    std::vector<std::string> rootMissing;
    for (int i = 0; i < kCfgFieldCount; ++i) if (!baseSeen[i]) { char b[64]; fmt_cfg(kCfgFields[i], b, sizeof b); rootMissing.push_back(std::string(kCfgFields[i].name) + " = " + b + "   # " + kCfgFields[i].help); }
    if (!rootMissing.empty()) {
        if (!lines.empty() && firstSection > 0 && !lines[firstSection - 1].empty()) rootMissing.insert(rootMissing.begin(), "");
        lines.insert(lines.begin() + firstSection, rootMissing.begin(), rootMissing.end());
    }
    std::map<std::string, std::vector<const IniValue*>> missing;
    for (const auto& m : mods) if (!modSeen[m.section + "\n" + m.key]) missing[m.section].push_back(&m);
    for (const auto& group : missing) {
        bool have = false; for (const auto& line : lines) if (line == "[" + group.first + "]") have = true;
        if (!have) { if (!lines.empty() && !lines.back().empty()) lines.push_back(""); lines.push_back("[" + group.first + "]"); }
        for (const IniValue* m : group.second) {
            char b[64]; snprintf(b, sizeof b, "%g", m->value);
            lines.push_back(m->key + " = " + b + (m->help.empty() ? "" : "   # " + m->help));
        }
    }
    if (hadBom && !lines.empty()) lines[0].insert(0, bom);
    std::string tmp = path + ".tmp"; FILE* w = u8path::fopen(tmp, "wb"); if (!w) return false;
    for (const auto& line : lines) { fputs(line.c_str(), w); fputs("\r\n", w); }
    bool ok = fclose(w) == 0; return ok && u8path::replace(tmp, path);
}

} // namespace config
