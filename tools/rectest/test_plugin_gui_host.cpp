#include "../../src/gui/plugin_gui_host.h"
#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iostream>
#include <thread>

namespace {
enum class ReplyMode { echo, wrong_id, delay };
struct FakeIpc {
    SOCKET listener = INVALID_SOCKET;
    SOCKET accepted = INVALID_SOCKET;
    std::thread thread;
    std::atomic<int> requestCount{ 0 };
    uint16_t port = 0;
    ReplyMode mode;
    std::string request;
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
        while (request.find('\n') == std::string::npos) {
            int n = recv(accepted, buffer, sizeof buffer, 0); if (n <= 0) break;
            request.append(buffer, (size_t)n);
            if (request.size() > 65536) break;
        }
        if (request.find('\n') != std::string::npos) {
            request.resize(request.find('\n')); ++requestCount;
            std::string requestId; json::get_str(request.c_str(), "id", requestId);
            std::string instance; json::get_str(request.c_str(), "expectedInstance", instance);
            if (mode == ReplyMode::delay) Sleep(350);
            std::string response = std::string("{\"ok\":true,\"id\":\"") +
                (mode == ReplyMode::wrong_id ? "different" : requestId) + "\",\"instance\":\"" + instance + "\"}\n";
            const char* p = response.data(); size_t left = response.size();
            while (left) { int n = send(accepted, p, (int)left, 0); if (n <= 0) break; p += n; left -= (size_t)n; }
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
const std::string configJson = "{\"config\":{\"fixture.enabled\":1},\"fields\":[{\"plugin\":\"fixture\",\"name\":\"fixture.enabled\",\"gui\":true}]}";
SwPluginGuiSnapshot snapshot(const std::string& status) {
    SwPluginGuiSnapshot value{}; value.size = sizeof value;
    value.plugin_status_json = SwText{ sizeof(SwText), (uint32_t)status.size(), status.data() };
    value.plugin_config_json = SwText{ sizeof(SwText), (uint32_t)configJson.size(), configJson.data() };
    return value;
}
bool setup_view(plugin_gui::PluginView& view, const std::wstring& folder, const char* filename,
                ipcc::Client* client, HWND parent, bool* busy, bool* input) {
    view.configure(client, parent, busy, input, nullptr, 0);
    if (view.load(folder, item(filename)) != plugin_gui::LoadState::ready) return false;
    std::string status = item(filename); SwPluginGuiSnapshot snap = snapshot(status);
    view.set_snapshot(status, configJson, "instance-123");
    SwPluginGuiLayout layout{}; layout.size = sizeof layout; layout.dpi = 96; layout.width_px = 500; layout.height_px = 400;
    if (!view.create_view(parent, layout, snap)) return false;
    return true;
}
void test_fallbacks(const std::wstring& folder) {
    const struct { const char* file; plugin_gui::LoadState state; const char* name; } cases[] = {
        {"mismatch_id.dll", plugin_gui::LoadState::failed, "id mismatch falls back"},
        {"mismatch_version.dll", plugin_gui::LoadState::failed, "product version mismatch falls back"},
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

void test_config_request(const std::wstring& folder, HWND parent) {
    FakeIpc server(ReplyMode::echo); check(server.start(), "config fake IPC server starts");
    if (!server.port) return;
    ipcc::Client client; bool connected = client.connect(server.port, 300); check(connected, "config request connects");
    if (!connected) { server.cancel(); return; }
    bool busy = false, userInput = true;
    plugin_gui::PluginView view;
    check(setup_view(view, folder, "fixture.dll", &client, parent, &busy, &userInput), "config request view created");
    std::string request = "{\"cmd\":\"config.set\",\"key\":\"fixture.enabled\",\"value\":0}";
    std::vector<char> reply(SWPLUGIN_GUI_MAX_REPLY_BYTES); uint32_t replyBytes = 0;
    SwText text{ sizeof(SwText), (uint32_t)request.size(), request.data() };
    SwResult result = view.host.call_ipc(view.host.gui_context, &text, reply.data(), (uint32_t)reply.size(), &replyBytes);
    check(result == SWPLUGIN_OK && server.request.find("\"key\":\"fixture.enabled\"") != std::string::npos,
        "owned GUI setting is scoped and accepted");
    view.shutdown(); client.close(); server.wait();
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
    test_config_request(folder, parent);
    test_request(ReplyMode::wrong_id, folder, parent, "wrong response id disconnects");
    test_request(ReplyMode::delay, folder, parent, "200 ms timeout disconnects");
    if (parent) DestroyWindow(parent);
    WSACleanup();
    if (failures) std::cout << "RESULT: FAIL (" << failures << " checks)\n";
    else std::cout << "RESULT: ok\n";
    return failures ? 1 : 0;
}
