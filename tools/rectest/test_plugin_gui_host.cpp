#include "../../src/gui/plugin_gui_host.h"
#include "../../src/gui/link_state.h"
#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iostream>
#include <iterator>
#include <thread>

namespace {
enum class ReplyMode { echo, wrong_id, delay, fail_reloads };
struct FakeIpc {
    SOCKET listener = INVALID_SOCKET;
    SOCKET accepted = INVALID_SOCKET;
    std::thread thread;
    std::atomic<int> requestCount{ 0 };
    std::atomic<int> reloadCount{ 0 };   // config.reload requests received
    uint16_t port = 0;
    ReplyMode mode;
    std::string request;
    int expected = 1;   // requests answered on the one connection
    int failReloads = 0;   // fail_reloads: the first this many config.reload replies report the plug-in as "failed"
    explicit FakeIpc(ReplyMode value) : mode(value) {}
    bool start() {
        listener = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        if (listener == INVALID_SOCKET) return false;
        sockaddr_in address{}; address.sin_family = AF_INET; address.sin_addr.s_addr = htonl(INADDR_LOOPBACK); address.sin_port = 0;
        if (bind(listener, reinterpret_cast<sockaddr*>(&address), sizeof address) != 0 || listen(listener, 1) != 0) return false;
        int length = sizeof address;
        if (getsockname(listener, reinterpret_cast<sockaddr*>(&address), &length) != 0) return false;
        port = ntohs(address.sin_port);
        thread = std::thread([this] { serve(); }); return true;
    }
    void serve() {
        accepted = accept(listener, nullptr, nullptr); if (accepted == INVALID_SOCKET) return;
        char buffer[4096];
        std::string pending;
        for (int served = 0; served < expected; ++served) {
        while (pending.find('\n') == std::string::npos) {
            int n = recv(accepted, buffer, sizeof buffer, 0); if (n <= 0) break;
            pending.append(buffer, (size_t)n);
            if (pending.size() > 65536) break;
        }
        if (pending.find('\n') == std::string::npos) break;
        {
            request = pending.substr(0, pending.find('\n')); pending.erase(0, request.size() + 1); ++requestCount;
            std::string requestId; json::get_str(request.c_str(), "id", requestId);
            std::string instance; json::get_str(request.c_str(), "expectedInstance", instance);
            if (mode == ReplyMode::delay) Sleep(350);
            // config.reload answers like the DLL: the plug-in's own state is in pluginResults. A failed state is an answer
            // on the same connection (no timeout), so the next request can still be made.
            std::string pluginResults;
            if (request.find("\"cmd\":\"config.reload\"") != std::string::npos) {
                const int n = ++reloadCount;
                const char* state = (mode == ReplyMode::fail_reloads && n <= failReloads) ? "failed" : "ok";
                pluginResults = std::string(",\"pluginResults\":[{\"id\":\"fixture\",\"state\":\"") + state + "\",\"changed\":true}]";
            }
            std::string response = std::string("{\"ok\":true,\"id\":\"") +
                (mode == ReplyMode::wrong_id ? "different" : requestId) + "\",\"instance\":\"" + instance + "\"" + pluginResults + "}\n";
            const char* p = response.data(); size_t left = response.size();
            while (left) { int n = send(accepted, p, (int)left, 0); if (n <= 0) break; p += n; left -= (size_t)n; }
        }
        }
        closesocket(accepted); accepted = INVALID_SOCKET;
    }
    void wait() { if (thread.joinable()) thread.join(); }
    void cancel() {
        if (listener != INVALID_SOCKET) { shutdown(listener, SD_BOTH); closesocket(listener); listener = INVALID_SOCKET; }
        wait();
    }
    ~FakeIpc() {
        cancel(); if (accepted != INVALID_SOCKET) closesocket(accepted);
    }
};

int failures = 0;
void check(bool ok, const char* name) {
    if (!ok) { ++failures; std::cout << "FAIL: " << name << "\n"; }
}
std::string item(const char* file, const char* version = "1.2.3") {
    return std::string("{\"file\":\"") + file + "\",\"id\":\"fixture\",\"name\":\"Fixture\",\"version\":\"" +
        version + "\",\"state\":\"active\",\"commands\":[\"fixture.ping\"]}";
}
// As the server writes it (pluginhost.h write_config_fields): the fixture server table, version 1.2.3.
const std::string configJson = "{\"config\":{\"fixture.enabled\":1,\"fixture.level\":5},\"fields\":["
    "{\"plugin\":\"fixture\",\"name\":\"fixture.enabled\",\"type\":\"bool\",\"default\":1,\"min\":0,\"max\":1,\"gui\":true},"
    "{\"plugin\":\"fixture\",\"name\":\"fixture.level\",\"type\":\"int\",\"default\":5,\"min\":0,\"max\":100,\"gui\":true}]}";
SwPluginGuiSnapshot snapshot(const std::string& status) {
    SwPluginGuiSnapshot value{}; value.size = sizeof value;
    value.plugin_status_json = SwText{ sizeof(SwText), (uint32_t)status.size(), status.data() };
    value.plugin_config_json = SwText{ sizeof(SwText), (uint32_t)configJson.size(), configJson.data() };
    return value;
}
// instance: the server's connection instance; empty = no server (the screen saves to its own folder).
bool setup_view(plugin_gui::PluginView& view, const std::wstring& folder, const char* filename,
                ipcc::Client* client, HWND parent, bool* busy, bool* input, const char* instance = "instance-123") {
    view.configure(client, parent, busy, input, nullptr, 0);
    if (view.load(folder, item(filename)) != plugin_gui::LoadState::ready) return false;
    std::string status = item(filename); SwPluginGuiSnapshot snap = snapshot(status);
    view.set_snapshot(status, configJson, instance, instance[0] ? folder : std::wstring());
    SwPluginGuiLayout layout{}; layout.size = sizeof layout; layout.dpi = 96; layout.width_px = 500; layout.height_px = 400;
    if (!view.create_view(parent, layout, snap)) return false;
    return true;
}
void test_fallbacks(const std::wstring& folder) {
    const struct { const char* file; plugin_gui::LoadState state; const char* name; } cases[] = {
        {"mismatch_id.dll", plugin_gui::LoadState::failed, "id mismatch falls back"},
        {"mismatch_version.dll", plugin_gui::LoadState::failed, "a DLL whose screen and settings table differ falls back"},
        {"mismatch_minor.dll", plugin_gui::LoadState::failed, "a different product minor version falls back"},
        {"newer_patch.dll", plugin_gui::LoadState::ready, "a newer patch of the same major.minor opens the screen"},
        {"bad_abi.dll", plugin_gui::LoadState::failed, "GUI ABI mismatch falls back"},
        {"no_gui.dll", plugin_gui::LoadState::no_view, "missing GUI entry falls back"}
    };
    for (const auto& itemCase : cases) {
        plugin_gui::PluginView view;
        view.configure(nullptr, nullptr, nullptr, nullptr, nullptr, 0);
        plugin_gui::LoadState got = view.load(folder, item(itemCase.file));
        check(got == itemCase.state, itemCase.name);
        view.shutdown();
    }
}
void test_request(ReplyMode mode, const std::wstring& folder, HWND parent, const char* label) {
    FakeIpc server(mode); check(server.start(), "fake IPC server starts");
    if (!server.port) return;
    ipcc::Client client; bool connected = client.connect(server.port, 300); check(connected, "GUI host connects to fake IPC");
    if (!connected) { server.cancel(); return; }
    bool busy = false, userInput = true;
    plugin_gui::PluginView view;
    check(setup_view(view, folder, "fixture.dll", &client, parent, &busy, &userInput), "fixture view created for IPC test");
    std::string request = "{\"cmd\":\"fixture.ping\"}";
    char reply[SWPLUGIN_GUI_MAX_REPLY_BYTES]{}; uint32_t replyBytes = 0;
    SwText text{ sizeof(SwText), (uint32_t)request.size(), request.data() };
    SwResult result = view.host.call_ipc(view.host.gui_context, &text, reply, sizeof reply, &replyBytes);
    if (mode == ReplyMode::echo) {
        check(result == SWPLUGIN_OK && replyBytes != 0, "matching response accepted");
        check(server.request.find("\"expectedInstance\":\"instance-123\"") != std::string::npos &&
            server.request.find("\"expectedPlugin\":\"fixture\"") != std::string::npos &&
            server.request.find("\"expectedPluginVersion\":\"1.2.3\"") != std::string::npos,
            "host attaches instance, id, and version scope");
        check(server.requestCount == 1, "valid GUI request sent once");
        char smallReply[16]{}; uint32_t smallBytes = 0;
        check(view.host.call_ipc(view.host.gui_context, &text, smallReply, sizeof smallReply, &smallBytes) == SWPLUGIN_E_INVALID &&
            server.requestCount == 1 && smallBytes == 0,
            "a reply buffer smaller than SWPLUGIN_GUI_MAX_REPLY_BYTES is refused before any request is sent");
        std::string duplicate = "{\"cmd\":\"fixture.ping\",\"cmd\":\"fixture.ping\"}";
        SwText duplicateText{ sizeof(SwText), (uint32_t)duplicate.size(), duplicate.data() };
        check(view.host.call_ipc(view.host.gui_context, &duplicateText, reply, sizeof reply, &replyBytes) == SWPLUGIN_E_INVALID,
            "duplicate request fields rejected");
        std::string unknown = "{\"cmd\":\"fixture.unknown\"}";
        SwText unknownText{ sizeof(SwText), (uint32_t)unknown.size(), unknown.data() };
        check(view.host.call_ipc(view.host.gui_context, &unknownText, reply, sizeof reply, &replyBytes) == SWPLUGIN_GUI_E_STALE,
            "unowned command rejected");
        busy = true;
        check(view.host.call_ipc(view.host.gui_context, &text, reply, sizeof reply, &replyBytes) == SWPLUGIN_GUI_E_BUSY,
            "shared IPC gate rejects a concurrent request");
        busy = false;
        userInput = false;
        check(view.host.call_ipc(view.host.gui_context, &text, reply, sizeof reply, &replyBytes) == SWPLUGIN_GUI_E_DISCONNECTED,
            "background callback cannot issue a request");
        userInput = true;
        std::string forged = "{\"cmd\":\"fixture.ping\",\"id\":\"self\"}";
        SwText forgedText{ sizeof(SwText), (uint32_t)forged.size(), forged.data() };
        check(view.host.call_ipc(view.host.gui_context, &forgedText, reply, sizeof reply, &replyBytes) == SWPLUGIN_GUI_E_STALE,
            "plugin supplied request id rejected");
        check(server.requestCount == 1, "rejected request not sent");
    } else {
        check(result == SWPLUGIN_GUI_E_TRANSPORT && view.needs_disconnect() && !client.connected(), label);
        server.wait(); check(server.requestCount == 1, "timeout or wrong response is not resent");
    }
    view.shutdown(); client.close(); server.wait();
}

// The plug-in's own INI (plugins\fixture.ini in the test folder). Each config test starts without it.
std::wstring fixture_ini(const std::wstring& folder) { return folder + L"\\fixture.ini"; }
void remove_fixture_ini(const std::wstring& folder) { DeleteFileW(fixture_ini(folder).c_str()); }
std::string read_text_file(const std::wstring& path) {
    std::ifstream in(path, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}
// One config request through the real GUI path (PluginView::do_call via host.call_ipc).
std::string send_config(plugin_gui::PluginView& view, const std::string& request, SwResult& result) {
    std::vector<char> reply(SWPLUGIN_GUI_MAX_REPLY_BYTES); uint32_t replyBytes = 0;
    SwText text{ sizeof(SwText), (uint32_t)request.size(), request.data() };
    result = view.host.call_ipc(view.host.gui_context, &text, reply.data(), (uint32_t)reply.size(), &replyBytes);
    return result == SWPLUGIN_OK ? std::string(reply.data(), replyBytes) : std::string();
}

// The screen saves config.set itself: the INI is written and a connected server is asked to re-read it.
void test_config_request(const std::wstring& folder, HWND parent) {
    FakeIpc server(ReplyMode::echo); check(server.start(), "config fake IPC server starts");
    if (!server.port) return;
    ipcc::Client client; bool connected = client.connect(server.port, 300); check(connected, "config request connects");
    if (!connected) { server.cancel(); return; }
    bool busy = false, userInput = true;
    plugin_gui::PluginView view;
    remove_fixture_ini(folder);
    check(setup_view(view, folder, "fixture.dll", &client, parent, &busy, &userInput), "config request view created");
    SwResult result = SWPLUGIN_E_INTERNAL;
    std::string reply = send_config(view, "{\"cmd\":\"config.set\",\"key\":\"fixture.enabled\",\"value\":0}", result);
    check(result == SWPLUGIN_OK && reply.find("\"ok\":true") != std::string::npos && reply.find("\"reloaded\":true") != std::string::npos,
        "config.set with a server saves and reports the reload");
    check(server.request.find("\"cmd\":\"config.reload\"") != std::string::npos && server.request.find("\"plugin\":\"fixture\"") != std::string::npos,
        "server receives config.reload for this plug-in only");
    check(server.request.find("config.set") == std::string::npos, "config.set is not forwarded to the server");
    check(read_text_file(fixture_ini(folder)).find("enabled = 0") != std::string::npos, "the plug-in's INI holds the new value");
    view.shutdown(); client.close(); server.wait(); remove_fixture_ini(folder);
}

// A screen DLL of a newer patch (1.2.4 against the server's 1.2.3) opens the screen. With the same settings table it
// saves; when the patch changed a default (against the rule), the save is refused and the INI is not written.
void test_patch_screen_saves(const std::wstring& folder, HWND parent) {
    {
        FakeIpc server(ReplyMode::echo); check(server.start(), "patch-save IPC server starts");
        if (!server.port) return;
        ipcc::Client client; bool connected = client.connect(server.port, 300); check(connected, "patch-save request connects");
        if (!connected) { server.cancel(); return; }
        bool busy = false, userInput = true;
        plugin_gui::PluginView view;
        remove_fixture_ini(folder);
        check(setup_view(view, folder, "newer_patch.dll", &client, parent, &busy, &userInput), "newer patch view created");
        SwResult result = SWPLUGIN_E_INTERNAL;
        std::string reply = send_config(view, "{\"cmd\":\"config.set\",\"key\":\"fixture.enabled\",\"value\":0}", result);
        check(result == SWPLUGIN_OK && reply.find("\"ok\":true") != std::string::npos, "a newer patch with the same settings table saves");
        check(read_text_file(fixture_ini(folder)).find("enabled = 0") != std::string::npos, "the newer patch's save reaches the INI");
        view.shutdown(); client.close(); server.wait(); remove_fixture_ini(folder);
    }
    {
        FakeIpc server(ReplyMode::echo); check(server.start(), "changed-table IPC server starts");
        if (!server.port) return;
        ipcc::Client client; bool connected = client.connect(server.port, 300); check(connected, "changed-table request connects");
        if (!connected) { server.cancel(); return; }
        bool busy = false, userInput = true;
        plugin_gui::PluginView view;
        remove_fixture_ini(folder);
        check(setup_view(view, folder, "patch_changed_table.dll", &client, parent, &busy, &userInput), "changed-table patch view created");
        SwResult result = SWPLUGIN_E_INTERNAL;
        std::string reply = send_config(view, "{\"cmd\":\"config.set\",\"key\":\"fixture.enabled\",\"value\":0}", result);
        check(result == SWPLUGIN_OK && reply.find("\"error\":\"config_table_mismatch\"") != std::string::npos,
            "a patch whose settings table differs from the server's is refused");
        reply = send_config(view, "{\"cmd\":\"config.set\",\"plugin\":\"fixture\",\"defaults\":true}", result);
        check(result == SWPLUGIN_OK && reply.find("\"error\":\"config_table_mismatch\"") != std::string::npos,
            "its 既定に戻す is refused too");
        check(GetFileAttributesW(fixture_ini(folder).c_str()) == INVALID_FILE_ATTRIBUTES, "the refused saves write no INI");
        check(server.request.empty(), "the refused saves send nothing to the server");
        view.shutdown(); client.close(); server.cancel(); remove_fixture_ini(folder);
    }
}

// Two saves in a row before the next poll (the 確定 button sends each unsent setting): the second save must compare the
// file with the first save's values, not with the snapshot taken before it, or it refuses itself as a hand edit.
void test_config_two_saves(const std::wstring& folder, HWND parent) {
    FakeIpc server(ReplyMode::echo); server.expected = 2;
    check(server.start(), "two-save IPC server starts");
    if (!server.port) return;
    ipcc::Client client; bool connected = client.connect(server.port, 300); check(connected, "two-save request connects");
    if (!connected) { server.cancel(); return; }
    bool busy = false, userInput = true;
    plugin_gui::PluginView view;
    remove_fixture_ini(folder);
    check(setup_view(view, folder, "fixture.dll", &client, parent, &busy, &userInput), "two-save view created");
    SwResult first = SWPLUGIN_E_INTERNAL, second = SWPLUGIN_E_INTERNAL;
    const std::string a = send_config(view, "{\"cmd\":\"config.set\",\"key\":\"fixture.enabled\",\"value\":0}", first);
    const std::string b = send_config(view, "{\"cmd\":\"config.set\",\"key\":\"fixture.level\",\"value\":7}", second);
    check(first == SWPLUGIN_OK && a.find("\"reloaded\":true") != std::string::npos, "first of two saves is saved and re-read");
    check(second == SWPLUGIN_OK && b.find("\"ok\":true") != std::string::npos && b.find("\"reloaded\":true") != std::string::npos,
        "second save before the next poll is not refused as a hand edit");
    const std::string text = read_text_file(fixture_ini(folder));
    check(text.find("enabled = 0") != std::string::npos && text.find("level = 7") != std::string::npos,
        "the INI holds both saved values");
    view.shutdown(); client.close(); server.wait(); remove_fixture_ini(folder);
}

// A failed re-read (here: the server answers after the 200 ms limit) does not undo the saved INI: the reply is
// still ok, with reloaded:false.
void test_config_reload_failure(const std::wstring& folder, HWND parent) {
    FakeIpc server(ReplyMode::delay); check(server.start(), "reload-failure IPC server starts");
    if (!server.port) return;
    ipcc::Client client; bool connected = client.connect(server.port, 300);
    if (!connected) { server.cancel(); return; }
    bool busy = false, userInput = true;
    plugin_gui::PluginView view;
    remove_fixture_ini(folder);
    check(setup_view(view, folder, "fixture.dll", &client, parent, &busy, &userInput), "reload-failure view created");
    view.set_visible(true);
    SwResult result = SWPLUGIN_E_INTERNAL;
    std::string reply = send_config(view, "{\"cmd\":\"config.set\",\"key\":\"fixture.enabled\",\"value\":0}", result);
    check(result == SWPLUGIN_OK && reply.find("\"reloaded\":false") != std::string::npos,
        "failed re-read after a saved INI still reports ok");
    check(read_text_file(fixture_ini(folder)).find("enabled = 0") != std::string::npos, "INI saved even though the re-read failed");
    view.shutdown(); client.close(); server.wait(); remove_fixture_ini(folder);
}

// Without a server (or with the server stopped) the screen saves the same INI itself; the DLL is not needed.
void test_config_offline(const std::wstring& folder, HWND parent) {
    bool busy = false, userInput = true;
    plugin_gui::PluginView view;
    remove_fixture_ini(folder);
    check(setup_view(view, folder, "fixture.dll", nullptr, parent, &busy, &userInput, ""), "offline view created without a server");
    view.set_visible(true);
    SwResult result = SWPLUGIN_E_INTERNAL;
    std::string reply = send_config(view, "{\"cmd\":\"config.set\",\"key\":\"fixture.enabled\",\"value\":0}", result);
    check(result == SWPLUGIN_OK && reply.find("\"ok\":true") != std::string::npos && reply.find("\"reloaded\"") == std::string::npos,
        "offline config.set saves the INI without a server");
    check(read_text_file(fixture_ini(folder)).find("enabled = 0") != std::string::npos, "offline INI holds the new value");
    send_config(view, "{\"cmd\":\"config.set\",\"key\":\"fixture.unknown\",\"value\":0}", result);
    check(result == SWPLUGIN_GUI_E_STALE, "offline config.set rejects an unknown key");
    send_config(view, "{\"cmd\":\"config.set\",\"plugin\":\"other\",\"defaults\":true}", result);
    check(result == SWPLUGIN_GUI_E_STALE, "offline config.reset rejects another plug-in");
    reply = send_config(view, "{\"cmd\":\"config.set\",\"plugin\":\"fixture\",\"defaults\":true}", result);
    check(result == SWPLUGIN_OK && reply.find("\"fixture.enabled\"") != std::string::npos, "offline defaults save this plug-in's settings");
    check(read_text_file(fixture_ini(folder)).find("enabled = 1") != std::string::npos, "offline defaults restore the default value");
    view.shutdown(); remove_fixture_ini(folder);
}

// A hand-written INI keeps its BOM, comments and unknown lines when the screen changes one value offline.
void test_config_ini_shape(const std::wstring& folder, HWND parent) {
    remove_fixture_ini(folder);
    {
        std::ofstream ini(fixture_ini(folder), std::ios::binary);
        ini << "\xEF\xBB\xBF# hand written\r\nenabled = 1\r\nunknown = 5\r\n";
    }
    bool busy = false, userInput = true;
    plugin_gui::PluginView view;
    check(setup_view(view, folder, "fixture.dll", nullptr, parent, &busy, &userInput, ""), "INI shape view created");
    view.set_visible(true);
    SwResult result = SWPLUGIN_E_INTERNAL;
    send_config(view, "{\"cmd\":\"config.set\",\"key\":\"fixture.enabled\",\"value\":0}", result);
    const std::string text = read_text_file(fixture_ini(folder));
    check(result == SWPLUGIN_OK, "INI shape change accepted");
    check(text.compare(0, 3, "\xEF\xBB\xBF") == 0, "INI keeps its BOM");
    check(text.find("# hand written\r\n") != std::string::npos, "INI keeps comments");
    check(text.find("unknown = 5\r\n") != std::string::npos, "INI keeps unknown lines");
    check(text.find("enabled = 0\r\n") != std::string::npos && text.find("enabled = 1") == std::string::npos,
        "INI changes only the edited value, with CRLF");
    view.shutdown(); remove_fixture_ini(folder);
}

// The offline scan reads the settings table and the INI of every DLL in the folder, without a server.
void test_config_scan(const std::wstring& folder) {
    remove_fixture_ini(folder);
    std::vector<plugin_gui::SettingsInfo> found = plugin_gui::scan_settings(folder);
    const plugin_gui::SettingsInfo* fixture = nullptr;
    for (const auto& s : found) if (s.file == "fixture.dll") fixture = &s;
    check(fixture && fixture->reasonCode.empty() && fixture->id == "fixture" && fixture->specs.size() == 2,
        "offline scan reads the fixture's table");
    if (!fixture) return;
    plugin_gui::OfflineView offline = plugin_gui::offline_view(folder, found);
    check(offline.items.find("\"state\":\"offline\"") != std::string::npos, "offline item is marked offline");
    check(offline.config.find("\"fixture.enabled\":1") != std::string::npos, "offline config defaults when the INI is missing");
    { std::ofstream ini(fixture_ini(folder), std::ios::binary); ini << "enabled = 0\r\n"; }
    offline = plugin_gui::offline_view(folder, plugin_gui::scan_settings(folder));
    check(offline.config.find("\"fixture.enabled\":0") != std::string::npos, "offline config reads the INI values");
    remove_fixture_ini(folder);
}

// The poll's flags reach the plug-in screens only while the server answers: stopped (or not answering) clears HOOKED and
// RELAY, and they come back with the server.
void test_link_flags() {
    const std::string up = "{\"ok\":true,\"hooked\":true,\"relay\":true,\"capturing\":false}";
    link_state::Flags f = link_state::from_status(true, up);
    check(f.dllUp && f.hooked && f.relay && link_state::snapshot_flags(f) == (SWPLUGIN_GUI_SNAPSHOT_HOOKED | SWPLUGIN_GUI_SNAPSHOT_RELAY),
        "a running server sets HOOKED and RELAY on the screens");
    f = link_state::from_status(false, up);   // up -> down
    check(!f.dllUp && !f.hooked && !f.relay && !f.capturing && link_state::snapshot_flags(f) == 0,
        "a server that stops answers with no flags: no HOOKED, no RELAY");
    f = link_state::from_status(false, "");
    check(link_state::snapshot_flags(f) == 0, "no status at all: no flags");
    f = link_state::from_status(true, up);   // down -> up
    check(f.dllUp && (link_state::snapshot_flags(f) & SWPLUGIN_GUI_SNAPSHOT_HOOKED) != 0, "the server coming back sets HOOKED again");
    // config.root as poll() decides it: teach once per instance, never again for a folder another GUI taught.
    const std::wstring guiDir = L"D:\\SW\\gui";
    link_state::Root r = link_state::root_state("i1", "C:\\dll", "", guiDir);
    check(r.teach && !r.foreign && !r.unsupported, "root: a new server instance is taught");
    r = link_state::root_state("i1", "D:\\SW\\GUI", "i1", guiDir);
    check(!r.teach && !r.foreign, "root: once confirmed, the same folder (any case) is neither taught again nor foreign");
    r = link_state::root_state("i1", "D:\\other", "i1", guiDir);
    check(!r.teach && r.foreign, "root: another GUI's folder afterwards makes it foreign, not taught again");
    r = link_state::root_state("i2", "D:\\other", "i1", guiDir);
    check(r.teach && !r.foreign, "root: a restarted server (new instance) is taught again");
    r = link_state::root_state("i1", "", "", guiDir);
    check(r.unsupported && !r.teach && !r.foreign, "root: an older DLL without configDir is not taught on every poll");
    f = link_state::from_status(true, "{\"ok\":true,\"hooked\":false,\"relay\":true}");
    check(f.dllUp && !f.hooked && (link_state::snapshot_flags(f) & SWPLUGIN_GUI_SNAPSHOT_HOOKED) == 0,
        "a server that is up but not hooked does not set HOOKED");
}

// The server refuses a plug-in ID that fails its own id rule (swplugin_describe). Without a server the same ID must not
// be offered as configurable, and saving for it must neither create nor touch any INI (not even one beside the folder).
void test_invalid_ids(const std::wstring& folder) {
    const struct { const char* file; const char* id; const wchar_t* ini; } cases[] = {
        {"bad_id_upper.dll", "Upperid", L"Upperid.ini"},
        {"bad_id_path.dll", "..\\x", L"..\\x.ini"}
    };
    for (const auto& c : cases) {
        const std::wstring iniPath = folder + L"\\" + c.ini;
        DeleteFileW(iniPath.c_str());
        plugin_gui::SettingsInfo info = plugin_gui::read_settings(folder, c.file);
        check(info.reasonCode == "invalid_metadata", "a plug-in with an invalid id is refused without a server");
        check(plugin_gui::ini_path(folder, c.id).empty(), "an invalid id has no INI path");
        plugin_gui::ConfigTarget target;
        target.iniPath = plugin_gui::ini_path(folder, c.id);   // empty for an invalid id
        target.plugin = c.id; target.fields = { { "enabled", SWPLUGIN_CFG_BOOL, 1, 0, 1 } }; target.running = { 1 };
        std::string reply = plugin_gui::save_config(target, false, std::string(c.id) + ".enabled", 0);
        bool saved = false; json::get_bool(reply.c_str(), "ok", saved);
        check(!saved, "saving for an invalid id is refused");
        check(GetFileAttributesW(iniPath.c_str()) == INVALID_FILE_ATTRIBUTES, "no INI is written for an invalid id");
        DeleteFileW(iniPath.c_str());
    }
}

// The wait between retries: 1 s after the first failed round, doubling to 30 s; a success starts again at 1 s.
// A reconnect to the same server (a timed-out config.reload closes the client) keeps the wait; a new instance or a
// newly taught folder retries at once.
void test_retry_is_new() {
    std::string seen;
    check(!plugin_gui::retry_is_new(seen, "a", false), "an instance that does not know the folder yet is not retried");
    check(plugin_gui::retry_is_new(seen, "a", true), "first rooted instance retries at once");
    check(!plugin_gui::retry_is_new(seen, "a", true), "a reconnect to the same instance keeps the wait");
    // A failed status clears the root; the same instance is taught again on the next poll: still not new.
    check(!plugin_gui::retry_is_new(seen, "", false), "a failed status is not new");
    check(!plugin_gui::retry_is_new(seen, "a", false), "the same instance before it is taught again is not new");
    check(!plugin_gui::retry_is_new(seen, "a", true), "the same instance taught again keeps the wait");
    check(plugin_gui::retry_is_new(seen, "b", true), "a new server instance retries at once");
    check(!plugin_gui::retry_is_new(seen, "b", true), "the new instance's next poll keeps the wait");
    // The wait itself survives that sequence: one failed round, then the status failure and the re-teach.
    plugin_gui::RetryBackoff backoff; std::string seen2;
    check(plugin_gui::retry_is_new(seen2, "x", true), "x rooted");
    backoff.record(true, true, 1000);   // a failed round at t=1000 (sent, still pending)
    plugin_gui::retry_is_new(seen2, "", false);
    const bool fresh = plugin_gui::retry_is_new(seen2, "x", true);
    check(!fresh && !backoff.due(1500), "after a status failure and a re-teach, the same server still waits");
}
void test_retry_backoff() {
    check(plugin_gui::retry_delay_ms(0) == 0, "no wait before any failed round");
    const uint64_t expectedDelays[] = { 1000, 2000, 4000, 8000, 16000, 30000, 30000, 30000 };
    for (uint32_t i = 0; i < 8; ++i)
        check(plugin_gui::retry_delay_ms(i + 1) == expectedDelays[i], "retry wait doubles from 1 s and stops at 30 s");
    check(plugin_gui::retry_delay_ms(1000) == 30000, "a long run of failures keeps the 30 s cap");
    plugin_gui::RetryBackoff backoff;
    check(backoff.due(0), "a fresh backoff is due at once");
    backoff.record(true, true, 10000);
    check(backoff.failures == 1 && !backoff.due(10999) && backoff.due(11000), "after one failed round the next waits 1 s");
    backoff.record(true, true, 11000);
    check(backoff.failures == 2 && !backoff.due(12999) && backoff.due(13000), "after two failed rounds the next waits 2 s");
    backoff.record(false, true, 13000);
    check(backoff.failures == 2 && backoff.nextAt == 13000, "a round that sent nothing leaves the wait as it was");
    backoff.record(true, false, 13000);
    check(backoff.failures == 0 && backoff.due(0), "a round that confirms everything starts again from 1 s");
}

// A save whose config.reload failed stays unconfirmed (the PendingStore). While connected the next rounds re-send it, but
// only when the server's folder is confirmed and no other request is in flight, only after the wait, and at once on a new
// connection. The round that gets the reload confirmed empties the store. The fake server fails the first 3 reloads on one
// connection (4 requests in all).
void test_retry_while_connected(const std::wstring& folder, HWND parent) {
    FakeIpc server(ReplyMode::fail_reloads); server.failReloads = 3; server.expected = 4;
    check(server.start(), "retry IPC server starts");
    if (!server.port) return;
    ipcc::Client client; bool connected = client.connect(server.port, 300); check(connected, "retry client connects");
    if (!connected) { server.cancel(); return; }
    bool busy = false, userInput = true;
    plugin_gui::PluginView view;
    plugin_gui::PendingStore store;
    plugin_gui::RetryBackoff backoff;
    remove_fixture_ini(folder);
    check(setup_view(view, folder, "fixture.dll", &client, parent, &busy, &userInput), "retry view created");
    view.set_pending_store(&store);
    view.set_visible(true);
    SwResult result = SWPLUGIN_E_INTERNAL;
    std::string reply = send_config(view, "{\"cmd\":\"config.set\",\"key\":\"fixture.enabled\",\"value\":0}", result);
    check(result == SWPLUGIN_OK && reply.find("\"reloaded\":false") != std::string::npos, "failed reload still saves the INI");
    check(store.count("fixture") == 1 && server.reloadCount == 1, "the failed reload leaves the save unconfirmed");
    check(plugin_gui::retry_connected(store, client, "instance-123", folder, &busy, false, false, backoff, 0) == 0 &&
          server.reloadCount == 1, "no retry while the server's folder is not confirmed");
    busy = true;
    check(plugin_gui::retry_connected(store, client, "instance-123", folder, &busy, true, false, backoff, 0) == 0 &&
          server.reloadCount == 1, "no retry while another request is in flight");
    busy = false;
    check(plugin_gui::retry_connected(store, client, "instance-123", folder, &busy, true, false, backoff, 0) == 1 &&
          server.reloadCount == 2 && store.count("fixture") == 1, "the first round re-sends the save (fails again)");
    check(plugin_gui::retry_connected(store, client, "instance-123", folder, &busy, true, false, backoff, 999) == 0 &&
          server.reloadCount == 2, "no round before the 1 s wait is over");
    check(plugin_gui::retry_connected(store, client, "instance-123", folder, &busy, true, true, backoff, 999) == 1 &&
          server.reloadCount == 3, "a new connection retries at once, even inside the wait (fails again)");
    check(plugin_gui::retry_connected(store, client, "instance-123", folder, &busy, true, false, backoff, 1998) == 0 &&
          server.reloadCount == 3, "the wait after that round is 1 s again, not less");
    check(plugin_gui::retry_connected(store, client, "instance-123", folder, &busy, true, false, backoff, 1999) == 1 &&
          server.reloadCount == 4, "the round after the wait is sent");
    check(store.empty() && backoff.failures == 0, "a confirmed reload empties the store and starts the wait again");
    check(plugin_gui::retry_connected(store, client, "instance-123", folder, &busy, true, false, backoff, 5000) == 0 &&
          server.reloadCount == 4, "nothing pending: nothing is sent");
    check(server.request.find("\"plugin\":\"fixture\"") != std::string::npos, "the retried request names this plug-in");
    view.shutdown(); client.close(); server.wait(); remove_fixture_ini(folder);
}

void test_lifecycle(const std::wstring& folder, HWND parent, const std::string& tracePath, DWORD threadId) {
    bool busy = false, userInput = true;
    plugin_gui::PluginView view;
    check(setup_view(view, folder, "fixture.dll", nullptr, parent, &busy, &userInput), "valid GUI fixture loads and creates");
    if (!view.is_created()) return;
    std::string status = item("fixture.dll"); SwPluginGuiSnapshot snap = snapshot(status);
    check(!view.update(snap, "different-instance"), "snapshot from another connection instance rejected");
    check(view.update(snap, "instance-123"), "matching connection snapshot updated");
    {   // the host places the child: after a resize it fills the new plug-in area (window / DPI change)
        SwPluginGuiLayout bigger{}; bigger.size = sizeof bigger; bigger.dpi = 144; bigger.width_px = 640; bigger.height_px = 480;
        view.resize(bigger);
        RECT rc{}; GetClientRect(view.child(), &rc);
        check(rc.right - rc.left == 640 && rc.bottom - rc.top == 480, "resize moves the screen's child window to the new area size");
    }
    view.set_visible(false); view.set_connected(false); view.shutdown();
    std::ifstream stream(tracePath, std::ios::binary); std::string line; std::vector<std::string> events;
    bool serverEntryCalled = false, sameThread = true;
    while (std::getline(stream, line)) {
        if (line.find("server.") != std::string::npos) serverEntryCalled = true;
        size_t split = line.find('|'); if (split != std::string::npos) {
            unsigned long callbackThread = strtoul(line.c_str() + split + 1, nullptr, 10);
            if (callbackThread != threadId) sameThread = false;
            events.push_back(line.substr(0, split));
        }
    }
    const std::vector<std::string> expected = {"create", "layout", "connected:1", "update", "visible:1", "update", "layout", "visible:0", "connected:0", "destroy"};
    check(events.size() >= expected.size() && std::equal(expected.begin(), expected.end(), events.begin()),
        "create/layout/connect/update/visible/disconnect/destroy order");
    check(sameThread, "all GUI callbacks stay on the host UI thread");
    check(!serverEntryCalled, "server-side entry points were never called");
    check(GetFileAttributesW((folder + L"\\fixture.dll").c_str()) != INVALID_FILE_ATTRIBUTES, "source DLL remains available after unload");
}
}

// ---- host.confirm: the question a screen asks for 既定に戻す ----
// The dialog is replaced by fake_ask, so no window is shown. It checks that the GUI's poll is refused while it is open,
// and that the screen's own IPC is refused too (the nested loop could reach it).
plugin_gui::PollGate* g_askGate = nullptr;
plugin_gui::PluginView* g_askView = nullptr;
bool g_askAnswer = false, g_pollHeldInside = false, g_closeInside = false, g_closeHeld = false;
int g_askCalls = 0;
SwResult g_ipcInside = SWPLUGIN_OK;
std::wstring g_question;
bool fake_ask(HWND, const std::wstring& message) {
    ++g_askCalls; g_question = message;
    g_pollHeldInside = !g_askGate->allow();
    if (g_closeInside) g_closeHeld = g_askGate->hold_close();   // as gui.cpp's WM_CLOSE does
    static char reply[SWPLUGIN_GUI_MAX_REPLY_BYTES];
    static const std::string probe = "{\"cmd\":\"fixture.ping\"}";
    uint32_t replyBytes = 0;
    SwText request{ sizeof(SwText), (uint32_t)probe.size(), probe.c_str() };
    g_ipcInside = g_askView->host.call_ipc(g_askView->host.gui_context, &request, reply, sizeof reply, &replyBytes);
    return g_askAnswer;
}
void test_confirm(const std::wstring& folder, HWND parent) {
    FakeIpc server(ReplyMode::echo);
    check(server.start(), "fake IPC server starts for the question test");
    if (!server.port) return;
    ipcc::Client client; bool connected = client.connect(server.port, 300);
    check(connected, "GUI host connects for the question test");
    if (!connected) { server.cancel(); return; }
    bool busy = false, userInput = true;
    plugin_gui::PluginView view;
    check(setup_view(view, folder, "fixture.dll", &client, parent, &busy, &userInput), "fixture view created for the question test");
    plugin_gui::PollGate gate;
    bool refreshFlag = false;
    view.gate = &gate; view.askUser = fake_ask; g_askGate = &gate; g_askView = &view;
    view.topWindow = parent; view.refreshPending = &refreshFlag; view.refreshMessage = WM_APP + 73;
    const std::string question = u8"すべての設定を既定の値に戻します。よろしいですか？";
    SwText text{ sizeof(SwText), (uint32_t)question.size(), question.c_str() };
    uint32_t accepted = 7;
    auto ask = [&](const SwText* t) { return view.host.confirm(view.host.gui_context, t, &accepted); };
    check(view.host.confirm != nullptr && view.host.size == sizeof(SwPluginGuiHost), "the host offers the question at its full size");

    // はい: the answer comes back; the poll was refused while the question was open; one refresh is posted afterwards.
    g_askCalls = 0; g_askAnswer = true; g_pollHeldInside = false;
    check(ask(&text) == SWPLUGIN_OK && accepted == 1 && g_askCalls == 1, "はい returns 1");
    check(g_question == L"すべての設定を既定の値に戻します。よろしいですか？", "the question text reaches the dialog");
    check(g_pollHeldInside, "the GUI's poll is refused while the question is open");
    check(g_ipcInside == SWPLUGIN_GUI_E_BUSY && server.requestCount == 0, "the screen's own IPC is refused while the question is open");
    check(!gate.confirming && !gate.deferred && gate.allow(), "the gate is open again after the question");
    MSG posted{};
    check(refreshFlag && PeekMessageW(&posted, parent, WM_APP + 73, WM_APP + 73, PM_REMOVE) && !PeekMessageW(&posted, parent, WM_APP + 73, WM_APP + 73, PM_REMOVE),
        "exactly one refresh is posted after the question closes");
    refreshFlag = false;

    // A WM_CLOSE while the question is open is held, then posted once after it closes (not run inside it).
    check(!gate.hold_close(), "no question open: the close is not held");
    g_closeInside = true; g_closeHeld = false; g_askAnswer = false;
    check(ask(&text) == SWPLUGIN_OK && accepted == 0, "a question with a close request inside");
    g_closeInside = false;
    check(g_closeHeld && !gate.closeRequested, "the close was held while the question was open, and handed on after");
    check(PeekMessageW(&posted, parent, WM_CLOSE, WM_CLOSE, PM_REMOVE) && !PeekMessageW(&posted, parent, WM_CLOSE, WM_CLOSE, PM_REMOVE),
        "exactly one WM_CLOSE is posted after the question closes");
    while (PeekMessageW(&posted, parent, WM_APP + 73, WM_APP + 73, PM_REMOVE)) {}
    refreshFlag = false;

    // いいえ: the answer is 0 and nothing else changes.
    g_askCalls = 0; g_askAnswer = false; accepted = 7;
    check(ask(&text) == SWPLUGIN_OK && accepted == 0 && g_askCalls == 1, "いいえ returns 0");

    // No question without the player's own input, from a hidden screen, without a gate, or while one is open.
    g_askCalls = 0; userInput = false; accepted = 7;
    check(ask(&text) == SWPLUGIN_GUI_E_DISCONNECTED && accepted == 0 && g_askCalls == 0, "no question outside the player's input");
    userInput = true;
    view.set_visible(false);
    check(ask(&text) == SWPLUGIN_GUI_E_DISCONNECTED && g_askCalls == 0, "no question from a hidden screen");
    view.set_visible(true);
    view.gate = nullptr;
    check(ask(&text) == SWPLUGIN_GUI_E_DISCONNECTED && g_askCalls == 0, "no question without the GUI's poll gate");
    view.gate = &gate;
    gate.confirming = true;
    check(ask(&text) == SWPLUGIN_GUI_E_BUSY && g_askCalls == 0, "a second question while one is open is refused");
    gate.confirming = false;
    SwText empty{ sizeof(SwText), 0, question.c_str() };
    check(ask(&empty) == SWPLUGIN_E_INVALID && g_askCalls == 0, "an empty question is refused");

    // The send after はい still goes through the input gate: the request reaches the server.
    g_askAnswer = true;
    check(ask(&text) == SWPLUGIN_OK && accepted == 1, "はい again");
    std::string request = "{\"cmd\":\"fixture.ping\"}";
    char reply[SWPLUGIN_GUI_MAX_REPLY_BYTES]{}; uint32_t replyBytes = 0;
    SwText req{ sizeof(SwText), (uint32_t)request.size(), request.data() };
    check(view.host.call_ipc(view.host.gui_context, &req, reply, sizeof reply, &replyBytes) == SWPLUGIN_OK && replyBytes != 0,
        "the send after はい is accepted by the input gate");
    check(server.requestCount == 1, "the send after はい reaches the server once");
    while (PeekMessageW(&posted, parent, WM_APP + 73, WM_APP + 73, PM_REMOVE)) {}
    view.shutdown(); client.close(); server.wait();
}

int main(int argc, char** argv) {
    if (argc != 3) { std::cout << "usage: test_plugin_gui_host <plugin-folder> <trace-file>\nRESULT: FAIL\n"; return 2; }
    WSADATA wsa{}; WSAStartup(MAKEWORD(2, 2), &wsa);
    std::wstring folder = plugin_gui::from_utf8(argv[1]); std::string tracePath = argv[2];
    SetEnvironmentVariableA("PLUGIN_GUI_TRACE", tracePath.c_str());
    HWND parent = CreateWindowExW(0, L"STATIC", L"test host", WS_OVERLAPPED, 0, 0, 600, 500, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    check(parent != nullptr, "hidden Win32 parent created");
    test_fallbacks(folder);
    { std::ofstream clear(tracePath, std::ios::trunc); }
    test_lifecycle(folder, parent, tracePath, GetCurrentThreadId());
    test_request(ReplyMode::echo, folder, parent, "response check");
    test_confirm(folder, parent);
    test_config_request(folder, parent);
    test_patch_screen_saves(folder, parent);
    test_config_reload_failure(folder, parent);
    test_config_two_saves(folder, parent);
    test_config_offline(folder, parent);
    test_config_ini_shape(folder, parent);
    test_config_scan(folder);
    test_invalid_ids(folder);
    test_link_flags();
    test_retry_is_new();
    test_retry_backoff();
    test_retry_while_connected(folder, parent);
    test_request(ReplyMode::wrong_id, folder, parent, "wrong response id disconnects");
    test_request(ReplyMode::delay, folder, parent, "200 ms timeout disconnects");
    if (parent) DestroyWindow(parent);
    WSACleanup();
    if (failures) std::cout << "RESULT: FAIL (" << failures << " checks)\n";
    else std::cout << "RESULT: ok\n";
    return failures ? 1 : 0;
}
