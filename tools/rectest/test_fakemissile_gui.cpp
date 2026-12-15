#define NOMINMAX
#include <windows.h>
#include <commctrl.h>
#include <cstdio>
#include <cstdlib>
#include "../../plugins/fakemissile/fakemissile_gui_logic.h"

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
    unsigned calls = 0, refreshes = 0;
    std::string last;
    static SwResult SWPLUGIN_CALL ipc(void* ctx, const SwText* request, char* output, uint32_t capacity, uint32_t* length) {
        auto& m = *static_cast<Mock*>(ctx);
        ++m.calls;
        m.last.assign(request->data, request->bytes);
        *length = 0;
        if (m.response == transport) return SWPLUGIN_GUI_E_TRANSPORT;
        if (m.response == busy) return SWPLUGIN_GUI_E_BUSY;
        if (m.response == staleScope) return SWPLUGIN_GUI_E_STALE;
        std::string result;
        const auto fields = object(m.last);
        const auto key = string_value(raw(fields, "key"));
        if (m.response == reject) result = R"({"ok":false,"error":"out_of_range"})";
        else if (m.response == writeError) result = R"({"ok":false,"error":"config_write_failed"})";
        else if (m.response == malformed) result = R"({"ok":true,"key":"fakemissile.enabled","value":4})";
        else if (raw(fields, "defaults") == "true")
            result = "{\"ok\":true,\"plugin\":\"fakemissile\",\"config\":" + config_values_json() + "}";
        else result = "{\"ok\":true,\"key\":\"" + key + "\",\"value\":" + raw(fields, "value") + "}";
        check(result.size() < capacity, "mock IPC buffer");
        std::memcpy(output, result.data(), result.size());
        *length = (uint32_t)result.size();
        return SWPLUGIN_OK;
    }
    static SwResult SWPLUGIN_CALL refresh(void* ctx) { ++static_cast<Mock*>(ctx)->refreshes; return SWPLUGIN_OK; }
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
        SwPluginGuiHost host{sizeof host, SWPLUGIN_GUI_ABI_MAJOR, SWPLUGIN_GUI_ABI_MINOR, 0, &mock, Mock::ipc, Mock::refresh};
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
        else if (item == defaults) InflateRect(&rect, -scale(4), -scale(4));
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
    gui.update(R"({"rows":[]})");
    gui.fit_all();
    gui.close();
    std::printf("DPI %d, client height %d, scroll %s: checked\n", dpi, clientHeight, scroll ? "yes" : "no");
}
void operation_tests(Gui& gui) {
    if (!gui.create(96, 525)) { check(false, "recreate GUI for operations"); return; }
    gui.update(status());
    const HWND depthControl = gui.hwnd(depthEdit), trailControl = gui.hwnd(trailEdit), defaultsControl = gui.hwnd(defaults);
    auto& m = gui.mock;
    auto set = [](HWND hwnd, const wchar_t* value) { SetFocus(hwnd); SetWindowTextW(hwnd, value); };
    auto enter = [](HWND hwnd) { SendMessageW(hwnd, WM_KEYDOWN, VK_RETURN, 0); };
    set(depthControl, L" 325.5e0 ");
    SendMessageW(depthControl, EM_SETSEL, 1, 3);
    gui.update(status());
    DWORD first = 0, last = 0;
    SendMessageW(depthControl, EM_GETSEL, (WPARAM)&first, (LPARAM)&last);
    check(text(depthControl) == L" 325.5e0 " && first == 1 && last == 3, "poll preserves dirty text and selection");
    enter(depthControl);
    check(m.calls == 1 && m.refreshes == 1 && m.last == set_request(depth, "325.5") &&
        text(depthControl) == L"325.5", "Enter sends once and reflects response");
    SetFocus(trailControl);
    check(m.calls == 1, "focus change after Enter does not send again");
    set(trailControl, L"17.25"); SetFocus(depthControl);
    check(m.calls == 2 && m.last == set_request(trail, "17.25"), "focus moves to another edit and commits");
    set(depthControl, L"326"); SetFocus(defaultsControl);
    check(m.calls == 3 && m.last == set_request(depth, "326"), "focus moves to a button and commits");
    set(depthControl, L"10001"); SetFocus(trailControl);
    check(m.calls == 3 && text(depthControl) == L"326" && text(gui.hwnd(feedback)) == wide(invalidNumber),
        "invalid blur restores the confirmed value without sending");
    set(trailControl, L"12"); SendMessageW(trailControl, WM_KEYDOWN, VK_ESCAPE, 0);
    check(m.calls == 3 && text(trailControl) == L"17.25", "Escape restores confirmed text");
    set(depthControl, L"330"); gui.api.set_visible(gui.view.view_context, 0);
    SetFocus(defaultsControl);
    SendMessageW(defaultsControl, BM_CLICK, 0, 0);
    check(m.calls == 3 && text(depthControl) == L"326", "hide discards dirty edit and prevents sends");
    gui.api.set_visible(gui.view.view_context, 1);
    SendMessageW(gui.hwnd(shipBox), BM_CLICK, 0, 0);
    check(m.calls == 4 && m.last == set_request(underShip, "0"), "checkbox sends one scoped key");
    m.response = Mock::writeError;
    set(depthControl, L"800"); enter(depthControl);
    check(m.calls == 5 && m.refreshes == 4 && text(depthControl) == L"326" &&
        text(gui.hwnd(feedback)) == wide(writeFailed), "save failure restores value and shows reason");
    m.response = Mock::reject;
    set(depthControl, L"900"); enter(depthControl);
    check(m.calls == 6 && m.refreshes == 4 && text(depthControl) == L"326" &&
        text(gui.hwnd(feedback)) == wide(rejected), "rejection restores value");
    m.response = Mock::transport;
    set(depthControl, L"700"); enter(depthControl); enter(depthControl);
    check(m.calls == 7 && m.refreshes == 5 && text(depthControl) == L"326" && !IsWindowEnabled(depthControl) &&
        text(gui.hwnd(feedback)) == wide(uncertain), "transport loss restores value, disables edits and never retransmits");
    gui.update(status());
    m.response = Mock::malformed;
    set(depthControl, L"400"); enter(depthControl);
    check(m.calls == 8 && m.refreshes == 6 && text(depthControl) == L"300" && !IsWindowEnabled(depthControl),
        "wrong-key success is treated as unknown");
    gui.update(status());
    m.response = Mock::accept;
    SendMessageW(defaultsControl, BM_CLICK, 0, 0);
    check(m.calls == 9 && m.refreshes == 7 && m.last == defaults_request && text(depthControl) == L"300",
        "defaults submits one bulk request");
    set(depthControl, L"987");
    gui.api.set_connected(gui.view.view_context, 0);
    enter(depthControl);
    check(m.calls == 9 && text(depthControl) == wide(dash) && !IsWindowEnabled(depthControl),
        "disconnect discards pending changes and forbids sending");
    gui.api.set_connected(gui.view.view_context, 1);
    gui.update(R"({"rows":[]})");
    check(text(depthControl) == L"300" && IsWindowEnabled(depthControl), "reconnect accepts fresh config even with missing status");
    gui.close();
}
}
int main(int argc, char** argv) {
    if (argc != 2) { std::puts("usage: test_fakemissile_gui <fakemissile.dll>"); return 2; }
    model_tests();
    Gui gui;
    if (gui.load(argv[1])) {
        layout_tests(gui, 96, 525, false);
        layout_tests(gui, 120, 525, true);
        layout_tests(gui, 120, 850, false);
        layout_tests(gui, 144, 525, true);
        layout_tests(gui, 144, 850, false);
        operation_tests(gui);
    }
    if (failures) { std::printf("RESULT: FAIL (%d checks)\n", failures); return 1; }
    std::puts("RESULT: ok");
    return 0;
}
