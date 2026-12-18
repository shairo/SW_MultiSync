// Strict per-plugin UTF-8 ini storage. The host owns files and commits them by atomic replacement.
#pragma once
#include <windows.h>
#include <algorithm>
#include <cerrno>
#include <cfloat>
#include <clocale>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>
#include <vector>
#include "../pluginapi/swplugin.h"
#include "../common/json.h"

namespace pluginconfig {

constexpr size_t kMaxBytes = 65536;
enum class State { ok, missing, invalid, io_error };
struct Field { std::string key; uint32_t type = 0; double def = 0, min = 0, max = 0; };
struct FileMeta {
    bool exists = false;
    uint64_t size = 0;
    FILETIME writeTime{};
    DWORD volume = 0, indexHigh = 0, indexLow = 0;
};
struct Line {
    std::string text, ending;
    std::string key;
    size_t valueBegin = 0, valueEnd = 0;
    bool setting = false;
};
struct Document {
    State state = State::missing;
    std::string message;
    bool bom = false;
    FileMeta meta;
    std::string original;
    std::vector<Line> lines;
    std::map<std::string, double> values;
};

inline std::string state_name(State s) {
    switch (s) {
    case State::ok: return "ok";
    case State::missing: return "missing";
    case State::invalid: return "invalid";
    default: return "io_error";
    }
}
inline const char* state_message(State s) {
    switch (s) {
    case State::ok: return "設定ファイルを読み込みました。";
    case State::missing: return "設定ファイルはまだありません。変更時に作成します。";
    case State::invalid: return "設定ファイルの形式が正しくありません。既定値で起動しました。";
    default: return "設定ファイルを読み込めません。既定値で起動しました。";
    }
}

inline bool valid_utf8(const std::string& s) {
    const unsigned char* p = reinterpret_cast<const unsigned char*>(s.data());
    size_t i = 0;
    while (i < s.size()) {
        unsigned char c = p[i++];
        if (c < 0x80) continue;
        if (c >= 0xC2 && c <= 0xDF) {
            if (i >= s.size() || (p[i++] & 0xC0) != 0x80) return false;
        } else if (c >= 0xE0 && c <= 0xEF) {
            if (i + 1 >= s.size()) return false;
            unsigned char b1 = p[i++], b2 = p[i++];
            if ((b1 & 0xC0) != 0x80 || (b2 & 0xC0) != 0x80 ||
                (c == 0xE0 && b1 < 0xA0) || (c == 0xED && b1 >= 0xA0)) return false;
        } else if (c >= 0xF0 && c <= 0xF4) {
            if (i + 2 >= s.size()) return false;
            unsigned char b1 = p[i++], b2 = p[i++], b3 = p[i++];
            if ((b1 & 0xC0) != 0x80 || (b2 & 0xC0) != 0x80 || (b3 & 0xC0) != 0x80 ||
                (c == 0xF0 && b1 < 0x90) || (c == 0xF4 && b1 > 0x8F)) return false;
        } else return false;
    }
    return true;
}

// A plug-in ID: its INI file name and the prefix of its keys. Starts with a lower-case letter; then lower-case letters,
// digits and '_'; at most 32 bytes; not a Windows device name. The server and the GUI (without a server) both check it.
inline bool valid_id(const std::string& s) {
    if (s.empty() || s.size() > 32 || s[0] < 'a' || s[0] > 'z') return false;
    for (char c : s) if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_')) return false;
    if (s == "con" || s == "prn" || s == "aux" || s == "nul") return false;
    return !(s.size() == 4 && (s.compare(0, 3, "com") == 0 || s.compare(0, 3, "lpt") == 0) && s[3] >= '1' && s[3] <= '9');
}
inline bool valid_key(const std::string& key) {
    if (key.empty() || key.size() > 63 || !((key[0] >= 'A' && key[0] <= 'Z') || (key[0] >= 'a' && key[0] <= 'z'))) return false;
    for (char c : key) if (!((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
                             (c >= '0' && c <= '9') || c == '_')) return false;
    return true;
}
// One setting as its plug-in declares it: the same checks serve registration (swplugin_init) and the
// table read without a server (swplugin_config_table), so both see the same settings.
struct Spec { std::string key, label, help; uint32_t type = 0, flags = 0; double def = 0, min = 0, max = 0; };
inline bool read_sw_text(const SwText* t, uint32_t maxBytes, std::string& out, bool allowEmpty = false) {
    if (!t || t->size < sizeof(SwText) || t->bytes > maxBytes || (!allowEmpty && !t->bytes) ||
        (t->bytes && !t->data) || (t->bytes && memchr(t->data, 0, t->bytes))) return false;
    out.assign(t->data ? t->data : "", t->bytes); return valid_utf8(out);
}
inline bool read_spec(const SwConfigDef* d, Spec& out, std::string& error) {
    if (!d || d->size < sizeof(SwConfigDef) || d->reserved || !std::isfinite(d->default_value) ||
        !std::isfinite(d->min_value) || !std::isfinite(d->max_value) || d->min_value > d->max_value ||
        d->default_value < d->min_value || d->default_value > d->max_value ||
        (d->type != SWPLUGIN_CFG_BOOL && d->type != SWPLUGIN_CFG_I32 && d->type != SWPLUGIN_CFG_F64) ||
        (d->flags & ~SWPLUGIN_CFG_SHOW)) { error = "invalid setting definition"; return false; }
    Spec s; s.type = d->type; s.flags = d->flags; s.def = d->default_value; s.min = d->min_value; s.max = d->max_value;
    if (!read_sw_text(&d->key, 63, s.key) || !valid_key(s.key) ||
        !read_sw_text(&d->label, 128, s.label) || s.label.empty() || !read_sw_text(&d->help, 512, s.help, true)) {
        error = "invalid setting name, label or help"; return false;
    }
    if (d->type == SWPLUGIN_CFG_BOOL && (d->min_value != 0 || d->max_value != 1 ||
        (d->default_value != 0 && d->default_value != 1))) { error = "invalid bool setting range"; return false; }
    if (d->type == SWPLUGIN_CFG_I32 && (std::floor(d->default_value) != d->default_value ||
        std::floor(d->min_value) != d->min_value || std::floor(d->max_value) != d->max_value ||
        d->min_value < INT32_MIN || d->max_value > INT32_MAX)) { error = "invalid integer setting range"; return false; }
    out = std::move(s); return true;
}
// The whole table: at most SWPLUGIN_MAX_CONFIG_KEYS settings with unique names.
inline bool read_table(const SwConfigTable* t, std::vector<Spec>& out, std::string& error) {
    out.clear();
    if (!t || t->size < sizeof(SwConfigTable) || t->count > SWPLUGIN_MAX_CONFIG_KEYS || (t->count && !t->items)) {
        error = "invalid configuration table"; return false;
    }
    for (uint32_t i = 0; i < t->count; ++i) {
        Spec s; if (!read_spec(&t->items[i], s, error)) return false;
        for (const Spec& old : out) if (old.key == s.key) { error = "duplicate setting in configuration table"; return false; }
        out.push_back(std::move(s));
    }
    return true;
}
inline bool same_spec(const Spec& a, const Spec& b) {
    return a.key == b.key && a.label == b.label && a.help == b.help && a.type == b.type && a.flags == b.flags &&
        a.def == b.def && a.min == b.min && a.max == b.max;
}

inline const Field* find_field(const std::vector<Field>& fields, const std::string& key) {
    for (const Field& f : fields) if (f.key == key) return &f;
    return nullptr;
}
template<class T> inline bool valid_value(const T& f, double v) {
    return std::isfinite(v) && v >= f.min && v <= f.max &&
        (f.type == SWPLUGIN_CFG_BOOL ? (v == 0 || v == 1) :
         f.type == SWPLUGIN_CFG_I32 ? (std::floor(v) == v && v >= INT32_MIN && v <= INT32_MAX) :
         f.type == SWPLUGIN_CFG_F64);
}
inline size_t trim_left(const std::string& s, size_t at, size_t end) {
    while (at < end && (s[at] == ' ' || s[at] == '\t')) ++at;
    return at;
}
inline size_t trim_right(const std::string& s, size_t begin, size_t end) {
    while (end > begin && (s[end - 1] == ' ' || s[end - 1] == '\t')) --end;
    return end;
}
inline bool parse_number(const std::string& token, const Field& f, double& value) {
    if (token.empty()) return false;
    if (f.type == SWPLUGIN_CFG_BOOL) {
        if (token == "0") value = 0;
        else if (token == "1") value = 1;
        else return false;
    } else if (f.type == SWPLUGIN_CFG_I32) {
        errno = 0; char* end = nullptr; long long q = strtoll(token.c_str(), &end, 10);
        if (errno == ERANGE || end == token.c_str() || *end != 0 || q < INT32_MIN || q > INT32_MAX) return false;
        value = static_cast<double>(q);
    } else if (f.type == SWPLUGIN_CFG_F64) {
        static _locale_t cLocale = _create_locale(LC_NUMERIC, "C");
        if (!cLocale) return false;
        errno = 0; char* end = nullptr; double q = _strtod_l(token.c_str(), &end, cLocale);
        if (errno == ERANGE || end == token.c_str() || *end != 0 || !std::isfinite(q)) return false;
        value = q;
    } else return false;
    return value >= f.min && value <= f.max;
}
inline std::string format_value(const Field& f, double value) {
    char buf[96] = {};
    if (f.type == SWPLUGIN_CFG_BOOL) return value != 0 ? "1" : "0";
    if (f.type == SWPLUGIN_CFG_I32) { _snprintf_s(buf, sizeof buf, _TRUNCATE, "%d", static_cast<int>(value)); return buf; }
    static _locale_t cLocale = _create_locale(LC_NUMERIC, "C");
    _snprintf_l(buf, sizeof buf, "%.*g", cLocale, DBL_DECIMAL_DIG, value);
    return buf;
}
inline bool valid_line(Line& line, const std::vector<Field>& fields,
                       std::map<std::string, bool>& seen, Document& doc) {
    std::string& error = doc.message;
    const std::string& s = line.text;
    size_t begin = trim_left(s, 0, s.size());
    if (begin == s.size() || s[begin] == '#' || s[begin] == ';') return true;
    if (s[begin] == '[') { error = "section headers are not allowed"; return false; }
    size_t eq = s.find('=', begin);
    if (eq == std::string::npos) { error = "setting line has no '='"; return false; }
    size_t keyEnd = trim_right(s, begin, eq);
    if (keyEnd == begin) { error = "empty setting name"; return false; }
    line.key.assign(s, begin, keyEnd - begin);
    if (!valid_key(line.key)) { error = "invalid setting name"; return false; }
    if (seen.find(line.key) != seen.end()) { error = "duplicate setting name"; return false; }
    seen[line.key] = true;
    size_t vBegin = trim_left(s, eq + 1, s.size());
    size_t comment = s.find_first_of("#;", vBegin);
    if (comment == std::string::npos) comment = s.size();
    size_t vEnd = trim_right(s, vBegin, comment);
    if (vBegin == vEnd) { error = "empty setting value"; return false; }
    line.valueBegin = vBegin; line.valueEnd = vEnd; line.setting = true;
    const Field* f = find_field(fields, line.key);
    if (!f) return true; // Unknown values stay opaque and the original line is preserved.
    std::string token(s, vBegin, vEnd - vBegin); double value = 0;
    if (!parse_number(token, *f, value)) { error = "invalid value for " + line.key; return false; }
    doc.values[line.key] = value;
    return true;
}

inline Document parse(std::string bytes, const std::vector<Field>& fields) {
    Document d; d.state = State::ok; d.meta.exists = true; d.meta.size = bytes.size();
    if (bytes.size() > kMaxBytes) { d.state = State::invalid; d.message = "設定ファイルが 64 KiB を超えています。"; return d; }
    if (bytes.find('\0') != std::string::npos) { d.state = State::invalid; d.message = "設定ファイルに NUL が含まれています。"; return d; }
    if (bytes.size() >= 3 && (unsigned char)bytes[0] == 0xEF && (unsigned char)bytes[1] == 0xBB && (unsigned char)bytes[2] == 0xBF) {
        d.bom = true; bytes.erase(0, 3);
    }
    if (bytes.find("\xEF\xBB\xBF") != std::string::npos || !valid_utf8(bytes)) {
        d.state = State::invalid; d.message = "設定ファイルの UTF-8 が正しくありません。"; return d;
    }
    std::map<std::string, bool> seen;
    size_t at = 0;
    while (at < bytes.size()) {
        size_t nl = bytes.find('\n', at);
        size_t end = nl == std::string::npos ? bytes.size() : nl;
        std::string ending;
        if (nl != std::string::npos) {
            if (end > at && bytes[end - 1] == '\r') { --end; ending = "\r\n"; }
            else ending = "\n";
        }
        size_t loneCr = bytes.find('\r', at);
        if (loneCr != std::string::npos && loneCr < end) {
            d.state = State::invalid; d.message = "設定ファイルの改行が正しくありません。"; return d;
        }
        Line line; line.text.assign(bytes, at, end - at); line.ending = std::move(ending);
        if (!valid_line(line, fields, seen, d)) { d.state = State::invalid; return d; }
        d.lines.push_back(std::move(line));
        if (nl == std::string::npos) { at = bytes.size(); break; }
        at = nl + 1;
    }
    d.message = state_message(State::ok);
    return d;
}

inline bool same_meta(const FileMeta& a, const FileMeta& b) {
    return a.exists == b.exists && (!a.exists || (a.size == b.size &&
        a.volume == b.volume && a.indexHigh == b.indexHigh && a.indexLow == b.indexLow &&
        a.writeTime.dwLowDateTime == b.writeTime.dwLowDateTime && a.writeTime.dwHighDateTime == b.writeTime.dwHighDateTime));
}
// Read bounded bytes and identity without parsing. Used again while the writer lock is held.
inline Document read_raw(const std::wstring& path) {
    Document d; DWORD e = ERROR_SUCCESS;
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           nullptr, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        e = GetLastError();
        if (e == ERROR_FILE_NOT_FOUND || e == ERROR_PATH_NOT_FOUND) {
            d.state = State::missing; d.message = state_message(d.state); return d;
        }
        d.state = State::io_error; d.message = "設定ファイルを開けません (" + std::to_string(e) + ")。"; return d;
    }
    BY_HANDLE_FILE_INFORMATION info{};
    if (GetFileType(h) != FILE_TYPE_DISK || !GetFileInformationByHandle(h, &info) ||
        (info.dwFileAttributes & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY)) || info.nNumberOfLinks != 1) {
        e = ERROR_ACCESS_DENIED; CloseHandle(h); d.state = State::io_error;
        d.message = "設定ファイルを確認できません (" + std::to_string(e) + ")。"; return d;
    }
    d.meta.exists = true;
    d.meta.size = (uint64_t(info.nFileSizeHigh) << 32) | info.nFileSizeLow;
    d.meta.writeTime = info.ftLastWriteTime;
    d.meta.volume = info.dwVolumeSerialNumber; d.meta.indexHigh = info.nFileIndexHigh; d.meta.indexLow = info.nFileIndexLow;
    if (d.meta.size > kMaxBytes) {
        CloseHandle(h); d.state = State::invalid; d.message = "設定ファイルが 64 KiB を超えています。"; return d;
    }
    std::string bytes((size_t)d.meta.size, '\0'); size_t done = 0;
    while (done < bytes.size()) {
        DWORD n = 0; DWORD request = (DWORD)((std::min)(bytes.size() - done, size_t(1u << 20)));
        if (!ReadFile(h, &bytes[done], request, &n, nullptr) || !n) {
            e = GetLastError(); CloseHandle(h); d.state = State::io_error;
            d.message = "設定ファイルを読み込めません (" + std::to_string(e) + ")。"; return d;
        }
        done += n;
    }
    CloseHandle(h);
    d.state = State::ok; d.original = std::move(bytes); d.message = state_message(d.state);
    return d;
}
inline Document read(const std::wstring& path, const std::vector<Field>& fields) {
    Document raw = read_raw(path);
    if (raw.state != State::ok) return raw;
    Document d = parse(raw.original, fields);
    d.meta = raw.meta; d.original = std::move(raw.original);
    return d;
}

inline std::string render(const Document& d, const std::vector<Field>& fields, const std::vector<double>& values) {
    std::vector<Line> lines = d.lines; std::vector<bool> seen(fields.size(), false);
    for (Line& line : lines) if (line.setting) {
        for (size_t i = 0; i < fields.size(); ++i) if (line.key == fields[i].key) {
            std::string value = format_value(fields[i], values[i]);
            line.text.replace(line.valueBegin, line.valueEnd - line.valueBegin, value);
            line.valueEnd = line.valueBegin + value.size(); seen[i] = true; break;
        }
    }
    for (size_t i = 0; i < fields.size(); ++i) if (!seen[i]) {
        if (!lines.empty() && lines.back().ending.empty()) lines.back().ending = "\r\n";
        Line line; line.key = fields[i].key; line.setting = true;
        line.text = fields[i].key + " = " + format_value(fields[i], values[i]); line.ending = "\r\n";
        lines.push_back(std::move(line));
    }
    std::string out = d.bom ? std::string("\xEF\xBB\xBF", 3) : std::string();
    for (const Line& line : lines) { out += line.text; out += line.ending; }
    return out;
}

inline bool atomic_write(const std::wstring& path, const std::string& bytes, std::wstring& tempPath, DWORD& error) {
    static volatile LONG serial = 0;
    wchar_t suffix[64];
    for (int tries = 0; tries < 16; ++tries) {
        LONG n = InterlockedIncrement(&serial);
        _snwprintf_s(suffix, _countof(suffix), _TRUNCATE, L".tmp.%08lx.%08lx", GetCurrentProcessId(), (unsigned long)n);
        tempPath = path + suffix;
        HANDLE h = CreateFileW(tempPath.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (h == INVALID_HANDLE_VALUE) {
            error = GetLastError(); if (error == ERROR_FILE_EXISTS || error == ERROR_ALREADY_EXISTS) continue;
            return false;
        }
        size_t done = 0; bool ok = true;
        while (done < bytes.size()) {
            DWORD nWrite = 0; DWORD request = (DWORD)((std::min)(bytes.size() - done, size_t(1u << 20)));
            if (!WriteFile(h, bytes.data() + done, request, &nWrite, nullptr) || !nWrite) { error = GetLastError(); ok = false; break; }
            done += nWrite;
        }
        if (ok && !FlushFileBuffers(h)) { error = GetLastError(); ok = false; }
        if (!CloseHandle(h) && ok) { error = GetLastError(); ok = false; }
        if (!ok) { DeleteFileW(tempPath.c_str()); return false; }
        error = ERROR_SUCCESS; return true;
    }
    error = ERROR_FILE_EXISTS; return false;
}
inline bool replace(const std::wstring& tempPath, const std::wstring& path, DWORD& error) {
    if (!MoveFileExW(tempPath.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        error = GetLastError(); return false;
    }
    error = ERROR_SUCCESS; return true;
}

// ---- the one writer of a plug-in's ini: the DLL (config.set / config.reload) and the GUI both use these ----
// A requested change: one setting to a value (defaults = false), or every setting back to its default.
struct Change { bool defaults = false; size_t index = 0; double value = 0; };
inline bool select_change(const std::vector<Field>& fields, const std::string& plugin, bool defaults,
                          const std::string& key, double value, Change& change) {
    change = {}; change.defaults = defaults; change.value = value;
    if (defaults) return true;
    const std::string prefix = plugin + ".";
    if (key.compare(0, prefix.size(), prefix) != 0) return false;
    for (size_t i = 0; i < fields.size(); ++i)
        if (fields[i].key == key.substr(prefix.size())) { change.index = i; return true; }
    return false;
}
// Append the common config.set fields to an already-open reply object.
inline void reply_fields(json::JsonW& w, const std::string& plugin, const std::vector<Field>& fields,
                         const Change& change, const std::vector<double>& values) {
    if (change.defaults) {
        w.kv("plugin", plugin).key("config").obj();
        for (size_t i = 0; i < fields.size(); ++i) w.kv((plugin + "." + fields[i].key).c_str(), values[i]);
        w.end();
    } else w.kv("key", plugin + "." + fields[change.index].key).kv("value", values[change.index]).kvb("startupOnly", false);
}
// The planned write. ok = false: code and message are the error a config reply reports (same codes as before).
struct Plan {
    bool ok = false;
    std::string code, message;
    std::vector<double> values;   // every setting after the change, validated
    Document document;            // the file as read; its metadata is checked again right before the replace
    std::string bytes;            // the complete new ini
};
enum class Commit { ok, plugin_changed, config_changed, write_failed, lock_failed, replace_failed };
struct Error { std::string code, message; };
inline Error commit_error(Commit commit, DWORD error, bool live) {
    if (commit == Commit::plugin_changed || commit == Commit::config_changed)
        return { commit == Commit::plugin_changed ? "plugin_changed" : "config_changed",
            live ? "保存中に対象または設定ファイルが変わりました。再取得してから操作してください。"
                 : "保存中に設定ファイルが変わりました。再取得してから操作してください。" };
    const char* action = commit == Commit::write_failed ? "一時保存" :
                         commit == Commit::lock_failed ? "保存ロックの取得" : "置換";
    return { "config_write_failed", std::string("設定ファイルの") + action + "に失敗しました (" + std::to_string(error) + ")。" };
}
inline double resolved_value(const Document& doc, const Field& field) {
    auto it = doc.values.find(field.key);
    return doc.state == State::ok && it != doc.values.end() ? it->second : field.def;
}
inline std::vector<double> resolved_values(const Document& doc, const std::vector<Field>& fields) {
    std::vector<double> values; values.reserve(fields.size());
    for (const Field& field : fields) values.push_back(resolved_value(doc, field));
    return values;
}

// Pure except for reading the file: validates the change, rejects a file that was hand-edited since the running
// values were loaded (every key but the changed one), and renders the new bytes. running has one value per field.
inline Plan plan_change(const std::wstring& path, const std::vector<Field>& fields,
                        std::vector<double> running, const Change& change) {
    Plan p;
    if (running.size() != fields.size()) { p.code = "config_invalid"; p.message = "設定値が型または範囲に合いません。"; return p; }
    if (change.defaults) { for (size_t i = 0; i < fields.size(); ++i) running[i] = fields[i].def; }
    else if (change.index < running.size()) running[change.index] = change.value;
    else { p.code = "unknown_key"; p.message = "設定項目が見つかりません。"; return p; }
    for (size_t i = 0; i < fields.size(); ++i) {
        const Field& f = fields[i]; const double v = running[i];
        if (!valid_value(f, v)) {
            p.code = "config_invalid"; p.message = "設定値が型または範囲に合いません。"; return p;
        }
    }
    Document d = read(path, fields);
    if (d.state == State::invalid || d.state == State::io_error) {
        p.code = d.state == State::invalid ? "config_invalid" : "config_read_failed"; p.message = d.message; return p;
    }
    if (!change.defaults) {   // a hand edit of another key not yet reloaded: saving the running values would undo it
        for (size_t i = 0; i < fields.size(); ++i) {
            if (i == change.index) continue;
            // Only a key the file holds can be a hand edit. A missing file or a removed line is not: the save writes
            // the running value back (as before the shared transaction model).
            auto fv = d.values.find(fields[i].key);
            if (fv != d.values.end() && fv->second != running[i]) {
                p.code = "config_stale"; p.message = "設定ファイルが手で変更されています。config.reload で読み直してから変更してください。"; return p;
            }
        }
    }
    std::string bytes = render(d, fields, running);
    if (bytes.size() > kMaxBytes) {   // the next read would reject it: keep the file and the values
        p.code = "config_too_large"; p.message = "設定ファイルが 64 KiB を超えるため保存できません。コメントなどを減らしてください。"; return p;
    }
    p.ok = true; p.values = std::move(running); p.document = std::move(d); p.bytes = std::move(bytes);
    return p;
}
// Step 1 of the write, done outside any lock: the planned bytes go to a temporary file next to the ini.
inline bool write_temp(const Plan& plan, const std::wstring& path, std::wstring& tempPath, DWORD& error) {
    return atomic_write(path, plan.bytes, tempPath, error);
}
// Persistent adjacent lock file. Opening without sharing serializes cooperating GUI/DLL writers across sessions.
// Never delete it: deleting a lock file can create two independent locks. Access or sharing failures fail closed.
// Directory aliases resolve to the same file. Reject reparse points and hard links on the lock itself.
inline HANDLE open_write_lock(const std::wstring& path, DWORD& error) {
    const std::wstring lockPath = path + L".lock";
    HANDLE h = CreateFileW(lockPath.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_ALWAYS,
                           FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (h == INVALID_HANDLE_VALUE) { error = GetLastError(); return h; }
    BY_HANDLE_FILE_INFORMATION info{};
    if (GetFileType(h) != FILE_TYPE_DISK || !GetFileInformationByHandle(h, &info) ||
        (info.dwFileAttributes & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY)) || info.nNumberOfLinks != 1) {
        CloseHandle(h); error = ERROR_ACCESS_DENIED; return INVALID_HANDLE_VALUE;
    }
    error = ERROR_SUCCESS; return h;
}
// The caller may hold its own state lock. Never wait for another writer or perform IPC while holding this handle.
// Re-read under the lock and compare identity, metadata and bytes. External editors do not take this lock and can
// still race the final rename; Windows provides no conditional replace by file identity and contents.
inline Commit replace_planned(const Plan& plan, const std::wstring& path, const std::wstring& tempPath,
                              bool stillCurrent, DWORD& error) {
    if (!stillCurrent) { DeleteFileW(tempPath.c_str()); return Commit::plugin_changed; }
    HANDLE lock = open_write_lock(path, error);
    if (lock == INVALID_HANDLE_VALUE) { DeleteFileW(tempPath.c_str()); return Commit::lock_failed; }
    Document now = read_raw(path);
    if ((now.state != State::ok && now.state != State::missing) ||
        !same_meta(plan.document.meta, now.meta) || plan.document.original != now.original) {
        CloseHandle(lock);
        DeleteFileW(tempPath.c_str()); return Commit::config_changed;
    }
    bool replaced = replace(tempPath, path, error);
    CloseHandle(lock);
    if (!replaced) { DeleteFileW(tempPath.c_str()); return Commit::replace_failed; }
    error = ERROR_SUCCESS; return Commit::ok;
}

} // namespace pluginconfig
