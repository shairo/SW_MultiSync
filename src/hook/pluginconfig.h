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

namespace pluginconfig {

constexpr size_t kMaxBytes = 65536;
enum class State { ok, missing, invalid, io_error };
struct Field { std::string key; uint32_t type = 0; double def = 0, min = 0, max = 0; };
struct FileMeta {
    bool exists = false;
    uint64_t size = 0;
    FILETIME writeTime{};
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

inline bool valid_key(const std::string& key) {
    if (key.empty() || key.size() > 63 || !((key[0] >= 'A' && key[0] <= 'Z') || (key[0] >= 'a' && key[0] <= 'z'))) return false;
    for (char c : key) if (!((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
                             (c >= '0' && c <= '9') || c == '_')) return false;
    return true;
}
inline const Field* find_field(const std::vector<Field>& fields, const std::string& key) {
    for (const Field& f : fields) if (f.key == key) return &f;
    return nullptr;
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
                       std::map<std::string, bool>& seen, std::string& error) {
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
    line.key = f->key;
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
        if (!valid_line(line, fields, seen, d.message)) { d.state = State::invalid; return d; }
        if (line.setting) {
            const Field* f = find_field(fields, line.key);
            if (f) {
                std::string token(line.text, line.valueBegin, line.valueEnd - line.valueBegin); double v = 0;
                if (!parse_number(token, *f, v)) { d.state = State::invalid; d.message = "設定値を読み取れません: " + line.key; return d; }
                d.values[line.key] = v;
            }
        }
        d.lines.push_back(std::move(line));
        if (nl == std::string::npos) { at = bytes.size(); break; }
        at = nl + 1;
    }
    d.message = state_message(State::ok);
    return d;
}

inline bool file_meta(const std::wstring& path, FileMeta& out, DWORD* error = nullptr) {
    WIN32_FILE_ATTRIBUTE_DATA a{};
    if (!GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &a)) {
        DWORD e = GetLastError(); if (error) *error = e;
        if (e == ERROR_FILE_NOT_FOUND || e == ERROR_PATH_NOT_FOUND) { out = {}; return true; }
        return false;
    }
    out.exists = true;
    out.size = (uint64_t(a.nFileSizeHigh) << 32) | a.nFileSizeLow;
    out.writeTime = a.ftLastWriteTime;
    if (error) *error = ERROR_SUCCESS;
    return true;
}
inline bool same_meta(const FileMeta& a, const FileMeta& b) {
    return a.exists == b.exists && (!a.exists || (a.size == b.size &&
        a.writeTime.dwLowDateTime == b.writeTime.dwLowDateTime && a.writeTime.dwHighDateTime == b.writeTime.dwHighDateTime));
}
inline Document read(const std::wstring& path, const std::vector<Field>& fields) {
    Document d; DWORD e = ERROR_SUCCESS;
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        e = GetLastError();
        if (e == ERROR_FILE_NOT_FOUND || e == ERROR_PATH_NOT_FOUND) {
            d.state = State::missing; d.message = state_message(d.state); return d;
        }
        d.state = State::io_error; d.message = "設定ファイルを開けません (" + std::to_string(e) + ")。"; return d;
    }
    BY_HANDLE_FILE_INFORMATION info{};
    if (!GetFileInformationByHandle(h, &info)) {
        e = GetLastError(); CloseHandle(h); d.state = State::io_error;
        d.message = "設定ファイルを確認できません (" + std::to_string(e) + ")。"; return d;
    }
    d.meta.exists = true;
    d.meta.size = (uint64_t(info.nFileSizeHigh) << 32) | info.nFileSizeLow;
    d.meta.writeTime = info.ftLastWriteTime;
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
    d = parse(std::move(bytes), fields); d.meta.exists = true;
    d.meta.size = (uint64_t(info.nFileSizeHigh) << 32) | info.nFileSizeLow; d.meta.writeTime = info.ftLastWriteTime;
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

} // namespace pluginconfig
