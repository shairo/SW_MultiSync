#pragma once

#include "../common/ipc_client.h"
#include "../pluginapi/swplugin_gui.h"
#include <aclapi.h>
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

struct PluginView {
    using LogFn = void (*)(void*, uint32_t, const std::string&);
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

    PluginView() = default;
    PluginView(const PluginView&) = delete;
    PluginView& operator=(const PluginView&) = delete;
    ~PluginView() { shutdown(); }

    static SwResult SWPLUGIN_CALL call_ipc(void* context, const SwText* request, char* reply,
                                           uint32_t capacity, uint32_t* replyBytes) {
        if (!context) return SWPLUGIN_E_INVALID;
        return static_cast<PluginView*>(context)->do_call(request, reply, capacity, replyBytes);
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
                   bool* refresh, UINT refreshMsg, void* loggerContext = nullptr, LogFn logger = nullptr) {
        client = ipc; topWindow = top; ipcBusy = busy; uiInputDispatch = userInput;
        refreshPending = refresh; refreshMessage = refreshMsg; logContext = loggerContext; logFn = logger;
        uiThread = GetCurrentThreadId();
    }

    LoadState load(const std::wstring& pluginFolder, const std::string& serverItem) {
        shutdown(); error.clear();
        if (!json::get_str(serverItem.c_str(), "file", file) || !json::get_str(serverItem.c_str(), "id", id) ||
            !json::get_str(serverItem.c_str(), "version", version) || !valid_plugin_filename(file)) {
            error = "プラグインのファイル名または宣言を確認できません。"; return LoadState::failed;
        }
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
        if (!parse_version(version, serverMajor, serverMinor, serverPatch) || api.plugin_version.major != serverMajor ||
            api.plugin_version.minor != serverMinor || api.plugin_version.patch != serverPatch) {
            error = "手元の画面 DLL とサーバー側の製品版が一致しません。"; FreeLibrary(module); module = nullptr; cleanup_clone(); return LoadState::failed;
        }
        loaded = true;
        host = {}; host.size = sizeof host; host.abi_major = SWPLUGIN_GUI_ABI_MAJOR; host.abi_minor = SWPLUGIN_GUI_ABI_MINOR;
        host.gui_context = this; host.call_ipc = call_ipc; host.request_refresh = request_refresh; host.log = log;
        return LoadState::ready;
    }

    void set_snapshot(const std::string& status, const std::string& config, const std::string& serverInstance) {
        statusJson = status; configJson = config; instance = serverInstance;
    }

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
        if (!created || !connected || snapshotInstance.empty() || snapshotInstance != instance) return false;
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
        bool allowed = false;
        if (command == "config.set") {
            std::string key, owner; bool defaults = false; double value = 0;
            auto keyRaw = json::object_value(fields, "key"); auto pluginRaw = json::object_value(fields, "plugin");
            auto defaultsRaw = json::object_value(fields, "defaults"); auto valueRaw = json::object_value(fields, "value");
            if (fields.size() == 3 && pluginRaw && defaultsRaw && !keyRaw && !valueRaw && *defaultsRaw == "true" &&
                json::get_str((std::string("{\"v\":") + *pluginRaw + "}").c_str(), "v", owner) && owner == id &&
                json::get_bool((std::string("{\"v\":") + *defaultsRaw + "}").c_str(), "v", defaults) && defaults) allowed = true;
            if (fields.size() == 3 && keyRaw && valueRaw && !pluginRaw && !defaultsRaw &&
                json::get_str((std::string("{\"v\":") + *keyRaw + "}").c_str(), "v", key)) {
                const std::string prefix = id + ".";
                if (key.compare(0, prefix.size(), prefix) == 0) {
                    std::string fieldName;
                    json::for_each_elem(json::find_value(configJson.c_str(), "fields"), [&](const char* f) {
                        std::string fieldPlugin, name;
                        if (json::get_str(f, "plugin", fieldPlugin) && json::get_str(f, "name", name) &&
                            fieldPlugin == id && name == key) fieldName = name;
                    });
                    allowed = !fieldName.empty() && json::get_num((std::string("{\"v\":") + *valueRaw + "}").c_str(), "v", value);
                }
            }
        } else {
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
    SwResult do_call(const SwText* request, char* reply, uint32_t capacity, uint32_t* replyBytes) {
        if (replyBytes) *replyBytes = 0;
        if (!request || !reply || !replyBytes || request->size < sizeof(SwText) ||
            !request->data || !request->bytes || request->bytes > SWPLUGIN_GUI_MAX_REPLY_BYTES ||
            capacity < SWPLUGIN_GUI_MAX_REPLY_BYTES || memchr(request->data, 0, request->bytes)) return SWPLUGIN_E_INVALID;
        if (GetCurrentThreadId() != uiThread || !uiInputDispatch || !*uiInputDispatch || !visible || !connected ||
            !client || !client->connected()) return SWPLUGIN_GUI_E_DISCONNECTED;
        if (ipcBusy && *ipcBusy) return SWPLUGIN_GUI_E_BUSY;
        std::string line(request->data, request->bytes);
        if (line.find('\n') != std::string::npos || line.find('\r') != std::string::npos) return SWPLUGIN_E_INVALID;
        std::vector<json::ObjectField> fields;
        if (!json::scan_object(line, fields)) return SWPLUGIN_E_INVALID;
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
