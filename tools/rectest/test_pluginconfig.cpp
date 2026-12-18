// Standalone Windows regression for the shared GUI/DLL INI transaction.
#include "../../src/hook/pluginconfig.h"
#include <cstdio>

static int failures = 0;
static void check(bool ok, const char* name) {
    if (!ok) { std::printf("FAIL: %s\n", name); ++failures; }
}
static bool put(const std::wstring& path, const std::string& bytes) {
    HANDLE h = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    DWORD n = 0; bool ok = WriteFile(h, bytes.data(), (DWORD)bytes.size(), &n, nullptr) && n == bytes.size();
    CloseHandle(h); return ok;
}
static bool exists(const std::wstring& path) { return GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES; }
int main() {
    wchar_t dir[MAX_PATH], name[MAX_PATH];
    if (!GetTempPathW(MAX_PATH, dir) || !GetTempFileNameW(dir, L"swc", 0, name)) return 2;
    const std::wstring base = name, path = base + L".ini";
    DeleteFileW(base.c_str());
    const std::vector<pluginconfig::Field> fields = {
        {"one", SWPLUGIN_CFG_I32, 0, 0, 10}, {"two", SWPLUGIN_CFG_BOOL, 0, 0, 1}
    };
    const std::string original = "\xEF\xBB\xBF# comment\r\none = 1 ; keep\r\ntwo = 1\r\nunknown = opaque\r\n";
    check(put(path, original), "create");
    pluginconfig::Change change;
    check(pluginconfig::select_change(fields, "demo", false, "demo.one", 2, change), "select");
    auto plan = pluginconfig::plan_change(path, fields, {1, 1}, change);
    check(plan.ok && plan.bytes.find("# comment\r\none = 2 ; keep\r\ntwo = 1\r\nunknown = opaque\r\n") != std::string::npos &&
          plan.bytes.compare(0, 3, "\xEF\xBB\xBF") == 0, "preserve BOM comments unknown");
    DWORD error = 0; std::wstring temp;
    HANDLE lock = pluginconfig::open_write_lock(path, error);
    check(lock != INVALID_HANDLE_VALUE, "acquire lock");
    check(pluginconfig::write_temp(plan, path, temp, error), "write temp");
    check(pluginconfig::replace_planned(plan, path, temp, true, error) == pluginconfig::Commit::lock_failed &&
          !exists(temp), "exclusive lock fails closed and cleans temp");
    if (lock != INVALID_HANDLE_VALUE) CloseHandle(lock);
    // Restore the old timestamp after a same-length edit to defeat metadata-only checks.
    HANDLE h = CreateFileW(path.c_str(), FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           nullptr, OPEN_EXISTING, 0, nullptr);
    FILETIME time{}; if (h != INVALID_HANDLE_VALUE) { GetFileTime(h, nullptr, nullptr, &time); CloseHandle(h); }
    std::string edited = original; edited[edited.find("comment")] = 'C';
    check(put(path, edited), "edit");
    h = CreateFileW(path.c_str(), FILE_WRITE_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                    nullptr, OPEN_EXISTING, 0, nullptr);
    if (h != INVALID_HANDLE_VALUE) { SetFileTime(h, nullptr, nullptr, &time); CloseHandle(h); }
    check(pluginconfig::write_temp(plan, path, temp, error), "write second temp");
    check(pluginconfig::replace_planned(plan, path, temp, true, error) == pluginconfig::Commit::config_changed &&
          !exists(temp), "same metadata content change rejected");
    check(put(path, "one = 1\r\n"), "remove key");
    plan = pluginconfig::plan_change(path, fields, {1, 1}, change);
    check(plan.ok && plan.bytes.find("two = 1") != std::string::npos,
          "a removed line is not a hand edit: the save writes the running value back");
    check(put(path, original), "restore");
    plan = pluginconfig::plan_change(path, fields, {1, 1}, change);
    check(plan.ok && pluginconfig::write_temp(plan, path, temp, error), "prepare commit");
    check(pluginconfig::replace_planned(plan, path, temp, true, error) == pluginconfig::Commit::ok, "commit");
    auto result = pluginconfig::read(path, fields);
    check(result.state == pluginconfig::State::ok && result.values["one"] == 2, "read committed");
    // A missing file is not a hand edit either: running values off their defaults can still be changed.
    DeleteFileW(path.c_str());
    pluginconfig::Change other;
    check(pluginconfig::select_change(fields, "demo", false, "demo.two", 0, other), "select two");
    plan = pluginconfig::plan_change(path, fields, {2, 1}, other);
    check(plan.ok && plan.bytes.find("one = 2") != std::string::npos && plan.bytes.find("two = 0") != std::string::npos,
          "missing file: another key can be changed while one is off its default");
    DeleteFileW(path.c_str()); DeleteFileW((path + L".lock").c_str());
    std::printf("RESULT: %s\n", failures ? "failed" : "ok");
    return failures ? 1 : 0;
}
