// SWMultiSync.exe — Win32 GUI front-end for swhook.dll. Zero dependencies (user32/comctl32 only).
// Responsibilities: watch for server64.exe, inject swhook.dll (auto by default), then act as an
// IPC client (ipc_client.h) polling the DLL once a second. Every action is one IPC command from
// ipc-protocol.md — the GUI has no private path into the DLL.
//
// Layout: a fixed, DPI-scaled window with three tabs — Status (injection state + inject, sync toggle, traffic, players,
// vehicles), Settings (every config knob, editable, save/reload ini), Log/Capture.
// Runs unelevated (asInvoker, build.bat): injecting into a server64 started by the same user needs
// no admin. Only a server running elevated / as another user refuses; then we ask the user to
// start the GUI as administrator (kDeniedMsg).
#include "../common/ipc_client.h"   // winsock2 before windows.h
#include "../inject/injector.h"
#include "../common/version.h"
#include "../hook/config.h"     // header-only: Cfg table + ini load/save, used for the startup tab
#include "ui_dispatch.h"
#include "plugin_gui_host.h"
#include "link_state.h"
#include <commctrl.h>
#include <shellapi.h>
#include <string>
#include <vector>
#include <map>
#include <memory>
#include <cmath>
#pragma comment(lib, "comctl32.lib")
#pragma comment(lib, "user32.lib")
#pragma comment(lib, "gdi32.lib")
#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "advapi32.lib")
#pragma comment(linker, "\"/manifestdependency:type='win32' name='Microsoft.Windows.Common-Controls' version='6.0.0.0' processorArchitecture='*' publicKeyToken='6595b64144ccf1df' language='*'\"")

// ---------------------------------------------------------------- state
static HINSTANCE g_hi;
static HWND g_wnd;
static HFONT g_font, g_fontBig;
static double g_s = 1.0;                 // DPI scale
static int  S(int v) { return (int)(v * g_s + 0.5); }
static std::map<HWND, RECT> g_logicalRects;
static std::map<HWND, std::vector<int>> g_logicalColumns;
static ipcc::Client g_c;
static bool g_ipcBusy = false, g_uiInputDispatch = false, g_pluginRefreshPending = false;
static bool g_pluginSnapshotReady = false;
static UINT g_pluginRefreshMessage = WM_APP + 73;
static UINT g_pluginDisconnectMessage = WM_APP + 74;
static int  g_port = 28215;
static bool g_autoInject = true;
// Auto-inject fires at most once per server process: after we (or anyone) got the DLL into a pid,
// its disappearance means a deliberate `swctl unload` (dev hot-swap) and must not be undone by
// the next poll — that would re-inject the stale DLL and lock the file against the rebuild.
static DWORD g_injectedPid = 0;
static std::string g_iniPath;
static std::string g_dllPath;
static std::wstring g_lastErr;

// last polled snapshot (raw JSON kept; parsed on render)
static std::string g_status, g_peersJson, g_vehJson, g_cfgJson;
static std::string g_instance;
static bool g_dllUp = false, g_hooked = false, g_relay = false, g_capturing = false;
static bool g_rootForeign = false;           // the server reports a settings folder other than this GUI's (another GUI taught it)
static bool g_rootUnsupported = false;       // the injected DLL predates config.root (its status has no configDir)
static std::string g_rootedInstance;        // the server instance that confirmed this GUI's folder as its settings folder (config.root)
static plugin_gui::PendingStore g_pendingSaves;   // settings saved to an INI that the server has not confirmed yet
static plugin_gui::RetryBackoff g_retryBackoff;   // waits between the retries of g_pendingSaves while connected
static bool g_showVeh = false;      // vehicle table is a debug aid (can be hundreds of rows): off unless toggled
static std::wstring g_lastCap;      // most recent capture file path: stays shown after stop so it can be copied
static std::string g_dllVersion;
// rate computation: previous cumulative counters
struct Prev { double sendBytes = 0, injBytes = 0, recvBytes = 0; };
static std::map<std::string, Prev> g_prevPeer; static Prev g_prevTotal; static double g_prevMs = 0;
static double g_rateSend = 0, g_rateInj = 0;   // totals across peers, bytes/s
// The DLL reports connected=false after 5 s of silence and evicts peers after 10 min (stats.h);
// the GUI additionally hides rows silent for over 2 minutes to keep the table short.
static const double kPeerDropSec = 120;
// SteamID -> in-game name (peers[].name, known only for players who joined after injection); rebuilt
// on every peers.get and used wherever a SteamID is shown.
static std::map<uint64_t, std::wstring> g_names;
static std::wstring name_of(uint64_t id) { auto it = g_names.find(id); return it == g_names.end() ? L"-" : it->second; }

// ---------------------------------------------------------------- controls
enum {
    ID_TAB = 100, ID_TIMER = 1,
    // header
    ID_SERVER_TXT, ID_DLL_TXT, ID_INJECT_BTN, ID_AUTO_CHK, ID_INJ_SEP,
    // status tab
    ID_RELAY_BTN, ID_RELAY_NOTE, ID_STATE_LBL, ID_TRAFFIC_TXT, ID_WALK_TXT, ID_PEERS_LV, ID_VEH_LV, ID_PEERS_LBL, ID_VEH_LBL, ID_VEH_CHK,
    // settings tab
    ID_CFG_LV, ID_CFG_NAME, ID_CFG_EDIT, ID_CFG_APPLY, ID_CFG_HELP, ID_CFG_SAVE, ID_CFG_RELOAD, ID_CFG_NOTE, ID_CFG_DEFAULT,
    // startup tab (edits swhook.ini directly; no DLL needed)
    ID_ST_NOTE, ID_ST_DLL, ID_ST_PORT_LBL, ID_ST_PORT, ID_ST_RELAY, ID_ST_PLUGINS, ID_ST_SAVE, ID_ST_INI,
    // log tab
    ID_LOGPKT_CHK, ID_DUMPWF_CHK, ID_CAP_AUTO, ID_DUMPMAX_LBL, ID_DUMPMAX, ID_DUMPMAX_APPLY, ID_CAP_TXT, ID_CAP_START, ID_CAP_STOP, ID_CAP_MARK, ID_CAP_COPY, ID_OPEN_DIR, ID_LOG_TXT, ID_LOG_NOTE,
    // Generic plug-in page
    ID_PLUGIN_TABS, ID_PLUGIN_AREA, ID_PLUGIN_EMPTY,
    ID_PLUGIN_STATE, ID_PLUGIN_ROWS, ID_PLUGIN_LV, ID_PLUGIN_NAME, ID_PLUGIN_EDIT, ID_PLUGIN_APPLY, ID_PLUGIN_HELP, ID_PLUGIN_NOTE,
    // startup tab: developer switch; debug tab (shown only with debugUi=1 in swhook.ini)
    ID_ST_DEBUG, ID_DBG_NOTE, ID_DBG_LV, ID_DBG_LBL, ID_DBG_HOLD_LBL, ID_DBG_HOLD_MS, ID_DBG_HOLD, ID_DBG_RELEASE, ID_DBG_NUDGE_LBL, ID_DBG_NUDGE_TP, ID_DBG_NUDGE_TILE, ID_DBG_NUDGE_UNLOAD, ID_DBG_NUDGE_RELOAD, ID_DBG_DLL_UNLOAD, ID_DBG_RESULT, ID_DBG_HELP,
};
static const int kTabs = 6;                  // the last page is the debug tab, present in the tab control only when g_debugUi
static const int kPluginTab = 4;
static const int kDebugTab = 5;
static bool g_debugUi = false;
static std::vector<HWND> g_tabCtl[kTabs];    // controls per tab page
static HWND g_tab;
static HWND H(int id) { return GetDlgItem(g_wnd, id); }

static HWND mk(const wchar_t* cls, const wchar_t* text, DWORD style, int x, int y, int w, int h, int id, int tab = -1, DWORD ex = 0) {
    HWND c = CreateWindowExW(ex, cls, text, WS_CHILD | WS_VISIBLE | style, S(x), S(y), S(w), S(h), g_wnd, (HMENU)(INT_PTR)id, g_hi, nullptr);
    if (c) g_logicalRects[c] = RECT{ x, y, x + w, y + h };
    SendMessageW(c, WM_SETFONT, (WPARAM)g_font, TRUE);
    if (tab >= 0) g_tabCtl[tab].push_back(c);
    return c;
}
static void set(int id, const std::wstring& t) {
    HWND h = H(id); if (!h) return;
    std::wstring cur((size_t)GetWindowTextLengthW(h) + 1, L'\0');
    cur.resize((size_t)GetWindowTextW(h, &cur[0], (int)cur.size()));
    if (t == cur) return;                                // avoid flicker on unchanged text (any length)
    wchar_t cls[16]{}; GetClassNameW(h, cls, 16);
    const bool edit = _wcsicmp(cls, L"Edit") == 0 && (GetWindowLongPtrW(h, GWL_STYLE) & ES_MULTILINE);
    const LRESULT top = edit ? SendMessageW(h, EM_GETFIRSTVISIBLELINE, 0, 0) : 0;
    SetWindowTextW(h, t.c_str());
    if (edit && top > 0) SendMessageW(h, EM_LINESCROLL, 0, top);   // a 1 s refresh keeps the reader's scroll position
}
static std::wstring W(const std::string& s) {          // UTF-8 -> UTF-16
    int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, nullptr, 0);
    std::wstring w(n ? n : 0, 0);
    if (n) { MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, &w[0], n); w.resize((size_t)n - 1); }
    return w;
}
static std::wstring fmtw(const wchar_t* f, ...) {
    wchar_t b[1024]; va_list ap; va_start(ap, f); _vsnwprintf_s(b, 1024, _TRUNCATE, f, ap); va_end(ap); return b;
}
static std::wstring bytesw(double b) {
    if (b >= 1e6) return fmtw(L"%.2f MB", b / 1e6);
    if (b >= 1e3) return fmtw(L"%.1f KB", b / 1e3);
    return fmtw(L"%.0f B", b);
}
static double N(const char* o, const char* k) { double v = 0; json::get_num(o, k, v); return v; }
static bool   B(const char* o, const char* k) { bool v = false; json::get_bool(o, k, v); return v; }
static std::string Sx(const char* o, const char* k) { std::string v; json::get_str(o, k, v); return v; }

// ListView helpers (explicit W messages: the commctrl macros follow UNICODE, which we don't define
// because injector.h uses the ANSI toolhelp API)
static void lv_get(HWND lv, int r, int c, wchar_t* buf, int n) {
    LVITEMW it{}; it.iSubItem = c; it.pszText = buf; it.cchTextMax = n; buf[0] = 0;
    SendMessageW(lv, LVM_GETITEMTEXTW, r, (LPARAM)&it);
}
static void lv_set(HWND lv, int r, int c, const wchar_t* t) {
    LVITEMW it{}; it.iSubItem = c; it.pszText = (LPWSTR)t;
    SendMessageW(lv, LVM_SETITEMTEXTW, r, (LPARAM)&it);
}
static void lv_cols(HWND lv, const std::vector<std::pair<const wchar_t*, int>>& cols) {
    ListView_SetExtendedListViewStyle(lv, LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER);
    std::vector<int>& logical = g_logicalColumns[lv];
    int i = 0;
    for (auto& c : cols) { logical.push_back(c.second); LVCOLUMNW col{}; col.mask = LVCF_TEXT | LVCF_WIDTH; col.pszText = (LPWSTR)c.first; col.cx = S(c.second); SendMessageW(lv, LVM_INSERTCOLUMNW, i++, (LPARAM)&col); }
}
// Rewrite all rows in place (keeps selection/scroll stable): grow/shrink to n rows, set each cell.
static void lv_fill(HWND lv, const std::vector<std::vector<std::wstring>>& rows) {
    int have = ListView_GetItemCount(lv);
    while (have > (int)rows.size()) ListView_DeleteItem(lv, --have);
    for (int r = 0; r < (int)rows.size(); r++) {
        if (r >= have) { LVITEMW it{}; it.mask = LVIF_TEXT; it.iItem = r; it.pszText = (LPWSTR)rows[r][0].c_str(); SendMessageW(lv, LVM_INSERTITEMW, 0, (LPARAM)&it); have++; }
        for (int c = 0; c < (int)rows[r].size(); c++) {
            wchar_t cur[512]; lv_get(lv, r, c, cur, 512);
            if (rows[r][c] != cur) lv_set(lv, r, c, rows[r][c].c_str());
        }
    }
}

// ---------------------------------------------------------------- IPC
static std::string ipc(const char* cmd, const std::string& extra = "") {
    if (g_ipcBusy) return "";
    g_ipcBusy = true;
    std::string r;
    if (!g_c.connected()) g_c.connect(g_port, 300);
    if (g_c.connected()) r = g_c.cmd(cmd, extra);
    g_ipcBusy = false;
    return r;
}
static bool ipc_ok(const std::string& r) { return !r.empty() && B(r.c_str(), "ok"); }
static void poll();

// Settings + log tab data source. The DLL reads swhook.ini at injection, so while it is not
// running the ini IS the pending configuration: we show it and write edits straight back to it.
// Once the DLL answers, the same rows come from config.get and edits go live via config.set
// (persisted only by the explicit "iniに保存"). config::g_cfg holds whichever snapshot is current;
// its field table gives names/help for both paths.
static bool is_log_key(const std::string& n) { return n == "log" || n == "dumpWalkFail" || n == "dumpWalkFailMax"; }

static void refresh_config() {
    if (g_dllUp) {
        std::string r = ipc("config.get");
        if (!ipc_ok(r)) return;
        g_cfgJson = r;
        const char* cfg = json::find_value(r.c_str(), "config");
        for (const config::CfgField& f : config::kCfgFields) { double v; if (json::get_num(cfg, f.name, v)) config::set_cfg(f.name, v); }
    } else {
        config::g_cfg = config::Cfg();
        config::load_config_file(g_iniPath);
    }
    std::vector<std::vector<std::wstring>> rows;
    for (const config::CfgField& f : config::kCfgFields) {
        if (f.startupOnly || is_log_key(f.name)) continue;      // startup tab / log tab
        char v[64], d[64]; config::fmt_cfg(f, v, sizeof v); config::fmt_default(f, d, sizeof d);
        rows.push_back({ W(f.name), W(v), W(d), W(f.helpJa) });
    }
    lv_fill(H(ID_CFG_LV), rows);
    CheckDlgButton(g_wnd, ID_LOGPKT_CHK, config::g_cfg.log ? BST_CHECKED : BST_UNCHECKED);
    CheckDlgButton(g_wnd, ID_DUMPWF_CHK, config::g_cfg.dumpWalkFail ? BST_CHECKED : BST_UNCHECKED);
    if (GetFocus() != H(ID_DUMPMAX)) SetWindowTextW(H(ID_DUMPMAX), fmtw(L"%d", config::g_cfg.dumpWalkFailMax).c_str());
    set(ID_CFG_NOTE, g_dllUp
        ? L"稼働中: 項目をクリック → 値を編集 → 「適用」で即反映。「iniに保存」で次回以降にも引き継がれます。"
        : L"未注入: swhook.ini の内容を表示中。「適用」で ini に書き込み、注入時にそのまま反映されます。");
    set(ID_LOG_NOTE, g_dllUp
        ? L"稼働中: 変更は即反映。「設定」タブの「iniに保存」で次回以降にも残ります。不具合報告のときは captures フォルダ内の .log（と必要なら .swcap）を送ってください。"
        : L"未注入: swhook.ini の内容を表示中。変更は ini に書き込まれ、注入時に反映されます。");
    EnableWindow(H(ID_CFG_SAVE), g_dllUp); EnableWindow(H(ID_CFG_RELOAD), g_dllUp);
}

static void cfg_set(const std::string& key, double val) {
    if (g_dllUp) {
        char extra[256]; snprintf(extra, sizeof extra, "\"key\":\"%s\",\"value\":%g", key.c_str(), val);
        std::string r = ipc("config.set", extra);
        if (!ipc_ok(r)) { MessageBoxW(g_wnd, (L"設定に失敗しました: " + W(Sx(r.c_str(), "error"))).c_str(), L"SWMultiSync", MB_ICONWARNING); return; }
    } else {
        config::g_cfg = config::Cfg();
        config::load_config_file(g_iniPath);     // re-read: never clobber concurrent edits
        if (!config::set_cfg(key.c_str(), val)) { MessageBoxW(g_wnd, L"不明な設定項目です。", L"SWMultiSync", MB_ICONWARNING); return; }
        if (!config::save_config_file(g_iniPath)) { MessageBoxW(g_wnd, L"swhook.ini の保存に失敗しました。", L"SWMultiSync", MB_ICONWARNING); return; }
    }
    refresh_config();
}

// ---------------------------------------------------------------- startup tab (ini-backed)
// The GUI reads swhook.ini itself for the startup-only keys: they matter before the DLL exists
// (ipcPort tells us where to connect) and must be editable while the server is down.
// Write one startup-only key straight to swhook.ini (these never go through the DLL: it reads them
// once at injection). Re-reads the file first so nothing saved by another tool is clobbered.
static void set_debug_ui(bool on);
static void ini_set(const char* key, double val) {
    config::g_cfg = config::Cfg();
    config::load_config_file(g_iniPath);
    config::set_cfg(key, val);
    if (!config::save_config_file(g_iniPath))
        MessageBoxW(g_wnd, L"swhook.ini の保存に失敗しました。", L"SWMultiSync", MB_ICONWARNING);
}
static void startup_load() {
    config::g_cfg = config::Cfg();
    config::load_config_file(g_iniPath);
    if (!g_dllUp) g_port = config::g_cfg.ipcPort;   // while connected, keep talking to the port the DLL actually uses
    g_autoInject = config::g_cfg.autoInject != 0;
    CheckDlgButton(g_wnd, ID_AUTO_CHK, g_autoInject ? BST_CHECKED : BST_UNCHECKED);
    CheckDlgButton(g_wnd, ID_ST_DEBUG, config::g_cfg.debugUi ? BST_CHECKED : BST_UNCHECKED);
    CheckDlgButton(g_wnd, ID_ST_PLUGINS, config::g_cfg.pluginsEnabled ? BST_CHECKED : BST_UNCHECKED);
    set_debug_ui(config::g_cfg.debugUi != 0);
    CheckDlgButton(g_wnd, ID_ST_RELAY, config::g_cfg.relay ? BST_CHECKED : BST_UNCHECKED);
    CheckDlgButton(g_wnd, ID_CAP_AUTO, config::g_cfg.capture ? BST_CHECKED : BST_UNCHECKED);
    SetWindowTextW(H(ID_ST_PORT), fmtw(L"%d", g_port).c_str());
    set(ID_ST_DLL, L"DLL: " + W(g_dllPath));
    set(ID_ST_INI, L"ini: " + W(g_iniPath));
}
static void startup_save() {
    // Re-read the file first so live values other tools saved meanwhile are not clobbered.
    config::g_cfg = config::Cfg();
    config::load_config_file(g_iniPath);
    wchar_t pw[16]; GetWindowTextW(H(ID_ST_PORT), pw, 16);
    config::set_cfg("ipcPort", _wtoi(pw));
    config::set_cfg("relay",      IsDlgButtonChecked(g_wnd, ID_ST_RELAY) == BST_CHECKED ? 1 : 0);
    config::set_cfg("pluginsEnabled", IsDlgButtonChecked(g_wnd, ID_ST_PLUGINS) == BST_CHECKED ? 1 : 0);
    bool ok = config::save_config_file(g_iniPath);
    if (!ok) { MessageBoxW(g_wnd, L"swhook.ini の保存に失敗しました。", L"SWMultiSync", MB_ICONWARNING); return; }
    bool portChanged = config::g_cfg.ipcPort != g_port;
    startup_load();
    refresh_config();
    MessageBoxW(g_wnd, portChanged && g_dllUp
        ? L"保存しました。ポート変更はサーバーを再起動して注入し直すと有効になります（それまでは現在のポートで接続を続けます）。"
        : L"保存しました。次に注入したときから有効になります。", L"SWMultiSync", MB_ICONINFORMATION);
}

// ---------------------------------------------------------------- rendering
static void render_header() {
    DWORD pid = injector::find_pid("server64.exe");
    set(ID_SERVER_TXT, pid ? fmtw(L"server64.exe: 稼働中 (pid %lu)", pid) : L"server64.exe: 未起動");
    std::wstring d;
    if (!pid) d = L"swhook: 待機中（サーバー起動待ち）";
    else if (!g_dllUp) d = injector::has_module(pid, "swhook.dll") ? L"swhook: 注入済み・IPC応答待ち…" : L"swhook: 未注入";
    else {
        std::string herr = Sx(g_status.c_str(), "hookError");
        d = g_hooked ? L"swhook: 動作中 (v" + W(g_dllVersion) + L")"
          : herr.empty() ? L"swhook: 注入済み・フック待ち (Steam初期化待ち)" : L"swhook: フック失敗 - " + W(herr);
    }
    set(ID_DLL_TXT, d);
    EnableWindow(H(ID_INJECT_BTN), pid && !g_dllUp);
    std::wstring title = fmtw(L"SW MultiSync v%hs", SWHOOK_VERSION) + (g_dllUp ? L"  (DLL v" + W(g_dllVersion) + L")" : L"");
    wchar_t cur[256]; GetWindowTextW(g_wnd, cur, 256);
    if (title != cur) SetWindowTextW(g_wnd, title.c_str());
}

// State rows on the status tab: a label followed by every state that item can be in; the current
// one is highlighted (painted in WM_CTLCOLORSTATIC), the rest stay grey.
enum Chip { CH_OFF, CH_ON, CH_WAIT, CH_ERR };
struct StateRow { const wchar_t* label; std::vector<std::pair<const wchar_t*, Chip>> states; };
static const StateRow kRows[] = {
    { L"同期改善", { {L"無効", CH_ERR}, {L"有効", CH_ON} } },
    { L"キャプチャ", { {L"停止", CH_ON}, {L"キャプチャ中", CH_WAIT} } },
};
static const int kRowCount = 2, kChipBase = 2000;          // chip id = kChipBase + row*10 + state
static std::map<int, Chip> g_chip;                          // chip id -> colour it is painted with
static void row_sel(int row, int sel) {                     // sel < 0: nothing highlighted
    const StateRow& R = kRows[row];
    for (int i = 0; i < (int)R.states.size(); i++) {
        int id = kChipBase + row * 10 + i;
        Chip c = i == sel ? R.states[i].second : CH_OFF;
        if (g_chip[id] != c) { g_chip[id] = c; InvalidateRect(H(id), nullptr, TRUE); }
    }
}
static void render_chips() {
    // nothing highlighted until the hook is up (server not running, not injected, not answering, hook pending/failed)
    bool live = g_dllUp && g_hooked;
    row_sel(0, !live ? -1 : g_relay ? 1 : 0);
    row_sel(1, !live ? -1 : g_capturing ? 1 : 0);
}

static bool g_pluginFilling = false;                              // render_plugin_tab is setting the check boxes
struct PluginPage {
    std::string key, id, file, name, version, state, itemJson, guiIssue;
    bool attempted = false;
    plugin_gui::LoadState loadState = plugin_gui::LoadState::no_view;
    plugin_gui::PluginView view;
};
static std::vector<std::unique_ptr<PluginPage>> g_pluginPages;
static PluginPage* g_selectedPlugin = nullptr;
static std::string g_selectedPluginKey;
// Plug-ins while the server (DLL) is not running: the DLLs are read once per stop, the INI files on every poll.
static std::vector<plugin_gui::SettingsInfo> g_offlineSettings;
static bool g_offlineScanned = false;
static std::string g_offlineItems;                  // the "plugins" array shown while the DLL is not running
static bool plugin_usable(const PluginPage& page) { return page.state == "active" || page.state == "offline"; }

static std::wstring gui_exe_dir() {
    std::wstring path(32768, L'\0'); DWORD n = GetModuleFileNameW(nullptr, &path[0], (DWORD)path.size());
    if (!n || n >= path.size()) return L".";
    path.resize(n); size_t slash = path.find_last_of(L"\\/"); if (slash != std::wstring::npos) path.resize(slash);
    return path;
}
static std::wstring offline_folder() { return gui_exe_dir() + L"\\plugins"; }
// This GUI's folder is the server's settings folder once the server confirmed it (config.root) for the instance it reports.
// Until then the plug-in screens stay off and nothing is saved (the server would read another INI).
static std::wstring gui_settings_folder() { return plugin_gui::full_path(gui_exe_dir()); }
static bool server_rooted() { return g_dllUp && !g_instance.empty() && g_rootedInstance == g_instance && !g_rootForeign; }
// Why the server is not using this GUI's folder, for the refusals and the plug-in tab.
static const wchar_t* unrooted_reason() {
    if (g_rootUnsupported) return L"注入されている DLL が古く、設定フォルダーを受け付けません。サーバーを再起動して、この版の DLL を注入してください。";
    if (g_rootForeign) return L"サーバーは別の設定フォルダーを使っています（別の SWMultiSync から教えられました）。この画面からは保存・読み直しできません。";
    return L"サーバーに設定フォルダーを教えている途中のため、今は保存・読み直しできません。少し待ってから操作してください。";
}
static std::wstring server_plugins_folder() { return server_rooted() ? offline_folder() : std::wstring(); }
// The body settings that write the file (save, reload) wait for the same confirmation.
static bool unrooted_refused() {
    if (!g_dllUp || server_rooted()) return false;
    MessageBoxW(g_wnd, unrooted_reason(), L"SWMultiSync", MB_ICONWARNING);
    return true;
}
// The unconfirmed save of a plug-in, if it is for the INI this GUI reads now (the server's folder, or the screen's own).
static const plugin_gui::PendingSave* pending_for(const std::string& id) {
    auto it = g_pendingSaves.find(id);
    if (it == g_pendingSaves.end()) return nullptr;
    return it->second.iniPath == plugin_gui::ini_path(offline_folder(), id) ? &it->second : nullptr;
}
static void refresh_offline_plugins(bool rescan) {
    if (rescan || !g_offlineScanned) { g_offlineSettings = plugin_gui::scan_settings(offline_folder()); g_offlineScanned = true; }
    plugin_gui::OfflineView view = plugin_gui::offline_view(offline_folder(), g_offlineSettings);
    g_offlineItems = view.items; g_cfgJson = view.config;
}
static void plugin_gui_log(void*, uint32_t level, const std::string& message) {
    std::wstring line = L"[plugin GUI " + std::to_wstring(level) + L"] " + W(message) + L"\r\n";
    OutputDebugStringW(line.c_str());
}
static std::string json_value_text(const char* value) {
    if (!value) return {};
    size_t n = 0; if (!json::value_span(value, strlen(value), n)) return {};
    return std::string(value, n);
}
static std::string plugin_identity(const std::string& file, const std::string& id) { return file + "\n" + id; }
static std::string plugin_config_snapshot(const std::string& id) {
    std::vector<json::ObjectField> top;
    if (!json::scan_object(g_cfgJson, top)) return {};
    const std::string* cfgRaw = json::object_value(top, "config");
    const std::string* fieldsRaw = json::object_value(top, "fields");
    if (!cfgRaw || !fieldsRaw) return {};
    std::vector<json::ObjectField> values;
    if (!json::scan_object(*cfgRaw, values)) return {};
    json::JsonW out; out.obj().key("config").obj();
    json::for_each_elem(fieldsRaw->c_str(), [&](const char* rawField) {
        std::string field = json_value_text(rawField), owner, name;
        if (field.empty() || !json::get_str(field.c_str(), "plugin", owner) || owner != id ||
            !json::get_str(field.c_str(), "name", name)) return;
        const std::string* rawValue = json::object_value(values, name.c_str());
        if (!rawValue) return;
        const plugin_gui::PendingSave* saved = pending_for(id);
        const std::string local = name.substr(id.size() + 1);
        if (saved && saved->values.count(local)) out.kv(name.c_str(), saved->values.at(local));   // saved, not yet applied
        else out.key(name.c_str()).raw(*rawValue);
    });
    out.end().key("fields").arr();
    json::for_each_elem(fieldsRaw->c_str(), [&](const char* rawField) {
        std::string field = json_value_text(rawField), owner;
        if (!field.empty() && json::get_str(field.c_str(), "plugin", owner) && owner == id) out.raw(field);
    });
    out.end().end(); return out.out;
}
static SwPluginGuiLayout plugin_gui_layout() {
    RECT r{}; GetClientRect(H(ID_PLUGIN_AREA), &r);
    SwPluginGuiLayout layout{}; layout.size = sizeof layout;
    layout.dpi = GetDpiForWindow(g_wnd); layout.width_px = r.right - r.left; layout.height_px = r.bottom - r.top;
    layout.font = g_font; layout.heading_font = g_fontBig; return layout;
}
static void position_plugin_children() {
    if (!g_tab || !H(ID_PLUGIN_TABS) || !H(ID_PLUGIN_AREA)) return;
    RECT outer{}; GetClientRect(g_tab, &outer); TabCtrl_AdjustRect(g_tab, FALSE, &outer);
    POINT corners[2] = { { outer.left, outer.top }, { outer.right, outer.bottom } };
    MapWindowPoints(g_tab, g_wnd, corners, 2);
    const int pageWidth = corners[1].x - corners[0].x, pageHeight = corners[1].y - corners[0].y;
    const int inset = S(8), tabHeight = S(32);
    const int tabsX = corners[0].x + inset, tabsY = corners[0].y + inset;
    const int tabsWidth = pageWidth - inset * 2;
    SetWindowPos(H(ID_PLUGIN_TABS), nullptr, tabsX, tabsY, tabsWidth, tabHeight, SWP_NOZORDER | SWP_NOACTIVATE);
    RECT content{ 0, 0, tabsWidth, pageHeight - inset * 2 };
    TabCtrl_AdjustRect(H(ID_PLUGIN_TABS), FALSE, &content);
    int x = tabsX + content.left;
    int y = tabsY + content.top;
    int width = content.right - content.left;
    int height = tabsY + content.bottom - y - inset;
    SetWindowPos(H(ID_PLUGIN_AREA), nullptr, x, y, max(0, width), max(0, height), SWP_NOZORDER | SWP_NOACTIVATE);
}
static SwPluginGuiSnapshot plugin_snapshot(PluginPage& page, const std::string& cfgJson) {
    SwPluginGuiSnapshot snapshot{}; snapshot.size = sizeof snapshot;
    snapshot.flags = link_state::snapshot_flags(link_state::Flags{ g_dllUp, g_hooked, g_relay, g_capturing });
    snapshot.plugin_status_json = SwText{ sizeof(SwText), (uint32_t)page.itemJson.size(), page.itemJson.data() };
    snapshot.plugin_config_json = SwText{ sizeof(SwText), (uint32_t)cfgJson.size(), cfgJson.data() };
    return snapshot;
}
static void hide_plugin_views() {
    for (auto& page : g_pluginPages) page->view.set_visible(false);
}
static void close_plugin_pages() {
    hide_plugin_views();
    for (auto& page : g_pluginPages) page->view.shutdown();
    g_pluginPages.clear(); g_selectedPlugin = nullptr; g_selectedPluginKey.clear();
}
static void show_generic_controls(bool visible) {
    const int ids[] = { ID_PLUGIN_STATE, ID_PLUGIN_ROWS, ID_PLUGIN_LV, ID_PLUGIN_NAME,
        ID_PLUGIN_EDIT, ID_PLUGIN_APPLY, ID_PLUGIN_HELP };
    for (int id : ids) ShowWindow(H(id), visible ? SW_SHOW : SW_HIDE);
}

static std::wstring plugin_reason_text(const char* item) {
    std::string state = Sx(item, "state"), reason = Sx(item, "reasonCode");
    std::string result = state == "active" ? "有効" : state == "failed" ? "読み込み失敗" :
        state == "disabled" ? "実行中に無効化" : state == "offline" ? "サーバー未起動（設定のみ変更できます）" : "状態不明";
    const std::map<std::string, std::string> reasons = {
        {"config_table_mismatch", "設定の表が宣言と一致しません"},
        {"load_failed", "DLL を読み込めません"}, {"missing_export", "必須の公開関数がありません"},
        {"invalid_metadata", "プラグインの宣言が不正です"}, {"abi_mismatch", "ABI 版が対応していません"},
        {"unsupported_capability", "必要な機能に対応していません"}, {"duplicate_id", "プラグイン ID が重複しています"},
        {"missing_dependency", "必須の依存先が見つかりません"}, {"dependency_version", "依存先の版が不足しています"},
        {"dependency_failed", "依存先を有効にできません"}, {"dependency_cycle", "依存関係が循環しています"},
        {"optional_cycle", "任意の依存関係が循環しています"}, {"init_failed", "初期化に失敗しました"},
        {"callback_failed", "プラグインの処理が失敗しました"}, {"host_conflict", "登録名が重複しています"},
        {"plugin_limit", "同時に有効化できる数の上限に達しました"}
    };
    auto it = reasons.find(reason);
    if (it != reasons.end()) result += "：" + it->second;
    std::string dependencyId = Sx(item, "reasonDependency"), minimumVersion;
    json::for_each_elem(json::find_value(item, "dependencies"), [&](const char* dependency) {
        if (Sx(dependency, "id") == dependencyId) minimumVersion = Sx(dependency, "minimumVersion");
    });
    if (!dependencyId.empty()) {
        result += "（依存先 " + dependencyId;
        if (reason == "dependency_version" && !minimumVersion.empty()) result += "、必要な版 " + minimumVersion + " 以上";
        result += "）";
    }
    if (reason == "dependency_cycle") {
        std::string cycle;
        json::for_each_elem(json::find_value(item, "cycle"), [&](const char* value) {
            std::string id; if (json::get_str((std::string("{\"v\":") + value + "}").c_str(), "v", id)) {
                if (!cycle.empty()) cycle += " → "; cycle += id;
            }
        });
        if (!cycle.empty()) result += "（" + cycle + "）";
    }
    return W(result);
}

static std::map<std::wstring, std::wstring> g_pluginHelp;   // setting key (without the plug-in prefix) -> help text
static void render_plugin_page(PluginPage& page, bool editable) {
    const char* item = page.itemJson.c_str();
    std::wstring stateText = L"読み込み: " + plugin_reason_text(item);
    const char* fileState = json::find_value(item, "configFile");
    std::string configState = Sx(fileState, "state"), configMessage = Sx(fileState, "message");
    if (configState == "missing") configMessage = "設定ファイルはまだありません。変更時に作成します。";
    if (!configState.empty() && configState != "ok") {
        if (configMessage.empty()) configMessage = "設定ファイルの状態を確認してください。";
        stateText += L"\r\n設定ファイル: " + W(configMessage);
    }
    if (!page.guiIssue.empty()) stateText += L"\r\n専用画面: " + W(page.guiIssue);
    set(ID_PLUGIN_STATE, stateText);
    std::wstring rowText;
    json::for_each_elem(json::find_value(item, "rows"), [&](const char* row) {
        std::string label = Sx(row, "label"), value = Sx(row, "value");
        if (!rowText.empty()) rowText += L"\r\n";
        rowText += W(label + ": " + value);
    });
    json::for_each_elem(json::find_value(item, "dependencies"), [&](const char* dependency) {
        std::string id = Sx(dependency, "id"), minimum = Sx(dependency, "minimumVersion");
        std::string actual = Sx(dependency, "actualVersion"), reason = Sx(dependency, "reasonCode");
        bool optional = B(dependency, "optional"), resolved = B(dependency, "resolved");
        if (!rowText.empty()) rowText += L"\r\n";
        std::string line = std::string(optional ? "使えると便利なプラグイン: " : "必要なプラグイン: ") + id;
        if (!minimum.empty()) line += " " + minimum + " 以上";
        if (resolved) {
            line += "・利用可能"; if (!actual.empty()) line += "（" + actual + "）";
        } else {
            const std::map<std::string, std::string> dependencyReasons = {
                {"missing_dependency", "見つかりません"}, {"dependency_version", "版が不足しています"},
                {"dependency_failed", "初期化できません"}, {"dependency_cycle", "循環しています"}
            };
            auto why = dependencyReasons.find(reason);
            line += "・" + (why == dependencyReasons.end() ? "解決できません" : why->second);
            if (!actual.empty()) line += "（実際の版 " + actual + "）";
        }
        rowText += W(line);
    });
    set(ID_PLUGIN_ROWS, rowText);

    std::vector<std::vector<std::wstring>> rows;
    const char* fields = json::find_value(g_cfgJson.c_str(), "fields");
    const char* cfg = json::find_value(g_cfgJson.c_str(), "config");
    const std::string prefix = page.id + ".";
    json::for_each_elem(fields, [&](const char* field) {
        if (Sx(field, "plugin") != page.id) return;
        bool gui = false; json::get_bool(field, "gui", gui); if (!gui) return;
        std::string key = Sx(field, "name"); double value = 0;
        if (key.compare(0, prefix.size(), prefix) != 0 || !json::get_num(cfg, key.c_str(), value)) return;
        std::string type = Sx(field, "type"), label = Sx(field, "label");
        char number[64]; snprintf(number, sizeof number, "%g", value);
        rows.push_back({ W(key.substr(prefix.size())), W(number), W(type), W(label) });
        g_pluginHelp[W(key.substr(prefix.size()))] = W(Sx(field, "help"));
    });
    HWND lv = H(ID_PLUGIN_LV);
    g_pluginFilling = true;
    lv_fill(lv, rows);
    for (int row = 0; row < (int)rows.size(); ++row) {
        UINT want = rows[row][2] == L"bool" ? INDEXTOSTATEIMAGEMASK(rows[row][1] != L"0" ? 2 : 1) : INDEXTOSTATEIMAGEMASK(0);
        if ((ListView_GetItemState(lv, row, LVIS_STATEIMAGEMASK) & LVIS_STATEIMAGEMASK) != want)
            ListView_SetItemState(lv, row, want, LVIS_STATEIMAGEMASK);
    }
    g_pluginFilling = false;
    EnableWindow(lv, editable);
    EnableWindow(H(ID_PLUGIN_EDIT), editable);
    EnableWindow(H(ID_PLUGIN_APPLY), editable);
    if (!editable || rows.empty()) {
        SetWindowTextW(H(ID_PLUGIN_NAME), L"（設定を選択）"); SetWindowTextW(H(ID_PLUGIN_EDIT), L"");
        set(ID_PLUGIN_HELP, rows.empty() ? L"表示できる設定項目はありません。" : L"このプラグインの設定は現在変更できません。");
    } else {
        // editable again: drop the "cannot change" note left by an earlier render (a row's own help stays)
        wchar_t name[128]; GetWindowTextW(H(ID_PLUGIN_NAME), name, 128);
        if (name[0] == L'（') set(ID_PLUGIN_HELP, L"");
    }
}

static std::string scoped_plugin_config(const PluginPage& page, const std::string& localKey, double value) {
    if (!g_pluginSnapshotReady || !g_uiInputDispatch || g_ipcBusy || !g_c.connected() || page.state != "active" || page.id.empty()) return {};
    const std::string key = page.id + "." + localKey;
    bool owned = false;
    json::for_each_elem(json::find_value(g_cfgJson.c_str(), "fields"), [&](const char* field) {
        if (Sx(field, "plugin") == page.id && Sx(field, "name") == key) {
            bool gui = false; json::get_bool(field, "gui", gui); owned = gui;
        }
    });
    if (!owned || !std::isfinite(value)) return {};
    std::string request = "{\"cmd\":\"config.set\",\"key\":\"";
    json::escape_into(request, key.c_str());
    char number[64]; snprintf(number, sizeof number, "\",\"value\":%.17g}", value); request += number;
    std::vector<json::ObjectField> fields;
    if (!json::scan_object(request, fields) || fields.size() != 3) return {};
    static uint64_t requestNo = 0;
    const std::string requestId = g_instance + "-gui-" + std::to_string(++requestNo);
    std::string scoped = request.substr(0, request.size() - 1);
    scoped += ",\"id\":\""; json::escape_into(scoped, requestId.c_str());
    scoped += "\",\"expectedInstance\":\""; json::escape_into(scoped, g_instance.c_str());
    scoped += "\",\"expectedPlugin\":\""; json::escape_into(scoped, page.id.c_str());
    scoped += "\",\"expectedPluginVersion\":\""; json::escape_into(scoped, page.version.c_str()); scoped += "\"}";
    g_ipcBusy = true;
    std::string reply = g_c.call_for(scoped, 200, SWPLUGIN_GUI_MAX_REPLY_BYTES);
    g_ipcBusy = false;
    std::string responseId, responseInstance;
    std::vector<json::ObjectField> response;
    if (reply.empty() || !json::scan_object(reply, response) || !json::get_str(reply.c_str(), "id", responseId) ||
        !json::get_str(reply.c_str(), "instance", responseInstance) || responseId != requestId || responseInstance != g_instance) {
        g_c.close(); return "transport";
    }
    return reply;
}

// Server not running: the same INI save the DLL makes (pluginconfig.h), with no reload.
static void offline_apply(const PluginPage& page, const std::string& localKey, double value) {
    const plugin_gui::SettingsInfo* info = nullptr;
    for (const auto& s : g_offlineSettings) if (s.reasonCode.empty() && s.id == page.id) info = &s;
    if (!info) { MessageBoxW(g_wnd, L"この設定を変更できません。状態を再取得してください。", L"SWMultiSync", MB_ICONWARNING); return; }
    plugin_gui::ConfigTarget target;
    target.iniPath = plugin_gui::ini_path(offline_folder(), page.id); target.plugin = page.id; target.pending = &g_pendingSaves;
    target.fields = plugin_gui::fields_of(info->specs);
    target.running = plugin_gui::snapshot_values(g_cfgJson, page.id, info->specs);
    std::string reply = plugin_gui::save_config(target, false, page.id + "." + localKey, value);
    if (!ipc_ok(reply)) MessageBoxW(g_wnd, (L"設定に失敗しました: " + W(Sx(reply.c_str(), "message"))).c_str(), L"SWMultiSync", MB_ICONWARNING);
    refresh_offline_plugins(false);
}

static void apply_plugin_value(const std::string& key, double value) {
    if (!g_selectedPlugin || !plugin_usable(*g_selectedPlugin)) return;
    if (!g_dllUp) { offline_apply(*g_selectedPlugin, key, value); poll(); return; }
    if (!g_pluginSnapshotReady) return;
    // A saved setting the server has not applied yet: the server re-reads it first, so its stale check accepts this change.
    if (pending_for(g_selectedPlugin->id)) {
        plugin_gui::retry_pending(g_pendingSaves, g_c, g_instance, offline_folder(), &g_ipcBusy);
        if (pending_for(g_selectedPlugin->id)) {
            MessageBoxW(g_wnd, L"保存済みの設定がサーバーにまだ反映されていません。反映されてから変更してください。", L"SWMultiSync", MB_ICONWARNING);
            poll(); return;
        }
    }
    std::string reply = scoped_plugin_config(*g_selectedPlugin, key, value);
    if (reply == "transport") {
        MessageBoxW(g_wnd, L"変更結果を確認できませんでした。接続を再取得しています。", L"SWMultiSync", MB_ICONWARNING);
        poll(); return;
    }
    if (reply.empty()) {
        MessageBoxW(g_wnd, L"この設定を変更できません。状態を再取得してください。", L"SWMultiSync", MB_ICONWARNING);
        return;
    }
    if (!ipc_ok(reply)) {
        std::string error = Sx(reply.c_str(), "error");
        MessageBoxW(g_wnd, (L"設定に失敗しました: " + W(error)).c_str(), L"SWMultiSync", MB_ICONWARNING);
    }
    poll();
}

static void render_plugin_tab() {
    const bool topVisible = g_wnd && TabCtrl_GetCurSel(g_tab) == kPluginTab;
    const char* pluginArray = g_dllUp ? json::find_value(g_status.c_str(), "plugins") : (g_offlineItems.empty() ? nullptr : g_offlineItems.c_str());
    std::vector<std::unique_ptr<PluginPage>> incoming;
    json::for_each_elem(pluginArray, [&](const char* rawItem) {
        std::string item = json_value_text(rawItem);
        if (item.empty()) return;
        auto page = std::make_unique<PluginPage>(); page->itemJson = item;
        page->id = Sx(item.c_str(), "id"); page->file = Sx(item.c_str(), "file");
        page->name = Sx(item.c_str(), "name"); page->version = Sx(item.c_str(), "version"); page->state = Sx(item.c_str(), "state");
        page->key = plugin_identity(page->file, page->id); incoming.push_back(std::move(page));
    });
    bool listChanged = incoming.size() != g_pluginPages.size();
    if (!listChanged) for (size_t i = 0; i < incoming.size(); ++i) if (incoming[i]->key != g_pluginPages[i]->key || incoming[i]->name != g_pluginPages[i]->name) { listChanged = true; break; }
    if (listChanged) {
        std::string keep = g_selectedPluginKey;
        close_plugin_pages();
        SendMessageW(H(ID_PLUGIN_TABS), TCM_DELETEALLITEMS, 0, 0);
        for (auto& page : incoming) {
            TCITEMW item{}; item.mask = TCIF_TEXT;
            std::wstring label = W(page->name.empty() ? (page->id.empty() ? page->file : page->id) : page->name);
            item.pszText = (LPWSTR)label.c_str();
            SendMessageW(H(ID_PLUGIN_TABS), TCM_INSERTITEMW, (WPARAM)g_pluginPages.size(), (LPARAM)&item);
            g_pluginPages.push_back(std::move(page));
        }
        int selected = 0;
        if (!keep.empty()) for (size_t i = 0; i < g_pluginPages.size(); ++i) if (g_pluginPages[i]->key == keep) { selected = (int)i; break; }
        if (g_pluginPages.empty()) selected = -1;
        TabCtrl_SetCurSel(H(ID_PLUGIN_TABS), selected);
        g_selectedPluginKey = selected >= 0 ? g_pluginPages[(size_t)selected]->key : std::string();
    } else {
        for (size_t i = 0; i < incoming.size(); ++i) {
            PluginPage& old = *g_pluginPages[i]; PluginPage& fresh = *incoming[i];
            if (old.version != fresh.version || plugin_usable(old) != plugin_usable(fresh)) {
                old.view.set_visible(false); old.view.shutdown(); old.attempted = false; old.guiIssue.clear();
            }
            old.name = fresh.name; old.version = fresh.version; old.state = fresh.state; old.itemJson = fresh.itemJson;
        }
        int selected = (int)SendMessageW(H(ID_PLUGIN_TABS), TCM_GETCURSEL, 0, 0);
        if (selected >= 0 && selected < (int)g_pluginPages.size()) g_selectedPluginKey = g_pluginPages[(size_t)selected]->key;
    }
    int selected = (int)SendMessageW(H(ID_PLUGIN_TABS), TCM_GETCURSEL, 0, 0);
    g_selectedPlugin = selected >= 0 && selected < (int)g_pluginPages.size() ? g_pluginPages[(size_t)selected].get() : nullptr;

    const char* cfg = json::find_value(g_status.c_str(), "config");
    bool pluginsEnabled = true; if (cfg) json::get_bool(cfg, "pluginsEnabled", pluginsEnabled);
    // Server not running: the plug-ins of the plugins folder are shown with their saved settings (offline).
    const bool pageAvailable = !g_dllUp || g_pluginSnapshotReady;
    std::wstring emptyText;
    if (!g_dllUp) emptyText = g_pluginPages.empty() ? L"手元の plugins フォルダーに連携プラグインはありません。" : L"";
    else if (!g_pluginSnapshotReady && g_instance.empty())   // DLL older than IPC protocol 4: no "instance" to scope requests
        emptyText = L"注入されている DLL が古いため、連携プラグインの画面を使えません。サーバーを再起動して、この版の DLL を注入してください。";
    else if (!server_rooted()) emptyText = (g_rootUnsupported || g_rootForeign) ? std::wstring(unrooted_reason())
        : std::wstring(L"サーバーに設定フォルダーを教えられていないため、連携プラグインの画面を使えません。次の接続で再試行します。");
    else if (!g_pluginSnapshotReady) emptyText = L"状態を取得できません。設定と診断の操作を停止しています。";
    else if (!pluginsEnabled && g_pluginPages.empty()) emptyText = L"起動設定で連携プラグインの読み込みが無効です。";
    else if (g_pluginPages.empty()) emptyText = L"読み込まれた連携プラグインはありません。";
    set(ID_PLUGIN_EMPTY, emptyText);
    bool showEmpty = !g_selectedPlugin || !pageAvailable;
    ShowWindow(H(ID_PLUGIN_EMPTY), topVisible && showEmpty ? SW_SHOW : SW_HIDE);
    ShowWindow(H(ID_PLUGIN_TABS), topVisible && !g_pluginPages.empty() ? SW_SHOW : SW_HIDE);
    ShowWindow(H(ID_PLUGIN_AREA), topVisible && !showEmpty ? SW_SHOW : SW_HIDE);

    for (auto& owned : g_pluginPages) {
        PluginPage& page = *owned;
        bool justCreated = false;
        if (!pageAvailable || !plugin_usable(page)) {
            page.view.set_connected(false); page.view.set_visible(false);
        }
        if (pageAvailable && plugin_usable(page)) {
            std::string configSnapshot = plugin_config_snapshot(page.id);
            if (!configSnapshot.empty()) {
                SwPluginGuiSnapshot snapshot = plugin_snapshot(page, configSnapshot);
                if (!page.attempted && topVisible && &page == g_selectedPlugin) {
                    page.attempted = true;
                    page.view.configure(&g_c, g_wnd, &g_ipcBusy, &g_uiInputDispatch,
                        &g_pluginRefreshPending, g_pluginRefreshMessage, nullptr, plugin_gui_log);
                    page.view.set_pending_store(&g_pendingSaves);
                    page.loadState = page.view.load(gui_exe_dir() + L"\\plugins", page.itemJson);
                    if (page.loadState == plugin_gui::LoadState::failed) page.guiIssue = page.view.error;
                    if (page.loadState == plugin_gui::LoadState::ready) {
                        page.view.set_snapshot(page.itemJson, configSnapshot, g_instance, server_plugins_folder());
                        if (!page.view.create_view(H(ID_PLUGIN_AREA), plugin_gui_layout(), snapshot)) {
                            page.guiIssue = page.view.error; page.view.shutdown(); page.loadState = plugin_gui::LoadState::failed;
                        } else justCreated = true;
                    }
                }
                if (page.view.is_created()) {
                    bool instanceChanged = page.view.instance != g_instance;
                    if (instanceChanged && page.view.is_connected()) page.view.set_connected(false);
                    page.view.set_snapshot(page.itemJson, configSnapshot, g_instance, server_plugins_folder());
                    if (!page.view.is_connected()) page.view.set_connected(true);
                    if (!justCreated && !page.view.update(snapshot, g_instance) && !page.view.error.empty()) {
                        page.guiIssue = page.view.error; page.view.shutdown(); page.loadState = plugin_gui::LoadState::failed;
                    }
                    if (page.view.is_created()) {
                        page.view.set_visible(topVisible && &page == g_selectedPlugin);
                        if (!page.view.error.empty()) {
                            page.guiIssue = page.view.error; page.view.shutdown(); page.loadState = plugin_gui::LoadState::failed;
                        }
                    }
                }
            } else {
                page.view.set_connected(false); page.view.set_visible(false);
            }
        }
    }
    bool customView = pageAvailable && g_selectedPlugin && plugin_usable(*g_selectedPlugin) && g_selectedPlugin->view.is_created();
    show_generic_controls(topVisible && !showEmpty && !customView);
    if (!topVisible || showEmpty || !g_selectedPlugin) { lv_fill(H(ID_PLUGIN_LV), {}); return; }
    render_plugin_page(*g_selectedPlugin, pageAvailable && g_selectedPlugin && plugin_usable(*g_selectedPlugin) && !customView);
}

static void render_status() {
    const char* o = g_status.c_str();
    bool up = g_dllUp;
    render_chips();
    EnableWindow(H(ID_RELAY_BTN), up && g_hooked);
    set(ID_RELAY_BTN, !up ? L"同期改善を開始" : g_relay ? L"同期改善を停止" : L"同期改善を開始");
    render_plugin_tab();
    if (!up) { set(ID_TRAFFIC_TXT, L"通信量: —"); set(ID_WALK_TXT, L"解析率: —"); return; }
    const char* walk = json::find_value(o, "walk"); const char* inj = json::find_value(o, "inject");
    double t8 = walk ? N(walk, "type8") : 0, full = walk ? N(walk, "full") : 0;
    set(ID_TRAFFIC_TXT, fmtw(L"通信量: ゲーム本来 %s/s  +  同期追加 %s/s   （追加合計 %s, 追記 %.0f / 書換 %.0f レコード）",
        bytesw(g_rateSend).c_str(), bytesw(g_rateInj).c_str(), bytesw(inj ? N(inj, "bytes") : 0).c_str(),
        inj ? N(inj, "appended") : 0, inj ? N(inj, "rewritten") : 0));
    set(ID_WALK_TXT, fmtw(L"解析率: %.2f%%  (%.0f / %.0f パケット解析成功、失敗 %.0f、ダンプ %.0f)   プレイヤー %.0f   車両 %.0f",
        t8 ? 100.0 * full / t8 : 0, full, t8, t8 - full, walk ? N(walk, "dumped") : 0, N(o, "peerCount"), N(o, "vehicleCount")));
}

// Client sync report for one peers[] entry (sync{} from the 1 Hz 0x34 heartbeat, see ipc-protocol.md):
// behind = "+N f" frames behind as the client reports it (what the in-game player list shows),
// lag = server tick - client tick, tps = client sim rate. All "-" once the heartbeat is stale.
struct SyncCells { std::wstring behind = L"-", lag = L"-", tps = L"-"; };
static SyncCells sync_cells(const char* p, double now) {
    SyncCells c;
    const char* sy = json::find_value(p, "sync");
    if (!sy || now - N(sy, "hbMs") >= 3000) return c;
    c.behind = N(sy, "clientTick") ? fmtw(L"+%.0ff", N(sy, "framesBehind")) : L"読込中";
    c.lag = fmtw(L"%.0f", N(sy, "tickLag"));
    c.tps = fmtw(L"%.0f", N(sy, "clientTps"));
    return c;
}

static void render_debug() {
    if (!g_debugUi) return;
    const char* o = g_peersJson.c_str();
    double now = N(o, "nowMs");
    std::vector<std::vector<std::wstring>> rows;
    json::for_each_elem(json::find_value(o, "peers"), [&](const char* p) {
        uint64_t id = 0; json::get_u64(p, "steamId", id);
        double ago = (now - N(p, "lastSeenMs")) / 1000;
        if (ago > kPeerDropSec) return;
        double pos[3] = {0,0,0}; bool hasPos = json::arr_nums(json::find_value(p, "pos"), pos, 3) == 3;
        SyncCells sc = sync_cells(p, now);
        rows.push_back({ W(std::to_string(id)), name_of(id), sc.behind, sc.lag, sc.tps, hasPos ?fmtw(L"%.0f, %.0f, %.0f", pos[0], pos[1], pos[2]) : L"-" });
    });
    lv_fill(H(ID_DBG_LV), rows);
    bool sel = ListView_GetNextItem(H(ID_DBG_LV), -1, LVNI_SELECTED) >= 0;
    for (int id : { ID_DBG_HOLD, ID_DBG_RELEASE, ID_DBG_NUDGE_TP, ID_DBG_NUDGE_TILE, ID_DBG_NUDGE_UNLOAD, ID_DBG_NUDGE_RELOAD }) EnableWindow(H(id), g_dllUp && g_hooked && sel);
    EnableWindow(H(ID_DBG_DLL_UNLOAD), g_dllUp);
    set(ID_DBG_LBL, g_dllUp ? fmtw(L"プレイヤー (%d) — 操作対象を選択", (int)rows.size()) : L"プレイヤー — DLL 未接続");
}
// The selected debug-tab peer as a JSON fragment for debug.* requests ("" when nothing is selected).
static std::string debug_peer() {
    int i = ListView_GetNextItem(H(ID_DBG_LV), -1, LVNI_SELECTED);
    if (i < 0) return "";
    wchar_t id[32]; lv_get(H(ID_DBG_LV), i, 0, id, 32);
    char a[32]; WideCharToMultiByte(CP_UTF8, 0, id, -1, a, 32, nullptr, nullptr);
    return std::string("\"peer\":") + a;
}
static void debug_cmd(const char* cmd, const std::string& extra) {
    std::string peer = debug_peer();
    if (peer.empty()) { set(ID_DBG_RESULT, L"プレイヤーを選択してください"); return; }
    std::string r = ipc(cmd, peer + extra);
    set(ID_DBG_RESULT, W(std::string(cmd) + " -> " + (r.empty() ? "(no reply)" : r)));
}

static void render_peers() {
    const char* o = g_peersJson.c_str();
    double now = N(o, "nowMs"); double dt = (g_prevMs && now > g_prevMs) ? (now - g_prevMs) / 1000.0 : 0;
    std::vector<std::vector<std::wstring>> rows;
    double totS = 0, totI = 0;
    g_names.clear();
    json::for_each_elem(json::find_value(o, "peers"), [&](const char* p) {
        uint64_t id = 0; json::get_u64(p, "steamId", id);
        std::string ids = std::to_string(id), nm = Sx(p, "name");
        if (!nm.empty()) g_names[id] = W(nm);
        double sb = N(p, "sendBytes"), ib = N(p, "injBytes"), rb = N(p, "recvBytes"), t8 = N(p, "type8"), wf = N(p, "walkFull");
        Prev& pv = g_prevPeer[ids];
        double vs = dt ? (sb - pv.sendBytes) / dt : 0, vi = dt ? (ib - pv.injBytes) / dt : 0, vr = dt ? (rb - pv.recvBytes) / dt : 0;
        pv = { sb, ib, rb }; totS += sb; totI += ib;
        double ago = (now - N(p, "lastSeenMs")) / 1000;
        if (ago > kPeerDropSec) return;                      // long gone: hide (the DLL keeps the counters)
        bool conn = B(p, "connected");
        double t3 = N(p, "type3"), rwf = N(p, "rwalkFull"), pos[3] = {0,0,0};
        bool hasPos = json::arr_nums(json::find_value(p, "pos"), pos, 3) == 3;
        SyncCells sc = sync_cells(p, now);
        rows.push_back({ name_of(id), W(ids), conn ? L"接続中" : L"切断", sc.behind, sc.lag, sc.tps,bytesw(vs) + L"/s", bytesw(vi) + L"/s", bytesw(vr) + L"/s",
                         fmtw(L"%.1f%%", t8 ? 100.0 * wf / t8 : 0), fmtw(L"%.1f%%", t3 ? 100.0 * rwf / t3 : 0),
                         hasPos ? fmtw(L"%.0f, %.0f, %.0f", pos[0], pos[1], pos[2]) : L"-",
                         fmtw(L"%.0f", N(p, "vehicles")), fmtw(L"%.0f 秒前", ago) });
    });
    if (dt) { g_rateSend = (totS - g_prevTotal.sendBytes) / dt; g_rateInj = (totI - g_prevTotal.injBytes) / dt; }
    g_prevTotal = { totS, totI, 0 }; g_prevMs = now;
    lv_fill(H(ID_PEERS_LV), rows);
    set(ID_PEERS_LBL, fmtw(L"参加プレイヤー (%d)", (int)rows.size()));
}

static void render_vehicles() {
    if (!g_showVeh) { lv_fill(H(ID_VEH_LV), {}); set(ID_VEH_LBL, L"車両一覧は非表示です（デバッグ用）"); return; }
    const char* o = g_vehJson.c_str();
    std::vector<std::vector<std::wstring>> rows;
    json::for_each_elem(json::find_value(o, "vehicles"), [&](const char* v) {
        double pos[3] = {0,0,0};
        json::arr_nums(json::find_value(v, "pos"), pos, 3);
        double sg = N(v, "srcGap"), grp;
        bool hasGrp = json::get_num(v, "group", grp);
        std::wstring feeds; int nf = 0; double minGap = 1e9;
        json::for_each_elem(json::find_value(v, "feeds"), [&](const char* f) {
            uint64_t id = 0; json::get_u64(f, "steamId", id); double g = N(f, "gap");
            if (g < minGap) minGap = g; nf++;
            if (!feeds.empty()) feeds += L", ";
            auto it = g_names.find(id);
            feeds += (it != g_names.end() ? it->second + fmtw(L":%.0f", g) : fmtw(L"%llu:%.0f", (unsigned long long)id, g)) + (B(f, "relayed") ? L"*" : L"");
        });
        rows.push_back({ fmtw(L"%.0f", N(v, "id")), hasGrp ? fmtw(L"%.0f", grp) : L"不明", fmtw(L"%.0f, %.0f, %.0f", pos[0], pos[1], pos[2]),
                         sg > 0 ? fmtw(L"%.0f", sg) : L"-", fmtw(L"%d", nf), feeds });
    });
    lv_fill(H(ID_VEH_LV), rows);
    set(ID_VEH_LBL, fmtw(L"車両 (%d)  — グループ: 注入前スポーンは不明 / I_src: 最密な更新間隔tick / 受信者: 名前(不明ならSteamID):間隔tick（*=中継中）", (int)rows.size()));
}

static void render_log() {
    EnableWindow(H(ID_CAP_COPY), !g_lastCap.empty());
    if (!g_dllUp) {
        set(ID_CAP_TXT, g_lastCap.empty() ? L"通信キャプチャ: —（注入後に操作できます）" : L"通信キャプチャ: —（最後のファイル: " + g_lastCap + L"）");
        set(ID_LOG_TXT, L""); EnableWindow(H(ID_CAP_START), false); EnableWindow(H(ID_CAP_STOP), false); EnableWindow(H(ID_CAP_MARK), false); return;
    }
    const char* o = g_status.c_str();
    if (g_capturing) { std::string cf = Sx(o, "captureFile"); if (!cf.empty()) g_lastCap = W(cf); }
    set(ID_CAP_TXT, g_capturing ? L"通信キャプチャ中: " + g_lastCap + fmtw(L"  (%s)", bytesw(N(o, "captureBytes")).c_str())
                  : g_lastCap.empty() ? L"通信キャプチャ: 停止中" : L"通信キャプチャ: 停止中（最後のファイル: " + g_lastCap + L"）");
    set(ID_LOG_TXT, L"ログ: " + W(Sx(o, "logFile")));
    EnableWindow(H(ID_CAP_START), true); EnableWindow(H(ID_CAP_STOP), g_capturing); EnableWindow(H(ID_CAP_MARK), g_capturing);
}
static void copy_text(const std::wstring& t) {
    if (!OpenClipboard(g_wnd)) return;
    EmptyClipboard();
    HGLOBAL h = GlobalAlloc(GMEM_MOVEABLE, (t.size() + 1) * sizeof(wchar_t));
    if (h) { memcpy(GlobalLock(h), t.c_str(), (t.size() + 1) * sizeof(wchar_t)); GlobalUnlock(h); SetClipboardData(CF_UNICODETEXT, h); }
    CloseClipboard();
}

// ---------------------------------------------------------------- polling
static const wchar_t* kDeniedMsg =
    L"サーバーへの組み込みが拒否されました（権限不足）。\n"
    L"サーバー（server64.exe）が管理者権限で動いている可能性があります。\n"
    L"SWMultiSync.exe を右クリック →「管理者として実行」で起動し直してください。";
static DWORD g_deniedPid = 0;   // auto-inject retries every poll: show the dialog once per server process

static void poll() {
    const bool linkedBefore = g_c.connected();   // before this poll's requests: a connection made now is a new one
    DWORD pid = injector::find_pid("server64.exe");
    if (pid && injector::has_module(pid, "swhook.dll")) g_injectedPid = pid;   // however it got there
    else if (pid && g_autoInject && pid != g_injectedPid) {
        std::string err; bool denied = false;
        if (injector::inject(pid, g_dllPath, err, &denied) != injector::Failed) g_injectedPid = pid;
        if (denied) {
            g_lastErr = L"組み込み失敗: 権限不足。GUIを管理者として実行してください";
            if (g_deniedPid != pid) { g_deniedPid = pid; MessageBoxW(g_wnd, kDeniedMsg, L"SWMultiSync", MB_ICONWARNING); }
        } else if (!err.empty()) g_lastErr = W(err);         // result shows up via the status line
    }
    if (!pid) { g_c.close(); g_port = config::g_cfg.ipcPort; }   // server gone: next DLL will use the ini's port
    std::string st = pid ? ipc("status") : "";
    bool wasUp = g_dllUp;
    const link_state::Flags flags = link_state::from_status(ipc_ok(st), st);
    g_dllUp = flags.dllUp; g_hooked = flags.hooked; g_relay = flags.relay; g_capturing = flags.capturing;
    if (g_dllUp) {
        g_status = st;
        const std::string statusInstance = Sx(st.c_str(), "instance");
        g_dllVersion = Sx(st.c_str(), "version");
        // Before any other settings request: tell the server this GUI's folder (config.root), once per server instance.
        // Until it confirms, the plug-in screens stay off and nothing is saved (server_rooted).
        bool taughtNow = false;
        const link_state::Root root = link_state::root_state(statusInstance, Sx(st.c_str(), "configDir"), g_rootedInstance,
                                                             gui_settings_folder());
        g_rootUnsupported = root.unsupported;
        g_rootForeign = root.foreign;
        if (root.teach) {
            g_rootedInstance.clear();
            taughtNow = plugin_gui::teach_config_root(g_c, gui_settings_folder(), statusInstance, &g_ipcBusy);
            if (taughtNow) g_rootedInstance = statusInstance;
        }
        const bool rooted = !statusInstance.empty() && g_rootedInstance == statusInstance && !g_rootForeign;
        // Saved settings the server has not confirmed are re-read: at once when the connection came up (or the server was taught
        // its folder now), and while connected on a growing wait (g_retryBackoff) after a failed round.
        plugin_gui::retry_connected(g_pendingSaves, g_c, statusInstance, offline_folder(), &g_ipcBusy, rooted,
                                    !linkedBefore || taughtNow, g_retryBackoff, GetTickCount64());
        std::string cf = ipc("config.get");
        const std::string configInstance = Sx(cf.c_str(), "instance");
        g_instance = statusInstance;
        g_pluginSnapshotReady = rooted && statusInstance == configInstance && ipc_ok(cf);
        if (g_pluginSnapshotReady) g_cfgJson = cf; else g_cfgJson.clear();
        std::string p = ipc("peers.get"); if (ipc_ok(p)) g_peersJson = p;
        if (g_showVeh) { std::string v = ipc("vehicles.get"); if (ipc_ok(v)) g_vehJson = v; }
        if (!wasUp) refresh_config();          // came up: switch the settings view to live values
    } else {
        g_pluginSnapshotReady = false; g_instance.clear(); g_cfgJson.clear(); g_rootedInstance.clear();
        g_rootForeign = g_rootUnsupported = false;
        g_status.clear(); g_peersJson.clear(); g_vehJson.clear(); g_prevPeer.clear(); g_prevMs = 0; g_rateSend = g_rateInj = 0;
        if (wasUp) refresh_config();           // went down: fall back to the ini view
        refresh_offline_plugins(wasUp);        // plug-ins and their INI files without the server (DLLs rescanned on the stop)
    }
    render_header(); render_peers(); render_vehicles(); render_status(); render_log(); render_debug();
}

// ---------------------------------------------------------------- UI build
static void show_tab(int t) {
    for (int i = 0; i < kTabs; i++) for (HWND c : g_tabCtl[i]) ShowWindow(c, i == t ? SW_SHOW : SW_HIDE);
    if (t != kPluginTab) hide_plugin_views();
    else render_plugin_tab();
}
// Developer switch (swhook.ini debugUi): add or remove the debug page from the tab control. It is
// always the last page, so the page indices of the normal tabs never move.
static void set_debug_ui(bool on) {
    if (on == g_debugUi) return;
    g_debugUi = on;
    if (on) { TCITEMW it{}; it.mask = TCIF_TEXT; it.pszText = (LPWSTR)L"デバッグ"; SendMessageW(g_tab, TCM_INSERTITEMW, kDebugTab, (LPARAM)&it); }
    else {
        if (TabCtrl_GetCurSel(g_tab) == kDebugTab) { TabCtrl_SetCurSel(g_tab, 0); show_tab(0); }
        SendMessageW(g_tab, TCM_DELETEITEM, kDebugTab, 0);
    }
    // Adding/removing an item repaints the whole tab control over the page controls (they are its
    // siblings, below it in z-order), so repaint the current page on top again.
    int cur = TabCtrl_GetCurSel(g_tab);
    if (cur >= 0 && cur < kTabs) for (HWND c : g_tabCtl[cur]) RedrawWindow(c, nullptr, nullptr, RDW_INVALIDATE | RDW_ERASE | RDW_FRAME | RDW_ALLCHILDREN);
}

static void build_ui() {
    // header
    g_tab = mk(L"SysTabControl32", L"", WS_TABSTOP | WS_CLIPSIBLINGS, 12, 10, 888, 610, ID_TAB);
    const wchar_t* names[] = { L"状態", L"設定", L"起動・注入", L"ログ・キャプチャ", L"連携プラグイン" };
    for (int i = 0; i < kTabs - 1; i++) { TCITEMW it{}; it.mask = TCIF_TEXT; it.pszText = (LPWSTR)names[i]; SendMessageW(g_tab, TCM_INSERTITEMW, i, (LPARAM)&it); }
    const int X = 24, Y = 42, WID = 864;   // page area

    // --- status tab
    // injection: server / DLL state, inject button, auto-inject, and the note that belongs with them
    mk(L"STATIC", L"", 0, X, Y, 440, 20, ID_SERVER_TXT, 0);
    mk(L"STATIC", L"", 0, X, Y + 22, 440, 20, ID_DLL_TXT, 0);
    mk(L"BUTTON", L"今すぐ注入", WS_TABSTOP | BS_PUSHBUTTON, X + 460, Y - 2, 110, 26, ID_INJECT_BTN, 0);
    mk(L"BUTTON", L"サーバー起動を検出したら自動で注入", WS_TABSTOP | BS_AUTOCHECKBOX, X + 580, Y, 284, 22, ID_AUTO_CHK, 0);
    mk(L"STATIC", L"※ 一度注入すればこの画面を閉じても効き続けます（サーバーを終了するまで）", 0, X, Y + 44, WID, 18, ID_RELAY_NOTE, 0);
    mk(L"STATIC", L"", SS_ETCHEDHORZ, X, Y + 70, WID, 2, ID_INJ_SEP, 0);
    // state rows (one per item, every possible state shown, current one highlighted); the toggle sits beside the 同期改善 row
    for (int r = 0; r < kRowCount; r++) {
        int ry = Y + 80 + r * 28;
        mk(L"STATIC", kRows[r].label, SS_CENTERIMAGE, X, ry, 80, 24, r == 0 ? ID_STATE_LBL : 0, 0);
        for (int i = 0; i < (int)kRows[r].states.size(); i++) {
            int id = kChipBase + r * 10 + i;
            mk(L"STATIC", kRows[r].states[i].first, SS_CENTER | SS_CENTERIMAGE | WS_BORDER, X + 84 + i * 96, ry, 90, 24, id, 0);
            g_chip[id] = CH_OFF;
        }
    }
    HWND rb = mk(L"BUTTON", L"同期改善を開始", WS_TABSTOP | BS_PUSHBUTTON, X + WID - 200, Y + 76, 200, 32, ID_RELAY_BTN, 0);
    SendMessageW(rb, WM_SETFONT, (WPARAM)g_fontBig, TRUE);
    mk(L"STATIC", L"", 0, X, Y + 140, WID, 18, ID_TRAFFIC_TXT, 0);
    mk(L"STATIC", L"", 0, X, Y + 160, WID, 18, ID_WALK_TXT, 0);
    mk(L"STATIC", L"参加プレイヤー", 0, X, Y + 184, 400, 18, ID_PEERS_LBL, 0);
    HWND pl = mk(L"SysListView32", L"", WS_TABSTOP | LVS_REPORT | LVS_SINGLESEL | LVS_NOSORTHEADER, X, Y + 204, WID, 170, ID_PEERS_LV, 0, WS_EX_CLIENTEDGE);
    lv_cols(pl, { {L"名前", 110}, {L"SteamID", 125}, {L"状態", 50}, {L"遅延(申告)", 70}, {L"tick差", 50}, {L"TPS", 40},{L"送信/s", 70}, {L"同期追加/s", 75}, {L"受信/s", 70}, {L"解析率", 55}, {L"受信解析率", 70}, {L"位置 (x, y, z)", 140}, {L"車両", 40},{L"最終通信", 60} });
    mk(L"STATIC", L"車両", 0, X, Y + 384, 640, 18, ID_VEH_LBL, 0);
    mk(L"BUTTON", L"車両一覧を表示（デバッグ用）", WS_TABSTOP | BS_AUTOCHECKBOX, X + WID - 220, Y + 382, 220, 22, ID_VEH_CHK, 0);
    HWND vl = mk(L"SysListView32", L"", WS_TABSTOP | LVS_REPORT | LVS_SINGLESEL | LVS_NOSORTHEADER, X, Y + 404, WID, 166, ID_VEH_LV, 0, WS_EX_CLIENTEDGE);
    lv_cols(vl, { {L"ID", 50}, {L"グループ", 60}, {L"位置 (x, y, z)", 210}, {L"I_src", 50}, {L"受信者数", 60}, {L"受信者 (名前:間隔、*=中継中)", 400} });

    // --- settings tab
    mk(L"STATIC", L"項目をクリックして値を編集し「適用」。適用した値は稼働中すぐ効きます。「iniに保存」で次回以降にも引き継がれます。",
       0, X, Y, WID, 18, ID_CFG_NOTE, 1);
    HWND cl = mk(L"SysListView32", L"", WS_TABSTOP | LVS_REPORT | LVS_SINGLESEL | LVS_SHOWSELALWAYS | LVS_NOSORTHEADER, X, Y + 24, WID, 380, ID_CFG_LV, 1, WS_EX_CLIENTEDGE);
    lv_cols(cl, { {L"項目", 150}, {L"値", 70}, {L"初期値", 70}, {L"説明", 560} });
    mk(L"STATIC", L"（項目を選択）", 0, X, Y + 416, 150, 22, ID_CFG_NAME, 1);
    mk(L"EDIT", L"", WS_TABSTOP | ES_AUTOHSCROLL, X + 156, Y + 413, 120, 24, ID_CFG_EDIT, 1, WS_EX_CLIENTEDGE);
    mk(L"BUTTON", L"適用", WS_TABSTOP | BS_PUSHBUTTON, X + 284, Y + 412, 80, 26, ID_CFG_APPLY, 1);
    mk(L"BUTTON", L"初期値に戻す", WS_TABSTOP | BS_PUSHBUTTON, X + 372, Y + 412, 110, 26, ID_CFG_DEFAULT, 1);
    mk(L"STATIC", L"", 0, X, Y + 444, WID, 18, ID_CFG_HELP, 1);
    mk(L"BUTTON", L"iniに保存", WS_TABSTOP | BS_PUSHBUTTON, X + WID - 240, Y + 412, 110, 26, ID_CFG_SAVE, 1);
    mk(L"BUTTON", L"iniを再読込", WS_TABSTOP | BS_PUSHBUTTON, X + WID - 120, Y + 412, 110, 26, ID_CFG_RELOAD, 1);

    // --- startup tab (swhook.ini, read/written by the GUI itself)
    mk(L"STATIC", L"ここは swhook.ini の起動時設定です。サーバー稼働中に変えても効かず、次に注入したときから有効になります。", 0, X, Y, WID, 18, ID_ST_NOTE, 2);
    mk(L"BUTTON", L"注入した時点で同期改善を ON にする (relay)", WS_TABSTOP | BS_AUTOCHECKBOX, X, Y + 30, WID, 22, ID_ST_RELAY, 2);
    mk(L"STATIC", L"制御ポート (ipcPort) 127.0.0.1:", 0, X, Y + 64, 220, 22, ID_ST_PORT_LBL, 2);
    mk(L"EDIT", L"", WS_TABSTOP | ES_NUMBER, X + 226, Y + 61, 90, 24, ID_ST_PORT, 2, WS_EX_CLIENTEDGE);
    mk(L"BUTTON", L"iniに保存", WS_TABSTOP | BS_PUSHBUTTON, X, Y + 98, 110, 26, ID_ST_SAVE, 2);
    mk(L"STATIC", L"", 0, X, Y + 138, WID, 18, ID_ST_DLL, 2);
    mk(L"STATIC", L"", 0, X, Y + 158, WID, 18, ID_ST_INI, 2);
    mk(L"BUTTON", L"開発者向け「デバッグ」タブを表示する (debugUi) — 通信遮断・テレポート等の実験操作。通常利用では OFF", WS_TABSTOP | BS_AUTOCHECKBOX, X, Y + 200, WID, 22, ID_ST_DEBUG, 2);
    mk(L"BUTTON", L"起動時に plugins\\ の連携プラグインを読み込む (pluginsEnabled)", WS_TABSTOP | BS_AUTOCHECKBOX, X, Y + 230, WID, 22, ID_ST_PLUGINS, 2);

    // --- plug-in sub-tabs and a shared page host. The generic view remains visible when a DLL
    // has no GUI entry, fails the local match, or is disabled/isolated.
    mk(L"STATIC", L"", WS_CLIPCHILDREN, X, Y + 34, WID, 460, ID_PLUGIN_AREA, kPluginTab, WS_EX_CONTROLPARENT);
    // The main tab control (WS_CLIPSIBLINGS, created first) sits above its later siblings, and this
    // strip clips itself against it, so without HWND_TOP the sub-tabs are never drawn.
    HWND subTabs = mk(L"SysTabControl32", L"", WS_TABSTOP | WS_CLIPSIBLINGS, X, Y, WID, 32, ID_PLUGIN_TABS, kPluginTab);
    SetWindowPos(subTabs, HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    mk(L"STATIC", L"", SS_EDITCONTROL | SS_LEFT, X, Y + 40, WID, 58, ID_PLUGIN_STATE, kPluginTab);
    // Status rows: 7 lines show at once; the ABI allows 16 rows plus 16 dependencies, so the rest scroll.
    mk(L"EDIT", L"", ES_MULTILINE | ES_READONLY | ES_AUTOVSCROLL | WS_VSCROLL, X, Y + 100, WID, 136, ID_PLUGIN_ROWS, kPluginTab);
    HWND ml = mk(L"SysListView32", L"", WS_TABSTOP | LVS_REPORT | LVS_SINGLESEL | LVS_SHOWSELALWAYS | LVS_NOSORTHEADER, X, Y + 242, WID, 148, ID_PLUGIN_LV, kPluginTab, WS_EX_CLIENTEDGE);
    lv_cols(ml, { {L"設定キー", 220}, {L"値", 100}, {L"型", 80}, {L"説明", 440} });
    // bool settings get a check box (click = config.set); the others keep the edit box below
    ListView_SetExtendedListViewStyle(ml, LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER | LVS_EX_CHECKBOXES);
    mk(L"STATIC", L"（設定を選択）", 0, X, Y + 398, 220, 22, ID_PLUGIN_NAME, kPluginTab);
    mk(L"EDIT", L"", WS_TABSTOP | ES_AUTOHSCROLL, X + 228, Y + 395, 150, 24, ID_PLUGIN_EDIT, kPluginTab, WS_EX_CLIENTEDGE);
    mk(L"BUTTON", L"適用", WS_TABSTOP | BS_PUSHBUTTON, X + 388, Y + 394, 80, 26, ID_PLUGIN_APPLY, kPluginTab);
    mk(L"STATIC", L"", SS_EDITCONTROL | SS_LEFT, X, Y + 428, WID, 44, ID_PLUGIN_HELP, kPluginTab);
    mk(L"STATIC", L"", SS_CENTER | SS_CENTERIMAGE, X, Y + 216, WID, 36, ID_PLUGIN_EMPTY, kPluginTab);

    // --- debug tab (developer only; the page always exists, its tab item only while debugUi=1)
    mk(L"STATIC", L"フリーズ調査用の実験操作です。実プレイヤーの受信内容を変えるので、了解を得た相手にだけ使ってください。操作はすべて captures\\*.log に記録されます。",
       0, X, Y, WID, 18, ID_DBG_NOTE, kDebugTab);
    mk(L"STATIC", L"プレイヤー", 0, X, Y + 26, WID, 18, ID_DBG_LBL, kDebugTab);
    HWND dl = mk(L"SysListView32", L"", WS_TABSTOP | LVS_REPORT | LVS_SINGLESEL | LVS_SHOWSELALWAYS | LVS_NOSORTHEADER, X, Y + 46, WID, 200, ID_DBG_LV, kDebugTab, WS_EX_CLIENTEDGE);
    lv_cols(dl, { {L"SteamID", 140}, {L"名前", 110}, {L"遅延(申告)", 70}, {L"tick差", 50}, {L"TPS", 40}, {L"位置 (x, y, z)", 150} });
    mk(L"STATIC", L"通信遮断 (debug.hold)：このプレイヤー宛の送信を指定 ms 間すべて棄却（再送しない）。同期の穴に対する挙動の実験用。", 0, X, Y + 258, WID, 18, ID_DBG_HOLD_LBL, kDebugTab);
    mk(L"EDIT", L"5000", WS_TABSTOP | ES_NUMBER, X, Y + 280, 80, 24, ID_DBG_HOLD_MS, kDebugTab, WS_EX_CLIENTEDGE);
    mk(L"BUTTON", L"遮断開始 (ms)", WS_TABSTOP | BS_PUSHBUTTON, X + 88, Y + 279, 130, 26, ID_DBG_HOLD, kDebugTab);
    mk(L"BUTTON", L"今すぐ解放", WS_TABSTOP | BS_PUSHBUTTON, X + 226, Y + 279, 110, 26, ID_DBG_RELEASE, kDebugTab);
    mk(L"STATIC", L"緩和プローブ (debug.nudge)：次の tick メッセージに 1 回だけレコードを追加。止まったプレイヤーに試し、復帰するか観察。", 0, X, Y + 318, WID, 18, ID_DBG_NUDGE_LBL, kDebugTab);
    mk(L"BUTTON", L"テレポート (0x5E, 現在位置へ)", WS_TABSTOP | BS_PUSHBUTTON, X, Y + 340, 220, 26, ID_DBG_NUDGE_TP, kDebugTab);
    mk(L"BUTTON", L"タイル再ロード (0x45, 現在タイル)", WS_TABSTOP | BS_PUSHBUTTON, X + 228, Y + 340, 230, 26, ID_DBG_NUDGE_TILE, kDebugTab);
    mk(L"BUTTON", L"タイルアンロード (0x46, 現在タイル)", WS_TABSTOP | BS_PUSHBUTTON, X + 466, Y + 340, 240, 26, ID_DBG_NUDGE_UNLOAD, kDebugTab);
    mk(L"BUTTON", L"タイル再ロード (0x46 → 0.5 秒後 0x45)", WS_TABSTOP | BS_PUSHBUTTON, X, Y + 372, 260, 26, ID_DBG_NUDGE_RELOAD, kDebugTab);
    mk(L"BUTTON", L"DLL をアンロード (swctl unload)", WS_TABSTOP | BS_PUSHBUTTON, X + 604, Y + 372, 260, 26, ID_DBG_DLL_UNLOAD, kDebugTab);
    mk(L"STATIC", L"", 0, X, Y + 410, WID, 36, ID_DBG_RESULT, kDebugTab);

    // --- log tab
    mk(L"BUTTON", L"ログファイルを書く (log) — captures\\session_<日時>.log。起動・設定変更・同期統計などのイベントを記録", WS_TABSTOP | BS_AUTOCHECKBOX, X, Y, WID, 22, ID_LOGPKT_CHK, 3);
    mk(L"BUTTON", L"解析に失敗したパケットを記録する (dumpWalkFail) — captures\\walkfail_<日時>.swcap に1セッション1ファイル", WS_TABSTOP | BS_AUTOCHECKBOX, X, Y + 26, WID, 22, ID_DUMPWF_CHK, 3);
    mk(L"STATIC", L"　　1セッションあたりの保存上限 (dumpWalkFailMax):", 0, X, Y + 52, 330, 22, ID_DUMPMAX_LBL, 3);
    mk(L"EDIT", L"", WS_TABSTOP | ES_NUMBER, X + 336, Y + 49, 80, 24, ID_DUMPMAX, 3, WS_EX_CLIENTEDGE);
    mk(L"BUTTON", L"適用", WS_TABSTOP | BS_PUSHBUTTON, X + 424, Y + 48, 70, 26, ID_DUMPMAX_APPLY, 3);
    mk(L"BUTTON", L"注入した時点で通信キャプチャ (.swcap) を開始する (capture) — 通常は OFF。調査依頼時のみ", WS_TABSTOP | BS_AUTOCHECKBOX, X, Y + 92, WID, 22, ID_CAP_AUTO, 3);
    mk(L"STATIC", L"", 0, X, Y + 122, WID, 18, ID_CAP_TXT, 3);
    mk(L"BUTTON", L"キャプチャ開始（新規ファイル）", WS_TABSTOP | BS_PUSHBUTTON, X, Y + 146, 180, 26, ID_CAP_START, 3);
    mk(L"BUTTON", L"キャプチャ停止", WS_TABSTOP | BS_PUSHBUTTON, X + 190, Y + 146, 100, 26, ID_CAP_STOP, 3);
    mk(L"BUTTON", L"マーカーを打つ", WS_TABSTOP | BS_PUSHBUTTON, X + 300, Y + 146, 120, 26, ID_CAP_MARK, 3);
    mk(L"BUTTON", L"ファイル名をコピー", WS_TABSTOP | BS_PUSHBUTTON, X + 430, Y + 146, 150, 26, ID_CAP_COPY, 3);
    mk(L"STATIC", L"", 0, X, Y + 184, WID, 18, ID_LOG_TXT, 3);
    mk(L"BUTTON", L"captures フォルダを開く", WS_TABSTOP | BS_PUSHBUTTON, X, Y + 208, 180, 26, ID_OPEN_DIR, 3);
    mk(L"STATIC", L"上のログ設定は稼働中すぐ効き、「設定」タブの「iniに保存」で次回以降にも残ります。不具合報告のときは captures フォルダ内の .log（と必要なら .swcap）を送ってください。",
       0, X, Y + 248, WID, 36, ID_LOG_NOTE, 3);
    position_plugin_children();
    show_tab(0);
}

static void on_command(int id) {
    switch (id) {
    case ID_INJECT_BTN: {
        DWORD pid = injector::find_pid("server64.exe");
        if (!pid) { MessageBoxW(g_wnd, L"server64.exe が起動していません。", L"SWMultiSync", MB_ICONINFORMATION); return; }
        std::string err; bool denied = false; injector::Result r = injector::inject(pid, g_dllPath, err, &denied);
        if (denied) MessageBoxW(g_wnd, kDeniedMsg, L"SWMultiSync", MB_ICONWARNING);
        else if (r == injector::Failed) MessageBoxW(g_wnd, (L"注入に失敗しました:\n" + W(err)).c_str(), L"SWMultiSync", MB_ICONERROR);
        poll(); break; }
    case ID_RELAY_BTN: ipc("relay.set", g_relay ? "\"enabled\":false" : "\"enabled\":true"); poll(); break;
    case ID_PLUGIN_APPLY: {
        wchar_t key[128], value[64]; GetWindowTextW(H(ID_PLUGIN_NAME), key, 128); GetWindowTextW(H(ID_PLUGIN_EDIT), value, 64);
        if (key[0] && value[0] && key[0] != L'（') {
            wchar_t* end = nullptr; double parsed = wcstod(value, &end);
            if (!end || *end || !std::isfinite(parsed)) { MessageBoxW(g_wnd, L"数値を入力してください。", L"SWMultiSync", MB_ICONWARNING); break; }
            char localKey[128]; WideCharToMultiByte(CP_UTF8, 0, key, -1, localKey, sizeof localKey, nullptr, nullptr);
            apply_plugin_value(localKey, parsed);
        }
        break; }
    case ID_VEH_CHK: g_showVeh = IsDlgButtonChecked(g_wnd, ID_VEH_CHK) == BST_CHECKED; g_vehJson.clear(); poll(); break;
    case ID_CFG_APPLY: {
        wchar_t name[64], val[64]; GetWindowTextW(H(ID_CFG_NAME), name, 64); GetWindowTextW(H(ID_CFG_EDIT), val, 64);
        if (name[0] == L'（' || !val[0]) return;
        char n8[64]; WideCharToMultiByte(CP_UTF8, 0, name, -1, n8, 64, nullptr, nullptr);
        cfg_set(n8, _wtof(val)); break; }
    case ID_CFG_DEFAULT: {   // put the default in the edit box; 「適用」 then sets it
        wchar_t name[64]; GetWindowTextW(H(ID_CFG_NAME), name, 64);
        char n8[64]; WideCharToMultiByte(CP_UTF8, 0, name, -1, n8, 64, nullptr, nullptr);
        if (const config::CfgField* f = config::find_field(n8)) { char d[64]; config::fmt_default(*f, d, sizeof d); SetWindowTextW(H(ID_CFG_EDIT), W(d).c_str()); }
        break; }
    case ID_CFG_SAVE: { if (unrooted_refused()) break; std::string r = ipc("config.save");
        MessageBoxW(g_wnd, ipc_ok(r) ? (L"保存しました:\n" + W(Sx(r.c_str(), "path"))).c_str() : L"保存に失敗しました。", L"SWMultiSync", ipc_ok(r) ? MB_ICONINFORMATION : MB_ICONWARNING); break; }
    case ID_CFG_RELOAD: if (unrooted_refused()) break; ipc("config.reload"); refresh_config(); break;
    case ID_AUTO_CHK: g_autoInject = IsDlgButtonChecked(g_wnd, ID_AUTO_CHK) == BST_CHECKED; ini_set("autoInject", g_autoInject ? 1 : 0); break;
    case ID_CAP_AUTO: ini_set("capture", IsDlgButtonChecked(g_wnd, ID_CAP_AUTO) == BST_CHECKED ? 1 : 0); break;
    case ID_ST_SAVE: startup_save(); break;
    case ID_ST_DEBUG: { bool on = IsDlgButtonChecked(g_wnd, ID_ST_DEBUG) == BST_CHECKED; ini_set("debugUi", on ? 1 : 0); set_debug_ui(on); break; }
    case ID_DBG_HOLD: { wchar_t v[16]; GetWindowTextW(H(ID_DBG_HOLD_MS), v, 16); debug_cmd("debug.hold", ",\"ms\":" + std::to_string(v[0] ? _wtoi(v) : 5000)); break; }
    case ID_DBG_RELEASE:    debug_cmd("debug.release", ""); break;
    case ID_DBG_NUDGE_TP:   debug_cmd("debug.nudge", ",\"kind\":\"tp\""); break;
    case ID_DBG_NUDGE_TILE: debug_cmd("debug.nudge", ",\"kind\":\"tile\""); break;
    case ID_DBG_NUDGE_UNLOAD: debug_cmd("debug.nudge", ",\"kind\":\"unload\""); break;
    case ID_DBG_NUDGE_RELOAD: debug_cmd("debug.nudge", ",\"kind\":\"reload\""); break;
    case ID_DBG_DLL_UNLOAD: {
        // Dev hot-swap: the DLL restores the vtable and unmaps itself; auto-inject stays off for this
        // server pid (g_injectedPid), so rebuild + 「注入」 is the way back in.
        if (MessageBoxW(g_wnd, L"swhook.dll をサーバーからアンロードします（フック解除・IPC 停止）。\n再注入は「起動・注入」タブの注入ボタンから。よろしいですか？", L"SWMultiSync", MB_OKCANCEL | MB_ICONQUESTION) != IDOK) break;
        std::string r = ipc("unload");
        set(ID_DBG_RESULT, W(std::string("unload -> ") + (r.empty() ? "(no reply)" : r)));
        break; }
    case ID_LOGPKT_CHK: cfg_set("log", IsDlgButtonChecked(g_wnd, ID_LOGPKT_CHK) == BST_CHECKED ? 1 : 0); break;
    case ID_DUMPMAX_APPLY: { wchar_t v[16]; GetWindowTextW(H(ID_DUMPMAX), v, 16); if (v[0]) cfg_set("dumpWalkFailMax", _wtof(v)); break; }
    case ID_DUMPWF_CHK: cfg_set("dumpWalkFail", IsDlgButtonChecked(g_wnd, ID_DUMPWF_CHK) == BST_CHECKED ? 1 : 0); break;
    case ID_CAP_START: ipc("capture.start"); poll(); break;
    case ID_CAP_STOP:  ipc("capture.stop");  poll(); break;
    case ID_CAP_MARK:  { std::string r = ipc("capture.mark"); if (ipc_ok(r)) set(ID_CAP_TXT, fmtw(L"マーカー #%.0f を記録しました", N(r.c_str(), "mark"))); break; }
    case ID_CAP_COPY:  { size_t k = g_lastCap.find_last_of(L"\\/"); copy_text(k == std::wstring::npos ? g_lastCap : g_lastCap.substr(k + 1)); break; }
    case ID_OPEN_DIR:  ShellExecuteW(g_wnd, L"open", W(injector::exe_dir() + "captures").c_str(), nullptr, nullptr, SW_SHOW); break;
    }
}

static LRESULT CALLBACK WndProc(HWND h, UINT m, WPARAM wp, LPARAM lp) {
    switch (m) {
    case WM_COMMAND: on_command(LOWORD(wp)); return 0;
    case WM_NOTIFY: {
        NMHDR* n = (NMHDR*)lp;
        if (n->idFrom == ID_TAB && n->code == TCN_SELCHANGE) show_tab(TabCtrl_GetCurSel(g_tab));
        if (n->idFrom == ID_PLUGIN_TABS && n->code == TCN_SELCHANGE) {
            int selected = (int)SendMessageW(H(ID_PLUGIN_TABS), TCM_GETCURSEL, 0, 0);
            if (selected >= 0 && selected < (int)g_pluginPages.size())
                g_selectedPluginKey = g_pluginPages[(size_t)selected]->key;
            // a row picked on the previous plug-in's page must not carry over to this one
            SetWindowTextW(H(ID_PLUGIN_NAME), L"（設定を選択）"); SetWindowTextW(H(ID_PLUGIN_EDIT), L""); set(ID_PLUGIN_HELP, L"");
            render_plugin_tab();
        }
        if (n->idFrom == ID_DBG_LV && (n->code == LVN_ITEMCHANGED || n->code == NM_CLICK)) render_debug();
        if (n->idFrom == ID_CFG_LV && (n->code == LVN_ITEMCHANGED || n->code == NM_CLICK)) {
            int i = ListView_GetNextItem(n->hwndFrom, -1, LVNI_SELECTED);
            if (i >= 0) {
                wchar_t name[64], val[64], def[64], help[512];
                lv_get(n->hwndFrom, i, 0, name, 64); lv_get(n->hwndFrom, i, 1, val, 64); lv_get(n->hwndFrom, i, 2, def, 64); lv_get(n->hwndFrom, i, 3, help, 512);
                SetWindowTextW(H(ID_CFG_NAME), name); SetWindowTextW(H(ID_CFG_EDIT), val);
                SetWindowTextW(H(ID_CFG_HELP), (std::wstring(help) + L"（初期値 " + def + L"）").c_str());
            }
        }
        if (n->idFrom == ID_PLUGIN_LV && n->code == LVN_ITEMCHANGED && !g_pluginFilling) {   // a bool's check box clicked
            const NMLISTVIEW* lvn = reinterpret_cast<const NMLISTVIEW*>(lp);
            UINT was = lvn->uOldState & LVIS_STATEIMAGEMASK, now = lvn->uNewState & LVIS_STATEIMAGEMASK;
            if ((lvn->uChanged & LVIF_STATE) && lvn->iItem >= 0 && was && now && was != now) {
                wchar_t key[128], type[64];
                lv_get(n->hwndFrom, lvn->iItem, 0, key, 128); lv_get(n->hwndFrom, lvn->iItem, 2, type, 64);
                if (!wcscmp(type, L"bool")) {
                    char k8[256]; WideCharToMultiByte(CP_UTF8, 0, key, -1, k8, sizeof k8, nullptr, nullptr);
                    apply_plugin_value(k8, now == INDEXTOSTATEIMAGEMASK(2) ? 1 : 0);
                }
            }
        }
        if (n->idFrom == ID_PLUGIN_LV && (n->code == LVN_ITEMCHANGED || n->code == NM_CLICK)) {
            int i = ListView_GetNextItem(n->hwndFrom, -1, LVNI_SELECTED);
            if (i >= 0) {
                wchar_t key[128], val[64], type[64], help[512];
                lv_get(n->hwndFrom, i, 0, key, 128); lv_get(n->hwndFrom, i, 1, val, 64);
                lv_get(n->hwndFrom, i, 2, type, 64); lv_get(n->hwndFrom, i, 3, help, 512);
                SetWindowTextW(H(ID_PLUGIN_NAME), key); SetWindowTextW(H(ID_PLUGIN_EDIT), val);
                auto h = g_pluginHelp.find(key);   // the plug-in's own description, as WebMap's screen shows it
                std::wstring text = std::wstring(help) + L"（" + type + L"）";
                if (h != g_pluginHelp.end() && !h->second.empty()) text += L"\r\n" + h->second;
                set(ID_PLUGIN_HELP, text);
            }
        }
        return 0; }
    case WM_TIMER: poll(); return 0;
    case WM_APP + 73:
        g_pluginRefreshPending = false;
        if (wp) for (auto& page : g_pluginPages) if (page->view.needs_disconnect()) page->view.set_connected(false);
        poll(); return 0;
    case WM_SIZE:
        position_plugin_children();
        for (auto& page : g_pluginPages) if (page->view.is_created()) page->view.resize(plugin_gui_layout());
        return 0;
    case WM_DPICHANGED: {
        const double oldScale = g_s;
        (void)oldScale;
        g_s = (double)HIWORD(wp) / 96.0;
        RECT* suggested = reinterpret_cast<RECT*>(lp);
        SetWindowPos(h, nullptr, suggested->left, suggested->top, suggested->right - suggested->left,
            suggested->bottom - suggested->top, SWP_NOZORDER | SWP_NOACTIVATE);
        NONCLIENTMETRICSW metrics{ sizeof metrics };
        SystemParametersInfoW(SPI_GETNONCLIENTMETRICS, sizeof metrics, &metrics, 0);
        metrics.lfMessageFont.lfHeight = -S(13);
        HFONT newFont = CreateFontIndirectW(&metrics.lfMessageFont);
        metrics.lfMessageFont.lfHeight = -S(16); metrics.lfMessageFont.lfWeight = FW_BOLD;
        HFONT newBig = CreateFontIndirectW(&metrics.lfMessageFont);
        HFONT oldFont = g_font, oldBig = g_fontBig; g_font = newFont; g_fontBig = newBig;
        for (const auto& entry : g_logicalRects) {
            const RECT& r = entry.second;
            SetWindowPos(entry.first, nullptr, S(r.left), S(r.top), S(r.right - r.left), S(r.bottom - r.top),
                SWP_NOZORDER | SWP_NOACTIVATE);
            SendMessageW(entry.first, WM_SETFONT, (WPARAM)g_font, TRUE);
        }
        SendMessageW(H(ID_RELAY_BTN), WM_SETFONT, (WPARAM)g_fontBig, TRUE);
        for (const auto& entry : g_logicalColumns) {
            for (int i = 0; i < (int)entry.second.size(); ++i)
                ListView_SetColumnWidth(entry.first, i, S(entry.second[(size_t)i]));
        }
        position_plugin_children();
        for (auto& page : g_pluginPages) if (page->view.is_created()) page->view.resize(plugin_gui_layout());
        if (oldFont) DeleteObject(oldFont); if (oldBig) DeleteObject(oldBig);
        InvalidateRect(h, nullptr, TRUE); return 0;
    }
    case WM_CLOSE:
        KillTimer(h, ID_TIMER); close_plugin_pages(); DestroyWindow(h); return 0;
    case WM_CTLCOLORSTATIC: {
        auto it = g_chip.find(GetDlgCtrlID((HWND)lp));
        if (it != g_chip.end()) {
            static const COLORREF bg[] = { RGB(235,235,235), RGB(200,235,205), RGB(255,240,190), RGB(250,210,210) };
            static const COLORREF fg[] = { RGB(160,160,160), RGB(20,100,40), RGB(130,90,0), RGB(170,30,30) };
            static HBRUSH br[4];
            if (!br[0]) for (int i = 0; i < 4; i++) br[i] = CreateSolidBrush(bg[i]);
            SetBkColor((HDC)wp, bg[it->second]); SetTextColor((HDC)wp, fg[it->second]);
            return (LRESULT)br[it->second];
        }
        if (GetDlgCtrlID((HWND)lp) == ID_PLUGIN_ROWS) {   // read-only scrolling edit: opaque, or scrolled lines smear
            SetBkColor((HDC)wp, GetSysColor(COLOR_WINDOW)); return (LRESULT)GetSysColorBrush(COLOR_WINDOW);
        }
        SetBkMode((HDC)wp, TRANSPARENT); return (LRESULT)GetSysColorBrush(COLOR_WINDOW); }
    case WM_DESTROY: KillTimer(h, ID_TIMER); PostQuitMessage(0); return 0;
    }
    return DefWindowProcW(h, m, wp, lp);
}

int WINAPI wWinMain(HINSTANCE hi, HINSTANCE, PWSTR cmd, int) {
    g_hi = hi;
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    INITCOMMONCONTROLSEX icc{ sizeof icc, ICC_LISTVIEW_CLASSES | ICC_TAB_CLASSES | ICC_STANDARD_CLASSES }; InitCommonControlsEx(&icc);
    // --port N on the command line overrides swhook.ini's ipcPort (the GUI does not read the ini).
    g_dllPath = injector::default_dll_path();
    g_iniPath = injector::exe_dir() + "swhook.ini";

    HDC dc = GetDC(nullptr); g_s = GetDeviceCaps(dc, LOGPIXELSX) / 96.0; ReleaseDC(nullptr, dc);
    NONCLIENTMETRICSW ncm{ sizeof ncm }; SystemParametersInfoW(SPI_GETNONCLIENTMETRICS, sizeof ncm, &ncm, 0);
    ncm.lfMessageFont.lfHeight = -S(13);
    g_font = CreateFontIndirectW(&ncm.lfMessageFont);
    ncm.lfMessageFont.lfHeight = -S(16); ncm.lfMessageFont.lfWeight = FW_BOLD;
    g_fontBig = CreateFontIndirectW(&ncm.lfMessageFont);

    WNDCLASSW wc{}; wc.lpfnWndProc = WndProc; wc.hInstance = hi; wc.lpszClassName = L"SWMultiSyncMain";
    wc.hCursor = LoadCursor(nullptr, IDC_ARROW); wc.hbrBackground = (HBRUSH)(COLOR_WINDOW + 1);
    HICON appIcon = LoadIconW(hi, MAKEINTRESOURCEW(1));   // IDI_APPICON from version.rc; nullptr if absent
    wc.hIcon = appIcon ? appIcon : LoadIcon(nullptr, IDI_APPLICATION);
    RegisterClassW(&wc);
    RECT r{ 0, 0, S(912), S(632) }; AdjustWindowRect(&r, WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX, FALSE);
    g_wnd = CreateWindowW(wc.lpszClassName, fmtw(L"SW MultiSync v%hs", SWHOOK_VERSION).c_str(),
                          WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX,
                          CW_USEDEFAULT, CW_USEDEFAULT, r.right - r.left, r.bottom - r.top, nullptr, nullptr, hi, nullptr);
    build_ui();
    startup_load();
    refresh_config();
    if (wcsstr(cmd, L"--port")) g_port = _wtoi(wcsstr(cmd, L"--port") + 6);   // explicit override wins over the ini
    poll();
    SetTimer(g_wnd, ID_TIMER, 1000, nullptr);
    ShowWindow(g_wnd, SW_SHOW);
    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0)) {
        ui_dispatch::dispatch(g_wnd, msg, g_uiInputDispatch);
    }
    return 0;
}
