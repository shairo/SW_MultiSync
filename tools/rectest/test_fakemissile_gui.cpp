#define NOMINMAX
#include <windows.h>
#include <commctrl.h>
#include <vector>
#include <cstdio>
#include <cstdlib>
#include "../../plugins/fakemissile/fakemissile_gui_logic.h"
#include "../../src/gui/ui_dispatch.h"
#include "test_desktop.h"   // the test windows run on a desktop of their own (see there)

using namespace fakemissile_gui;

namespace {
int failures = 0;
void check(bool ok, const char* label) {
    if (!ok) { std::printf("FAIL: %s\n", label); ++failures; }
}
std::wstring wide(const std::string& s) {
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0);
    std::wstring result(n, L'\0');
    if (n) MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), result.data(), n);
    return result;
}
std::wstring text(HWND window) {
    std::wstring result(GetWindowTextLengthW(window) + 1, L'\0');
    result.resize(GetWindowTextW(window, result.data(), (int)result.size()));
    return result;
}
SwText slice(const std::string& value) {
    return {sizeof(SwText), (uint32_t)value.size(), value.c_str()};
}
// Windows under `parent` whose text is exactly `exact` (番号のない固定の文言だけを探す。「確定」は「未確定」に含まれる)。
struct TextSearch { const wchar_t* exact; std::vector<HWND> found; };
std::vector<HWND> windows_with_text(HWND parent, const wchar_t* exact) {
    TextSearch search{exact, {}};
    EnumChildWindows(parent, [](HWND child, LPARAM data) -> BOOL {
        auto& s = *reinterpret_cast<TextSearch*>(data);
        if (text(child) == s.exact) s.found.push_back(child);
        return TRUE;
    }, (LPARAM)&search);
    return search.found;
}
// A push button (the 既定に戻す and 確定 buttons), told apart from the owner-drawn badges and checkboxes by style.
bool push_button(HWND child) {
    wchar_t cls[32]{};
    GetClassNameW(child, cls, _countof(cls));
    return std::wcscmp(cls, L"BUTTON") == 0 && (GetWindowLongPtrW(child, GWL_STYLE) & 0xF) == BS_PUSHBUTTON;
}
std::string config_values_json() {
    json::JsonW config;
    config.obj();
    for (unsigned i = 0; i < settingCount; ++i) config.kv(key_name(i).c_str(), settings[i].initial);
    return config.end().out;
}
std::string config_json() {
    json::JsonW output;
    output.obj().key("config").raw(config_values_json()).key("fields").arr();
    for (unsigned i = 0; i < settingCount; ++i) {
        const auto& def = settings[i];
        output.obj().kv("name", key_name(i)).kv("plugin", id)
            .kv("type", def.type == SWPLUGIN_CFG_BOOL ? "bool" : def.type == SWPLUGIN_CFG_I32 ? "int" : "double").end();
    }
    return output.end().end().out;
}
std::string status(const char* provider = "ready", const char* order = "current", bool enabled = true,
                   bool failed = false, uint64_t applied = 128, uint64_t errors = UINT64_MAX,
                   unsigned kind = 2, unsigned count = 128, unsigned tick = INT32_MAX, bool largest = false) {
    const char* version = largest ? "4294967295.4294967295.4294967295" : "1.1.0";
    json::JsonW w;
    w.obj().kv("version", version).key("dependencies").arr()
        .obj().kv("id", "webmap").kv("minimumVersion", "1.0.0").kv("actualVersion", version).kvb("resolved", true)
        .end().end()
        .key("data").obj().kv("providerState", provider).kv("orderState", order)
        .kvb("enabled", enabled).kvb("applyFailed", failed).kv("appliedVehicles", applied).kv("errors", errors)
        .kv("followOrders", kind == 0 ? count : 0).kv("parkOrders", kind == 1 ? count : 0)
        .kv("standbyOrders", kind == 2 ? count : 0);
    if (std::strcmp(order, "waiting")) w.kv("lastOrderAgeTicks", tick);
    return w.end().end().out;
}
void model_tests() {
    const auto full = evaluate(status(), true);
    check(full.provider == ready && full.orders == current && full.correction == applying && full.overall == applying,
        "three stage classification");
    check(full.subtitle.find("webmap 1.1.0") != std::string::npos, "subtitle uses resolved actualVersion");
    check(evaluate(R"({"version":"4294967296.0.0","dependencies":[{"id":"webmap","resolved":true,"minimumVersion":"1.0.0"}]})",
        true).subtitle == "連携プラグイン fakemissile.dll —（webmap の版を取得できません）", "invalid product versions");
    check(full.totals.find("18,446,744,073,709,551,615") != std::string::npos &&
        evaluate(status("ready","current",true,false,1,9007199254740993ULL), true).totals.find("9,007,199,254,740,993") !=
        std::string::npos, "U64 stays exact above 2^53");
    check(evaluate(status("ready","current",true,false,0,0,0,0), true).overall == empty, "empty current bundle");
    check(evaluate(status("ready","waiting"), true).age == "最後の命令 未受信", "waiting age");
    check(evaluate(status("ready","expired"), true).overall == expired, "expired takes precedence over correction");
    check(evaluate(status("waiting"), true).overall == connecting && evaluate(status("error"), true).overall == unavailable,
        "provider takes precedence over orders");
    check(evaluate(status("error","waiting",false), true).overall == stopped &&
        evaluate(status("error","waiting",false,true), true).overall == failed, "failure then disabled priorities");
    const auto offline = evaluate(status("ready","current",false,true), false);
    check(offline.overall == connecting && offline.orders < 0 && offline.correction < 0 &&
        offline.totals == "補正中の車両 — 台・失敗 — 回", "disconnected clears server data");
    const auto legacy = evaluate(R"({"rows":[{"key":"state","value":"補正中"}]})", true);
    check(legacy.incomplete && legacy.overall == unavailable && legacy.orders < 0 && legacy.correction < 0 &&
        legacy.orderCounts == order_text({dash,dash,dash}), "legacy rows cannot impersonate typed data");
    const auto invalid = evaluate(R"({"data":{"providerState":"ready","orderState":"current","enabled":1,"applyFailed":"false",
        "errors":18446744073709551616,"appliedVehicles":-1,"followOrders":"0","parkOrders":0.5,"standbyOrders":0,
        "lastOrderAgeTicks":2147483648}})", true);
    check(invalid.incomplete && invalid.orderCounts == order_text({dash,dash,"0"}) &&
        invalid.age == "最後の命令 —" && invalid.totals == "補正中の車両 — 台・失敗 — 回",
        "malformed data rejected individually");
    const Model stages[] = {full, evaluate(status("waiting","waiting"), true), evaluate(status("error","expired",true,true), true),
        evaluate(status("ready","current",false), true), evaluate(status("ready","current",true,false,0), true)};
    bool seen[10]{};
    for (auto& stage : stages) {
        for (int selected : {stage.provider, stage.orders, stage.correction}) {
            if (selected < 0) continue;
            seen[selected] = true;
            check(stage.tip(selected, selected) == badges[selected].tip, "selected badge reason");
            check(stage.tip(selected, (selected + 1) % 10) ==
                std::string("現在は『") + badges[selected].label + "』です。" + badges[selected].tip,
                "unselected badge uses current reason");
        }
    }
    for (bool yes : seen) check(yes, "each badge takes its active state");
    Values config{};
    check(config_snapshot(config_json(), config) && config[depth] == "300", "five owned fields enable editing");
    check(!config_snapshot("{\"config\":" + config_values_json() + "}", config), "missing descriptors disable editing");
    for (const char* bad : {"", "1 2", "０", "1,000", "0x1", "NaN", "1e-350", "1e-310", "-1", "10000.1", "9m"})
        check(input_value(bad, depth).empty(), "invalid number rejected");
    check(input_value(" +0325.5e0 ", depth) == "325.5" && input_value("1e2", stale).empty() &&
        input_value("1.23456789", trail) == "1.23456789", "decimal normalization without six-digit rounding");
}

struct Monitor {
    HWND panel = nullptr;
    unsigned moving = 0, fullPaint = 0;
    bool paints[itemCount]{};
    void reset() { moving = fullPaint = 0; for (auto& paint : paints) paint = false; }
};
LRESULT CALLBACK monitor_proc(HWND h, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR id, DWORD_PTR context) {
    auto& monitor = *reinterpret_cast<Monitor*>(context);
    if (msg == WM_WINDOWPOSCHANGED && id != itemCount + 1) ++monitor.moving;
    if (msg == WM_PAINT && id != itemCount + 1) monitor.paints[id - 1] = true;
    if (msg == WM_PAINT && id == itemCount + 1) {
        RECT paint{}, client{};
        if (GetUpdateRect(h, &paint, FALSE) && GetClientRect(h, &client) && EqualRect(&paint, &client))
            ++monitor.fullPaint;
    }
    if (msg == WM_NCDESTROY) RemoveWindowSubclass(h, monitor_proc, id);
    return DefSubclassProc(h, msg, wp, lp);
}
struct Mock {
    enum Response { accept, reject, writeError, malformed, transport, busy, staleScope } response = accept;
    unsigned calls = 0, refreshes = 0, gated = 0;
    // The next `okFirst` calls succeed whatever `response` says (a batch that fails after its first sends).
    unsigned okFirst = 0;
    // The real host (plugin_gui_host.h do_call) lets a screen call the IPC only while it dispatches user
    // input; focus lost because the GUI was deactivated arrives outside that. Tests clear `input` for it.
    bool input = true;
    // When set, the mock gates like the real host: only while ui_dispatch::dispatch handles user input.
    const bool* dispatching = nullptr;
    std::string last;
    static SwResult SWPLUGIN_CALL ipc(void* ctx, const SwText* request, char* output, uint32_t capacity, uint32_t* length) {
        auto& m = *static_cast<Mock*>(ctx);
        *length = 0;
        if (!m.input || (m.dispatching && !*m.dispatching)) { ++m.gated; return SWPLUGIN_GUI_E_DISCONNECTED; }
        ++m.calls;
        m.last.assign(request->data, request->bytes);
        *length = 0;
        const Response response = m.okFirst ? (--m.okFirst, accept) : m.response;
        if (response == transport) return SWPLUGIN_GUI_E_TRANSPORT;
        if (response == busy) return SWPLUGIN_GUI_E_BUSY;
        if (response == staleScope) return SWPLUGIN_GUI_E_STALE;
        std::string result;
        const auto fields = object(m.last);
        const auto key = string_value(raw(fields, "key"));
        if (response == reject) result = R"({"ok":false,"error":"out_of_range"})";
        else if (response == writeError) result = R"({"ok":false,"error":"config_write_failed"})";
        else if (response == malformed) result = R"({"ok":true,"key":"fakemissile.enabled","value":4})";
        else if (raw(fields, "defaults") == "true")
            result = "{\"ok\":true,\"plugin\":\"fakemissile\",\"config\":" + config_values_json() + "}";
        else result = "{\"ok\":true,\"key\":\"" + key + "\",\"value\":" + raw(fields, "value") + "}";
        check(result.size() < capacity, "mock IPC buffer");
        std::memcpy(output, result.data(), result.size());
        *length = (uint32_t)result.size();
        return SWPLUGIN_OK;
    }
    static SwResult SWPLUGIN_CALL refresh(void* ctx) { ++static_cast<Mock*>(ctx)->refreshes; return SWPLUGIN_OK; }
    // host.confirm as the player answers it: `answer` is the choice; `asks` counts the questions and `askedText` keeps the last one.
    enum class Answer { yes, no, cannotAnswer } answer = Answer::yes;
    unsigned asks = 0;
    std::string askedText;
    // The connection drops while the question is open (the screen must not send after it).
    bool disconnectWhileAsked = false;
    SwPluginGuiApi* screenApi = nullptr;
    void* screenContext = nullptr;
    static SwResult SWPLUGIN_CALL confirm(void* ctx, const SwText* message, uint32_t* accepted) {
        auto& m = *static_cast<Mock*>(ctx);
        *accepted = 0;
        ++m.asks;
        m.askedText.assign(message->data, message->bytes);
        if (m.disconnectWhileAsked && m.screenApi) m.screenApi->set_connected(m.screenContext, 0);
        if (m.answer == Answer::cannotAnswer) return SWPLUGIN_GUI_E_BUSY;
        *accepted = m.answer == Answer::yes ? 1u : 0u;
        return SWPLUGIN_OK;
    }
};
struct Gui {
    HMODULE module = nullptr;
    SwPluginGuiApi api{};
    SwPluginGuiView view{};
    HWND parent = nullptr;
    HFONT font = nullptr, heading = nullptr;
    int dpi = 96;
    Mock mock;
    Monitor monitor;
    bool oldHost = false;   // the host reports the size it had before host.confirm was added
    bool load(const char* dll) {
        module = LoadLibraryA(dll);
        check(module != nullptr, "load FakeMissile DLL");
        if (!module) return false;
        auto describe = reinterpret_cast<SwPluginDescribe>(GetProcAddress(module, "swplugin_describe"));
        auto init = reinterpret_cast<SwPluginGuiInit>(GetProcAddress(module, "swplugin_gui_init"));
        check(describe && GetProcAddress(module, "swplugin_init"), "server exports");
        check(init != nullptr, "GUI export swplugin_gui_init");
        if (!init || !describe) return false;
        SwPluginInfo info{}; info.size = sizeof info; api.size = sizeof api;
        bool ok = describe(&info) == SWPLUGIN_OK && init(&api) == SWPLUGIN_OK;
        check(ok && info.version.major == 1 && info.version.minor == 1 && info.version.patch == 0 &&
            api.plugin_version.major == info.version.major && api.plugin_version.minor == info.version.minor &&
            api.plugin_version.patch == info.version.patch, "server and GUI product version 1.1.0");
        return ok;
    }
    int scale(int n) const { return MulDiv(n, dpi, 96); }
    bool create(int testDpi, int height) {
        dpi = testDpi;
        NONCLIENTMETRICSW metrics{sizeof metrics};
        if (!SystemParametersInfoW(SPI_GETNONCLIENTMETRICS, sizeof metrics, &metrics, 0)) {
            std::printf("SPI_GETNONCLIENTMETRICS: %lu\n", GetLastError()); return false;
        }
        metrics.lfMessageFont.lfHeight = -scale(13);
        font = CreateFontIndirectW(&metrics.lfMessageFont);
        metrics.lfMessageFont.lfHeight = -scale(16); metrics.lfMessageFont.lfWeight = FW_BOLD;
        heading = CreateFontIndirectW(&metrics.lfMessageFont);
        parent = CreateWindowExW(WS_EX_TOOLWINDOW, L"STATIC", L"", WS_POPUP | WS_VISIBLE,
            -20000, -20000, scale(840), height, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
        if (!parent || !font || !heading) {
            std::printf("CreateWindow/CreateFont: %lu (parent=%p font=%p heading=%p)\n",
                GetLastError(), (void*)parent, (void*)font, (void*)heading); return false;
        }
        SwPluginGuiHost host{sizeof host, SWPLUGIN_GUI_ABI_MAJOR, SWPLUGIN_GUI_ABI_MINOR, 0, &mock, Mock::ipc, Mock::refresh, nullptr, Mock::confirm};
        if (oldHost) host.size = (uint32_t)offsetof(SwPluginGuiHost, confirm);
        SwPluginGuiCreate create{};
        create.size = sizeof create; create.parent = parent; create.module = module; create.host = &host;
        create.layout = {sizeof(SwPluginGuiLayout), (uint32_t)dpi, scale(840), height, font, heading};
        view.size = sizeof view;
        const auto result = api.create(&create, &view);
        if (result != SWPLUGIN_OK || !view.child) {
            std::printf("GUI create: %d Win32 error %lu\n", result, GetLastError()); return false;
        }
        check(GetParent(view.child) == parent && !IsWindowVisible(view.child) &&
            !(GetWindowLongPtrW(view.child, GWL_STYLE) & WS_CLIPCHILDREN), "hidden direct child without WS_CLIPCHILDREN");
        api.layout(view.view_context, &create.layout);
        api.set_connected(view.view_context, 1);
        api.set_visible(view.view_context, 1);
        SetWindowSubclass(view.child, monitor_proc, itemCount + 1, (DWORD_PTR)&monitor);
        for (unsigned i = 0; i < itemCount; ++i) {
            check(hwnd(i) != nullptr, "layout control HWND exists");
            SetWindowSubclass(hwnd(i), monitor_proc, i + 1, (DWORD_PTR)&monitor);
        }
        return true;
    }
    void update(const std::string& statusJson, const std::string& configJson = config_json()) {
        SwPluginGuiSnapshot snapshot{sizeof snapshot, SWPLUGIN_GUI_SNAPSHOT_HOOKED, slice(statusJson), slice(configJson)};
        api.update(view.view_context, &snapshot);
    }
    void close() {
        if (view.child) {
            HWND child = view.child;
            api.destroy(view.view_context);
            check(!IsWindow(child), "destroy releases child");
            view = {};
        }
        if (parent) DestroyWindow(parent);
        if (font) DeleteObject(font);
        if (heading) DeleteObject(heading);
        parent = nullptr; font = heading = nullptr;
    }
    ~Gui() { close(); if (module) FreeLibrary(module); }
    HWND hwnd(unsigned item) const { return GetDlgItem(view.child, item + 1); }
    RECT rect(unsigned item) const {
        RECT r{};
        GetWindowRect(hwnd(item), &r);
        MapWindowPoints(HWND_DESKTOP, view.child, reinterpret_cast<POINT*>(&r), 2);
        return r;
    }
    void flush() { RedrawWindow(view.child, nullptr, nullptr, RDW_UPDATENOW | RDW_ALLCHILDREN); }
    bool fit(unsigned item, const std::wstring& label, RECT rect, bool diagnostic = true) const {
        if (label.empty()) return true;
        HWND child = hwnd(item);
        const auto font = (HFONT)SendMessageW(child, WM_GETFONT, 0, 0);
        check(font == ((item == title || item == settingsTitle || item == statusTitle) ? heading : this->font),
            "actual control borrows the correct font");
        const bool badge = item == overall || (item >= providerFirst && item <= providerLast) ||
            (item >= ordersFirst && item <= ordersLast) || (item >= applyFirst && item <= applyLast);
        const bool edit = item == trailEdit || item == depthEdit;
        if (badge) InflateRect(&rect, -scale(4), -scale(2));
        else if (item == enableBox || item == shipBox) rect.left += scale(20);
        else if (push_button(child)) InflateRect(&rect, -scale(4), -scale(4));
        else if (edit && diagnostic) {
            SendMessageW(child, EM_GETRECT, 0, (LPARAM)&rect);
            RECT client{};
            GetClientRect(child, &client);
            RECT inside{};
            if (!IntersectRect(&inside, &client, &rect)) return false;
            rect = inside;
        }
        const bool multi = item == subtitle || item == enableHelp || item == depthHelp || item == shipHelp ||
            item == enterHelp || item == feedback || item == counts || item == totals || item == statusHelp;
        HDC dc = GetDC(child);
        const auto old = SelectObject(dc, font);
        const int w = rect.right - rect.left, h = rect.bottom - rect.top;
        RECT needed{0,0,w,0};
        DrawTextW(dc, label.c_str(), -1, &needed, DT_CALCRECT | DT_NOPREFIX | (multi ? DT_WORDBREAK : DT_SINGLELINE));
        SelectObject(dc, old);
        ReleaseDC(child, dc);
        const bool fits = needed.right > 0 && needed.bottom > 0 && needed.right <= w && needed.bottom <= h;
        if (!fits && diagnostic) std::printf("DPI %d item %u: allocated %d x %d, measured %ld x %ld\n",
            dpi, item, w, h, needed.right, needed.bottom);
        return fits;
    }
    void fit_all() {
        RECT panel{};
        GetClientRect(view.child, &panel);
        for (unsigned i = 0; i < itemCount; ++i) {
            const auto r = rect(i);
            check(r.left >= scale(12) && r.right <= panel.right - scale(12), "control within panel side margins");
            check(fit(i, text(hwnd(i)), r), "actual HWND text fits");
            for (unsigned j = 0; j < i; ++j) {
                RECT intersection{};
                const auto sibling = rect(j);
                check(!IntersectRect(&intersection, &r, &sibling), "control rectangles do not intersect");
            }
        }
    }
};

void tooltip_tests(const Gui& gui) {
    struct Search { HWND panel; HWND tooltip = nullptr; } search{gui.view.child};
    EnumThreadWindows(GetCurrentThreadId(), [](HWND hwnd, LPARAM arg) -> BOOL {
        auto& state = *reinterpret_cast<Search*>(arg);
        wchar_t cls[64]{};
        GetClassNameW(hwnd, cls, _countof(cls));
        if (std::wcscmp(cls, TOOLTIPS_CLASSW) != 0) return TRUE;
        TOOLINFOW ti{};
        ti.cbSize = TTTOOLINFOW_V2_SIZE; ti.hwnd = state.panel; ti.uId = overall + 1;
        if (!SendMessageW(hwnd, TTM_GETTOOLINFOW, 0, (LPARAM)&ti)) return TRUE;
        state.tooltip = hwnd;
        return FALSE;
    }, (LPARAM)&search);
    check(search.tooltip != nullptr, "tooltip registers an independent tracking tool");
    if (!search.tooltip) return;
    check(SendMessageW(search.tooltip, TTM_GETMAXTIPWIDTH, 0, 0) == gui.scale(420), "actual tooltip wrap width");
    const auto reason = wide(badges[applying].tip);
    for (bool keyboard : {false, true}) {
        TOOLINFOW tool{};
        wchar_t buffer[1024]{};
        tool.cbSize = TTTOOLINFOW_V2_SIZE; tool.hwnd = gui.view.child;
        tool.uId = keyboard ? overall + 1 : reinterpret_cast<UINT_PTR>(gui.hwnd(overall));
        tool.lpszText = buffer;
        check(SendMessageW(search.tooltip, TTM_GETTOOLINFOW, 0, (LPARAM)&tool) != 0 &&
            (tool.uFlags & (keyboard ? TTF_TRACK : (TTF_IDISHWND | TTF_SUBCLASS))) ==
                (keyboard ? TTF_TRACK : (TTF_IDISHWND | TTF_SUBCLASS)), "mouse and Tab use separate tooltip registrations");
        tool.lpszText = buffer;
        SendMessageW(search.tooltip, TTM_GETTEXTW, _countof(buffer), (LPARAM)&tool);
        check(buffer == reason, "tooltip carries the full current reason");
    }
    HDC dc = GetDC(search.tooltip);
    auto old = SelectObject(dc, gui.font);
    RECT single{}, multi{0, 0, gui.scale(420), 0};
    DrawTextW(dc, reason.c_str(), -1, &single, DT_CALCRECT | DT_NOPREFIX | DT_SINGLELINE);
    DrawTextW(dc, reason.c_str(), -1, &multi, DT_CALCRECT | DT_NOPREFIX | DT_WORDBREAK);
    check(multi.right <= gui.scale(420) && multi.bottom > single.bottom, "full tooltip reason wraps at actual maximum width");
    SelectObject(dc, old); ReleaseDC(search.tooltip, dc);
}
void layout_tests(Gui& gui, int dpi, int clientHeight, bool scroll) {
    if (!gui.create(dpi, clientHeight)) { check(false, "create actual Win32 view"); return; }
    for (unsigned kind = 0; kind < 3; ++kind) {
        gui.update(status("ready","current",true,false,128,UINT64_MAX,kind,128,INT32_MAX,true));
        gui.fit_all();
    }
    tooltip_tests(gui);
    for (const char* message : {inProgress, changed, rejected, writeFailed, invalidNumber, uncertain})
        check(gui.fit(feedback, wide(message), gui.rect(feedback)), "operation feedback fits");
    for (const wchar_t* value : {L"0", L"10000", L"325.5", L"0.000123456", L"1.23456e-307", L"—"})
        check(gui.fit(depthEdit, value, gui.rect(depthEdit)), "canonical edit text fits");
    for (const auto& badge : badges) check(gui.fit(overall, wide(badge.label), gui.rect(overall)), "overall badge text fits");
    RECT shortRect = gui.rect(subtitle); shortRect.bottom = shortRect.top + 1;
    RECT narrowRect = gui.rect(depthUnit); narrowRect.right = narrowRect.left + 1;
    check(!gui.fit(subtitle, text(gui.hwnd(subtitle)), shortRect, false), "negative control detects insufficient height");
    check(!gui.fit(depthUnit, L"m", narrowRect, false), "negative control detects insufficient one-line width");
    {   // staleTicks stays in the ini and config.set only: no control on the screen shows it.
        struct Seen { std::wstring label; bool found = false; } seen{wide(settings[stale].label)};
        EnumChildWindows(gui.view.child, [](HWND child, LPARAM data) -> BOOL {
            auto& s = *reinterpret_cast<Seen*>(data);
            if (text(child).find(s.label) != std::wstring::npos) s.found = true;
            return TRUE;
        }, (LPARAM)&seen);
        check(!seen.found, "the order lifetime (staleTicks) has no field on the screen");
    }
    // The largest version text wraps the subtitle and pushes the view down; an ordinary one keeps
    // the header on one line, with the title and subtitle where the WebMap screen has them.
    const LONG grownTop = gui.rect(settingsTitle).top;
    gui.update(status("ready","current",true,false,128,UINT64_MAX,2,128,INT32_MAX,false));
    gui.fit_all();
    const auto atLogical = [&](LONG actual, int logical) { return std::abs(actual - MulDiv(logical, dpi, 96)) <= 1; };
    check(atLogical(gui.rect(title).top, 10) && atLogical(gui.rect(title).left, 18) && atLogical(gui.rect(subtitle).top, 36) &&
        atLogical(gui.rect(subtitle).bottom, 56) && atLogical(gui.rect(settingsTitle).top, 76),
        "ordinary versions keep the header where the WebMap screen has it");
    check(grownTop > gui.rect(settingsTitle).top, "a wrapped subtitle lays the view out again and pushes it down");
    SCROLLINFO range{sizeof range, SIF_ALL};
    GetScrollInfo(gui.view.child, SB_VERT, &range);
    if ((range.nMax + 1 > (int)range.nPage) != scroll)
        std::printf("unexpected scroll DPI %d content %d page %u subtitle bottom %ld feedback bottom %ld\n",
            dpi, range.nMax + 1, range.nPage, gui.rect(subtitle).bottom, gui.rect(feedback).bottom);
    check((range.nMax + 1 > (int)range.nPage) == scroll, "vertical scroll only when content exceeds viewport");
    if (scroll) {
        SetFocus(gui.hwnd(defaults));
        GetScrollInfo(gui.view.child, SB_VERT, &range);
        check(range.nPos > 0 && gui.rect(defaults).bottom <= clientHeight, "keyboard focus scrolls an offscreen control into view");
    }
    SendMessageW(gui.view.child, WM_VSCROLL, SB_BOTTOM, 0);
    GetScrollInfo(gui.view.child, SB_VERT, &range);
    check(range.nPos == (scroll ? range.nMax + 1 - (int)range.nPage : 0), "scroll reaches end");
    const int scrolled = range.nPos;
    gui.flush(); gui.monitor.reset();
    gui.update(status("ready","current",true,false,128,UINT64_MAX,2,128,INT32_MAX,false));
    gui.flush();
    check(gui.monitor.moving == 0 && gui.monitor.fullPaint == 0, "identical snapshot neither moves nor paints whole view");
    for (bool painted : gui.monitor.paints) check(!painted, "identical snapshot leaves controls untouched");
    gui.update(status("ready","current",true,false,1,1,2,128,INT32_MAX,false));
    gui.flush();
    check(gui.monitor.moving == 0 && gui.monitor.fullPaint == 0 && gui.monitor.paints[totals],
        "shortening a count repaints its field");
    for (unsigned i = 0; i < itemCount; ++i) if (i != totals)
        check(!gui.monitor.paints[i], "shortening a count leaves other controls untouched");
    gui.monitor.reset();
    RedrawWindow(gui.view.child, nullptr, nullptr, RDW_INVALIDATE | RDW_UPDATENOW | RDW_ALLCHILDREN);
    check(gui.monitor.fullPaint > 0, "negative control detects injected broad redraw");
    GetScrollInfo(gui.view.child, SB_VERT, &range);
    check(range.nPos == scrolled, "polling holds scroll position");
    SendMessageW(gui.view.child, WM_VSCROLL, SB_TOP, 0);
    GetScrollInfo(gui.view.child, SB_VERT, &range);
    check(range.nPos == 0, "can scroll back to top");
    if (scroll) {
        SendMessageW(gui.view.child, WM_MOUSEWHEEL, MAKEWPARAM(0, (SHORT)-WHEEL_DELTA), 0);
        GetScrollInfo(gui.view.child, SB_VERT, &range);
        check(range.nPos > 0, "wheel scrolls the view");
        SendMessageW(gui.view.child, WM_VSCROLL, SB_TOP, 0);
    }
    // Unsent numbers: both 未確定 marks and the 確定 button are on the screen and fit at every DPI.
    SetWindowTextW(gui.hwnd(trailEdit), L"7"); SetWindowTextW(gui.hwnd(depthEdit), L"8");
    check(windows_with_text(gui.view.child, L"未確定").size() == 2, "each unsent edit shows 未確定");
    check(windows_with_text(gui.view.child, L"確定").size() == 1, "one 確定 button on the screen");
    gui.fit_all();
    gui.update(R"({"rows":[]})");
    gui.fit_all();
    gui.close();
    std::printf("DPI %d, client height %d, scroll %s: checked\n", dpi, clientHeight, scroll ? "yes" : "no");
}
void operation_tests(Gui& gui) {
    if (!gui.create(96, 525)) { check(false, "recreate GUI for operations"); return; }
    gui.update(status());
    const HWND panel = gui.view.child;
    const HWND depthControl = gui.hwnd(depthEdit), trailControl = gui.hwnd(trailEdit), defaultsControl = gui.hwnd(defaults);
    const auto buttons = windows_with_text(panel, L"確定");
    const HWND confirmButton = buttons.size() == 1 ? buttons[0] : nullptr;
    auto& m = gui.mock;
    auto set = [](HWND hwnd, const wchar_t* value) { SetFocus(hwnd); SetWindowTextW(hwnd, value); };
    auto enter = [](HWND hwnd) { SendMessageW(hwnd, WM_KEYDOWN, VK_RETURN, 0); };
    auto press = [](HWND button) { if (button) SendMessageW(button, BM_CLICK, 0, 0); };
    auto pending = [&] { return (int)windows_with_text(panel, L"未確定").size(); };
    auto confirmable = [&] { return confirmButton != nullptr && IsWindowEnabled(confirmButton) != FALSE; };
    auto feedbackText = [&] { return text(gui.hwnd(feedback)); };

    // Poll keeps the typed text and its selection; Enter sends that one edit.
    set(depthControl, L" 325.5e0 ");
    SendMessageW(depthControl, EM_SETSEL, 1, 3);
    gui.update(status());
    DWORD first = 0, last = 0;
    SendMessageW(depthControl, EM_GETSEL, (WPARAM)&first, (LPARAM)&last);
    check(text(depthControl) == L" 325.5e0 " && first == 1 && last == 3, "poll preserves unsent text and selection");
    enter(depthControl);
    check(m.calls == 1 && m.refreshes == 1 && m.last == set_request(depth, "325.5") &&
        text(depthControl) == L"325.5", "Enter sends once and reflects response");
    SetFocus(trailControl);
    check(m.calls == 1, "focus change after Enter does not send again");

    // Typing sends nothing. Moving between the screen's controls or to another window keeps the value and its mark.
    check(!confirmable() && pending() == 0, "nothing unsent: 確定 is disabled and no 未確定 shows");
    set(depthControl, L"10");
    check(m.calls == 1 && text(depthControl) == L"10" && pending() == 1 && confirmable(),
        "typing sends nothing, shows 未確定 and enables 確定");
    SetFocus(defaultsControl);
    check(m.calls == 1 && m.gated == 0 && text(depthControl) == L"10" && pending() == 1, "focus to a button sends nothing");
    const HWND otherApp = CreateWindowExW(0, L"STATIC", L"other", WS_POPUP | WS_VISIBLE, 0, 0, 10, 10, nullptr, nullptr, nullptr, nullptr);
    m.input = false;
    SetFocus(otherApp);
    check(m.calls == 1 && m.gated == 0 && text(depthControl) == L"10" && pending() == 1,
        "another window sends nothing and keeps the unsent value");
    m.input = true;
    SetFocus(depthControl);
    check(m.calls == 1 && text(depthControl) == L"10" && pending() == 1, "coming back keeps the unsent value");
    DestroyWindow(otherApp);
    enter(depthControl);
    check(m.calls == 2 && m.refreshes == 2 && m.last == set_request(depth, "10") && text(depthControl) == L"10" &&
        pending() == 0 && !confirmable(), "Enter sends only its own edit");

    // 確定 sends every unsent number in screen order (trail, then depth) and clears their marks.
    set(trailControl, L"17.25"); set(depthControl, L"326");
    check(m.calls == 2 && pending() == 2 && confirmable(), "two unsent numbers, 確定 enabled");
    press(confirmButton);
    check(m.calls == 4 && m.refreshes == 3 && m.last == set_request(depth, "326") && text(trailControl) == L"17.25" &&
        text(depthControl) == L"326" && pending() == 0 && !confirmable() && feedbackText() == wide(changed),
        "確定 sends each unsent number in order and clears 未確定");

    // An out-of-range number is not sent and stays unsent; the valid one still goes. Both orders.
    set(trailControl, L"9999"); set(depthControl, L"500");
    press(confirmButton);
    check(m.calls == 5 && m.last == set_request(depth, "500") && text(trailControl) == L"9999" && pending() == 1 &&
        confirmable() && feedbackText() == wide(invalidNumber),
        "an out-of-range edit stays unsent and the valid one is sent");
    set(trailControl, L"12"); set(depthControl, L"10001");
    press(confirmButton);
    check(m.calls == 6 && m.last == set_request(trail, "12") && text(depthControl) == L"10001" && pending() == 1 &&
        feedbackText() == wide(invalidNumber),
        "a valid edit goes before an out-of-range one, which stays unsent");
    SendMessageW(depthControl, WM_KEYDOWN, VK_ESCAPE, 0);
    check(m.calls == 6 && text(depthControl) == L"500" && pending() == 0 && !confirmable(),
        "Escape returns to the confirmed value and clears 未確定");

    // A failed send stops the batch: the failed edit keeps its typed text and 未確定 (decided 2026-12-16, so 確定
    // can send it again), the later edit stays unsent, and an earlier saved edit stays confirmed.
    set(trailControl, L"5"); set(depthControl, L"600");
    m.response = Mock::writeError;
    press(confirmButton);
    check(m.calls == 7 && m.last == set_request(trail, "5") && text(trailControl) == L"5" && text(depthControl) == L"600" &&
        pending() == 2 && confirmable() && feedbackText() == wide(writeFailed),
        "a failed first send stops the batch, keeps the failed edit 未確定 and the later edit unsent");
    set(trailControl, L"6");
    m.okFirst = 1;
    press(confirmButton);
    check(m.calls == 9 && m.last == set_request(depth, "600") && text(trailControl) == L"6" && text(depthControl) == L"600" &&
        pending() == 1 && confirmable() && feedbackText() == wide(writeFailed),
        "a failure after a success keeps the success and keeps the failed edit 未確定");
    m.response = Mock::accept; m.okFirst = 0;

    // Hiding the screen sends nothing and keeps the unsent number and its mark, even when Enter, 確定, 既定 and a
    // poll arrive while it is hidden. Showing it again shows them still.
    set(depthControl, L"42");
    const unsigned hiddenCalls = m.calls, hiddenGated = m.gated;
    gui.api.set_visible(gui.view.view_context, 0);
    enter(depthControl);
    press(confirmButton);
    press(defaultsControl);
    gui.update(status());
    check(m.calls == hiddenCalls && m.gated == hiddenGated && text(depthControl) == L"42" && pending() == 1,
        "while hidden, Enter, 確定, 既定 and a poll send nothing and keep the unsent number");
    gui.api.set_visible(gui.view.view_context, 1);
    check(text(depthControl) == L"42" && pending() == 1 && confirmable(),
        "showing the screen again keeps the unsent number and its mark");

    // A checkbox sends its own key and leaves the unsent number alone.
    SendMessageW(gui.hwnd(shipBox), BM_CLICK, 0, 0);
    check(m.calls == 10 && m.last == set_request(underShip, "0") && text(depthControl) == L"42" && pending() == 1,
        "a checkbox sends one scoped key and keeps the unsent number");

    // Failures on a single send keep the typed text and 未確定, and report why.
    set(depthControl, L"800");
    m.response = Mock::writeError;
    enter(depthControl);
    check(m.calls == 11 && m.refreshes == 7 && text(depthControl) == L"800" && pending() == 1 && feedbackText() == wide(writeFailed),
        "save failure keeps the typed value 未確定 and shows reason");
    set(depthControl, L"900");
    m.response = Mock::reject;
    enter(depthControl);
    check(m.calls == 12 && m.refreshes == 7 && text(depthControl) == L"900" && pending() == 1 && feedbackText() == wide(rejected),
        "rejection keeps the typed value 未確定");
    m.response = Mock::transport;
    set(depthControl, L"700"); enter(depthControl); enter(depthControl);
    check(m.calls == 13 && m.refreshes == 8 && text(depthControl) == L"700" && pending() == 1 && !IsWindowEnabled(depthControl) &&
        feedbackText() == wide(uncertain), "transport loss keeps the typed value, disables edits and never retransmits");
    gui.update(status());
    m.response = Mock::malformed;
    set(depthControl, L"400"); enter(depthControl);
    check(m.calls == 14 && m.refreshes == 9 && text(depthControl) == L"400" && pending() == 1 && !IsWindowEnabled(depthControl),
        "wrong-key success is treated as unknown");
    gui.update(status());
    m.response = Mock::accept;

    // 既定に戻す sends one bulk request and discards the unsent number.
    set(depthControl, L"987");
    press(defaultsControl);
    check(m.calls == 15 && m.refreshes == 10 && m.last == defaults_request && text(depthControl) == L"300" && pending() == 0,
        "defaults submits one bulk request and discards unsent numbers");

    // Disconnect discards the unsent number and forbids sending.
    set(depthControl, L"987");
    gui.api.set_connected(gui.view.view_context, 0);
    enter(depthControl);
    check(m.calls == 15 && text(depthControl) == wide(dash) && !IsWindowEnabled(depthControl) && pending() == 0 && !confirmable(),
        "disconnect discards unsent numbers and their marks, and forbids sending");
    gui.api.set_connected(gui.view.view_context, 1);
    gui.update(R"({"rows":[]})");
    check(text(depthControl) == L"300" && IsWindowEnabled(depthControl), "reconnect accepts fresh config even with missing status");

    // A refused 既定に戻す keeps the unsent number and its mark (decided 2026-12-16: nothing was reset, so the
    // typed value is not lost either). 確定 then still sends it.
    for (Mock::Response refused : { Mock::reject, Mock::writeError }) {
        gui.update(status());
        m.response = refused;
        set(depthControl, L"987");
        const unsigned before = m.calls;
        press(defaultsControl);
        check(m.calls == before + 1 && m.last == defaults_request && text(depthControl) == L"987" && pending() == 1 && confirmable(),
            "a refused 既定に戻す keeps the unsent number and its 未確定 mark");
        m.response = Mock::accept;
        gui.update(status());
        press(confirmButton);
        check(m.calls == before + 2 && m.last == set_request(depth, "987") && pending() == 0,
            "after a refused 既定に戻す, 確定 sends the kept number");
    }
    gui.close();
}
}
// 既定に戻す asks the player first, through host.confirm. いいえ sends nothing and changes nothing; はい sends the one
// bulk request as before; a host without confirm sends at once; a question that cannot be answered sends nothing.
void reset_confirm_tests(Gui& gui) {
    auto& m = gui.mock;
    auto set = [](HWND hwnd, const wchar_t* value) { SetFocus(hwnd); SetWindowTextW(hwnd, value); };
    auto press = [](HWND button) { if (button) SendMessageW(button, BM_CLICK, 0, 0); };
    const std::string question = u8"すべての設定を既定の値に戻します。よろしいですか？";
    // A fresh screen (the host variant chosen), a connected status, and the counters cleared.
    auto start = [&](bool withoutConfirm) {
        gui.close();
        gui.oldHost = withoutConfirm;
        if (!gui.create(96, 525)) { check(false, "recreate GUI for reset confirmation"); return false; }
        gui.oldHost = false;
        gui.update(status());
        m.calls = m.refreshes = m.asks = 0; m.last.clear(); m.answer = Mock::Answer::yes; m.response = Mock::accept;
        m.disconnectWhileAsked = false; m.screenApi = &gui.api; m.screenContext = gui.view.view_context;
        return true;
    };
    if (start(false)) {
        const HWND panel = gui.view.child, depthControl = gui.hwnd(depthEdit), defaultsControl = gui.hwnd(defaults);
        const HWND feedbackControl = gui.hwnd(feedback);
        set(depthControl, L"987");
        const std::wstring feedbackBefore = text(feedbackControl);
        m.answer = Mock::Answer::no;
        press(defaultsControl);
        check(m.asks == 1 && m.askedText == question, "既定に戻す asks the player once, with the question");
        check(m.calls == 0 && m.refreshes == 0 && m.last.empty(), "いいえ sends nothing");
        check(text(depthControl) == L"987" && windows_with_text(panel, L"未確定").size() == 1,
            "いいえ keeps the unsent number and its 未確定 mark");
        check(text(feedbackControl) == feedbackBefore, "いいえ leaves the feedback unchanged");
    }
    if (start(false)) {
        const HWND panel = gui.view.child, depthControl = gui.hwnd(depthEdit), defaultsControl = gui.hwnd(defaults);
        set(depthControl, L"987");
        press(defaultsControl);
        check(m.asks == 1 && m.calls == 1 && m.last == defaults_request && m.refreshes == 1,
            "はい sends the one bulk request");
        check(text(depthControl) == L"300" && windows_with_text(panel, L"未確定").empty(),
            "はい discards the unsent number, as before");
    }
    if (start(false)) {
        const HWND depthControl = gui.hwnd(depthEdit), defaultsControl = gui.hwnd(defaults);
        set(depthControl, L"987");
        m.answer = Mock::Answer::cannotAnswer;
        press(defaultsControl);
        check(m.asks == 1 && m.calls == 0 && text(depthControl) == L"987", "an unanswered question sends nothing");
    }
    if (start(false)) {
        const HWND depthControl = gui.hwnd(depthEdit), defaultsControl = gui.hwnd(defaults);
        set(depthControl, L"987");
        m.disconnectWhileAsked = true;
        press(defaultsControl);
        check(m.asks == 1 && m.calls == 0, "a disconnect while the question is open: yes still sends nothing");
    }
    if (start(false)) {
        const HWND defaultsControl = gui.hwnd(defaults);
        gui.api.set_connected(gui.view.view_context, 0);
        press(defaultsControl);
        check(m.asks == 0 && m.calls == 0, "a reset that cannot be sent is not asked about");
    }
    if (start(true)) {
        const HWND depthControl = gui.hwnd(depthEdit), defaultsControl = gui.hwnd(defaults);
        set(depthControl, L"987");
        press(defaultsControl);
        check(m.asks == 0 && m.calls == 1 && m.last == defaults_request && text(depthControl) == L"300",
            "an older host without confirm sends at once, as before");
    }
    gui.close();
}
// Clicks go through the GUI's own message loop step (ui_dispatch), with the host's input gate.
void dispatch_tests(Gui& gui) {
    if (!gui.create(96, 525)) { check(false, "recreate GUI for dispatch"); return; }
    gui.update(status());
    auto& m = gui.mock;
    bool dispatching = false;
    m.dispatching = &dispatching;
    m.response = Mock::accept;
    const HWND panel = gui.view.child;
    const auto buttons = windows_with_text(panel, L"確定");
    const HWND confirmButton = buttons.size() == 1 ? buttons[0] : nullptr;
    const HWND depthControl = gui.hwnd(depthEdit), trailControl = gui.hwnd(trailEdit), ship = gui.hwnd(shipBox);
    auto pump = [&] {
        MSG msg;
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) ui_dispatch::dispatch(gui.parent, msg, dispatching);
    };
    auto click = [&](HWND button) {
        if (!button) return;
        RECT box{}; GetClientRect(button, &box);
        const LPARAM at = MAKELPARAM(8, (box.bottom - box.top) / 2);
        PostMessageW(button, WM_LBUTTONDOWN, MK_LBUTTON, at);
        PostMessageW(button, WM_LBUTTONUP, 0, at);
        pump();
    };
    auto pending = [&] { return (int)windows_with_text(panel, L"未確定").size(); };

    // A mouse click on 確定 sends the unsent numbers through the input gate: trail, then depth.
    SetFocus(trailControl); SetWindowTextW(trailControl, L"6");
    SetFocus(depthControl); SetWindowTextW(depthControl, L"333");
    unsigned calls = m.calls, gated = m.gated;
    click(confirmButton);
    check(m.calls == calls + 2 && m.last == set_request(depth, "333") && m.gated == gated &&
        text(depthControl) == L"333" && text(trailControl) == L"6" && pending() == 0,
        "a mouse click on 確定 sends the unsent numbers as user input");
    check(GetFocus() == depthControl, "once 確定 disables itself, the focus goes to the edit last sent, not to 既定に戻す");

    // A checkbox click sends only its key; the unsent number stays unsent.
    SetFocus(depthControl); SetWindowTextW(depthControl, L"334");
    const bool checked = SendMessageW(ship, BM_GETCHECK, 0, 0) == BST_CHECKED;
    calls = m.calls; gated = m.gated;
    click(ship);
    check(m.calls == calls + 1 && m.last == set_request(underShip, checked ? "0" : "1") && m.gated == gated &&
        text(depthControl) == L"334" && pending() == 1,
        "clicking a checkbox sends only its key and keeps the unsent number");

    // A request refused before sending (outside user input) keeps the typed text and 未確定, and is not unknown.
    calls = m.calls; gated = m.gated;
    SetFocus(depthControl);
    SendMessageW(depthControl, WM_KEYDOWN, VK_RETURN, 0);
    check(m.calls == calls && m.gated == gated + 1 && text(gui.hwnd(feedback)) == wide(rejected) &&
        IsWindowEnabled(depthControl) && text(depthControl) == L"334" && pending() == 1,
        "a request refused before sending keeps the typed value 未確定 and the screen usable");
    m.dispatching = nullptr;
    gui.close();
}
// A save is reported by where it stands: re-read by the server, saved for the next connection, or saved for the next start.
void feedback_tests() {
    Values values{};
    const std::string key = key_name(0);
    const std::string applied = "{\"ok\":true,\"saved\":true,\"reloaded\":true,\"key\":\"" + key + "\",\"value\":1}";
    const std::string waiting = "{\"ok\":true,\"saved\":true,\"reloaded\":false,\"key\":\"" + key + "\",\"value\":1}";
    const std::string offline = "{\"ok\":true,\"saved\":true,\"key\":\"" + key + "\",\"value\":1}";
    Feedback f = mutation_feedback(applied, SWPLUGIN_OK, 0, values);
    check(f.message == changed, "re-read by the server: plain success");
    f = mutation_feedback(waiting, SWPLUGIN_OK, 0, values);
    check(f.message == savedPending, "saved, not yet re-read by the server: a waiting message");
    f = mutation_feedback(offline, SWPLUGIN_OK, 0, values);
    check(f.message == savedOffline, "saved without a server: applied when the server starts");
}

int main(int argc, char** argv) {
    if (argc != 2) { std::puts("usage: test_fakemissile_gui <fakemissile.dll>"); return 2; }
    check(enter_private_desktop(L"fakemissile_gui_test") != nullptr, "run the test windows on a private desktop");
    model_tests();
    feedback_tests();
    Gui gui;
    if (gui.load(argv[1])) {
        layout_tests(gui, 96, 525, false);
        layout_tests(gui, 120, 525, true);
        layout_tests(gui, 120, 850, false);
        layout_tests(gui, 144, 525, true);
        layout_tests(gui, 144, 850, false);
        operation_tests(gui);
        reset_confirm_tests(gui);
        dispatch_tests(gui);
    }
    if (failures) { std::printf("RESULT: FAIL (%d checks)\n", failures); return 1; }
    std::puts("RESULT: ok");
    return 0;
}
