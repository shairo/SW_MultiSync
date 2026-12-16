#pragma once

#include "../common/ipc_client.h"
#include "../common/json.h"
#include "../hook/pluginconfig.h"
#include "../pluginapi/swplugin_gui.h"
#include <aclapi.h>
#include <algorithm>
#include <cwctype>
#include <map>
#include <objbase.h>
#include <sddl.h>
#include <string>
#include <vector>

namespace plugin_gui {

enum class LoadState { ready, no_view, failed };

inline std::wstring from_utf8(const std::string& s) {
    if (s.empty()) return {};
    int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s.data(), (int)s.size(), nullptr, 0);
    if (n <= 0) return {};
    std::wstring out((size_t)n, L'\0');
    MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s.data(), (int)s.size(), &out[0], n);
    return out;
}

inline bool read_text(const SwText& text, std::string& out, size_t limit = 128) {
    if (text.size < sizeof(SwText) || text.bytes > limit || (text.bytes && !text.data) ||
        (text.bytes && memchr(text.data, 0, text.bytes))) return false;
    out.assign(text.data ? text.data : "", text.bytes);
    return !from_utf8(out).empty() || out.empty();
}

inline bool parse_version(const std::string& text, uint32_t& major, uint32_t& minor, uint32_t& patch) {
    unsigned a = 0, b = 0, c = 0; char tail = 0;
    if (sscanf_s(text.c_str(), "%u.%u.%u%c", &a, &b, &c, &tail, 1) != 3) return false;
    major = a; minor = b; patch = c; return true;
}

inline bool valid_plugin_filename(const std::string& file) {
    if (file.empty() || file.size() > 240 || file == "." || file == "..") return false;
    for (unsigned char c : file) if (c < 0x20 || c == '/' || c == '\\' || c == ':') return false;
    if (file.back() == ' ' || file.back() == '.') return false;
    size_t dot = file.find('.');
    std::string stem = file.substr(0, dot);
    for (char& c : stem) c = (char)tolower((unsigned char)c);
    if (stem == "con" || stem == "prn" || stem == "aux" || stem == "nul" ||
        stem == "conin$" || stem == "conout$" ||
        (stem.size() == 4 && (stem.compare(0, 3, "com") == 0 || stem.compare(0, 3, "lpt") == 0) && stem[3] >= '1' && stem[3] <= '9')) return false;
    return dot != std::string::npos && _stricmp(file.c_str() + dot, ".dll") == 0;
}

inline std::wstring full_path(const std::wstring& path) {
    DWORD n = GetFullPathNameW(path.c_str(), 0, nullptr, nullptr);
    if (!n) return {};
    std::wstring out((size_t)n, L'\0');
    DWORD written = GetFullPathNameW(path.c_str(), n, &out[0], nullptr);
    if (!written || written >= n) return {};
    out.resize(written); return out;
}

inline bool apply_private_acl(const std::wstring& path, bool directory) {
    HANDLE token = nullptr; if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) return false;
    DWORD bytes = 0; GetTokenInformation(token, TokenUser, nullptr, 0, &bytes);
    std::vector<unsigned char> userBuffer(bytes);
    bool gotUser = bytes && GetTokenInformation(token, TokenUser, userBuffer.data(), bytes, &bytes) != FALSE;
    CloseHandle(token); if (!gotUser) return false;
    PSID userSid = reinterpret_cast<TOKEN_USER*>(userBuffer.data())->User.Sid;
    SID_IDENTIFIER_AUTHORITY nt = SECURITY_NT_AUTHORITY;
    PSID systemSid = nullptr;
    if (!AllocateAndInitializeSid(&nt, 1, SECURITY_LOCAL_SYSTEM_RID, 0, 0, 0, 0, 0, 0, 0, &systemSid)) return false;
    EXPLICIT_ACCESSW entries[2]{};
    for (int i = 0; i < 2; ++i) {
        entries[i].grfAccessPermissions = FILE_ALL_ACCESS;
        entries[i].grfAccessMode = SET_ACCESS;
        entries[i].grfInheritance = directory ? (SUB_CONTAINERS_AND_OBJECTS_INHERIT | NO_PROPAGATE_INHERIT_ACE) : NO_INHERITANCE;
        entries[i].Trustee.TrusteeForm = TRUSTEE_IS_SID;
        entries[i].Trustee.TrusteeType = TRUSTEE_IS_USER;
    }
    entries[0].Trustee.ptstrName = (LPWSTR)userSid;
    entries[1].Trustee.ptstrName = (LPWSTR)systemSid;
    PACL acl = nullptr;
    DWORD rc = SetEntriesInAclW(2, entries, nullptr, &acl);
    FreeSid(systemSid);
    if (rc != ERROR_SUCCESS) return false;
    rc = SetNamedSecurityInfoW((LPWSTR)path.c_str(), SE_FILE_OBJECT,
        DACL_SECURITY_INFORMATION | PROTECTED_DACL_SECURITY_INFORMATION,
        nullptr, nullptr, acl, nullptr);
    LocalFree(acl); return rc == ERROR_SUCCESS;
}

inline bool make_clone(const std::wstring& source, const std::wstring& requestedFile,
                       std::wstring& cloneDir, std::wstring& clonePath) {
    std::wstring tempRoot(32768, L'\0'); DWORD n = GetTempPathW((DWORD)tempRoot.size(), &tempRoot[0]);
    if (!n || n >= tempRoot.size()) return false; tempRoot.resize(n);
    GUID guid{}; if (CoCreateGuid(&guid) != S_OK) return false;
    wchar_t id[40]{}; if (!StringFromGUID2(guid, id, _countof(id))) return false;
    cloneDir = tempRoot + L"SWMultiSyncPluginGui\\" + std::to_wstring(GetCurrentProcessId()) + L"-" + id;
    std::wstring base = tempRoot + L"SWMultiSyncPluginGui";
    if (!CreateDirectoryW(base.c_str(), nullptr) && GetLastError() != ERROR_ALREADY_EXISTS) return false;
    if (!apply_private_acl(base, true)) return false;
    if (!CreateDirectoryW(cloneDir.c_str(), nullptr)) return false;
    if (!apply_private_acl(cloneDir, true)) { RemoveDirectoryW(cloneDir.c_str()); return false; }
    clonePath = cloneDir + L"\\" + requestedFile;
    HANDLE in = CreateFileW(source.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                            FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (in == INVALID_HANDLE_VALUE) { RemoveDirectoryW(cloneDir.c_str()); return false; }
    BY_HANDLE_FILE_INFORMATION info{};
    bool good = GetFileInformationByHandle(in, &info) && !(info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) &&
        GetFileType(in) == FILE_TYPE_DISK;
    HANDLE out = good ? CreateFileW(clonePath.c_str(), GENERIC_WRITE | GENERIC_READ, 0, nullptr, CREATE_NEW,
                                     FILE_ATTRIBUTE_NORMAL, nullptr) : INVALID_HANDLE_VALUE;
    if (out == INVALID_HANDLE_VALUE) good = false;
    unsigned char bytes[64 * 1024];
    while (good) {
        DWORD read = 0; if (!ReadFile(in, bytes, sizeof bytes, &read, nullptr)) { good = false; break; }
        if (!read) break;
        DWORD offset = 0;
        while (offset < read) {
            DWORD written = 0;
            if (!WriteFile(out, bytes + offset, read - offset, &written, nullptr) || !written) { good = false; break; }
            offset += written;
        }
    }
    if (out != INVALID_HANDLE_VALUE) { if (good) FlushFileBuffers(out); CloseHandle(out); }
    CloseHandle(in);
    if (good) good = apply_private_acl(clonePath, false);
    if (!good) { DeleteFileW(clonePath.c_str()); RemoveDirectoryW(cloneDir.c_str()); cloneDir.clear(); clonePath.clear(); }
    return good;
}

inline std::string to_utf8(const std::wstring& s) {
    if (s.empty()) return {};
    int n = WideCharToMultiByte(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0, nullptr, nullptr);
    if (n <= 0) return {};
    std::string out((size_t)n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, s.data(), (int)s.size(), &out[0], n, nullptr, nullptr);
    return out;
}
inline std::string version_text_of(const SwVersion& v) {
    return std::to_string(v.major) + "." + std::to_string(v.minor) + "." + std::to_string(v.patch);
}
// The INI of a plug-in: the same path the DLL reads (plugins\<id>.ini beside it).
// An invalid ID has no INI: the empty path makes every save refuse (save_config).
inline std::wstring ini_path(const std::wstring& folder, const std::string& id) {
    if (!pluginconfig::valid_id(id)) return {};
    return folder + L"\\" + from_utf8(id) + L".ini";
}

// ---- settings without a server ----
// A plug-in DLL read in a private copy: swplugin_describe (name, version) and swplugin_config_table (settings).
// swplugin_init never runs, so nothing is registered or started. Both calls are side-effect free by contract.
using ConfigTableFn = SwResult (SWPLUGIN_CALL *)(SwConfigTable*);
struct SettingsInfo {
    std::string file, id, name, version;   // version: "major.minor.patch" as swplugin_describe reports it
    std::vector<pluginconfig::Spec> specs;
    std::string reasonCode, error;         // set when the DLL cannot be read or its declarations disagree
};
inline SettingsInfo read_settings(const std::wstring& folder, const std::string& file) {
    SettingsInfo out; out.file = file;
    auto fail = [&](const char* code, const std::string& message) { out.reasonCode = code; out.error = message; return out; };
    if (!valid_plugin_filename(file)) return fail("invalid_metadata", "プラグインのファイル名が不正です。");
    const std::wstring wideFile = from_utf8(file), root = full_path(folder);
    if (wideFile.empty() || root.empty()) return fail("load_failed", "手元のプラグインフォルダーを確認できません。");
    const std::wstring source = full_path(root + L"\\" + wideFile);
    if (source.empty() || GetFileAttributesW(source.c_str()) == INVALID_FILE_ATTRIBUTES)
        return fail("load_failed", "DLL が見つかりません。");
    std::wstring cloneDir, clonePath;
    if (!make_clone(source, wideFile, cloneDir, clonePath)) return fail("load_failed", "手元の DLL を保護領域へ複製できません。");
    HMODULE module = LoadLibraryExW(clonePath.c_str(), nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
    auto cleanup = [&] {
        if (module) { FreeLibrary(module); module = nullptr; }
        SetFileAttributesW(clonePath.c_str(), FILE_ATTRIBUTE_NORMAL); DeleteFileW(clonePath.c_str());
        RemoveDirectoryW(cloneDir.c_str());
    };
    if (!module) { cleanup(); return fail("load_failed", "複製した DLL を読み込めません。"); }
    auto describe = reinterpret_cast<SwPluginDescribe>(GetProcAddress(module, "swplugin_describe"));
    auto table = reinterpret_cast<ConfigTableFn>(GetProcAddress(module, "swplugin_config_table"));
    if (!describe || !table) { cleanup(); return fail("missing_export", "必須の公開関数がありません（swplugin_describe / swplugin_config_table）。"); }
    SwPluginInfo info{}; info.size = sizeof info; SwResult rc = SWPLUGIN_E_INTERNAL;
    try { rc = describe(&info); } catch (...) { rc = SWPLUGIN_E_INTERNAL; }
    if (rc != SWPLUGIN_OK || info.size < sizeof(SwPluginInfo) || !read_text(info.id, out.id, 32) || out.id.empty() ||
        !read_text(info.name, out.name, 128) || out.name.empty()) {
        cleanup(); return fail("invalid_metadata", "プラグインの宣言を読めません。");
    }
    // The same ID rule the server applies when it loads the DLL (pluginloader.h): without a server nothing is offered for it.
    if (!pluginconfig::valid_id(out.id)) { cleanup(); return fail("invalid_metadata", "プラグイン ID が使えません。"); }
    out.version = version_text_of(info.version);
    SwConfigTable raw{}; raw.size = sizeof raw; rc = SWPLUGIN_E_INTERNAL;
    try { rc = table(&raw); } catch (...) { rc = SWPLUGIN_E_INTERNAL; }
    std::string tableError;
    if (rc != SWPLUGIN_OK || !pluginconfig::read_table(&raw, out.specs, tableError)) {
        cleanup(); return fail("invalid_metadata", rc != SWPLUGIN_OK ? "設定の表を読めません。" : tableError);
    }
    std::string tableId;
    if (!read_text(raw.id, tableId, 32) || tableId != out.id || version_text_of(raw.version) != out.version) {
        cleanup(); out.specs.clear(); return fail("config_table_mismatch", "設定の表の ID または版がプラグインの宣言と一致しません。");
    }
    cleanup();
    return out;
}
// Every plug-in DLL in the folder, in file name order.
inline std::vector<SettingsInfo> scan_settings(const std::wstring& folder) {
    std::vector<std::wstring> files;
    WIN32_FIND_DATAW fd{}; HANDLE find = FindFirstFileW((folder + L"\\*.dll").c_str(), &fd);
    if (find != INVALID_HANDLE_VALUE) {
        do { if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) files.emplace_back(fd.cFileName); }
        while (FindNextFileW(find, &fd));
        FindClose(find);
    }
    std::sort(files.begin(), files.end(), [](const std::wstring& a, const std::wstring& b) {
        std::wstring la = a, lb = b;
        for (wchar_t& c : la) c = (wchar_t)towlower(c);
        for (wchar_t& c : lb) c = (wchar_t)towlower(c);
        return la != lb ? la < lb : a < b;
    });
    std::vector<SettingsInfo> out; out.reserve(files.size());
    for (const std::wstring& f : files) out.push_back(read_settings(folder, to_utf8(f)));
    return out;
}
inline std::vector<pluginconfig::Field> fields_of(const std::vector<pluginconfig::Spec>& specs) {
    std::vector<pluginconfig::Field> fields; fields.reserve(specs.size());
    for (const pluginconfig::Spec& s : specs) fields.push_back({ s.key, s.type, s.def, s.min, s.max });
    return fields;
}
// Values as the server would load them from the INI: the file's values when it reads, the defaults otherwise.
inline std::vector<double> loaded_values(const pluginconfig::Document& d, const std::vector<pluginconfig::Spec>& specs) {
    std::vector<double> values; values.reserve(specs.size());
    for (const pluginconfig::Spec& s : specs) {
        double v = s.def;
        if (d.state == pluginconfig::State::ok) { auto it = d.values.find(s.key); if (it != d.values.end()) v = it->second; }
        values.push_back(v);
    }
    return values;
}
// The current values of one plug-in in a config snapshot ({"config":{"<id>.<key>":v}}), defaults when absent.
inline std::vector<double> snapshot_values(const std::string& configJson, const std::string& id,
                                           const std::vector<pluginconfig::Spec>& specs) {
    const char* cfg = json::find_value(configJson.c_str(), "config");
    std::vector<double> values; values.reserve(specs.size());
    for (const pluginconfig::Spec& s : specs) {
        double v = s.def;
        if (cfg) json::get_num(cfg, (id + "." + s.key).c_str(), v);
        values.push_back(v);
    }
    return values;
}
// Items and config snapshot for the plug-ins found without a server, in the server's shape (status "plugins"
// items and the config snapshot), so the same page code renders them. Failed DLLs get a failed item only.
struct OfflineView { std::string items, config; };
inline OfflineView offline_view(const std::wstring& folder, const std::vector<SettingsInfo>& found) {
    json::JsonW items; items.arr();
    json::JsonW config; config.obj().key("config").obj();
    json::JsonW fields; fields.arr();
    for (const SettingsInfo& s : found) {
        if (!s.reasonCode.empty()) {
            items.obj().kv("file", s.file).kv("name", s.file).kv("state", "failed")
                 .kv("reasonCode", s.reasonCode).kv("error", s.error);
            items.key("rows").arr().end(); items.key("dependencies").arr().end(); items.end();
            continue;
        }
        const std::wstring path = ini_path(folder, s.id);
        const std::vector<pluginconfig::Field> f = fields_of(s.specs);
        pluginconfig::Document d = pluginconfig::read(path, f);
        const std::vector<double> values = loaded_values(d, s.specs);
        items.obj().kv("id", s.id).kv("file", s.file).kv("name", s.name).kv("version", s.version).kv("state", "offline");
        items.key("configFile").obj().kv("state", pluginconfig::state_name(d.state)).kv("message", d.message).end();
        items.key("rows").arr().end(); items.key("dependencies").arr().end(); items.end();
        for (size_t i = 0; i < s.specs.size(); ++i) {
            const pluginconfig::Spec& p = s.specs[i];
            const char* type = p.type == SWPLUGIN_CFG_BOOL ? "bool" : p.type == SWPLUGIN_CFG_I32 ? "int" : "double";
            config.kv((s.id + "." + p.key).c_str(), values[i]);
            fields.obj().kv("plugin", s.id).kv("name", s.id + "." + p.key).kv("type", type)
                  .kv("default", p.def).kv("min", p.min).kv("max", p.max)
                  .kv("label", p.label).kv("help", p.help).kvb("gui", (p.flags & SWPLUGIN_CFG_SHOW) != 0)
                  .kvb("startupOnly", false).end();
        }
    }
    config.end(); fields.end();
    config.key("fields").raw(fields.out); config.end();
    items.end();
    return OfflineView{ items.out, config.out };
}

// ---- config.set without a server, and its shared writer ----
// One plug-in's INI as the GUI writes it. running: the values the screen shows (the hand-edit check compares the
// file with them). instance empty: no server. With a server, the plug-in is asked to re-read its INI afterwards.
// A plug-in's settings the screen saved to an INI that the server has not confirmed yet: no server at the time, or the
// config.reload after the save failed. Keyed by plug-in ID. The values are the ones the screen wrote (local key -> value):
// they are the file's values, so the next change is checked against them and not against the server's old values.
struct PendingSave {
    std::wstring iniPath;
    std::map<std::string, double> values;
};
using PendingStore = std::map<std::string, PendingSave>;

struct ConfigTarget {
    std::wstring iniPath;                  // empty: the target cannot be saved (invalid ID, or the server folder is unknown)
    std::string plugin, instance;
    std::vector<pluginconfig::Field> fields;
    std::vector<double> running;
    ipcc::Client* client = nullptr;
    bool* ipcBusy = nullptr;
    PendingStore* pending = nullptr;       // updated by save_config: an unconfirmed save stays here until a reload succeeds
    std::vector<double> saved;             // set by save_config once the INI is saved: every value the file now holds
};
inline std::string config_error(const std::string& code, const std::string& message) {
    json::JsonW w; w.obj().kvb("ok", false).kv("error", code).kv("message", message).end(); return w.out;
}
// config.reload for one plug-in on a connected client: true when the server reports that plug-in's state as ok. The
// reply is ok at the top level even when this plug-in failed, so its own state (pluginResults) decides. A reply that
// never came closes the client; the next poll reconnects.
inline bool reload_plugin(ipcc::Client& client, const std::string& plugin, bool* busy) {
    if (busy) *busy = true;
    std::string reply = client.call_for("{\"cmd\":\"config.reload\",\"plugin\":\"" + plugin + "\"}", 200, SWPLUGIN_GUI_MAX_REPLY_BYTES);
    if (busy) *busy = false;
    if (reply.empty()) client.close();
    bool replyOk = false; if (!reply.empty()) json::get_bool(reply.c_str(), "ok", replyOk);
    std::string state;
    json::for_each_elem(json::find_value(reply.c_str(), "pluginResults"), [&](const char* item) {
        std::string id; if (json::get_str(item, "id", id) && id == plugin) json::get_str(item, "state", state);
    });
    return replyOk && state == "ok";
}
// Called once when a connection comes up: every unconfirmed plug-in is asked to re-read its INI, once. An entry whose
// INI is not the one the server reads stays pending (a reload would apply the server's other file). Entries the reload
// confirms are removed. Returns the number of config.reload requests sent.
inline int retry_pending(PendingStore& store, ipcc::Client& client, const std::string& instance,
                         const std::wstring& serverFolder, bool* busy) {
    if (instance.empty()) return 0;
    int sent = 0;
    for (auto it = store.begin(); it != store.end() && client.connected();) {
        const std::wstring serverIni = ini_path(serverFolder, it->first);
        if (serverIni.empty() || _wcsicmp(serverIni.c_str(), it->second.iniPath.c_str()) != 0) { ++it; continue; }
        ++sent;
        if (reload_plugin(client, it->first, busy)) it = store.erase(it); else ++it;
    }
    return sent;
}
// Wait before the next round of retries while connected: 1 s after the first failed round, then 2, 4 ... up to 30 s.
inline uint64_t retry_delay_ms(uint32_t failures) {
    if (failures == 0) return 0;
    const uint64_t ms = 1000ULL << std::min<uint32_t>(failures - 1, 5);
    return std::min<uint64_t>(ms, 30000);
}
struct RetryBackoff {
    uint32_t failures = 0;   // failed rounds in a row
    uint64_t nextAt = 0;     // GetTickCount64 value before which no round is sent
    bool due(uint64_t now) const { return now >= nextAt; }
    void reset() { failures = 0; nextAt = 0; }
    // sent: at least one config.reload went out this round. stillPending: unconfirmed saves are left after it.
    // A round that sent nothing leaves the wait as it is (nothing was tried).
    void record(bool sent, bool stillPending, uint64_t now) {
        if (!sent) return;
        if (!stillPending) { reset(); return; }
        ++failures; nextAt = now + retry_delay_ms(failures);
    }
};
// Called on every poll: re-sends the config.reload of the unconfirmed saves while connected. justConnected (retry_is_new:
// a server instance not seen before) retries at once, once per instance, and restarts the wait. Otherwise a
// round waits for the backoff and for the GUI's own request (busy) to finish. Nothing is sent unless the server's folder
// is confirmed (rooted). Returns the number of config.reload requests sent.
// True the first time this GUI sees a server instance that knows its folder (rooted). Only a new instance is new:
// a reconnect to the same one keeps the wait, even when a failed status cleared the root and the folder was taught
// again (a timed-out config.reload closes the client), or a slow server would get a config.reload every second.
// An instance not rooted yet is not remembered, so it retries at once when it becomes rooted.
inline bool retry_is_new(std::string& seenInstance, const std::string& instance, bool rooted) {
    if (!rooted || instance.empty()) return false;
    const bool fresh = instance != seenInstance;
    seenInstance = instance;
    return fresh;
}
inline int retry_connected(PendingStore& store, ipcc::Client& client, const std::string& instance,
                           const std::wstring& serverFolder, bool* busy, bool rooted, bool justConnected,
                           RetryBackoff& backoff, uint64_t now) {
    if (store.empty() || !rooted) return 0;
    if (justConnected) backoff.reset();
    else if ((busy && *busy) || !backoff.due(now)) return 0;
    const int sent = retry_pending(store, client, instance, serverFolder, busy);
    backoff.record(sent > 0, !store.empty(), now);
    return sent;
}
// config.root: tells the server which folder this screen keeps the settings in (this GUI's own folder, where swhook.ini
// and plugins\ are). True only when the server confirms that folder and the instance this poll saw, so nothing is shown
// or saved as "with a server" before that. The server's reply is the DLL's config.root reply (ok, configDir, instance).
inline bool teach_config_root(ipcc::Client& client, const std::wstring& folder, const std::string& instance, bool* busy) {
    if (instance.empty() || folder.empty() || !client.connected()) return false;
    json::JsonW request; request.obj().kv("cmd", "config.root").kv("dir", to_utf8(folder)).end();
    if (busy) *busy = true;
    std::string reply = client.call_for(request.out, 200, SWPLUGIN_GUI_MAX_REPLY_BYTES);
    if (busy) *busy = false;
    if (reply.empty()) client.close();
    bool ok = false; json::get_bool(reply.c_str(), "ok", ok);
    std::string replyInstance, configDir;
    json::get_str(reply.c_str(), "instance", replyInstance); json::get_str(reply.c_str(), "configDir", configDir);
    return ok && replyInstance == instance && _wcsicmp(from_utf8(configDir).c_str(), folder.c_str()) == 0;
}
// Saves one setting (defaults = false) or every setting back to its default, with the DLL's own planning and
// writer (pluginconfig.h), then asks a connected server to re-read this plug-in's INI. Once the INI is saved the
// result is ok: a failed re-read is reported as reloaded:false, and the next start applies the file.
// The reply has the DLL's config.set shape.
inline std::string save_config(ConfigTarget& t, bool defaults, const std::string& key, double value) {
    if (t.iniPath.empty()) return config_error("config_folder_unknown", "設定の保存先を確認できません。");
    pluginconfig::Change change; change.defaults = defaults;
    if (!defaults) {
        const std::string local = key.substr(t.plugin.size() + 1);
        size_t index = t.fields.size();
        for (size_t i = 0; i < t.fields.size(); ++i) if (t.fields[i].key == local) { index = i; break; }
        if (index == t.fields.size()) return config_error("unknown_key", "設定項目が見つかりません。");
        change.index = index; change.value = value;
    }
    pluginconfig::Plan plan = pluginconfig::plan_change(t.iniPath, t.fields, t.running, change);
    if (!plan.ok) return config_error(plan.code, plan.message);
    std::wstring temp; DWORD error = ERROR_SUCCESS;
    if (!pluginconfig::write_temp(plan, t.iniPath, temp, error))
        return config_error("config_write_failed", "設定ファイルの一時保存に失敗しました (" + std::to_string(error) + ")。");
    const pluginconfig::Commit commit = pluginconfig::replace_planned(plan, t.iniPath, temp, true, error);
    if (commit == pluginconfig::Commit::replace_failed)
        return config_error("config_write_failed", "設定ファイルの置換に失敗しました (" + std::to_string(error) + ")。");
    if (commit != pluginconfig::Commit::ok)
        return config_error("config_changed", "保存中に設定ファイルが変わりました。再取得してから操作してください。");
    // A server that is known (instance) gets the re-read; reloaded:false then means "saved, applied at the next connection".
    const bool serverKnown = !t.instance.empty();
    bool reloaded = false;
    if (serverKnown && t.client && t.client->connected()) reloaded = reload_plugin(*t.client, t.plugin, t.ipcBusy);
    t.saved = plan.values;
    if (t.pending) {
        if (reloaded) t.pending->erase(t.plugin);
        else {
            PendingSave& p = (*t.pending)[t.plugin];
            p.iniPath = t.iniPath; p.values.clear();
            for (size_t i = 0; i < t.fields.size(); ++i) p.values[t.fields[i].key] = plan.values[i];
        }
    }
    json::JsonW w; w.obj().kvb("ok", true).kvb("saved", true);
    if (serverKnown) w.kvb("reloaded", reloaded);
    if (defaults) {
        w.kv("plugin", t.plugin).key("config").obj();
        for (size_t i = 0; i < t.fields.size(); ++i) w.kv((t.plugin + "." + t.fields[i].key).c_str(), plan.values[i]);
        w.end();
    } else {
        w.kv("key", key).kv("value", plan.values[change.index]).kvb("startupOnly", false);
    }
    w.end(); return w.out;
}

// The GUI's own 1-second poll and its refresh message wait while a plug-in's question is open. The dialog runs a nested
// message loop inside the plug-in's button handler: a poll there could update or destroy the screen whose handler is
// still on the stack. PluginView::do_confirm posts one refresh after the question closes when any work was skipped.
struct PollGate {
    bool confirming = false;   // a question is open now
    bool deferred = false;     // work was asked for while it was open, and skipped
    // True when the work may run now. False: the caller returns at once, and the work waits for the refresh.
    bool allow() {
        if (!confirming) return true;
        deferred = true; return false;
    }
    // WM_CLOSE while a question is open would destroy the screen and unload the DLL whose button handler is still on the
    // stack. True: the close is held, and PluginView::do_confirm posts it again once the question closes.
    bool closeRequested = false;
    bool hold_close() {
        if (!confirming) return false;
        closeRequested = true; return true;
    }
};

struct PluginView {
    using LogFn = void (*)(void*, uint32_t, const std::string&);
    // The yes/no question for host.confirm. show_question is the real dialog; a test replaces it with askUser.
    using AskFn = bool (*)(HWND owner, const std::wstring& message);
    static bool show_question(HWND owner, const std::wstring& message) {
        return MessageBoxW(owner, message.c_str(), L"SWMultiSync", MB_YESNO | MB_ICONQUESTION | MB_DEFBUTTON2) == IDYES;
    }
    ipcc::Client* client = nullptr;
    HWND topWindow = nullptr;
    HWND parent = nullptr;
    bool* ipcBusy = nullptr;
    bool* uiInputDispatch = nullptr;
    bool* refreshPending = nullptr;
    UINT refreshMessage = 0;
    void* logContext = nullptr;
    LogFn logFn = nullptr;
    DWORD uiThread = 0;
    std::string id, version, instance, file, statusJson, configJson;
    std::wstring cloneDir, clonePath;
    HMODULE module = nullptr;
    SwPluginGuiApi api{};
    SwPluginGuiView view{};
    SwPluginGuiHost host{};
    SwPluginGuiCreate createArgs{};
    SwPluginGuiLayout layoutInfo{};
    bool loaded = false, created = false, connected = false, visible = false;
    bool transportFailed = false, retainModule = false;
    std::string error;
    uint64_t requestNo = 0;
    std::vector<pluginconfig::Spec> specs;   // the DLL's settings (swplugin_config_table), read in load()
    std::wstring iniPath;                    // plugins\<id>.ini beside the screen's own DLL (used without a server)
    std::wstring configFolder;               // with a server: this GUI's plugins folder, once the server confirmed it (config.root)
    PendingStore* pending = nullptr;         // shared by the screens: settings saved but not confirmed by the server
    // The values of this screen's last save, until the next snapshot. configJson is only renewed by the next poll, so
    // a second save before it (確定 sends two settings in a row) would otherwise compare the file with the old values
    // and refuse itself as a hand edit (config_stale).
    std::vector<double> lastSaved;
    std::wstring lastSavedPath;
    AskFn askUser = show_question;           // host.confirm asks through this (tests replace it)
    PollGate* gate = nullptr;                // set by configure: the GUI's poll waits while a question is open

    PluginView() = default;
    PluginView(const PluginView&) = delete;
    PluginView& operator=(const PluginView&) = delete;
    ~PluginView() { shutdown(); }

    static SwResult SWPLUGIN_CALL call_ipc(void* context, const SwText* request, char* reply,
                                           uint32_t capacity, uint32_t* replyBytes) {
        if (!context) return SWPLUGIN_E_INVALID;
        return static_cast<PluginView*>(context)->do_call(request, reply, capacity, replyBytes);
    }
    static SwResult SWPLUGIN_CALL confirm_call(void* context, const SwText* message, uint32_t* accepted) {
        if (!context || !accepted) return SWPLUGIN_E_INVALID;
        return static_cast<PluginView*>(context)->do_confirm(message, accepted);
    }
    static SwResult SWPLUGIN_CALL request_refresh(void* context) {
        if (!context) return SWPLUGIN_E_INVALID;
        PluginView& self = *static_cast<PluginView*>(context);
        if (!self.loaded || !self.visible || !self.refreshPending || !self.topWindow) return SWPLUGIN_GUI_E_DISCONNECTED;
        if (!*self.refreshPending) { *self.refreshPending = true; PostMessageW(self.topWindow, self.refreshMessage, 0, 0); }
        return SWPLUGIN_OK;
    }
    static SwResult SWPLUGIN_CALL log(void* context, uint32_t level, const SwText* text) {
        if (!context || !text || text->size < sizeof(SwText) || text->bytes > 2048 || (text->bytes && !text->data) ||
            (text->bytes && memchr(text->data, 0, text->bytes))) return SWPLUGIN_E_INVALID;
        PluginView& self = *static_cast<PluginView*>(context); std::string message(text->data ? text->data : "", text->bytes);
        if (self.logFn) self.logFn(self.logContext, level, message);
        return SWPLUGIN_OK;
    }

    void configure(ipcc::Client* ipc, HWND top, bool* busy, bool* userInput,
                   bool* refresh, UINT refreshMsg, void* loggerContext = nullptr, LogFn logger = nullptr,
                   PollGate* pollGate = nullptr) {
        client = ipc; topWindow = top; ipcBusy = busy; uiInputDispatch = userInput;
        refreshPending = refresh; refreshMessage = refreshMsg; logContext = loggerContext; logFn = logger;
        gate = pollGate; uiThread = GetCurrentThreadId();
    }

    LoadState load(const std::wstring& pluginFolder, const std::string& serverItem) {
        shutdown(); error.clear();
        if (!json::get_str(serverItem.c_str(), "file", file) || !json::get_str(serverItem.c_str(), "id", id) ||
            !json::get_str(serverItem.c_str(), "version", version) || !valid_plugin_filename(file)) {
            error = "プラグインのファイル名または宣言を確認できません。"; return LoadState::failed;
        }
        if (!pluginconfig::valid_id(id)) { error = "プラグイン ID が使えません。"; return LoadState::failed; }
        std::wstring wideFile = from_utf8(file), root = full_path(pluginFolder);
        if (wideFile.empty() || root.empty()) { error = "手元のプラグインフォルダーを確認できません。"; return LoadState::failed; }
        DWORD rootAttr = GetFileAttributesW(root.c_str());
        if (rootAttr == INVALID_FILE_ATTRIBUTES || !(rootAttr & FILE_ATTRIBUTE_DIRECTORY) || (rootAttr & FILE_ATTRIBUTE_REPARSE_POINT)) {
            error = "手元の plugins フォルダーがありません。"; return LoadState::failed;
        }
        std::wstring source = full_path(root + L"\\" + wideFile);
        if (source.empty() || source.size() <= root.size() || _wcsnicmp(source.c_str(), root.c_str(), root.size()) != 0 ||
            (source[root.size()] != L'\\' && source[root.size()] != L'/')) {
            error = "DLL の場所が plugins フォルダー外です。"; return LoadState::failed;
        }
        if (GetFileAttributesW(source.c_str()) == INVALID_FILE_ATTRIBUTES ||
            !make_clone(source, wideFile, cloneDir, clonePath)) {
            error = "手元の DLL を保護領域へ複製できません。"; return LoadState::failed;
        }
        module = LoadLibraryExW(clonePath.c_str(), nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (!module) { error = "複製した DLL を読み込めません。"; cleanup_clone(); return LoadState::failed; }
        auto init = reinterpret_cast<SwPluginGuiInit>(GetProcAddress(module, "swplugin_gui_init"));
        if (!init) { FreeLibrary(module); module = nullptr; cleanup_clone(); return LoadState::no_view; }
        api = {}; api.size = sizeof api;
        SwResult rc = SWPLUGIN_E_INTERNAL;
        try { rc = init(&api); } catch (...) { rc = SWPLUGIN_E_INTERNAL; }
        if (rc != SWPLUGIN_OK || api.size < sizeof(SwPluginGuiApi) || api.reserved ||
            api.required_major != SWPLUGIN_GUI_ABI_MAJOR || api.required_minor > SWPLUGIN_GUI_ABI_MINOR ||
            api.plugin_version.size < sizeof(SwVersion) || !api.create || !api.layout || !api.update ||
            !api.set_visible || !api.set_connected || !api.destroy) {
            error = "画面 ABI が対応していないか、画面の公開情報が不正です。"; FreeLibrary(module); module = nullptr; cleanup_clone(); return LoadState::failed;
        }
        std::string guiId;
        if (!read_text(api.plugin_id, guiId, 32) || guiId != id || api.plugin_version.major == 0) {
            error = "手元の画面 DLL とサーバー側のプラグイン ID が一致しません。"; FreeLibrary(module); module = nullptr; cleanup_clone(); return LoadState::failed;
        }
        uint32_t serverMajor = 0, serverMinor = 0, serverPatch = 0;
        // major.minor must match the server's: a patch release keeps the status data, settings and commands the
        // screen reads, so a newer or older patch of the same major.minor still opens the screen.
        if (!parse_version(version, serverMajor, serverMinor, serverPatch) || api.plugin_version.major != serverMajor ||
            api.plugin_version.minor != serverMinor) {
            error = "手元の画面 DLL とサーバー側の製品版 (major.minor) が一致しません。"; FreeLibrary(module); module = nullptr; cleanup_clone(); return LoadState::failed;
        }
        // The settings the screen edits come from the same DLL: the table must name this plug-in and the screen's own version.
        auto table = reinterpret_cast<ConfigTableFn>(GetProcAddress(module, "swplugin_config_table"));
        SwConfigTable raw{}; raw.size = sizeof raw; SwResult trc = SWPLUGIN_E_INTERNAL;
        if (table) { try { trc = table(&raw); } catch (...) { trc = SWPLUGIN_E_INTERNAL; } }
        std::string tableId, tableError;
        if (!table || trc != SWPLUGIN_OK || !pluginconfig::read_table(&raw, specs, tableError) ||
            !read_text(raw.id, tableId, 32) || tableId != id || version_text_of(raw.version) != version_text_of(api.plugin_version)) {
            error = "手元の画面 DLL の設定の表が、画面の宣言と一致しません。";
            specs.clear(); FreeLibrary(module); module = nullptr; cleanup_clone(); return LoadState::failed;
        }
        iniPath = ini_path(root, id);
        loaded = true;
        host = {}; host.size = sizeof host; host.abi_major = SWPLUGIN_GUI_ABI_MAJOR; host.abi_minor = SWPLUGIN_GUI_ABI_MINOR;
        host.gui_context = this; host.call_ipc = call_ipc; host.request_refresh = request_refresh; host.log = log;
        host.confirm = confirm_call;
        return LoadState::ready;
    }

    // configPluginsDir: this GUI's plugins folder when the server confirmed it as its settings folder (config.root), empty
    // otherwise. With a server (serverInstance) an empty folder refuses the save.
    void set_snapshot(const std::string& status, const std::string& config, const std::string& serverInstance,
                      const std::wstring& configPluginsDir = std::wstring()) {
        statusJson = status; configJson = config; instance = serverInstance; configFolder = configPluginsDir;
        lastSaved.clear();
    }
    void set_pending_store(PendingStore* store) { pending = store; }

    bool create_view(HWND parentWindow, const SwPluginGuiLayout& layout, const SwPluginGuiSnapshot& snapshot) {
        if (!loaded || created || !parentWindow) return false;
        parent = parentWindow; layoutInfo = layout; view = {}; view.size = sizeof view;
        createArgs = {}; createArgs.size = sizeof createArgs; createArgs.parent = parent;
        createArgs.module = module; createArgs.layout = layoutInfo; createArgs.host = &host;
        SwResult rc = SWPLUGIN_E_INTERNAL;
        try { rc = api.create(&createArgs, &view); } catch (...) { rc = SWPLUGIN_E_INTERNAL; }
        if (rc != SWPLUGIN_OK || view.size < sizeof(SwPluginGuiView) || !view.child ||
            GetParent(view.child) != parent || !(GetWindowLongPtrW(view.child, GWL_STYLE) & WS_CHILD)) {
            error = "専用画面を作成できませんでした。";
            if (rc == SWPLUGIN_OK && view.size >= sizeof(SwPluginGuiView)) safe_destroy_callback();
            view = {}; return false;
        }
        created = true;
        try {
            api.layout(view.view_context, &layoutInfo);
            api.set_connected(view.view_context, 1); connected = true;
            api.update(view.view_context, &snapshot);
            api.set_visible(view.view_context, 1); visible = true;
        } catch (...) { error = "専用画面の初期化中にエラーが発生しました。"; shutdown(); return false; }
        ShowWindow(view.child, SW_SHOW); return true;
    }

    bool update(const SwPluginGuiSnapshot& snapshot, const std::string& snapshotInstance) {
        // Without a server both are empty: the screen then shows the INI's values.
        if (!created || !connected || snapshotInstance != instance) return false;
        try { api.update(view.view_context, &snapshot); return true; }
        catch (...) { error = "専用画面の更新中にエラーが発生しました。"; transportFailed = true; return false; }
    }

    void resize(const SwPluginGuiLayout& layout) {
        if (!created || !view.child) return;
        layoutInfo = layout;
        // The host owns the child's placement: it fills the plug-in area, so a window or DPI change resizes it
        // before the screen lays itself out again.
        MoveWindow(view.child, 0, 0, (int)layout.width_px, (int)layout.height_px, TRUE);
        try { api.layout(view.view_context, &layoutInfo); } catch (...) { error = "専用画面の配置に失敗しました。"; }
    }

    void set_visible(bool show) {
        if (!created || visible == show) return;
        try { api.set_visible(view.view_context, show ? 1u : 0u); }
        catch (...) { error = "専用画面の表示を切り替えられませんでした。"; return; }
        visible = show; ShowWindow(view.child, show ? SW_SHOW : SW_HIDE);
    }

    void set_connected(bool value) {
        if (!created || connected == value) return;
        if (value && transportFailed) transportFailed = false;
        try { api.set_connected(view.view_context, value ? 1u : 0u); connected = value; }
        catch (...) { error = "専用画面の接続状態を切り替えられませんでした。"; connected = false; }
    }

    void close_after_callback() {
        if (!created) return;
        set_visible(false); set_connected(false);
        safe_destroy_callback();
        if (retainModule) { loaded = false; created = false; module = nullptr; view = {}; return; }
        created = false; view = {};
        if (module) { FreeLibrary(module); module = nullptr; }
        loaded = false; cleanup_clone();
    }

    void shutdown() {
        if (created) close_after_callback();
        else if (module && !retainModule) { FreeLibrary(module); module = nullptr; cleanup_clone(); loaded = false; }
    }

    bool is_created() const { return created; }
    HWND child() const { return view.child; }
    bool is_connected() const { return connected; }
    bool is_visible() const { return visible; }
    bool needs_disconnect() const { return transportFailed; }

private:
    void cleanup_clone() {
        if (!clonePath.empty()) { SetFileAttributesW(clonePath.c_str(), FILE_ATTRIBUTE_NORMAL); DeleteFileW(clonePath.c_str()); }
        if (!cloneDir.empty()) RemoveDirectoryW(cloneDir.c_str());
        clonePath.clear(); cloneDir.clear();
    }
    void safe_destroy_callback() {
        if (!api.destroy) return;
        try { api.destroy(view.view_context); }
        catch (...) { retainModule = true; error = "専用画面の終了を確認できないため DLL を終了まで保持します。"; }
    }
    std::string with_scope(const std::string& request, const std::vector<json::ObjectField>& fields,
                           std::string& requestId) {
        if (json::object_value(fields, "id") || json::object_value(fields, "expectedInstance") ||
            json::object_value(fields, "expectedPlugin") || json::object_value(fields, "expectedPluginVersion")) return {};
        std::string command;
        auto cmdRaw = json::object_value(fields, "cmd");
        if (!cmdRaw || !json::get_str((std::string("{\"v\":") + *cmdRaw + "}").c_str(), "v", command)) return {};
        // config.set never reaches here: local_config() saves it. Only this plug-in's own server commands do.
        bool allowed = false;
        {
            bool owns = false;
            json::for_each_elem(json::find_value(statusJson.c_str(), "commands"), [&](const char* c) {
                std::string value; if (json::get_str((std::string("{\"v\":") + c + "}").c_str(), "v", value) && value == command) owns = true;
            });
            allowed = owns;
        }
        if (!allowed) return {};
        requestId = instance + "-" + std::to_string(++requestNo);
        std::string escapedId; json::escape_into(escapedId, requestId.c_str());
        size_t end = request.find_last_not_of(" \t\r\n");
        if (end == std::string::npos || request[end] != '}') return {};
        std::string out = request.substr(0, end);
        if (fields.size() > 0) out += ',';
        out += "\"id\":\"" + escapedId + "\",\"expectedInstance\":\"";
        json::escape_into(out, instance.c_str());
        out += "\",\"expectedPlugin\":\""; json::escape_into(out, id.c_str());
        out += "\",\"expectedPluginVersion\":\""; json::escape_into(out, version.c_str()); out += "\"}";
        return out;
    }
    enum class Local { not_config, rejected, handled };
    static bool raw_text(const std::string* raw, std::string& out) {
        return raw && json::get_str((std::string("{\"v\":") + *raw + "}").c_str(), "v", out);
    }
    static bool raw_flag(const std::string* raw, bool& out) {
        return raw && json::get_bool((std::string("{\"v\":") + *raw + "}").c_str(), "v", out);
    }
    static bool raw_number(const std::string* raw, double& out) {
        return raw && json::get_num((std::string("{\"v\":") + *raw + "}").c_str(), "v", out) && std::isfinite(out);
    }
    // With a server, the screen's settings table must be the server's own: a screen DLL of another patch release
    // that changed a key, type, default or range would write an INI the server reads differently (the server
    // reloads it without complaint). The numbers are compared as the server writes them (json::JsonW::num).
    static std::string number_text(double v) { json::JsonW w; w.num(v); return w.out; }
    static std::string table_mismatch_reply() {
        return config_error("config_table_mismatch",
            "手元の画面 DLL とサーバーの設定の定義が違うため保存できません。同じ版の DLL をサーバーに入れ直してください。");
    }
    bool fields_match_server() const {
        if (instance.empty()) return true;   // without a server the table is this DLL's own
        const char* fieldsRaw = json::find_value(configJson.c_str(), "fields");
        if (!fieldsRaw) return false;
        size_t count = 0; bool ok = true;
        json::for_each_elem(fieldsRaw, [&](const char* rawField) {
            size_t n = 0; if (!ok || !json::value_span(rawField, strlen(rawField), n)) { ok = false; return; }
            const std::string field(rawField, n);
            std::string owner, name, type; double def = 0, lo = 0, hi = 0;
            if (!json::get_str(field.c_str(), "plugin", owner) || owner != id) return;
            ++count;
            if (!json::get_str(field.c_str(), "name", name) || !json::get_str(field.c_str(), "type", type) ||
                !json::get_num(field.c_str(), "default", def) || !json::get_num(field.c_str(), "min", lo) ||
                !json::get_num(field.c_str(), "max", hi)) { ok = false; return; }
            const pluginconfig::Spec* spec = nullptr;
            for (const pluginconfig::Spec& sp : specs) if (id + "." + sp.key == name) spec = &sp;
            const char* want = !spec ? "" : spec->type == SWPLUGIN_CFG_BOOL ? "bool" : spec->type == SWPLUGIN_CFG_I32 ? "int" : "double";
            if (!spec || type != want || number_text(spec->def) != number_text(def) ||
                number_text(spec->min) != number_text(lo) || number_text(spec->max) != number_text(hi)) ok = false;
        });
        return ok && count == specs.size();
    }
    ConfigTarget make_target() const {
        ConfigTarget t; t.plugin = id; t.instance = instance; t.fields = fields_of(specs);
        // Always this GUI's folder. With a server it is used only once the server confirmed that folder (config.root);
        // until then the save is refused, so the server never ends up with a different INI.
        t.iniPath = instance.empty() ? iniPath : configFolder.empty() ? std::wstring() : ini_path(configFolder, id);
        t.running = snapshot_values(configJson, id, specs);
        if (lastSaved.size() == specs.size() && t.iniPath == lastSavedPath) t.running = lastSaved;
        if (pending) {
            // Unconfirmed values are the file's values: the stale check compares the file with them, not with the old ones.
            auto it = pending->find(id);
            if (it != pending->end() && it->second.iniPath == t.iniPath)
                for (size_t i = 0; i < specs.size(); ++i) {
                    auto v = it->second.values.find(specs[i].key);
                    if (v != it->second.values.end()) t.running[i] = v->second;
                }
        }
        t.client = client; t.ipcBusy = ipcBusy; t.pending = pending;
        return t;
    }
    void remember(const ConfigTarget& t) {
        if (t.saved.empty()) return;
        lastSaved = t.saved; lastSavedPath = t.iniPath;
    }
    // config.set for this plug-in is saved here, the same way the DLL saves it, with or without a server. Any
    // other config.set (another plug-in's key, extra fields) is rejected: it is not this screen's to send.
    Local local_config(const std::vector<json::ObjectField>& fields, std::string& reply) {
        std::string command;
        if (!raw_text(json::object_value(fields, "cmd"), command) || command != "config.set") return Local::not_config;
        for (const json::ObjectField& f : fields)
            if (f.name != "cmd" && f.name != "key" && f.name != "value" && f.name != "plugin" && f.name != "defaults")
                return Local::rejected;
        const std::string* keyRaw = json::object_value(fields, "key"), *valueRaw = json::object_value(fields, "value");
        const std::string* pluginRaw = json::object_value(fields, "plugin"), *defaultsRaw = json::object_value(fields, "defaults");
        if (fields.size() == 3 && pluginRaw && defaultsRaw && !keyRaw && !valueRaw) {
            std::string owner; bool defaults = false;
            if (!raw_text(pluginRaw, owner) || owner != id || !raw_flag(defaultsRaw, defaults) || !defaults) return Local::rejected;
            if (!fields_match_server()) { reply = table_mismatch_reply(); return Local::handled; }
            ConfigTarget target = make_target();
            reply = save_config(target, true, std::string(), 0); remember(target); return Local::handled;
        }
        if (fields.size() == 3 && keyRaw && valueRaw && !pluginRaw && !defaultsRaw) {
            std::string key; double value = 0;
            if (!raw_text(keyRaw, key) || !raw_number(valueRaw, value)) return Local::rejected;
            const std::string prefix = id + ".";
            if (key.size() <= prefix.size() || key.compare(0, prefix.size(), prefix) != 0) return Local::rejected;
            const std::string local = key.substr(prefix.size());
            bool known = false; for (const pluginconfig::Spec& s : specs) if (s.key == local) known = true;
            if (!known) return Local::rejected;
            if (!fields_match_server()) { reply = table_mismatch_reply(); return Local::handled; }
            ConfigTarget target = make_target();
            reply = save_config(target, false, key, value); remember(target); return Local::handled;
        }
        return Local::rejected;
    }
    // host.confirm: a yes/no question a screen asks from its own button handler, which the player's input started.
    // Only that case gets a dialog: the UI thread, the input gate open, the screen visible, the gate present, and no
    // other question open. While it is open the GUI's poll waits (PollGate). Once it closes, one refresh is posted if
    // work was skipped. *accepted is 1 only for はい.
    SwResult do_confirm(const SwText* message, uint32_t* accepted) {
        *accepted = 0;
        if (!message || message->size < sizeof(SwText) || !message->data || !message->bytes || message->bytes > 1024 ||
            memchr(message->data, 0, message->bytes)) return SWPLUGIN_E_INVALID;
        const std::wstring text = from_utf8(std::string(message->data, message->bytes));
        if (text.empty()) return SWPLUGIN_E_INVALID;
        if (GetCurrentThreadId() != uiThread || !uiInputDispatch || !*uiInputDispatch || !visible || !gate)
            return SWPLUGIN_GUI_E_DISCONNECTED;
        if (gate->confirming) return SWPLUGIN_GUI_E_BUSY;
        gate->confirming = true;
        bool yes = false;
        try { yes = askUser(topWindow, text); } catch (...) { yes = false; }
        gate->confirming = false;
        if (gate->closeRequested) {   // a WM_CLOSE came while it was open: close now, after the handler has returned
            gate->closeRequested = false;
            if (topWindow) PostMessageW(topWindow, WM_CLOSE, 0, 0);
        }
        if (gate->deferred) {
            gate->deferred = false;
            if (refreshPending && !*refreshPending && topWindow) { *refreshPending = true; PostMessageW(topWindow, refreshMessage, 1, 0); }
        }
        *accepted = yes ? 1u : 0u;
        return SWPLUGIN_OK;
    }
    SwResult do_call(const SwText* request, char* reply, uint32_t capacity, uint32_t* replyBytes) {
        if (replyBytes) *replyBytes = 0;
        if (!request || !reply || !replyBytes || request->size < sizeof(SwText) ||
            !request->data || !request->bytes || request->bytes > SWPLUGIN_GUI_MAX_REPLY_BYTES ||
            capacity < SWPLUGIN_GUI_MAX_REPLY_BYTES || memchr(request->data, 0, request->bytes)) return SWPLUGIN_E_INVALID;
        // While the question is open the nested message loop runs, and it can reach the screen's own handlers; no request then.
        if (gate && gate->confirming) return SWPLUGIN_GUI_E_BUSY;
        // The user's input gate applies to every request. Only server commands need a server connection.
        if (GetCurrentThreadId() != uiThread || !uiInputDispatch || !*uiInputDispatch || !visible) return SWPLUGIN_GUI_E_DISCONNECTED;
        if (ipcBusy && *ipcBusy) return SWPLUGIN_GUI_E_BUSY;
        std::string line(request->data, request->bytes);
        if (line.find('\n') != std::string::npos || line.find('\r') != std::string::npos) return SWPLUGIN_E_INVALID;
        std::vector<json::ObjectField> fields;
        if (!json::scan_object(line, fields)) return SWPLUGIN_E_INVALID;
        std::string saved;
        switch (local_config(fields, saved)) {
        case Local::handled:
            if (saved.size() > capacity || saved.size() > SWPLUGIN_GUI_MAX_REPLY_BYTES) return SWPLUGIN_GUI_E_TRANSPORT;
            memcpy(reply, saved.data(), saved.size()); *replyBytes = (uint32_t)saved.size(); return SWPLUGIN_OK;
        case Local::rejected: return SWPLUGIN_GUI_E_STALE;
        case Local::not_config: break;
        }
        if (!connected || !client || !client->connected()) return SWPLUGIN_GUI_E_DISCONNECTED;
        std::string requestId, scoped = with_scope(line, fields, requestId);
        if (scoped.empty()) return SWPLUGIN_GUI_E_STALE;
        if (ipcBusy) *ipcBusy = true;
        std::string result = client->call_for(scoped, 200, SWPLUGIN_GUI_MAX_REPLY_BYTES);
        if (ipcBusy) *ipcBusy = false;
        if (result.empty() || result.size() > capacity || result.size() > SWPLUGIN_GUI_MAX_REPLY_BYTES) {
            transportFailed = true;
            if (refreshPending && !*refreshPending && topWindow) { *refreshPending = true; PostMessageW(topWindow, refreshMessage, 1, 0); }
            return SWPLUGIN_GUI_E_TRANSPORT;
        }
        std::vector<json::ObjectField> response;
        std::string actualId, actualInstance;
        if (!json::scan_object(result, response) || !json::get_str(result.c_str(), "id", actualId) ||
            !json::get_str(result.c_str(), "instance", actualInstance) || actualId != requestId || actualInstance != instance) {
            client->close(); transportFailed = true;
            if (refreshPending && !*refreshPending && topWindow) { *refreshPending = true; PostMessageW(topWindow, refreshMessage, 1, 0); }
            return SWPLUGIN_GUI_E_TRANSPORT;
        }
        memcpy(reply, result.data(), result.size()); *replyBytes = (uint32_t)result.size(); return SWPLUGIN_OK;
    }
};

} // namespace plugin_gui
