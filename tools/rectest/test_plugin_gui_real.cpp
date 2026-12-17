// The settings screen against the real swhook.dll, with the settings folder the GUI teaches it (config.root).
// The DLL starts from its own folder (the one holding swhook.dll) and reads plugins\cfgscreen.ini there. The GUI's folder
// (argv[3]) holds its own swhook.ini and plugins\. After the GUI teaches that folder, the DLL reads and writes there.
// Checks: (a) after the teaching the DLL uses the GUI's folder; (b) screen changes land in the GUI's INI and the DLL
// applies them; (c) the DLL's own folder is never written; (d) teaching the same folder again re-reads only the plug-in INI files;
// invalid folders are refused and keep the current one; config.save keeps the GUI's startup-only lines; a DLL-side
// config.set and a screen change write byte-identical INI files; an unconfirmed save is re-read once on reconnect; a
// server whose folder is unknown refuses the save; without a server the screen saves in the GUI's folder.
#include "../../src/gui/plugin_gui_host.h"
#include "../../src/gui/link_state.h"
#include <commctrl.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

namespace {
int failures = 0;
void check(bool pass, const char* label) {
    std::printf("CHECK %s %s\n", pass ? "ok" : "FAIL", label); if (!pass) ++failures;
}
bool reply_ok(const std::string& r) { bool v = false; json::get_bool(r.c_str(), "ok", v); return v; }
bool has(const std::string& r, const char* text) { return r.find(text) != std::string::npos; }
bool exists(const std::wstring& path) { return GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES; }
std::string read_bytes(const std::wstring& path) {
    std::ifstream f(path.c_str(), std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
}
void write_bytes(const std::wstring& path, const std::string& bytes) {
    std::ofstream f(path.c_str(), std::ios::binary | std::ios::trunc); f.write(bytes.data(), (std::streamsize)bytes.size());
}
// The server's "plugins" item of one plug-in, as its own JSON text (the same item the GUI shows).
std::string status_item(const std::string& status, const char* id) {
    std::string found;
    json::for_each_elem(json::find_value(status.c_str(), "plugins"), [&](const char* p) {
        size_t n = 0; if (!json::value_span(p, strlen(p), n)) return;
        std::string item(p, n), itemId; json::get_str(item.c_str(), "id", itemId);
        if (itemId == id && found.empty()) found = item;
    });
    return found;
}
double dll_value(ipcc::Client& client, const char* key) {
    std::string r = client.cmd("config.get");
    const char* cfg = json::find_value(r.c_str(), "config");
    double v = -1; if (cfg) json::get_num(cfg, key, v);
    return v;
}
// The settings folder the DLL reports in its status ("configDir").
std::wstring config_dir(ipcc::Client& client) {
    std::string status = client.cmd("status"), dir;
    json::get_str(status.c_str(), "configDir", dir);
    return plugin_gui::from_utf8(dir);
}
// config.root as the GUI would send it, with the raw reply.
std::string config_root(ipcc::Client& client, const std::wstring& dir) {
    std::string escaped; json::escape_into(escaped, plugin_gui::to_utf8(dir).c_str());
    return client.call_for("{\"cmd\":\"config.root\",\"dir\":\"" + escaped + "\"}", 1000, SWPLUGIN_GUI_MAX_REPLY_BYTES);
}
bool start_server(const std::wstring& dll, int port, ipcc::Client& client) {
    if (!LoadLibraryW(dll.c_str())) return false;
    for (int i = 0; i < 150; ++i) {
        if (client.connect(port, 300) && reply_ok(client.cmd("ping"))) return true;
        Sleep(100);
    }
    return false;
}
// The screen's snapshot: the server's item and its settings as the GUI holds them now (the GUI refreshes on every poll).
SwPluginGuiSnapshot snapshot_of(const std::string& item, const std::string& config, const std::string& status) {
    SwPluginGuiSnapshot s{}; s.size = sizeof s;
    s.flags = link_state::snapshot_flags(link_state::from_status(true, status));
    s.plugin_status_json = SwText{ sizeof(SwText), (uint32_t)item.size(), item.data() };
    s.plugin_config_json = SwText{ sizeof(SwText), (uint32_t)config.size(), config.data() };
    return s;
}
// One change made on the screen (PluginView::do_call through the host), as the screen sends it.
SwResult change(plugin_gui::PluginView& view, const char* key, int value, std::string& reply) {
    std::string request = std::string("{\"cmd\":\"config.set\",\"key\":\"") + key + "\",\"value\":" + std::to_string(value) + "}";
    std::vector<char> buffer(SWPLUGIN_GUI_MAX_REPLY_BYTES); uint32_t n = 0;
    SwText text{ sizeof(SwText), (uint32_t)request.size(), request.data() };
    SwResult rc = view.host.call_ipc(view.host.gui_context, &text, buffer.data(), (uint32_t)buffer.size(), &n);
    reply.assign(buffer.data(), rc == SWPLUGIN_OK ? n : 0);
    return rc;
}
// Gives the screen the server's current item and settings (what the GUI's poll does before every change).
void refresh(plugin_gui::PluginView& view, ipcc::Client& client, const std::wstring& folder) {
    std::string status = client.cmd("status"), instance;
    json::get_str(status.c_str(), "instance", instance);
    view.set_snapshot(status_item(status, "cfgscreen"), client.cmd("config.get"), instance, folder);
}
}

int main(int argc, char** argv) {
    if (argc != 4) { std::printf("usage: test_plugin_gui_real <swhook.dll> <port> <GUI folder>\nRESULT: FAIL\n"); return 2; }
    const std::wstring dll = plugin_gui::from_utf8(argv[1]);
    const int port = std::atoi(argv[2]);
    const std::wstring dllFull = plugin_gui::full_path(dll);
    const std::wstring serverDir = dllFull.substr(0, dllFull.find_last_of(L'\\'));     // the DLL's own folder
    const std::wstring gui = plugin_gui::full_path(plugin_gui::from_utf8(argv[3]));    // the GUI's folder
    const std::wstring guiPlugins = gui + L"\\plugins";
    const std::wstring serverIni = serverDir + L"\\plugins\\cfgscreen.ini", guiIni = guiPlugins + L"\\cfgscreen.ini";
    const std::wstring serverSwhook = serverDir + L"\\swhook.ini", guiSwhook = gui + L"\\swhook.ini";
    // The DLL's own copy of cfgscreen.ini, and the GUI's copy: different values, so the teaching is visible.
    const std::string serverOriginal = "# the DLL's own copy\r\nkeyA = 0\r\nkeyB = 1\r\n";
    // The GUI's copy, the file the server reads once it is taught: a BOM, mixed line endings, comments, an unknown key,
    // and no final newline.
    const std::string original = "\xEF\xBB\xBF# hand written\r\nkeyA = 1\nunknown_key = 5\r\nkeyE=1 ; comment\r\nkeyB = 1";
    write_bytes(serverIni, serverOriginal);
    write_bytes(guiIni, original);
    // The GUI's swhook.ini: a startup-only key (ipcPort) that differs from the DLL's own file, and a body value (budgetWindow).
    write_bytes(guiSwhook, "ipcPort = 28499\r\nbudgetWindow = 7\r\n");

    ipcc::Client client;
    if (!start_server(dll, port, client)) { check(false, "the real swhook.dll starts and answers ping"); std::printf("RESULT: FAIL\n"); return 1; }
    const std::string status = client.cmd("status");
    std::string instance; json::get_str(status.c_str(), "instance", instance);
    const std::string item = status_item(status, "cfgscreen");
    check(!item.empty() && !instance.empty(), "the server reports cfgscreen in its plug-in list");
    check(_wcsicmp(config_dir(client).c_str(), serverDir.c_str()) == 0, "before any teaching the DLL reads from its own folder");
    check(dll_value(client, "cfgscreen.keyA") == 0, "before any teaching the DLL holds its own folder's value");
    const std::string serverIniBefore = read_bytes(serverIni), serverSwhookBefore = read_bytes(serverSwhook);

    // Invalid folders are refused and the current folder stays.
    const std::wstring invalid[] = { L"gui", gui + L"\\missing", gui + L"\\swhook.ini" };
    for (const std::wstring& dir : invalid) {
        std::string reply = config_root(client, dir);
        check(!reply_ok(reply) && has(reply, "config_root_invalid") && _wcsicmp(config_dir(client).c_str(), serverDir.c_str()) == 0,
            "an invalid settings folder is refused and the DLL keeps its own folder");
    }

    // The GUI teaches its folder: the server confirms it and the instance it reports.
    bool busy = false, input = true;
    check(plugin_gui::teach_config_root(client, gui, instance, &busy), "the GUI teaches its folder and the server confirms it");
    check(_wcsicmp(config_dir(client).c_str(), gui.c_str()) == 0, "(a) the server reports the GUI's folder as its settings folder");
    check(dll_value(client, "cfgscreen.keyA") == 1, "(a) after the teaching the DLL reads the GUI's plugins\\cfgscreen.ini");
    check(dll_value(client, "budgetWindow") == 7, "(a) after the teaching the DLL reads the GUI's swhook.ini body values");
    check(dll_value(client, "ipcPort") != 28499, "(a) the startup-only key of the GUI's swhook.ini applies at the next start, not now");
    std::string refused = config_root(client, gui + L"\\missing");
    check(!reply_ok(refused) && _wcsicmp(config_dir(client).c_str(), gui.c_str()) == 0,
        "an invalid folder after the teaching is refused and the GUI's folder stays");

    // The screen (PluginView::do_call through the host) works on the GUI's folder.
    plugin_gui::PendingStore pending;
    HWND parent = nullptr;
    {
        INITCOMMONCONTROLSEX icc{ sizeof icc, ICC_WIN95_CLASSES | ICC_TAB_CLASSES }; InitCommonControlsEx(&icc);
        parent = CreateWindowExW(0, L"STATIC", L"test host", WS_OVERLAPPED, 0, 0, 600, 500, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    }
    plugin_gui::PluginView view;
    view.configure(&client, parent, &busy, &input, nullptr, 0);
    view.set_pending_store(&pending);
    check(view.load(guiPlugins, item) == plugin_gui::LoadState::ready, "the screen loads cfgscreen.dll from the GUI's folder");
    const std::string config = client.cmd("config.get");
    SwPluginGuiLayout layout{}; layout.size = sizeof layout; layout.dpi = 96; layout.width_px = 500; layout.height_px = 400;
    SwPluginGuiSnapshot snap = snapshot_of(item, config, status);
    view.set_snapshot(item, config, instance, guiPlugins);
    check(view.create_view(parent, layout, snap), "the screen is created");
    view.set_visible(true);

    // (b) A change with the server: saved in the GUI's folder, re-read at once; the DLL's own folder is not written.
    std::string reply; SwResult rc = change(view, "cfgscreen.keyC", 1, reply);
    check(rc == SWPLUGIN_OK && reply_ok(reply) && has(reply, "\"reloaded\":true"), "(b) a change with the server is saved and re-read");
    check(read_bytes(guiIni).find("keyC = 1") != std::string::npos, "(b) the change lands in the GUI's plugins\\cfgscreen.ini");
    check(dll_value(client, "cfgscreen.keyC") == 1, "(b) the DLL applies the change");
    check(read_bytes(serverIni) == serverIniBefore, "(c) the DLL's own folder's cfgscreen.ini is not written");

    // config.save writes the GUI's folder and keeps the startup-only line of its swhook.ini.
    const std::string saved = client.cmd("config.save");
    const std::string guiSwhookText = read_bytes(guiSwhook);
    check(reply_ok(saved) && guiSwhookText.find("ipcPort = 28499") != std::string::npos,
        "config.save keeps the startup-only line of the GUI's swhook.ini");
    check(guiSwhookText.find("budgetWindow = 7") != std::string::npos, "config.save writes the body values into the GUI's swhook.ini");
    check(read_bytes(serverSwhook) == serverSwhookBefore, "config.save does not write the DLL's own swhook.ini");

    // The same change by the DLL (config.set) and by the screen writes the same bytes.
    write_bytes(guiIni, original);
    plugin_gui::reload_plugin(client, "cfgscreen", nullptr);
    std::string dllReply = client.call_for("{\"cmd\":\"config.set\",\"key\":\"cfgscreen.keyB\",\"value\":0}", 1000, SWPLUGIN_GUI_MAX_REPLY_BYTES);
    const std::string byDll = read_bytes(guiIni);
    check(reply_ok(dllReply) && !byDll.empty(), "the DLL applies config.set to the GUI's INI");
    write_bytes(guiIni, original);
    plugin_gui::reload_plugin(client, "cfgscreen", nullptr);
    refresh(view, client, guiPlugins);
    rc = change(view, "cfgscreen.keyB", 0, reply);
    check(rc == SWPLUGIN_OK && reply_ok(reply), "the screen applies the same change");
    check(read_bytes(guiIni) == byDll, "the DLL and the screen write byte-identical INI files");
    write_bytes(guiIni, original);
    plugin_gui::reload_plugin(client, "cfgscreen", nullptr);
    check(dll_value(client, "cfgscreen.keyB") == 1, "after the re-read the DLL holds the original value again");

    // A save the server has not confirmed (no connection at that moment) is shown as saved, and the next change works.
    refresh(view, client, guiPlugins);
    ipcc::Client dead;   // not connected: the save cannot be confirmed now
    view.configure(&dead, parent, &busy, &input, nullptr, 0);
    rc = change(view, "cfgscreen.keyD", 1, reply);
    check(rc == SWPLUGIN_OK && reply_ok(reply) && has(reply, "\"reloaded\":false"), "an unconfirmed save is reported as not yet re-read");
    check(read_bytes(guiIni).find("keyD = 1") != std::string::npos, "the unconfirmed save is in the GUI's INI");
    check(dll_value(client, "cfgscreen.keyD") == 0, "the DLL has not applied it yet");
    check(pending.count("cfgscreen") == 1 && pending["cfgscreen"].iniPath == guiIni, "the unconfirmed save is remembered for the GUI's INI");
    view.configure(&client, parent, &busy, &input, nullptr, 0);
    refresh(view, client, guiPlugins);
    rc = change(view, "cfgscreen.keyB", 1, reply);
    check(rc == SWPLUGIN_OK && reply_ok(reply) && has(reply, "\"reloaded\":true") && !has(reply, "config_stale"),
        "the next change is not refused as a hand edit");
    check(dll_value(client, "cfgscreen.keyD") == 1 && pending.empty(), "that change re-reads the earlier save too; nothing stays pending");

    // Connected again: the unconfirmed save is re-read exactly once.
    refresh(view, client, guiPlugins);
    view.configure(&dead, parent, &busy, &input, nullptr, 0);
    rc = change(view, "cfgscreen.keyE", 0, reply);
    check(has(reply, "\"reloaded\":false") && pending.count("cfgscreen") == 1, "a save without a connection stays pending");
    check(dll_value(client, "cfgscreen.keyE") == 1, "the DLL still has the old value before the re-read");
    int sent = plugin_gui::retry_pending(pending, client, instance, guiPlugins, &busy);
    check(sent == 1 && pending.empty(), "the reconnect re-reads that plug-in once and clears the pending save");
    check(dll_value(client, "cfgscreen.keyE") == 0, "after the re-read the DLL holds the saved value");
    check(plugin_gui::retry_pending(pending, client, instance, guiPlugins, &busy) == 0, "nothing is re-read again");

    // A pending save for another INI (the DLL's own folder) is kept and not re-read from the GUI's folder.
    refresh(view, client, guiPlugins);
    view.configure(&dead, parent, &busy, &input, nullptr, 0);
    rc = change(view, "cfgscreen.keyB", 0, reply);
    if (pending.count("cfgscreen")) pending["cfgscreen"].iniPath = serverIni;
    view.configure(&client, parent, &busy, &input, nullptr, 0);
    sent = plugin_gui::retry_pending(pending, client, instance, guiPlugins, &busy);
    check(sent == 0 && pending.count("cfgscreen") == 1, "a pending save for another folder's INI is kept, not re-read");
    pending.clear();
    // The unconfirmed write above was not re-read: the DLL's values follow the file again before the next checks.
    plugin_gui::reload_plugin(client, "cfgscreen", nullptr);

    // A server whose folder is not taught refuses the save and leaves the INI alone.
    const std::string before = read_bytes(guiIni);
    view.set_snapshot(item, client.cmd("config.get"), instance, std::wstring());
    rc = change(view, "cfgscreen.keyC", 0, reply);
    check(rc == SWPLUGIN_OK && has(reply, "config_folder_unknown") && read_bytes(guiIni) == before,
        "a server whose folder is not taught refuses the save");

    // Without a server the screen saves in the GUI's folder, not re-read.
    view.set_snapshot(item, client.cmd("config.get"), std::string(), std::wstring());   // fresh values: the file changed since
    rc = change(view, "cfgscreen.keyC", 0, reply);
    check(rc == SWPLUGIN_OK && reply_ok(reply) && !has(reply, "\"reloaded\"") && has(reply, "\"saved\":true"),
        "without a server the save is not re-read");
    check(read_bytes(guiIni).find("keyC = 0") != std::string::npos, "without a server the change goes to the GUI's folder");
    pending.clear();

    // (d) The GUI reconnects or is opened again: it teaches the same folder again, and the DLL re-reads nothing, so a
    // body value applied but not saved (config.set without config.save) stays.
    std::string applied = client.cmd("config.set", "\"key\":\"budgetWindow\",\"value\":9");
    check(reply_ok(applied) && dll_value(client, "budgetWindow") == 9, "(d) a body value is applied without saving");
    // A save the closed GUI never saw re-read: the file is ahead of the DLL's value until the reopened GUI teaches.
    const double shipBefore = dll_value(client, "cfgscreen.keyC");
    write_bytes(guiIni, shipBefore == 0 ? "keyC = 1\r\n" : "keyC = 0\r\n");
    view.shutdown();
    check(plugin_gui::teach_config_root(client, gui, instance, &busy), "(d) the reopened GUI teaches its folder again");
    check(dll_value(client, "budgetWindow") == 9, "(d) teaching the same folder again keeps the applied, unsaved value");
    check(dll_value(client, "cfgscreen.keyC") == 1 - shipBefore,
        "(d) teaching the same folder again re-reads the plug-in INI a closed GUI saved without a re-read");
    // Another folder and back: a real change of folder reads that folder's INI files.
    check(plugin_gui::teach_config_root(client, serverDir, instance, &busy), "(d) teaching another folder is confirmed");
    check(plugin_gui::teach_config_root(client, gui, instance, &busy), "(d) teaching the GUI's folder again is confirmed");
    check(dll_value(client, "budgetWindow") == 7, "(d) a change of folder reads the GUI's swhook.ini again");

    check(read_bytes(serverIni) == serverIniBefore, "(c) at the end the DLL's own folder's cfgscreen.ini is unchanged");
    check(read_bytes(serverSwhook) == serverSwhookBefore, "(c) at the end the DLL's own swhook.ini is unchanged");
    client.close();
    if (failures) std::printf("RESULT: FAIL (%d checks)\n", failures);
    else std::printf("RESULT: ok\n");
    return failures ? 1 : 0;
}
