// test_webmap_gui: WebMap screen state logic (no window) and the real Win32 screen (fit, overlap, Tab order, the
// Drone toggle and revert) at 100, 125, 150 and 200 %. webmap_gui.cpp is compiled in with this file (plugin_gui_tests.bat).
#define NOMINMAX
#include <windows.h>
#include <commctrl.h>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>
#include "../../src/pluginapi/swplugin_gui.h"
#include "../../plugins/webmap/webmap_gui_logic.h"
#include "test_desktop.h"
#include <iostream>

namespace webmap_gui { SwResult init(SwPluginGuiApi* out); }

namespace {
int checks = 0, failures = 0;
void check(bool okay, const char* name) {
    ++checks;
    std::cout << (okay ? "PASS: " : "FAIL: ") << name << "\n";
    if (!okay) ++failures;
}
const char* data_template =
    "\"batches\":1,\"samples\":10,\"receiveAgeMs\":%u,\"sentEntries\":10,\"lastSentAgeMs\":%u,"
    "\"vehMatched\":%u,\"vehBadRecent\":%u,\"matchOk\":10,\"matchBad\":0,\"matchBand\":0,"
    "\"kindVehicles\":4,\"offsetKnown\":%s,\"offset\":1,\"trusted\":%s,\"kindsKnown\":true,"
    "\"arrivalSamples\":41,\"votes\":64";
std::string data(unsigned receiveAge = 0, unsigned sentAge = 0, unsigned matched = 5,
                 unsigned bad = 0, bool offsetKnown = true, bool trusted = true) {
    char text[1024]; snprintf(text, sizeof text, data_template, receiveAge, sentAge, matched, bad,
        offsetKnown ? "true" : "false", trusted ? "true" : "false");
    return text;
}
std::string status(const std::string& d) { return "{\"data\":{" + d + "}}"; }
// The seven switches. Missile and Drone follow `enabled`; the others stay off.
std::string config(bool enabled = true) {
    const char* on = enabled ? "1" : "0";
    return std::string("{\"config\":{\"webmap.addonMissile\":") + on + ",\"webmap.addonDrone\":" + on +
        ",\"webmap.addonShip\":0,\"webmap.addonTank\":0,\"webmap.addonSub\":0,"
        "\"webmap.addonAir\":0,\"webmap.addonOther\":0},\"fields\":[]}";
}
bool has_choice(const webmap_gui::Stage& stage, const char* wanted) {
    for (unsigned i = 0; i < stage.choiceCount; ++i) if (std::string(stage.choices[i]) == wanted) return true;
    return false;
}
void test_states() {
    auto m = webmap_gui::evaluate(status("\"batches\":0,\"samples\":0,\"sentEntries\":0,\"vehMatched\":0,\"vehBadRecent\":0,\"matchOk\":0,\"matchBad\":0,\"matchBand\":0,\"kindVehicles\":0,\"offsetKnown\":false,\"trusted\":false,\"kindsKnown\":false"), config(), 3);
    check(m.stages[0].current == "未受信" && m.stages[0].tip.find("@sk7z") != std::string::npos, "未受信札と連絡先の文");
    check(webmap_gui::badge_tooltip(m, 0, 0) == m.stages[0].tip, "未受信札の文を画面部品から分離");
    check(m.overall == "受信待ち" && m.overallTone == webmap_gui::tone_gray, "未受信の全体札は受信待ち(同期中ではない)");
    check(!*m.stages[1].current && m.stages[1].tone == webmap_gui::tone_gray &&
        !*m.stages[2].current, "未受信では時刻の同期・位置の検証の札をどれも点けない");
    m = webmap_gui::evaluate(status(data(3000, 100, 0, 0, false, false)), config(), 3);
    check(m.overall == "受信待ち" && !*m.stages[1].current, "途絶して時刻が未確定なら受信待ち・測定中にしない");
    m = webmap_gui::evaluate(status(data(3000, 100)), config(), 3);
    check(m.overall == "受信待ち" && m.stages[1].current == "完了", "途絶しても分かった時刻のずれは残す");
    m = webmap_gui::evaluate(status(data(0, 100, 0, 0, false, false)), config(), 3);
    check(m.overall == "時刻を同期中" && m.overallTone == webmap_gui::tone_yellow, "受信中で時刻が未確定なら時刻を同期中");
    m = webmap_gui::evaluate(status(data(2999, 100)), config(), 3);
    check(m.stages[0].current == "受信中", "受信 2,999 ms は受信中");
    m = webmap_gui::evaluate(status(data(3000, 100)), config(), 3);
    check(m.stages[0].current == "途絶" && m.stages[0].tone == webmap_gui::tone_red, "受信 3,000 ms は途絶");
    m = webmap_gui::evaluate(status(data(0, 100, 0, 0, false, false)), config(), 3);
    check(m.stages[1].current == "測定中" && m.stages[1].numbers == "測定中（到着観測 41 回・位置照合 64 回）", "未同期の状態と実測値");
    m = webmap_gui::evaluate(status(data(0, 100, 3, 1, true, true)), config(), 3);
    check(m.stages[2].current == "不一致" && m.stages[2].tip.find("その車両には WebMap の位置を使いません") != std::string::npos,
        "部分不一致は個別車両だけの案内");
    m = webmap_gui::evaluate(status(data(0, 100, 5, 0, true, true)), config(), 3);
    check(webmap_gui::badge_tooltip(m, 2, 2) == "位置が一致しない車両があります。その車両には WebMap の位置を使いません。",
        "非選択の不一致札も個別拒否の文");
    m = webmap_gui::evaluate(status(data(0, 100, 3, 3, true, false)), config(), 3);
    check(m.overall == "停止中（位置が一致しない）" && m.overallTone == webmap_gui::tone_red &&
        m.stages[2].tip.find("@sk7z") != std::string::npos, "全体拒否札と連絡先の文");
    check(webmap_gui::badge_tooltip(m, 2, 2) == m.stages[2].tip, "全体拒否の札にモックの説明");
    m = webmap_gui::evaluate(status(data(0, 100)), config(false), 3);
    check(m.overall == "未使用" && m.overallTone == webmap_gui::tone_gray, "全種類 OFF は未使用");
    // Sync improvement (relay) stopped: flags 1 = hooked without relay.
    m = webmap_gui::evaluate(status(data(0, 100)), config(), 1);
    check(m.overall == "待機中（同期改善が停止中）" && m.overallTone == webmap_gui::tone_gray,
        "同期改善が停止中なら、受信と時刻が揃っていても連携中にしない");
    check(m.stages[3].current == "停止" && m.stages[3].tip == "同期改善が停止しているため、配信していません。" &&
        webmap_gui::badge_tooltip(m, 3, 0) == m.stages[3].tip, "同期改善の停止を配信の停止の理由として出す");
    check(m.stages[0].current == "受信中" && m.stages[1].current == "完了", "同期改善が停止中でも受信と時刻の同期は動いて見える");
    m = webmap_gui::evaluate(status(data(0, 100)), config(), 3);
    check(m.overall == "連携中", "同期改善が動いていれば連携中のまま");
    {   // Relay on, everything ready, but nothing sent (0 entries) though the last send was recent: 停止, not 配信中.
        std::string d = data(0, 500); const std::string from = "\"sentEntries\":10", to = "\"sentEntries\":0";
        d.replace(d.find(from), from.size(), to);
        m = webmap_gui::evaluate(status(d), config(), 3);
        check(m.stages[3].current == "停止" && m.stages[3].tone == webmap_gui::tone_gray, "0 件しか送っていなければ同期改善が動いていても停止");
    }
    m = webmap_gui::evaluate(status(data(0, 100)), config(false), 1);
    check(m.overall == "未使用", "全種類 OFF は同期改善の停止より先に未使用");
}
void test_dispatch() {
    auto m = webmap_gui::evaluate(status(data(0, 1999)), config(), 3);
    check(m.stages[3].current == "配信中" && m.stages[3].tone == webmap_gui::tone_green &&
        m.stages[3].tip == "遠くの車両の位置を WebMap の位置で補って配信しています。", "送信 1,999 ms は配信中・モックのツールチップ");
    m = webmap_gui::evaluate(status(data(0, 2000)), config(), 3);
    check(m.stages[3].current == "停止" && m.stages[3].tone == webmap_gui::tone_gray, "送信 2,000 ms は停止");
    m = webmap_gui::evaluate(status(data(0, 1)), config(), 1);
    check(m.stages[3].current == "停止", "relay 無効では停止");
    m = webmap_gui::evaluate(status(data(0, 1, 2, 0, true, true)), config(), 3);
    check(m.stages[3].numbers == "10 件", "実際の送信累計を表示");
}
void test_offset_text() {
    auto with_offset = [](const char* k) {
        std::string d = data(); d.replace(d.find("\"offset\":1"), 10, std::string("\"offset\":") + k);
        return webmap_gui::evaluate(status(d), config(), 3).stages[1].numbers;
    };
    check(with_offset("-1") == "ずれ −1 tick（約 0.02 秒、WebMap が進み・補正済み）", "ずれは tick と符号と向き(WebMap が進み)");
    check(with_offset("3") == "ずれ +3 tick（約 0.05 秒、WebMap が遅れ・補正済み）", "ずれは tick と符号と向き(WebMap が遅れ)");
    check(with_offset("0") == "ずれ 0 tick（一致）", "ずれ 0 は一致");
}
void test_missing() {
    std::string missingReceive = data(0, 10); size_t pos = missingReceive.find("\"receiveAgeMs\":0,");
    missingReceive.erase(pos, strlen("\"receiveAgeMs\":0,"));
    auto m = webmap_gui::evaluate(status(missingReceive), config(), 3);
    check(m.stages[0].current == "取得不全" && m.overall == "状態を取得できません", "receiveAgeMs 欠損を未受信扱いしない");
    check(webmap_gui::badge_tooltip(m, 0, 3) == "状態の一部を取得できません。再取得しています。", "取得不全札の説明");
    std::string missingSent = data(0, 10); pos = missingSent.find("\"lastSentAgeMs\":10,");
    missingSent.erase(pos, strlen("\"lastSentAgeMs\":10,"));
    m = webmap_gui::evaluate(status(missingSent), config(), 3);
    check(m.stages[3].current == "取得不全", "送信実績ありの lastSentAgeMs 欠損は取得不全");
    m = webmap_gui::evaluate("{\"data\":{}}", config(), 3);
    check(m.stages[0].current == "取得不全" && m.stages[1].current == "取得不全", "診断値不足をゼロ表示しない");
    check(has_choice(m.stages[0], "取得不全") && has_choice(m.stages[1], "取得不全") &&
        has_choice(m.stages[2], "取得不全") && has_choice(m.stages[3], "取得不全"),
        "全状態札に取得不全の表示候補がある");
}
void test_kinds() {
    // Seven switches in screen order; the Drone switch is read like the others.
    check(webmap_gui::kGuiKindCount == 7 && std::string(webmap_gui::kKindKeys[1]) == "addonDrone" &&
        std::string(webmap_gui::kKindLabels[1]) == "無人機" && std::string(webmap_gui::kKindKeys[0]) == "addonMissile" &&
        std::string(webmap_gui::kKindKeys[6]) == "addonOther", "seven kinds: Missile, Drone, Ship, Tank, Sub, Air, Other");
    check(!webmap_gui::kKindDeprecated[0] && !webmap_gui::kKindDeprecated[1] &&
        webmap_gui::kKindDeprecated[2] && webmap_gui::kKindDeprecated[5] && webmap_gui::kKindDeprecated[6],
        "非推奨の札はミサイルと無人機以外");
    auto m = webmap_gui::evaluate(status(data(0, 100)), config(), 3);
    check(m.valid && m.kinds[0] && m.kinds[1] && !m.kinds[2], "Missile and Drone ON by default");
    std::string missingDrone = config();
    missingDrone.erase(missingDrone.find("\"webmap.addonDrone\":1,"), 22);
    check(!webmap_gui::evaluate(status(data(0, 100)), missingDrone, 3).configValid, "config without addonDrone is invalid");
    m = webmap_gui::evaluate(status(data(0, 100) + ",\"kindDroneVehicles\":12"), config(), 3);
    check(m.droneKnown && m.droneVehicles == "12", "kindDroneVehicles present: known count");
    m = webmap_gui::evaluate(status(data(0, 100) + ",\"kindDroneVehicles\":0"), config(), 3);
    check(m.droneKnown && m.droneVehicles == "0", "an empty Drone array is 0, not unknown");
    m = webmap_gui::evaluate(status(data(0, 100)), config(), 3);
    check(!m.droneKnown && m.droneVehicles.empty() && m.valid, "kindDroneVehicles omitted: unknown, and the screen stays valid");
    check(webmap_gui::set_request(1, true) == "{\"cmd\":\"config.set\",\"key\":\"webmap.addonDrone\",\"value\":1}",
        "無人機のチェックは addonDrone を一度だけ送る");
    check(webmap_gui::set_request(6, false) == "{\"cmd\":\"config.set\",\"key\":\"webmap.addonOther\",\"value\":0}",
        "そのほかは index 6");
    check(webmap_gui::set_request(7, false).empty(), "index 7 is refused");
}
void test_mutations() {
    check(webmap_gui::set_request(0, true) == "{\"cmd\":\"config.set\",\"key\":\"webmap.addonMissile\",\"value\":1}",
        "チェック変更は対象キーを一度だけ送る");
    check(webmap_gui::set_request(5, false) == "{\"cmd\":\"config.set\",\"key\":\"webmap.addonAir\",\"value\":0}",
        "航空機は index 5");
    check(webmap_gui::defaults_request() == "{\"cmd\":\"config.set\",\"plugin\":\"webmap\",\"defaults\":true}",
        "既定に戻す要求は一件");
    auto f = webmap_gui::mutation_feedback("{\"ok\":true,\"config\":{}}", false);
    check(f.success && f.tone == webmap_gui::tone_green && f.label == "変更しました", "保存成功札");
    check(f.message == "変更しました。", "成功の文は下の常設の案内（変更はすぐに効き…）と重ならない");
    f = webmap_gui::mutation_feedback("{\"ok\":false,\"error\":\"config_write_failed\"}", false);
    check(!f.success && f.tone == webmap_gui::tone_red && f.message == "設定ファイルに保存できませんでした。", "保存失敗札");
    f = webmap_gui::mutation_feedback("", true);
    check(f.unknown && f.tone == webmap_gui::tone_yellow && f.label == "変更結果不明", "通信異常の結果不明札");
    // Saved, but the server has not re-read it yet: not the plain success.
    f = webmap_gui::mutation_feedback("{\"ok\":true,\"saved\":true,\"reloaded\":false,\"config\":{}}", false);
    check(f.success && f.pending && f.message == "保存しました。サーバーへの反映は次の接続のときに行います。", "saved, not re-read: a waiting message");
    // Saved with no server: the next start applies it.
    f = webmap_gui::mutation_feedback("{\"ok\":true,\"saved\":true,\"config\":{}}", false);
    check(f.success && !f.pending && f.message == "保存しました。サーバーの起動時に反映されます。", "saved without a server: applied when the server starts");
    f = webmap_gui::mutation_feedback("{\"ok\":true,\"saved\":true,\"reloaded\":true,\"config\":{}}", false);
    check(f.success && !f.pending && f.message == "変更しました。", "re-read by the server: plain success");
    check(std::string(webmap_gui::save_notice(true)) == "変更はすぐに効き、自動で保存されます。", "notice while the server runs");
    check(std::string(webmap_gui::save_notice(false)).find("サーバーの起動時に反映されます") != std::string::npos,
        "notice without the server says when the change applies");
}

// ---- the real screen -------------------------------------------------------------------------------------
struct GuiMock {
    enum Response { accept, reject, transport } response = accept;
    unsigned calls = 0, refreshes = 0;
    std::string last;
    static SwResult SWPLUGIN_CALL ipc(void* ctx, const SwText* request, char* output, uint32_t capacity, uint32_t* length) {
        auto& m = *static_cast<GuiMock*>(ctx);
        ++m.calls; m.last.assign(request->data, request->bytes); *length = 0;
        if (m.response == transport) return SWPLUGIN_GUI_E_TRANSPORT;
        const std::string result = m.response == reject ? R"({"ok":false,"error":"out_of_range"})" : R"({"ok":true,"config":{}})";
        if (result.size() > capacity) return SWPLUGIN_GUI_E_TRANSPORT;
        memcpy(output, result.data(), result.size()); *length = (uint32_t)result.size();
        return SWPLUGIN_OK;
    }
    static SwResult SWPLUGIN_CALL refresh(void* ctx) { ++static_cast<GuiMock*>(ctx)->refreshes; return SWPLUGIN_OK; }
    // host.confirm as the player answers it (see reset_confirm_tests).
    enum class Answer { yes, no, cannotAnswer } answer = Answer::yes;
    unsigned asks = 0;
    std::string askedText;
    bool disconnectWhileAsked = false;   // the connection drops while the question is open
    SwPluginGuiApi* screenApi = nullptr;
    void* screenContext = nullptr;
    static SwResult SWPLUGIN_CALL confirm(void* ctx, const SwText* message, uint32_t* accepted) {
        auto& m = *static_cast<GuiMock*>(ctx);
        *accepted = 0;
        ++m.asks;
        m.askedText.assign(message->data, message->bytes);
        if (m.disconnectWhileAsked && m.screenApi) m.screenApi->set_connected(m.screenContext, 0);
        if (m.answer == Answer::cannotAnswer) return SWPLUGIN_GUI_E_BUSY;
        *accepted = m.answer == Answer::yes ? 1u : 0u;
        return SWPLUGIN_OK;
    }
};
std::wstring text_of(HWND h) {
    std::wstring value((size_t)GetWindowTextLengthW(h) + 1, L'\0');
    value.resize((size_t)GetWindowTextW(h, value.data(), (int)value.size()));
    return value;
}
// The ids are the ones webmap_gui.cpp creates. Multi-line text is measured with word wrap.
bool multiline_id(int id) { return id == 4 || id == 5 || id == 42 || id == 4500; }
bool owner_drawn_id(int id) { return id == 3 || (id >= 4400 && id < 4414); }
bool checkbox_id(int id) { return id >= 4100 && id < 4107; }
constexpr int kLogicalHeight = 525;     // the plug-in area at 100 % (the cards end at 516, see webmap_gui.cpp)

struct Gui {
    SwPluginGuiApi api{};
    SwPluginGuiView view{};
    HWND parent = nullptr;
    HFONT font = nullptr, heading = nullptr;
    int dpi = 96;
    GuiMock mock;
    bool oldHost = false;   // the host reports the size it had before host.confirm was added
    bool load() {
        api.size = sizeof api;
        const bool ok = webmap_gui::init(&api) == SWPLUGIN_OK && api.create && api.layout && api.update && api.set_connected;
        check(ok, "webmap GUI init");
        return ok;
    }
    int scale(int n) const { return MulDiv(n, dpi, 96); }
    bool create(int testDpi) {
        dpi = testDpi;
        NONCLIENTMETRICSW metrics{sizeof metrics};
        if (!SystemParametersInfoW(SPI_GETNONCLIENTMETRICS, sizeof metrics, &metrics, 0)) return false;
        metrics.lfMessageFont.lfHeight = -scale(13);
        font = CreateFontIndirectW(&metrics.lfMessageFont);
        metrics.lfMessageFont.lfHeight = -scale(16); metrics.lfMessageFont.lfWeight = FW_BOLD;
        heading = CreateFontIndirectW(&metrics.lfMessageFont);
        parent = CreateWindowExW(WS_EX_TOOLWINDOW, L"STATIC", L"", WS_POPUP | WS_VISIBLE,
            -20000, -20000, scale(840), scale(kLogicalHeight), nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
        if (!parent || !font || !heading) return false;
        SwPluginGuiHost host{sizeof host, SWPLUGIN_GUI_ABI_MAJOR, SWPLUGIN_GUI_ABI_MINOR, 0, &mock, GuiMock::ipc, GuiMock::refresh, nullptr, GuiMock::confirm};
        if (oldHost) host.size = (uint32_t)offsetof(SwPluginGuiHost, confirm);
        SwPluginGuiCreate create{};
        create.size = sizeof create; create.parent = parent; create.module = GetModuleHandleW(nullptr); create.host = &host;
        create.layout = {sizeof(SwPluginGuiLayout), (uint32_t)dpi, scale(840), scale(kLogicalHeight), font, heading};
        view.size = sizeof view;
        if (api.create(&create, &view) != SWPLUGIN_OK || !view.child) return false;
        api.layout(view.view_context, &create.layout);
        api.set_connected(view.view_context, 1);
        api.set_visible(view.view_context, 1);
        return true;
    }
    void update(const std::string& statusJson, const std::string& configJson = config()) {
        SwText s{sizeof(SwText), (uint32_t)statusJson.size(), statusJson.c_str()};
        SwText c{sizeof(SwText), (uint32_t)configJson.size(), configJson.c_str()};
        SwPluginGuiSnapshot snapshot{sizeof snapshot, SWPLUGIN_GUI_SNAPSHOT_HOOKED | SWPLUGIN_GUI_SNAPSHOT_RELAY, s, c};
        api.update(view.view_context, &snapshot);
    }
    void close() {
        if (view.child) { api.destroy(view.view_context); view = {}; }
        if (parent) DestroyWindow(parent);
        if (font) DeleteObject(font);
        if (heading) DeleteObject(heading);
        parent = nullptr; font = heading = nullptr;
    }
    ~Gui() { close(); }
    // The first control with this id (id 8 is shared by the two section titles, see webmap_gui.cpp).
    HWND item(int id) const { return GetDlgItem(view.child, id); }
    std::vector<HWND> all() const {
        std::vector<HWND> out;
        EnumChildWindows(view.child, [](HWND h, LPARAM p) -> BOOL {
            reinterpret_cast<std::vector<HWND>*>(p)->push_back(h); return TRUE;
        }, reinterpret_cast<LPARAM>(&out));
        return out;
    }
    RECT rect(HWND h) const {
        RECT r{}; GetWindowRect(h, &r); MapWindowPoints(HWND_DESKTOP, view.child, reinterpret_cast<POINT*>(&r), 2); return r;
    }
    // Does the text of control `h` fit its rectangle in the font the control really uses?
    bool fits(HWND h, RECT r) const {
        const std::wstring text = text_of(h);
        if (text.empty()) return true;
        const int id = GetDlgCtrlID(h);
        const auto f = (HFONT)SendMessageW(h, WM_GETFONT, 0, 0);
        if (owner_drawn_id(id)) InflateRect(&r, -scale(3), -scale(1));   // draw_button() insets the text
        else if (checkbox_id(id)) r.left += scale(20);                   // the check box itself
        HDC dc = GetDC(h); HGDIOBJ old = SelectObject(dc, f);
        const int w = r.right - r.left, hh = r.bottom - r.top;
        RECT need{0, 0, w, 0};
        DrawTextW(dc, text.c_str(), -1, &need, DT_CALCRECT | DT_NOPREFIX | (multiline_id(id) ? DT_WORDBREAK : DT_SINGLELINE));
        SelectObject(dc, old); ReleaseDC(h, dc);
        const bool ok = w > 0 && hh > 0 && need.right <= w && need.bottom <= hh;
        if (!ok) std::printf("  DPI %d control %d: allocated %d x %d, measured %ld x %ld [%ls]\n",
            dpi, id, w, hh, need.right, need.bottom, text.c_str());
        return ok;
    }
};

void tooltip_tests(const Gui& gui) {
    // The screen's own tooltip is the one that knows the Drone check (other tooltip windows on this thread do not).
    wchar_t buffer[1024]{};
    TOOLINFOW ti{};
    ti.cbSize = TTTOOLINFOW_V2_SIZE; ti.hwnd = gui.view.child; ti.uId = reinterpret_cast<UINT_PTR>(gui.item(4101));
    ti.uFlags = TTF_IDISHWND | TTF_SUBCLASS; ti.lpszText = buffer;
    struct Find { TOOLINFOW* info; HWND tooltip = nullptr; } find{&ti};
    EnumThreadWindows(GetCurrentThreadId(), [](HWND hwnd, LPARAM arg) -> BOOL {
        auto& f = *reinterpret_cast<Find*>(arg);
        wchar_t cls[64]{};
        GetClassNameW(hwnd, cls, _countof(cls));
        if (std::wcscmp(cls, TOOLTIPS_CLASSW) != 0) return TRUE;
        if (SendMessageW(hwnd, TTM_GETTOOLINFOW, 0, (LPARAM)f.info) == 0) return TRUE;
        f.tooltip = hwnd;
        return FALSE;
    }, reinterpret_cast<LPARAM>(&find));
    check(find.tooltip != nullptr, "tooltip window knows the Drone check");
    if (!find.tooltip) return;
    check(SendMessageW(find.tooltip, TTM_GETMAXTIPWIDTH, 0, 0) == gui.scale(420), "tooltip wrap width follows the DPI (420 logical px)");
    check(std::wstring(buffer) == L"座席があり、誰も乗っていない航空機に WebMap の位置を使います。", "無人機のチェックにツールチップ");
}

void drone_label_tests(Gui& gui) {
    // The count shares the kinds line (item 41): no row of its own, so the card keeps its height.
    gui.update(status(data(0, 100) + ",\"kindDroneVehicles\":3"));
    const std::wstring withDrone = text_of(gui.item(41));
    check(withDrone.find(L"（うち無人機 3 台）") != std::wstring::npos, "kinds line: うち無人機 N 台");
    gui.update(status(data(0, 100)));
    check(text_of(gui.item(41)).find(L"（無人機の一覧は未受信）") != std::wstring::npos, "kinds line: 無人機の一覧は未受信 (kindDroneVehicles omitted)");
    gui.update(status(data(0, 100) + ",\"kindDroneVehicles\":0"));
    check(text_of(gui.item(41)).find(L"（うち無人機 0 台）") != std::wstring::npos, "kinds line: うち無人機 0 台 (empty Drone array)");
    check(gui.item(43) == nullptr, "no separate unmanned-aircraft row");
}

void screen_tests(Gui& gui) {
    const int dpi = gui.dpi;
    const std::vector<std::string> samples = {
        status(data(0, 100) + ",\"kindDroneVehicles\":12345"),
        status("\"batches\":0,\"samples\":0,\"sentEntries\":0,\"vehMatched\":0,\"vehBadRecent\":0,\"matchOk\":0,\"matchBad\":0,"
               "\"matchBand\":0,\"kindVehicles\":0,\"offsetKnown\":false,\"trusted\":false,\"kindsKnown\":false,\"kindDroneVehicles\":0"),
    };
    bool allFit = true, allInside = true;
    for (const std::string& s : samples) {
        gui.update(s);
        for (HWND h : gui.all()) {
            const RECT r = gui.rect(h);
            if (!gui.fits(h, r)) allFit = false;
            // The cards end at the client's right edge minus 12 logical px (paint: rightW = clientWidth - s(374) - s(12)),
            // so the bound is the real client width, which the vertical scroll bar reduces; bottom at most 516.
            RECT client{}; GetClientRect(gui.view.child, &client);
            if (r.left < gui.scale(12) || r.right > client.right - gui.scale(12) || r.bottom > gui.scale(516)) {
                allInside = false;
                std::printf("  outside: control %d rect %ld %ld %ld %ld (device px)\n", GetDlgCtrlID(h), r.left, r.top, r.right, r.bottom);
            }
        }
    }
    check(allFit, "every control's text fits its rectangle (100-200 % real font)");
    check(allInside, "every control lies inside the cards (bottom at most 516 logical px)");
    {   // No two controls overlap (touching edges are fine).
        const auto hs = gui.all();
        bool overlap = false;
        for (size_t i = 0; i < hs.size(); ++i)
            for (size_t j = 0; j < i; ++j) {
                RECT a = gui.rect(hs[i]), b = gui.rect(hs[j]), out{};
                if (IntersectRect(&out, &a, &b)) { overlap = true; std::printf("  overlap: %d and %d\n", GetDlgCtrlID(hs[i]), GetDlgCtrlID(hs[j])); }
            }
        check(!overlap, "no two controls overlap");
    }
    {   // Tab moves through the seven checkboxes in screen order: ミサイル, 無人機, 船, 戦車, 潜水艦, 航空機, そのほか.
        std::vector<int> order{4100};
        const HWND start = gui.item(4100);
        HWND h = start;
        for (int guard = 0; guard < 64; ++guard) {
            h = GetNextDlgTabItem(gui.view.child, h, FALSE);
            if (!h || h == start) break;
            const int id = GetDlgCtrlID(h);
            if (id >= 4100 && id < 4107) order.push_back(id);
        }
        bool inOrder = order.size() == 7;
        for (size_t i = 0; inOrder && i < order.size(); ++i) inOrder = order[i] == 4100 + (int)i;
        check(inOrder, "Tab moves through the checkboxes in screen order");
    }
    check(gui.item(4200) == nullptr && gui.item(4201) == nullptr && gui.item(4202) && gui.item(4204) && gui.item(4206),
        "非推奨 badges only under 船・戦車・潜水艦・航空機・そのほか");
    tooltip_tests(gui);
    drone_label_tests(gui);
    {   // The content is 520 logical px and the view shows its client height: the scroll range matches.
        SCROLLINFO range{sizeof range, SIF_ALL};
        GetScrollInfo(gui.view.child, SB_VERT, &range);
        RECT client{}; GetClientRect(gui.view.child, &client);
        // At 100 % the 520 px content fits the 525 px area: no scroll bar (the unmanned-aircraft count shares a line).
        const bool scrollBar = (GetWindowLongW(gui.view.child, GWL_STYLE) & WS_VSCROLL) != 0;
        if (gui.scale(520) <= client.bottom) check(!scrollBar, "the content fits: no vertical scroll bar");
        else check(scrollBar && range.nMax == gui.scale(520) && (int)range.nPage == client.bottom, "scroll range is the 520 px content");
    }
    std::printf("DPI %d: screen checked\n", dpi);
}

void toggle_tests(Gui& gui) {
    gui.update(status(data(0, 100)), config());
    HWND drone = gui.item(4101);
    check(SendMessageW(drone, BM_GETCHECK, 0, 0) == BST_CHECKED, "the 無人機 check reads ON from the config");
    SendMessageW(drone, BM_SETCHECK, BST_UNCHECKED, 0);
    SendMessageW(gui.view.child, WM_COMMAND, MAKEWPARAM(4101, BN_CLICKED), (LPARAM)drone);
    check(gui.mock.last == webmap_gui::set_request(1, false) && gui.mock.calls == 1,
        "clicking 無人機 sends addonDrone once");
    // The last confirmed value is OFF (the accepted click above). Turning ON is rejected: the check goes back to OFF.
    gui.mock.response = GuiMock::reject;
    SendMessageW(drone, BM_SETCHECK, BST_CHECKED, 0);
    SendMessageW(gui.view.child, WM_COMMAND, MAKEWPARAM(4101, BN_CLICKED), (LPARAM)drone);
    check(gui.mock.last == webmap_gui::set_request(1, true) && SendMessageW(drone, BM_GETCHECK, 0, 0) == BST_UNCHECKED,
        "a rejected 無人機 change reverts to the last confirmed value");
    gui.mock.response = GuiMock::accept;
    // The last kind (そのほか, index 6): an accepted change must become the confirmed value, so a later
    // rejected change goes back to it.
    HWND other = gui.item(4106);
    check(SendMessageW(other, BM_GETCHECK, 0, 0) == BST_UNCHECKED, "the そのほか check reads OFF from the config");
    SendMessageW(other, BM_SETCHECK, BST_CHECKED, 0);
    SendMessageW(gui.view.child, WM_COMMAND, MAKEWPARAM(4106, BN_CLICKED), (LPARAM)other);
    check(gui.mock.last == webmap_gui::set_request(6, true), "clicking そのほか sends addonOther ON");
    gui.mock.response = GuiMock::reject;
    SendMessageW(other, BM_SETCHECK, BST_UNCHECKED, 0);
    SendMessageW(gui.view.child, WM_COMMAND, MAKEWPARAM(4106, BN_CLICKED), (LPARAM)other);
    check(gui.mock.last == webmap_gui::set_request(6, false) && SendMessageW(other, BM_GETCHECK, 0, 0) == BST_CHECKED,
        "a rejected そのほか change reverts to the accepted ON");
    gui.mock.response = GuiMock::accept;
}

// 既定に戻す asks the player first (host.confirm): いいえ sends nothing; はい sends the one bulk request; a host without
// confirm sends at once; a reset that cannot be sent is not asked about.
void reset_confirm_tests() {
    const std::string question = u8"すべての設定を既定の値に戻します。よろしいですか？";
    Gui gui;
    auto start = [&](bool withoutConfirm) {
        gui.close();
        gui.oldHost = withoutConfirm;
        if (!gui.load() || !gui.create(96)) { check(false, "create the screen for the reset confirmation"); return false; }
        gui.oldHost = false;
        gui.update(status(data(0, 100)), config());
        GuiMock& m = gui.mock;
        m.calls = m.refreshes = m.asks = 0; m.last.clear(); m.askedText.clear();
        m.answer = GuiMock::Answer::yes; m.disconnectWhileAsked = false;
        m.screenApi = &gui.api; m.screenContext = gui.view.view_context;
        return true;
    };
    if (start(false)) {
        gui.mock.answer = GuiMock::Answer::no;
        SendMessageW(gui.item(4300), BM_CLICK, 0, 0);
        check(gui.mock.asks == 1 && gui.mock.askedText == question, "既定に戻す asks the player once, with the question");
        check(gui.mock.calls == 0 && gui.mock.refreshes == 0 && gui.mock.last.empty(), "いいえ sends nothing");
    }
    if (start(false)) {
        SendMessageW(gui.item(4300), BM_CLICK, 0, 0);
        check(gui.mock.asks == 1 && gui.mock.calls == 1 && gui.mock.last == webmap_gui::defaults_request(),
            "はい sends the one bulk request");
    }
    if (start(false)) {
        gui.mock.answer = GuiMock::Answer::cannotAnswer;
        SendMessageW(gui.item(4300), BM_CLICK, 0, 0);
        check(gui.mock.asks == 1 && gui.mock.calls == 0, "an unanswered question sends nothing");
    }
    if (start(false)) {
        gui.mock.disconnectWhileAsked = true;
        SendMessageW(gui.item(4300), BM_CLICK, 0, 0);
        check(gui.mock.asks == 1 && gui.mock.calls == 0, "a disconnect while the question is open: yes still sends nothing");
    }
    if (start(false)) {
        gui.api.set_connected(gui.view.view_context, 0);
        SendMessageW(gui.item(4300), BM_CLICK, 0, 0);
        check(gui.mock.asks == 0 && gui.mock.calls == 0, "a reset that cannot be sent is not asked about");
    }
    if (start(true)) {
        SendMessageW(gui.item(4300), BM_CLICK, 0, 0);
        check(gui.mock.asks == 0 && gui.mock.calls == 1 && gui.mock.last == webmap_gui::defaults_request(),
            "an older host without confirm sends at once, as before");
    }
}
void layout_all() {
    for (int dpi : {96, 120, 144, 192}) {
        Gui gui;
        if (!gui.load() || !gui.create(dpi)) { check(false, "create the actual Win32 screen"); continue; }
        screen_tests(gui);
    }
    Gui gui;
    if (gui.load() && gui.create(96)) toggle_tests(gui);
    else check(false, "create the screen for the toggle test");
}
}

int main() {
    // Before any window is created: the windows of this test go on a private desktop (test_desktop.h).
    check(enter_private_desktop(L"webmap_gui_test") != nullptr, "run the test windows on a private desktop");
    INITCOMMONCONTROLSEX common{ sizeof common, ICC_WIN95_CLASSES };   // the tooltip window class
    InitCommonControlsEx(&common);
    test_states(); test_dispatch(); test_offset_text(); test_missing(); test_kinds(); test_mutations();
    layout_all();
    reset_confirm_tests();
    if (failures) std::cout << "RESULT: FAIL (" << failures << "/" << checks << ")\n";
    else std::cout << "RESULT: ok (" << checks << " checks)\n";
    return failures ? 1 : 0;
}
